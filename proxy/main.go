// TCP proxy with Postgres protocol parser and HTTP control plane.
//
// Data plane: listens on --listen, dials --target. Per connection runs two
// goroutines (one per direction) that pass bytes through unchanged while a
// streaming parser counts bytes, messages, and per-type histograms.
//
// Control plane: HTTP on --control. POST /reset?label=... zeros counters and
// arms the marker watcher; GET /snapshot returns the current counters as JSON;
// GET /health is liveness.
//
// Marker: when --mark is set, the parser scans Q-message and Parse-message
// payloads for the marker string; on first sight, it auto-resets counters so
// warmup iterations are excluded.
package main

import (
	"bytes"
	"encoding/binary"
	"encoding/json"
	"flag"
	"fmt"
	"io"
	"log"
	"net"
	"net/http"
	"sync"
	"sync/atomic"
	"time"
)

type direction int

const (
	c2s direction = 0
	s2c direction = 1
)

type counters struct {
	mu                  sync.Mutex
	label               string
	resetAt             int64 // unix nanos
	armedAt             int64
	armed               bool
	markerSeen          bool
	bytes               [2]uint64
	messages            [2]uint64
	messagesByType      [2]map[byte]uint64
	connectionsOpened   uint64
	connectionsClosed   uint64
}

func newCounters() *counters {
	return &counters{
		messagesByType: [2]map[byte]uint64{{}, {}},
	}
}

func (c *counters) snapshot() map[string]any {
	c.mu.Lock()
	defer c.mu.Unlock()
	byType := func(d direction) map[string]uint64 {
		m := map[string]uint64{}
		for k, v := range c.messagesByType[d] {
			m[string([]byte{k})] = v
		}
		return m
	}
	return map[string]any{
		"label":              c.label,
		"reset_at_unix_ns":   c.resetAt,
		"armed":              c.armed,
		"marker_seen":        c.markerSeen,
		"connections_opened": atomic.LoadUint64(&c.connectionsOpened),
		"connections_closed": atomic.LoadUint64(&c.connectionsClosed),
		"client_to_server": map[string]any{
			"bytes":             c.bytes[c2s],
			"messages":          c.messages[c2s],
			"messages_by_type":  byType(c2s),
		},
		"server_to_client": map[string]any{
			"bytes":             c.bytes[s2c],
			"messages":          c.messages[s2c],
			"messages_by_type":  byType(s2c),
		},
	}
}

func (c *counters) reset(label string, armMarker bool) {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.label = label
	c.resetAt = nowNs()
	c.armed = armMarker
	c.armedAt = c.resetAt
	c.markerSeen = false
	c.bytes = [2]uint64{}
	c.messages = [2]uint64{}
	c.messagesByType = [2]map[byte]uint64{{}, {}}
	// connection counters intentionally not reset
}

func (c *counters) markerArmed() bool {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.armed && !c.markerSeen
}

func (c *counters) markerHit() {
	c.mu.Lock()
	defer c.mu.Unlock()
	// Reset all counters as if /reset was called again with same label.
	label := c.label
	c.label = label
	c.resetAt = nowNs()
	c.markerSeen = true
	c.bytes = [2]uint64{}
	c.messages = [2]uint64{}
	c.messagesByType = [2]map[byte]uint64{{}, {}}
}

func nowNs() int64 { return time.Now().UnixNano() }

func (c *counters) recordBytes(d direction, n int) {
	c.mu.Lock()
	c.bytes[d] += uint64(n)
	c.mu.Unlock()
}

func (c *counters) recordMessage(d direction, t byte) {
	c.mu.Lock()
	c.messages[d]++
	if c.messagesByType[d] == nil {
		c.messagesByType[d] = map[byte]uint64{}
	}
	c.messagesByType[d][t]++
	c.mu.Unlock()
}

// connState tracks per-direction parser state for a single TCP connection.
type connState struct {
	startupDone bool
	buf         []byte
}

// parseStream feeds bytes into the per-direction parser, calls onMessage for
// each fully-framed Postgres protocol message, and (when armed) detects the
// marker string in Q and Parse payloads to trigger counter reset.
//
// During the startup phase (first message from client only) the framing is
// length-only (no type byte). After that, all messages are typed.
func (st *connState) feed(b []byte, d direction, c *counters, marker []byte) {
	st.buf = append(st.buf, b...)
	for {
		if !st.startupDone && d == c2s {
			if len(st.buf) < 4 {
				return
			}
			length := int(binary.BigEndian.Uint32(st.buf[:4]))
			if length < 4 || length > 1<<20 {
				// Bogus framing — give up parsing this direction. Bytes are
				// still counted at the caller; we just won't report messages.
				st.buf = nil
				return
			}
			if len(st.buf) < length {
				return
			}
			// Treat startup as a single synthetic message of type '\x00'.
			c.recordMessage(d, 0)
			st.buf = st.buf[length:]
			st.startupDone = true
			continue
		}
		// Typed framing: 1 type byte + 4 length bytes (length includes itself
		// but not the type byte) + payload.
		if len(st.buf) < 5 {
			return
		}
		t := st.buf[0]
		length := int(binary.BigEndian.Uint32(st.buf[1:5]))
		if length < 4 || length > 1<<24 {
			st.buf = nil
			return
		}
		total := 1 + length
		if len(st.buf) < total {
			return
		}
		payload := st.buf[5:total]
		c.recordMessage(d, t)
		if len(marker) > 0 && c.markerArmed() {
			if (t == 'Q' || t == 'P') && bytes.Contains(payload, marker) {
				c.markerHit()
			}
		}
		st.buf = st.buf[total:]
	}
}

func proxyOne(src, dst net.Conn, d direction, c *counters, marker []byte, done chan<- struct{}) {
	defer func() { done <- struct{}{} }()
	st := &connState{}
	bufp := make([]byte, 32*1024)
	for {
		n, err := src.Read(bufp)
		if n > 0 {
			c.recordBytes(d, n)
			st.feed(bufp[:n], d, c, marker)
			if _, werr := dst.Write(bufp[:n]); werr != nil {
				return
			}
		}
		if err != nil {
			if err != io.EOF {
				// silent; benign on shutdown
			}
			return
		}
	}
}

func handleConn(client net.Conn, target string, c *counters, marker []byte) {
	defer client.Close()
	server, err := net.Dial("tcp", target)
	if err != nil {
		log.Printf("proxy: dial %s: %v", target, err)
		return
	}
	defer server.Close()
	atomic.AddUint64(&c.connectionsOpened, 1)
	defer atomic.AddUint64(&c.connectionsClosed, 1)
	done := make(chan struct{}, 2)
	go proxyOne(client, server, c2s, c, marker, done)
	go proxyOne(server, client, s2c, c, marker, done)
	<-done
	// closing either side will unblock the other Read
	_ = server.Close()
	_ = client.Close()
	<-done
}

func startControl(addr string, c *counters) {
	mux := http.NewServeMux()
	mux.HandleFunc("/health", func(w http.ResponseWriter, r *http.Request) {
		fmt.Fprint(w, "ok\n")
	})
	mux.HandleFunc("/snapshot", func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "application/json")
		_ = json.NewEncoder(w).Encode(c.snapshot())
	})
	mux.HandleFunc("/reset", func(w http.ResponseWriter, r *http.Request) {
		if r.Method != http.MethodPost {
			http.Error(w, "POST only", http.StatusMethodNotAllowed)
			return
		}
		label := r.URL.Query().Get("label")
		armMarker := r.URL.Query().Get("mark") != ""
		c.reset(label, armMarker)
		w.Header().Set("Content-Type", "application/json")
		_ = json.NewEncoder(w).Encode(map[string]any{"ok": true, "label": label, "armed": armMarker})
	})
	srv := &http.Server{Addr: addr, Handler: mux}
	go func() {
		if err := srv.ListenAndServe(); err != nil && err != http.ErrServerClosed {
			log.Fatalf("control plane: %v", err)
		}
	}()
}

func main() {
	listen := flag.String("listen", "127.0.0.1:6432", "data plane listen address")
	target := flag.String("target", "127.0.0.1:5432", "upstream Postgres address")
	control := flag.String("control", "127.0.0.1:6433", "control plane HTTP address")
	mark := flag.String("mark", "PROXY_MARK_BEGIN", "marker string; when found in Q/Parse, auto-resets counters")
	flag.Parse()

	c := newCounters()
	startControl(*control, c)

	ln, err := net.Listen("tcp", *listen)
	if err != nil {
		log.Fatalf("listen %s: %v", *listen, err)
	}
	log.Printf("proxy: data=%s target=%s control=%s mark=%q", *listen, *target, *control, *mark)

	marker := []byte(*mark)
	for {
		conn, err := ln.Accept()
		if err != nil {
			log.Printf("accept: %v", err)
			continue
		}
		go handleConn(conn, *target, c, marker)
	}
}

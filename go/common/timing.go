package common

import (
	"math"
	"sort"
	"time"
)

// Run executes the warmup + measured timing loop. The `do` closure performs
// one iteration end-to-end (including result-row consumption). Returns the
// measured-only timings in nanoseconds.
//
// If proxyMark is set, after warmup and before measured iterations, mark()
// is invoked exactly once.
func Run(iterations, warmup int, do func() error, mark func() error) ([]int64, time.Duration, error) {
	for i := 0; i < warmup; i++ {
		if err := do(); err != nil {
			return nil, 0, err
		}
	}
	if mark != nil {
		if err := mark(); err != nil {
			return nil, 0, err
		}
	}
	measured := iterations - warmup
	timings := make([]int64, measured)
	wall := time.Now()
	for i := 0; i < measured; i++ {
		t := time.Now()
		if err := do(); err != nil {
			return nil, 0, err
		}
		timings[i] = time.Since(t).Nanoseconds()
	}
	return timings, time.Since(wall), nil
}

type Summary struct {
	Min    int64   `json:"min"`
	P50    int64   `json:"p50"`
	P95    int64   `json:"p95"`
	P99    int64   `json:"p99"`
	P999   int64   `json:"p999"`
	Max    int64   `json:"max"`
	Mean   float64 `json:"mean"`
	Stddev float64 `json:"stddev"`
}

func Summarize(timings []int64) Summary {
	if len(timings) == 0 {
		return Summary{}
	}
	sorted := make([]int64, len(timings))
	copy(sorted, timings)
	sort.Slice(sorted, func(i, j int) bool { return sorted[i] < sorted[j] })
	pct := func(p float64) int64 {
		idx := int(float64(len(sorted)-1) * p)
		return sorted[idx]
	}
	var sum float64
	for _, v := range timings {
		sum += float64(v)
	}
	mean := sum / float64(len(timings))
	var sq float64
	for _, v := range timings {
		d := float64(v) - mean
		sq += d * d
	}
	stddev := math.Sqrt(sq / float64(len(timings)))
	return Summary{
		Min:    sorted[0],
		P50:    pct(0.50),
		P95:    pct(0.95),
		P99:    pct(0.99),
		P999:   pct(0.999),
		Max:    sorted[len(sorted)-1],
		Mean:   mean,
		Stddev: stddev,
	}
}

// pgx-conn benchmark: pgx.Conn used directly (not via database/sql).
//
// Default mode: stock `conn.QueryRow(ctx, sql)` — pgx v5 default is
// QueryExecModeCacheStatement, so it auto-prepares and caches by SQL string.
// Prepared mode: `conn.Prepare(ctx, name, sql)` once, then call by name.
package main

import (
	"context"
	"fmt"
	"math"
	"os"
	"runtime/debug"
	"time"

	"github.com/jackc/pgx/v5"
	"github.com/jncsoftware/pgbench/go/common"
)

// Volatile sink prevents the optimizer from eliding the row decode.
var sink int64

const driverName = "pgx-conn"
const library = "github.com/jackc/pgx/v5"

func main() {
	if err := run(); err != nil {
		fmt.Fprintln(os.Stderr, "error:", err)
		os.Exit(1)
	}
}

func run() error {
	f := common.ParseFlags()
	scen, err := common.LoadScenario(f.Catalog, f.Scenario)
	if err != nil {
		return err
	}
	scen = common.ApplyOverrides(f, scen)

	if scen.ResultFormat == "text" {
		return common.EmitSkipped(f, scen, driverName, library, "pgx.Conn does not expose result-format selection; text not supported for binary-capable types")
	}

	ctx := context.Background()
	cfg, err := pgx.ParseConfig(fmt.Sprintf("host=%s port=%d user=%s password=%s dbname=%s sslmode=disable",
		f.Host, f.Port, f.User, f.Password, f.DB))
	if err != nil {
		return err
	}
	conn, err := pgx.ConnectConfig(ctx, cfg)
	if err != nil {
		return err
	}
	defer conn.Close(ctx)

	var stmtName string
	if scen.Mode == "prepared" {
		const name = "stmt1"
		if _, err := conn.Prepare(ctx, name, scen.SQL); err != nil {
			return err
		}
		stmtName = name
	}

	scan := scanFor(scen.Scan)
	do := func() error {
		var sql string
		if scen.Mode == "prepared" {
			sql = stmtName
		} else {
			sql = scen.SQL
		}
		rows, err := conn.Query(ctx, sql)
		if err != nil {
			return err
		}
		for rows.Next() {
			if err := scan(rows); err != nil {
				rows.Close()
				return err
			}
		}
		rows.Close()
		return rows.Err()
	}

	var mark func() error
	if f.ProxyMark {
		mark = func() error {
			_, err := conn.Exec(ctx, "SELECT 'PROXY_MARK_BEGIN'")
			return err
		}
	}

	started := time.Now()
	timings, wall, err := common.Run(scen.Iterations, scen.Warmup, do, mark)
	if err != nil {
		return err
	}

	meta := common.Meta{
		Driver:         driverName,
		Library:        library,
		LibraryVersion: pgxVersion(),
		ActualFormat:   "binary", // pgx default for prepared/extended
	}
	if scen.Mode == "default" {
		meta.ActualFormat = "binary"
	}
	return common.Emit(f, scen, meta, timings, wall, started)
}

func scanFor(mode string) func(pgx.Rows) error {
	switch mode {
	case "read-int":
		return func(r pgx.Rows) error {
			var n int64
			return r.Scan(&n)
		}
	case "read-text":
		return func(r pgx.Rows) error {
			var s string
			return r.Scan(&s)
		}
	case "read-mixed":
		return func(r pgx.Rows) error {
			var i int32
			var s string
			var f float64
			var d time.Time
			var ts time.Time
			if err := r.Scan(&i, &s, &f, &d, &ts); err != nil {
				return err
			}
			sink ^= int64(i) ^ int64(len(s)) ^ int64(math.Float64bits(f)) ^ d.Unix() ^ ts.UnixMicro()
			return nil
		}
	case "discard":
		return func(r pgx.Rows) error { return nil }
	}
	return func(r pgx.Rows) error {
		var n int64
		return r.Scan(&n)
	}
}

func pgxVersion() string {
	if bi, ok := debug.ReadBuildInfo(); ok {
		for _, d := range bi.Deps {
			if d.Path == "github.com/jackc/pgx/v5" {
				return d.Version
			}
		}
	}
	return ""
}

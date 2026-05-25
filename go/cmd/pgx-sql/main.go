// pgx-sql benchmark: pgx driver via database/sql.
//
// Default mode: stock `conn.QueryRowContext(ctx, sql)` — uses pgx underneath,
// which auto-prepares and caches by SQL string at the pgx layer.
// Prepared mode: `conn.PrepareContext(ctx, sql)` once, then `stmt.QueryRowContext`.
// A single Conn is pinned for the run so we don't pool-rotate.
package main

import (
	"context"
	"database/sql"
	"fmt"
	"math"
	"os"
	"runtime/debug"
	"time"

	"github.com/jackc/pgx/v5"
	"github.com/jackc/pgx/v5/stdlib"
	"github.com/jncsoftware/pgbench/go/common"
)

// Volatile sink prevents the optimizer from eliding the row decode.
var sink int64

const driverName = "pgx-sql"
const library = "github.com/jackc/pgx/v5/stdlib"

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

	if scen.ResultFormat == "binary" {
		return common.EmitSkipped(f, scen, driverName, library, "database/sql exposes only text-marshalled values to the driver layer")
	}

	ctx := context.Background()
	cfg, err := pgx.ParseConfig(fmt.Sprintf("host=%s port=%d user=%s password=%s dbname=%s sslmode=disable",
		f.Host, f.Port, f.User, f.Password, f.DB))
	if err != nil {
		return err
	}
	db := sql.OpenDB(stdlib.GetConnector(*cfg))
	defer db.Close()
	conn, err := db.Conn(ctx)
	if err != nil {
		return err
	}
	defer conn.Close()

	var stmt *sql.Stmt
	if scen.Mode == "prepared" {
		stmt, err = conn.PrepareContext(ctx, scen.SQL)
		if err != nil {
			return err
		}
		defer stmt.Close()
	}

	do := func() error {
		var (
			rows *sql.Rows
			err  error
		)
		if stmt != nil {
			rows, err = stmt.QueryContext(ctx)
		} else {
			rows, err = conn.QueryContext(ctx, scen.SQL)
		}
		if err != nil {
			return err
		}
		for rows.Next() {
			if err := scanRow(scen.Scan, rows); err != nil {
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
			_, err := conn.ExecContext(ctx, "SELECT 'PROXY_MARK_BEGIN'")
			return err
		}
	}

	started := time.Now()
	timings, wall, err := common.Run(scen.Iterations, scen.Warmup, do, mark)
	if err != nil {
		return err
	}

	return common.Emit(f, scen, common.Meta{
		Driver:         driverName,
		Library:        library,
		LibraryVersion: pgxVersion(),
		ActualFormat:   "text",
	}, timings, wall, started)
}

func scanRow(mode string, rows *sql.Rows) error {
	switch mode {
	case "read-text":
		var s string
		return rows.Scan(&s)
	case "read-mixed":
		var i int32
		var s string
		var f float64
		var d time.Time
		var ts time.Time
		if err := rows.Scan(&i, &s, &f, &d, &ts); err != nil {
			return err
		}
		sink ^= int64(i) ^ int64(len(s)) ^ int64(math.Float64bits(f)) ^ d.Unix() ^ ts.UnixMicro()
		return nil
	case "discard":
		return nil
	}
	var n int64
	return rows.Scan(&n)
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

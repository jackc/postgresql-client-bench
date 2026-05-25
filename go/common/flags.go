package common

import (
	"flag"
	"os"
)

type Flags struct {
	Scenario   string
	Catalog    string
	Iterations int
	Warmup     int
	Host       string
	Port       int
	User       string
	Password   string
	DB         string
	Output     string
	EmitRaw    bool
	ProxyMark  bool
}

func ParseFlags() Flags {
	f := Flags{}
	flag.StringVar(&f.Scenario, "scenario", "", "scenario name (required)")
	flag.StringVar(&f.Catalog, "catalog", "scripts/scenarios.json", "path to scenarios catalog")
	flag.IntVar(&f.Iterations, "iterations", 0, "override catalog iterations (0 = use catalog)")
	flag.IntVar(&f.Warmup, "warmup", -1, "override catalog warmup (-1 = use catalog)")
	flag.StringVar(&f.Host, "host", envOr("PGHOST", "localhost"), "Postgres host")
	flag.IntVar(&f.Port, "port", 5432, "Postgres port")
	flag.StringVar(&f.User, "user", envOr("PGUSER", "postgres"), "Postgres user")
	flag.StringVar(&f.Password, "password", envOr("PGPASSWORD", "postgres"), "Postgres password")
	flag.StringVar(&f.DB, "db", envOr("PGDATABASE", "postgres"), "Postgres database")
	flag.StringVar(&f.Output, "output", "-", "JSON output path (- = stdout)")
	flag.BoolVar(&f.EmitRaw, "emit-raw", false, "include per-iteration timings_ns array")
	flag.BoolVar(&f.ProxyMark, "proxy-mark", false, "emit SELECT 'PROXY_MARK_BEGIN' between warmup and measured")
	flag.Parse()
	if f.Scenario == "" {
		flag.Usage()
		os.Exit(2)
	}
	return f
}

func envOr(k, d string) string {
	if v := os.Getenv(k); v != "" {
		return v
	}
	return d
}

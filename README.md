# PostgreSQL client overhead benchmark

Measures per-query overhead of `SELECT 1` across 8 driver variants in five
languages, in default and explicit-prepared modes. Also captures the on-wire
byte/message count via a custom TCP proxy.

## Drivers tested

| # | Language | Driver | Variant |
|---|---|---|---|
| 1 | Go | pgx v5 | direct `pgx.Conn` |
| 2 | Go | pgx v5 stdlib | via `database/sql` |
| 3 | C | libpq | — |
| 4 | Ruby | pg gem | — |
| 5 | Rust | `postgres` crate | sync |
| 6 | Rust | `tokio-postgres` | async (current_thread) |
| 7 | Python | psycopg3 | sync |
| 8 | Python | asyncpg | async (stdlib asyncio) |

## Methodology

- Persistent connection per scenario (connection setup excluded from timing).
- 100 000 measured iterations + 10 000 warmup (discarded). Catalog-overridable.
- Monotonic timer per language (Go `time.Now`, C `clock_gettime(CLOCK_MONOTONIC)`,
  Ruby `Process.clock_gettime(:nanosecond)`, Rust `Instant`, Python
  `time.perf_counter_ns`).
- `sslmode=disable` to remove TLS variance.
- **CPU pinning** via `taskset -c 0` (on by default) — without it, run-to-run
  variance hits ±25% on the fastest drivers because the kernel migrates the
  benchmark process between cores, scrambling L1/L2 cache state. Pinning makes
  the median rock-stable. Disable with `--no-pin`; change CPU with
  `--pin-cpu=N`.
- Each iteration consumes the result row (`Scan` / `fetchone` / `PQgetvalue`).
- Network capture is a separate pass through a TCP proxy on `127.0.0.1:6432`
  that parses the Postgres protocol and counts bytes/messages per direction.
  A marker query (`SELECT 'PROXY_MARK_BEGIN'`) issued between warmup and
  measured iterations resets proxy counters so per-query averages are exact.

### Default vs prepared — what they really do

| Driver | Default mode wire | Prepared mode wire |
|---|---|---|
| pgx.Conn | `B`/`E`/`S` (auto-cached after iter 1) | `B`/`E`/`S` |
| pgx + db/sql | `B`/`E`/`S` (auto-cached after iter 1) | `B`/`E`/`S` |
| libpq | `Q` (simple-query) | `B`/`E`/`S` |
| pg gem | `Q` (simple-query) | `B`/`E`/`S` |
| rust-postgres | `P`/`B`/`D`/`E`/`S` (unnamed extended per call) | `B`/`E`/`S` |
| tokio-postgres | `P`/`B`/`D`/`E`/`S` (unnamed extended per call) | `B`/`E`/`S` |
| psycopg3 | first 5 calls `P`/`B`/`D`/`E`/`S`, then `B`/`E`/`S` | `B`/`E`/`S` |
| asyncpg | `B`/`E`/`S` (auto-cached after iter 1) | `B`/`E`/`S` |

So default-mode for pgx and asyncpg should be essentially identical to prepared,
because they already auto-prepare-and-cache. psycopg3 default is close (90k of
100k calls reuse a cached prepare). libpq, pg gem, rust-postgres, and
tokio-postgres show the real difference between default and prepared.

## Running

```sh
make build                       # build every driver binary
python scripts/run-all.py all    # preflight + build + timing + proxy + aggregate
```

Outputs land in `results/`:
- `results/timings/<driver>-<scenario>.json` — one per (driver, scenario)
- `results/proxy/<driver>-<scenario>.proxy.json` — proxy counter snapshot
- `results/combined.json` — merged
- `results/report.md` — markdown summary tables
- `results/logs/` — per-run stdout/stderr
- `results/environment.json` — tool versions and host info

Subset scenarios: `python scripts/run-all.py time --scenarios=select-1-prepared`.

## Adding test cases

Append a scenario object to `scripts/scenarios.json`. The binaries read the
catalog at startup; no code changes needed if you stay within the existing
dimension values:

- `mode`: `default` | `prepared`
- `result_format`: `driver-default` | `text` | `binary` (some drivers will skip
  unsupported combinations, reported as `status: "skipped"`)
- `scan`: `discard` | `read-int` | `read-text`
- `sql`, `expected_rows`, `iterations`, `warmup`

To add a new dimension value (e.g. a new `scan` mode for multi-row decoding),
extend each driver's dispatcher — one switch arm per language.

## CLI contract (every binary)

```
--scenario=NAME                 required, looked up in --catalog
--catalog=PATH                  default scripts/scenarios.json
--iterations=N --warmup=N       override catalog
--host --port --user --password --db
--output=PATH                   default stdout
--emit-raw                      include per-iteration timings_ns array
--proxy-mark                    emit marker between warmup and measured
```

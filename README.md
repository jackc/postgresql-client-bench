# PostgreSQL client overhead benchmark

Measures per-query overhead across 8 driver variants in five languages, in
default and explicit-prepared modes, against a small catalog of scenarios that
range from `SELECT 1` (pure protocol overhead) to 100-row mixed-type results
(per-row type decoding). Also captures the on-wire byte/message count via a
custom TCP proxy.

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

## Scenarios

| Scenario | Rows × cols | Result format | Iterations (warmup) | What it isolates |
|---|---|---|---|---|
| `select-1-default` | 1 × 1 (int4) | driver-default | 100 000 (10 000) | Pure per-query protocol overhead, default mode |
| `select-1-prepared` | 1 × 1 (int4) | driver-default | 100 000 (10 000) | Pure per-query protocol overhead, explicit-prepared |
| `select-mixed-1row-default` | 1 × 5 mixed | driver-default | 50 000 (5 000) | Per-query type-decode cost, default mode |
| `select-mixed-1row-prepared-text` | 1 × 5 mixed | text | 50 000 (5 000) | Text decode of mixed types, prepared |
| `select-mixed-1row-prepared-binary` | 1 × 5 mixed | binary | 50 000 (5 000) | Binary decode of mixed types, prepared |
| `select-mixed-100rows-default` | 100 × 5 mixed | driver-default | 5 000 (500) | Per-row decode cost at scale, default mode |
| `select-mixed-100rows-prepared-text` | 100 × 5 mixed | text | 5 000 (500) | Text per-row decode at scale, prepared |
| `select-mixed-100rows-prepared-binary` | 100 × 5 mixed | binary | 5 000 (500) | Binary per-row decode at scale, prepared |

The "mixed" scenarios return five columns in a fixed order: `int4, text, float8,
date, timestamptz`. Each client parses every column of every row into the
native language type (`time.Time` in Go, `chrono::NaiveDate`/`DateTime<Utc>` in
Rust, `datetime.date`/`datetime` in Python, `Date`/`Time` via
`PG::BasicTypeMapForResults` in Ruby, hand-rolled `sscanf` for text and
big-endian intrinsics for binary in C), with the parsed values XOR-folded into
a sink variable so optimizers can't elide the decode. This means the prepared-
text vs prepared-binary scenarios are a direct comparison of each driver's
text vs binary type decoders, not just protocol-format selection.

Drivers without a configurable result format mark unsupported variants as
`status: "skipped"` rather than running them in the wrong format:

- pgx-conn, rust-postgres, tokio-postgres, asyncpg: skip `*-prepared-text` (binary-only).
- pgx-sql: skips `*-prepared-binary` (database/sql exposes only text).
- libpq, psycopg, pg: run all six.

## Methodology

- Persistent connection per scenario (connection setup excluded from timing).
- Iteration and warmup counts per scenario (see catalog above); overridable on
  the CLI with `--iterations` / `--warmup`.
- Monotonic timer per language (Go `time.Now`, C `clock_gettime(CLOCK_MONOTONIC)`,
  Ruby `Process.clock_gettime(:nanosecond)`, Rust `Instant`, Python
  `time.perf_counter_ns`).
- `sslmode=disable` to remove TLS variance.
- **CPU pinning** via `taskset -c 0` (on by default) — without it, run-to-run
  variance hits ±25% on the fastest drivers because the kernel migrates the
  benchmark process between cores, scrambling L1/L2 cache state. Pinning makes
  the median rock-stable. Disable with `--no-pin`; change CPU with
  `--pin-cpu=N`.
- Each iteration consumes the result. For `read-int` / `read-text` scenarios
  that's one typed scan of the first column. For `read-mixed` it's every column
  of every row, parsed into native types — the timing reflects real decoding
  work, not just byte fetching.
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
- `scan`: `discard` | `read-int` | `read-text` | `read-mixed`
- `sql`, `expected_rows`, `iterations`, `warmup`

`read-mixed` requires the result to have exactly five columns in the order
`int4, text, float8, date, timestamptz` — the per-language decoders are
hard-coded to that shape.

To add a new dimension value (e.g. another `scan` mode), extend each driver's
dispatcher — one switch arm per language.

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

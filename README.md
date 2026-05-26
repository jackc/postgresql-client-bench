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

## Observations from a sample run

Numbers below are p50 from one local run against PostgreSQL 18.3 over a Unix
loopback connection, CPU-pinned to core 0. See `results/report.md` for the full
matrix.

- **The "fast" cluster is tighter than driver-choice debates suggest.** On
  `select-1-prepared`, the top six drivers (libpq, pg gem, pgx.Conn,
  rust-postgres, tokio-postgres, pgx + db/sql) all land within ~1.3µs
  (7.96–9.28µs). With a prepared statement, per-query cost is dominated by the
  syscalls and the protocol roundtrip, not the driver.
- **rust-postgres / tokio-postgres pay ~3× in default mode.** Because both
  emit `P`/`B`/`D`/`E`/`S` with an unnamed Parse on *every* call, their
  default-mode `SELECT 1` lands around 21–22µs versus ~9µs in prepared mode.
  In real applications, this is the single biggest performance footgun the
  bench surfaces: you have to opt in to prepared statements to get the
  numbers the README marketing implies.
- **libpq wins decisively on binary decode at scale.** On
  `select-mixed-100rows-prepared-binary`, libpq is 27.0µs versus 36.5µs for
  rust-postgres and 36.8µs for tokio-postgres — a ~25% edge from
  `-O3 -march=native -flto`, no allocation in PQgetvalue, and inlined
  big-endian intrinsics, on the same wire format and the same protocol.
- **pgx.Conn wins where the *driver's* defaults matter more than the
  language.** On `select-mixed-100rows-default`, pgx.Conn lands at 35.8µs
  versus 62.8µs for libpq — pgx auto-prepares and uses binary by default,
  while libpq's `PQexec` falls back to simple-query text. Same C decoder
  speed doesn't help when you're decoding text dates row by row.
- **database/sql costs about 0.5µs on small queries and ~10µs on 100-row
  decode.** pgx-conn → pgx-sql: 8.75→9.08µs on `select-1-default`,
  35.8→45.3µs on `select-mixed-100rows-default`. The reflection-based Scan
  path scales with column count × row count.
- **Async runtime overhead is in the noise.** tokio-postgres (current-thread
  runtime) trails the sync `postgres` crate by ~0.05µs on prepared SELECT 1.
  The tokio current-thread scheduler is not the bottleneck.
- **Python drivers invert with row count.** psycopg wins 1-row scenarios
  (12.4µs vs asyncpg 14.1µs on `select-mixed-1row-default`); asyncpg wins
  100-row scenarios (95.6µs vs 114.8µs). psycopg's cursor iteration adds
  per-row overhead; asyncpg materialises a list once and indexes into it.
- **GC tails are real for pg gem and psycopg on 100-row default.** p99/p50
  ratios are ~4× for pg gem (506/131µs) and ~3× for psycopg (319/115µs),
  versus ~1.1× for libpq and pgx.Conn. Allocation-heavy decode paths +
  generational GC = visible jitter even with CPU pinning.

### Bottom line

For most applications driver overhead is a rounding error — a typical real
query is 100µs–10ms of server-side and network time, and even the worst
driver here adds a single-digit percent on top. The bench is more useful as
a "are you using your driver right?" diagnostic than a driver-vs-driver
leaderboard: the largest swing it surfaces (rust-postgres' 3× default-mode
penalty) is a *defaults* problem, not a *language* problem. Where the
numbers *do* matter is high-qps overhead-bound workloads (heartbeats,
pool probes, transaction boilerplate) and decode-heavy batch jobs streaming
many small results.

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

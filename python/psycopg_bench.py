"""psycopg3 (sync) benchmark.

Default mode: stock `cur.execute(sql)` — psycopg's default prepare_threshold=5
means the first 5 calls re-parse, then it auto-prepares and reuses.
Prepared mode: `cur.execute(sql, prepare=True)` — prepares on first call.
"""
from __future__ import annotations

import sys
import time

import psycopg

import common


def main() -> int:
    flags = common.parse_flags()
    scen = common.apply_overrides(common.load_scenario(flags.catalog, flags.scenario), flags)

    binary = scen["result_format"] == "binary"
    actual_format = "binary" if binary else "text"
    meta = {
        "driver": "psycopg",
        "library": "psycopg",
        "library_version": psycopg.__version__,
        "actual_format": actual_format,
    }

    conn = psycopg.connect(
        host=flags.host, port=flags.port,
        user=flags.user, password=flags.password,
        dbname=flags.db, sslmode="disable",
    )
    cur = conn.cursor(binary=binary)

    sql = scen["sql"]
    mode = scen["mode"]
    scan = scen["scan"]

    sink = [0]

    def consume_mixed():
        s = 0
        for row in cur:
            s ^= row[0] ^ len(row[1]) ^ hash(row[2]) ^ row[3].toordinal() ^ int(row[4].timestamp() * 1e6)
        sink[0] ^= s

    if scan == "read-mixed":
        if mode == "prepared":
            def do_one():
                cur.execute(sql, prepare=True)
                consume_mixed()
        else:
            def do_one():
                cur.execute(sql)
                consume_mixed()
    elif mode == "prepared":
        do_one = lambda: (cur.execute(sql, prepare=True), cur.fetchone() if scan != "discard" else None)
    else:
        do_one = lambda: (cur.execute(sql), cur.fetchone() if scan != "discard" else None)

    # Warmup
    for _ in range(scen["warmup"]):
        do_one()

    if flags.proxy_mark:
        cur.execute("SELECT 'PROXY_MARK_BEGIN'")
        cur.fetchone()

    measured = scen["iterations"] - scen["warmup"]
    timings = [0] * measured
    started = common.iso_now()
    wall_start = time.perf_counter_ns()
    for i in range(measured):
        t = time.perf_counter_ns()
        do_one()
        timings[i] = time.perf_counter_ns() - t
    wall = (time.perf_counter_ns() - wall_start) / 1e9

    common.emit_ok(flags, scen, meta, timings, wall, started)
    cur.close()
    conn.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())

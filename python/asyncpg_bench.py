"""asyncpg benchmark.

Default mode: `await conn.fetch(sql)` — asyncpg's default
statement_cache_size=100 means it auto-prepares-and-caches.
Prepared mode: `stmt = await conn.prepare(sql)` once, then `await stmt.fetch()`.
"""
from __future__ import annotations

import asyncio
import sys
import time

import asyncpg

import common


async def amain() -> int:
    flags = common.parse_flags()
    scen = common.apply_overrides(common.load_scenario(flags.catalog, flags.scenario), flags)

    meta = {
        "driver": "asyncpg",
        "library": "asyncpg",
        "library_version": asyncpg.__version__,
        "actual_format": "binary",
    }
    if scen["result_format"] == "text":
        common.emit_skipped(flags, scen, meta, "asyncpg always uses binary format")
        return 0

    conn = await asyncpg.connect(
        host=flags.host, port=flags.port,
        user=flags.user, password=flags.password,
        database=flags.db, ssl=False,
    )

    sql = scen["sql"]
    mode = scen["mode"]
    scan = scen["scan"]

    sink = [0]

    if mode == "prepared":
        stmt = await conn.prepare(sql)
        if scan == "discard":
            async def do_one():
                await stmt.fetch()
        elif scan == "read-mixed":
            async def do_one():
                rows = await stmt.fetch()
                s = 0
                for row in rows:
                    s ^= row[0] ^ len(row[1]) ^ hash(row[2]) ^ row[3].toordinal() ^ int(row[4].timestamp() * 1e6)
                sink[0] ^= s
        else:
            async def do_one():
                rows = await stmt.fetch()
                if rows:
                    _ = rows[0][0]
    else:
        if scan == "discard":
            async def do_one():
                await conn.fetch(sql)
        elif scan == "read-mixed":
            async def do_one():
                rows = await conn.fetch(sql)
                s = 0
                for row in rows:
                    s ^= row[0] ^ len(row[1]) ^ hash(row[2]) ^ row[3].toordinal() ^ int(row[4].timestamp() * 1e6)
                sink[0] ^= s
        else:
            async def do_one():
                rows = await conn.fetch(sql)
                if rows:
                    _ = rows[0][0]

    for _ in range(scen["warmup"]):
        await do_one()

    if flags.proxy_mark:
        await conn.fetchval("SELECT 'PROXY_MARK_BEGIN'")

    measured = scen["iterations"] - scen["warmup"]
    timings = [0] * measured
    started = common.iso_now()
    wall_start = time.perf_counter_ns()
    for i in range(measured):
        t = time.perf_counter_ns()
        await do_one()
        timings[i] = time.perf_counter_ns() - t
    wall = (time.perf_counter_ns() - wall_start) / 1e9

    common.emit_ok(flags, scen, meta, timings, wall, started)
    await conn.close()
    return 0


if __name__ == "__main__":
    sys.exit(asyncio.run(amain()))

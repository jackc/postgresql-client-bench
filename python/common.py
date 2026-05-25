"""Shared CLI parsing, scenario loading, timing helpers, JSON output."""
from __future__ import annotations

import argparse
import dataclasses
import json
import math
import os
import sys
import time
from datetime import datetime, timezone


@dataclasses.dataclass
class Flags:
    scenario: str
    catalog: str
    iterations: int  # 0 = use catalog
    warmup: int      # -1 = use catalog
    host: str
    port: int
    user: str
    password: str
    db: str
    output: str
    emit_raw: bool
    proxy_mark: bool


def parse_flags() -> Flags:
    p = argparse.ArgumentParser()
    p.add_argument("--scenario", required=True)
    p.add_argument("--catalog", default="scripts/scenarios.json")
    p.add_argument("--iterations", type=int, default=0)
    p.add_argument("--warmup", type=int, default=-1)
    p.add_argument("--host", default=os.environ.get("PGHOST", "localhost"))
    p.add_argument("--port", type=int, default=5432)
    p.add_argument("--user", default=os.environ.get("PGUSER", "postgres"))
    p.add_argument("--password", default=os.environ.get("PGPASSWORD", "postgres"))
    p.add_argument("--db", default=os.environ.get("PGDATABASE", "postgres"))
    p.add_argument("--output", default="-")
    p.add_argument("--emit-raw", action="store_true")
    p.add_argument("--proxy-mark", action="store_true")
    a = p.parse_args()
    return Flags(
        scenario=a.scenario, catalog=a.catalog,
        iterations=a.iterations, warmup=a.warmup,
        host=a.host, port=a.port, user=a.user, password=a.password, db=a.db,
        output=a.output, emit_raw=a.emit_raw, proxy_mark=a.proxy_mark,
    )


def load_scenario(path: str, name: str) -> dict:
    with open(path, "r") as f:
        cat = json.load(f)
    for s in cat["scenarios"]:
        if s["name"] == name:
            return dict(s)
    raise SystemExit(f"scenario {name} not in {path}")


def apply_overrides(scen: dict, flags: Flags) -> dict:
    scen = dict(scen)
    if flags.iterations > 0:
        scen["iterations"] = flags.iterations
    if flags.warmup >= 0:
        scen["warmup"] = flags.warmup
    return scen


def summarize(timings: list[int]) -> dict:
    sorted_t = sorted(timings)
    n = len(sorted_t)
    pct = lambda p: sorted_t[int((n - 1) * p)]
    mean = sum(timings) / n
    sq = sum((v - mean) ** 2 for v in timings)
    return {
        "min": sorted_t[0],
        "p50": pct(0.50),
        "p95": pct(0.95),
        "p99": pct(0.99),
        "p999": pct(0.999),
        "max": sorted_t[-1],
        "mean": mean,
        "stddev": math.sqrt(sq / n),
    }


def emit_ok(flags: Flags, scen: dict, meta: dict, timings: list[int],
            wall_seconds: float, started: str) -> None:
    out = {
        "schema_version": 1,
        "status": "ok",
        "driver": meta["driver"],
        "language": "python",
        "library": meta["library"],
        "library_version": meta["library_version"],
        "runtime_version": f"python {sys.version_info.major}.{sys.version_info.minor}.{sys.version_info.micro}",
        "scenario": scen["name"],
        "scenario_resolved": scen,
        "actual_result_format": meta["actual_format"],
        "iterations": scen["iterations"],
        "warmup": scen["warmup"],
        "measured_iterations": len(timings),
        "host": flags.host,
        "port": flags.port,
        "started_at": started,
        "wall_seconds": wall_seconds,
        "summary_ns": summarize(timings),
    }
    if flags.emit_raw:
        out["timings_ns"] = timings
    _write(flags.output, out)


def emit_skipped(flags: Flags, scen: dict, meta: dict, reason: str) -> None:
    out = {
        "schema_version": 1,
        "status": "skipped",
        "skip_reason": reason,
        "driver": meta["driver"],
        "language": "python",
        "library": meta["library"],
        "library_version": meta["library_version"],
        "runtime_version": f"python {sys.version_info.major}.{sys.version_info.minor}.{sys.version_info.micro}",
        "scenario": scen["name"],
        "scenario_resolved": scen,
        "iterations": scen["iterations"],
        "warmup": scen["warmup"],
        "host": flags.host,
        "port": flags.port,
        "started_at": datetime.now(timezone.utc).isoformat(),
    }
    _write(flags.output, out)


def _write(path: str, obj: dict) -> None:
    data = json.dumps(obj, indent=2) + "\n"
    if path == "-":
        sys.stdout.write(data)
    else:
        with open(path, "w") as f:
            f.write(data)


def iso_now() -> str:
    return datetime.now(timezone.utc).isoformat()


def now_ns() -> int:
    return time.perf_counter_ns()

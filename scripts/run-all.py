#!/usr/bin/env python3
"""Orchestrator for the PostgreSQL client overhead benchmark.

Subcommands:
  preflight  Verify tool versions and Postgres reachability.
  build      Build every driver binary (delegates to top-level Makefile).
  time       Run the timing pass for each (driver, scenario) against PG directly.
  proxy      Run the proxy pass for each (driver, scenario) through the TCP proxy.
  aggregate  Merge timing + proxy results into combined.json and report.md.
  all        preflight, build, time, proxy, aggregate in sequence.

Use --scenarios=NAME[,NAME...] to subset the catalog (default: all).
"""
from __future__ import annotations

import argparse
import contextlib
import json
import os
import shutil
import socket
import subprocess
import sys
import time
import urllib.error
import urllib.request
from datetime import datetime, timezone
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
CATALOG_PATH = ROOT / "scripts" / "scenarios.json"

# Ensure mise-managed tool shims are on PATH for subprocess calls.
_MISE_SHIMS = "/persist/shared/mise/data/shims"
if Path(_MISE_SHIMS).is_dir() and _MISE_SHIMS not in os.environ.get("PATH", ""):
    os.environ["PATH"] = _MISE_SHIMS + ":" + os.environ.get("PATH", "")
RESULTS = ROOT / "results"
TIMINGS_DIR = RESULTS / "timings"
PROXY_DIR = RESULTS / "proxy"
LOGS_DIR = RESULTS / "logs"

PROXY_BIN = ROOT / "bin" / "proxy"
PROXY_LISTEN = "127.0.0.1:6432"
PROXY_CONTROL = "127.0.0.1:6433"
PROXY_TARGET = "127.0.0.1:5432"


def load_catalog() -> dict:
    with open(CATALOG_PATH) as f:
        return json.load(f)


def driver_cmd(d: dict, args: list[str], pin_cpu: int | None = None) -> list[str]:
    base = [str(ROOT / d["bin"])] if "bin" in d else list(d["cmd"])
    if pin_cpu is not None and shutil.which("taskset"):
        return ["taskset", "-c", str(pin_cpu), *base, *args]
    return [*base, *args]


def run_subprocess(cmd: list[str], log_path: Path, env: dict | None = None) -> int:
    log_path.parent.mkdir(parents=True, exist_ok=True)
    with open(log_path, "w") as lf:
        proc = subprocess.run(cmd, cwd=ROOT, stdout=lf, stderr=subprocess.STDOUT, env=env)
    return proc.returncode


def http_get(url: str) -> dict:
    with urllib.request.urlopen(url) as r:
        return json.loads(r.read())


def http_post(url: str) -> dict:
    req = urllib.request.Request(url, method="POST", data=b"")
    with urllib.request.urlopen(req) as r:
        return json.loads(r.read())


def wait_for_port(addr: str, timeout: float = 5.0) -> None:
    host, port = addr.split(":")
    port = int(port)
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        with contextlib.closing(socket.socket(socket.AF_INET, socket.SOCK_STREAM)) as s:
            s.settimeout(0.2)
            try:
                s.connect((host, port))
                return
            except OSError:
                time.sleep(0.05)
    raise RuntimeError(f"timeout waiting for {addr}")


# ---------- subcommands -----------------------------------------------------

def cmd_preflight(args) -> int:
    print("[preflight] checking PG reachable …")
    r = subprocess.run(
        ["psql", "-h", "localhost", "-U", "postgres", "-d", "postgres", "-c", "SELECT 1"],
        env={**os.environ, "PGPASSWORD": "postgres"},
        capture_output=True,
    )
    if r.returncode != 0:
        print("FAIL:", r.stderr.decode(), file=sys.stderr)
        return 1
    env = {
        "started_at": datetime.now(timezone.utc).isoformat(),
        "postgres_version": subprocess.run(
            ["psql", "-h", "localhost", "-U", "postgres", "-d", "postgres", "-t", "-c", "SHOW server_version"],
            env={**os.environ, "PGPASSWORD": "postgres"},
            capture_output=True, text=True,
        ).stdout.strip(),
        "uname": subprocess.run(["uname", "-srm"], capture_output=True, text=True).stdout.strip(),
        "tools": {},
    }
    for tool, args in [("go", ["version"]), ("cargo", ["--version"]), ("rustc", ["--version"]),
                        ("cc", ["--version"]), ("ruby", ["--version"]), ("python", ["--version"]),
                        ("bundle", ["--version"]), ("pg_config", ["--version"])]:
        try:
            v = subprocess.run([tool, *args], capture_output=True, text=True, timeout=10)
            env["tools"][tool] = v.stdout.splitlines()[0] if v.stdout else v.stderr.splitlines()[0]
        except FileNotFoundError:
            env["tools"][tool] = "MISSING"
    RESULTS.mkdir(exist_ok=True)
    (RESULTS / "environment.json").write_text(json.dumps(env, indent=2) + "\n")
    print("[preflight] ok; env saved to results/environment.json")
    return 0


def cmd_build(args) -> int:
    print("[build] make build")
    r = subprocess.run(["make", "build"], cwd=ROOT)
    return r.returncode


def select_scenarios(args, cat: dict) -> list[dict]:
    if args.scenarios:
        wanted = set(args.scenarios.split(","))
        return [s for s in cat["scenarios"] if s["name"] in wanted]
    return cat["scenarios"]


def cmd_time(args) -> int:
    cat = load_catalog()
    scenarios = select_scenarios(args, cat)
    TIMINGS_DIR.mkdir(parents=True, exist_ok=True)
    LOGS_DIR.mkdir(parents=True, exist_ok=True)
    pin = None if args.no_pin else args.pin_cpu
    for d in cat["drivers"]:
        for s in scenarios:
            label = f"{d['name']}-{s['name']}"
            print(f"[time]  {label}")
            out = TIMINGS_DIR / f"{label}.json"
            log = LOGS_DIR / f"{label}.timing.log"
            cmd = driver_cmd(d, [
                "--scenario", s["name"],
                "--catalog", str(CATALOG_PATH),
                "--output", str(out),
                "--host", "127.0.0.1", "--port", "5432",
            ], pin_cpu=pin)
            rc = run_subprocess(cmd, log)
            if rc != 0:
                print(f"  FAIL rc={rc} — see {log}", file=sys.stderr)
    return 0


def cmd_proxy(args) -> int:
    cat = load_catalog()
    scenarios = select_scenarios(args, cat)
    PROXY_DIR.mkdir(parents=True, exist_ok=True)
    LOGS_DIR.mkdir(parents=True, exist_ok=True)

    proxy_log = open(LOGS_DIR / "proxy.log", "w")
    proxy_proc = subprocess.Popen(
        [str(PROXY_BIN), "--listen", PROXY_LISTEN, "--target", PROXY_TARGET, "--control", PROXY_CONTROL],
        stdout=proxy_log, stderr=subprocess.STDOUT, cwd=ROOT,
    )
    try:
        wait_for_port(PROXY_CONTROL)
        wait_for_port(PROXY_LISTEN)
        for d in cat["drivers"]:
            for s in scenarios:
                label = f"{d['name']}-{s['name']}"
                print(f"[proxy] {label}")
                http_post(f"http://{PROXY_CONTROL}/reset?label={label}&mark=PROXY_MARK_BEGIN")
                tmp_out = PROXY_DIR / f"{label}.timing.json"  # we don't care, but binary needs an output path
                log = LOGS_DIR / f"{label}.proxy.log"
                cmd = driver_cmd(d, [
                    "--scenario", s["name"],
                    "--catalog", str(CATALOG_PATH),
                    "--output", str(tmp_out),
                    "--host", "127.0.0.1", "--port", "6432",
                    "--proxy-mark",
                ], pin_cpu=(None if args.no_pin else args.pin_cpu))
                rc = run_subprocess(cmd, log)
                # Always snapshot, even on failure, to record what bytes flowed.
                snap = http_get(f"http://{PROXY_CONTROL}/snapshot")
                measured = s["iterations"] - s["warmup"]
                rec = {
                    "label": label,
                    "driver": d["name"],
                    "scenario": s["name"],
                    "measured_iterations": measured,
                    "marker_seen": snap.get("marker_seen", False),
                    "client_to_server": snap["client_to_server"],
                    "server_to_client": snap["server_to_client"],
                    "per_query": {
                        "client_to_server_bytes": snap["client_to_server"]["bytes"] / max(measured, 1),
                        "server_to_client_bytes": snap["server_to_client"]["bytes"] / max(measured, 1),
                        "client_to_server_messages": snap["client_to_server"]["messages"] / max(measured, 1),
                        "server_to_client_messages": snap["server_to_client"]["messages"] / max(measured, 1),
                    },
                    "rc": rc,
                }
                (PROXY_DIR / f"{label}.proxy.json").write_text(json.dumps(rec, indent=2) + "\n")
                # Clean up the proxy-pass timing file; it's noisy and not used.
                with contextlib.suppress(FileNotFoundError):
                    tmp_out.unlink()
    finally:
        proxy_proc.terminate()
        try:
            proxy_proc.wait(timeout=2)
        except subprocess.TimeoutExpired:
            proxy_proc.kill()
        proxy_log.close()
    return 0


def cmd_aggregate(args) -> int:
    cat = load_catalog()
    scenarios = select_scenarios(args, cat)
    combined: list[dict] = []
    for d in cat["drivers"]:
        for s in scenarios:
            label = f"{d['name']}-{s['name']}"
            t_path = TIMINGS_DIR / f"{label}.json"
            p_path = PROXY_DIR / f"{label}.proxy.json"
            row = {"driver": d["name"], "scenario": s["name"]}
            if t_path.exists():
                row["timing"] = json.loads(t_path.read_text())
            if p_path.exists():
                row["proxy"] = json.loads(p_path.read_text())
            combined.append(row)
    (RESULTS / "combined.json").write_text(json.dumps(combined, indent=2) + "\n")
    _write_report(combined, scenarios)
    print(f"[aggregate] wrote {RESULTS}/combined.json and report.md")
    return 0


def _fmt_ns(ns: int | float | None) -> str:
    if ns is None:
        return "—"
    if ns >= 1_000_000:
        return f"{ns/1_000_000:.2f}ms"
    if ns >= 1_000:
        return f"{ns/1_000:.2f}µs"
    return f"{int(ns)}ns"


def _fmt_msgs(by_type: dict) -> str:
    if not by_type:
        return "—"
    items = sorted(by_type.items(), key=lambda kv: kv[0])
    return " ".join(f"{k}:{int(v)}" for k, v in items)


def _write_report(combined: list[dict], scenarios: list[dict]) -> None:
    out = ["# PostgreSQL Client Overhead — Results", ""]
    env = {}
    try:
        env = json.loads((RESULTS / "environment.json").read_text())
    except FileNotFoundError:
        pass
    if env:
        out.append(f"_PostgreSQL: {env.get('postgres_version', '?')} · {env.get('uname','?')} · run at {env.get('started_at','?')}_")
        out.append("")
    for s in scenarios:
        out.append(f"## Scenario `{s['name']}`")
        out.append("")
        out.append(f"`{s['sql']}` · mode `{s['mode']}` · result_format `{s['result_format']}` · scan `{s['scan']}` · iterations {s['iterations']} (warmup {s['warmup']})")
        out.append("")
        out.append("| Driver | Status | p50 | p95 | p99 | mean | C→S bytes/q | S→C bytes/q | C→S msgs | S→C msgs |")
        out.append("|---|---|---|---|---|---|---|---|---|---|")
        rows = [r for r in combined if r["scenario"] == s["name"]]
        rows.sort(key=lambda r: (r.get("timing", {}).get("summary_ns", {}).get("p50") or 1e18))
        for r in rows:
            t = r.get("timing", {})
            p = r.get("proxy", {})
            status = t.get("status", "?")
            sm = t.get("summary_ns", {})
            pq = p.get("per_query", {})
            c2s_msgs_h = _fmt_msgs(p.get("client_to_server", {}).get("messages_by_type", {}))
            s2c_msgs_h = _fmt_msgs(p.get("server_to_client", {}).get("messages_by_type", {}))
            out.append("| {drv} | {st} | {p50} | {p95} | {p99} | {mean} | {c2sb:.1f} | {s2cb:.1f} | {c2sm} | {s2cm} |".format(
                drv=r["driver"], st=status,
                p50=_fmt_ns(sm.get("p50")), p95=_fmt_ns(sm.get("p95")), p99=_fmt_ns(sm.get("p99")),
                mean=_fmt_ns(sm.get("mean")),
                c2sb=pq.get("client_to_server_bytes", 0.0),
                s2cb=pq.get("server_to_client_bytes", 0.0),
                c2sm=c2s_msgs_h, s2cm=s2c_msgs_h,
            ))
        out.append("")
    (RESULTS / "report.md").write_text("\n".join(out) + "\n")


def cmd_all(args) -> int:
    for fn in (cmd_preflight, cmd_build, cmd_time, cmd_proxy, cmd_aggregate):
        rc = fn(args)
        if rc != 0:
            return rc
    return 0


def main() -> int:
    p = argparse.ArgumentParser()
    sub = p.add_subparsers(dest="sub", required=True)
    for name, fn in [
        ("preflight", cmd_preflight),
        ("build", cmd_build),
        ("time", cmd_time),
        ("proxy", cmd_proxy),
        ("aggregate", cmd_aggregate),
        ("all", cmd_all),
    ]:
        sp = sub.add_parser(name)
        sp.add_argument("--scenarios", default="", help="comma-separated scenario names; default = all in catalog")
        sp.add_argument("--pin-cpu", type=int, default=0,
                        help="pin each driver process to this CPU with taskset (default: 0)")
        sp.add_argument("--no-pin", action="store_true",
                        help="disable CPU pinning; results will have more variance")
        sp.set_defaults(fn=fn)
    args = p.parse_args()
    return args.fn(args)


if __name__ == "__main__":
    sys.exit(main())

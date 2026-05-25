//! Shared CLI parsing, scenario catalog loading, timing loop, percentile
//! summarisation, and JSON output for the Rust benchmark binaries.

use clap::Parser;
use serde::{Deserialize, Serialize};
use std::fs;
use std::path::PathBuf;
use std::time::{Duration, Instant};

#[derive(Parser, Debug, Clone)]
#[command(version, about)]
pub struct Flags {
    #[arg(long)]
    pub scenario: String,
    #[arg(long, default_value = "scripts/scenarios.json")]
    pub catalog: PathBuf,
    #[arg(long, default_value_t = 0)]
    pub iterations: usize,
    #[arg(long, default_value_t = -1)]
    pub warmup: i64,
    #[arg(long, env = "PGHOST", default_value = "localhost")]
    pub host: String,
    #[arg(long, default_value_t = 5432)]
    pub port: u16,
    #[arg(long, env = "PGUSER", default_value = "postgres")]
    pub user: String,
    #[arg(long, env = "PGPASSWORD", default_value = "postgres")]
    pub password: String,
    #[arg(long, env = "PGDATABASE", default_value = "postgres")]
    pub db: String,
    #[arg(long, default_value = "-")]
    pub output: String,
    #[arg(long, default_value_t = false)]
    pub emit_raw: bool,
    #[arg(long, default_value_t = false)]
    pub proxy_mark: bool,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct Scenario {
    pub name: String,
    pub sql: String,
    pub mode: String,
    pub result_format: String,
    pub scan: String,
    pub expected_rows: i64,
    #[serde(default)]
    pub params: Vec<serde_json::Value>,
    pub iterations: usize,
    pub warmup: usize,
}

#[derive(Deserialize)]
struct Catalog {
    scenarios: Vec<Scenario>,
}

pub fn load_scenario(path: &PathBuf, name: &str) -> Result<Scenario, String> {
    let data = fs::read_to_string(path).map_err(|e| format!("read {:?}: {}", path, e))?;
    let cat: Catalog = serde_json::from_str(&data).map_err(|e| format!("parse catalog: {}", e))?;
    cat.scenarios
        .into_iter()
        .find(|s| s.name == name)
        .ok_or_else(|| format!("scenario {} not in {:?}", name, path))
}

pub fn apply_overrides(flags: &Flags, mut s: Scenario) -> Scenario {
    if flags.iterations > 0 {
        s.iterations = flags.iterations;
    }
    if flags.warmup >= 0 {
        s.warmup = flags.warmup as usize;
    }
    s
}

#[derive(Serialize)]
pub struct Summary {
    pub min: u64,
    pub p50: u64,
    pub p95: u64,
    pub p99: u64,
    pub p999: u64,
    pub max: u64,
    pub mean: f64,
    pub stddev: f64,
}

pub fn summarize(t: &[u64]) -> Summary {
    let mut sorted: Vec<u64> = t.to_vec();
    sorted.sort_unstable();
    let n = sorted.len();
    let pct = |p: f64| sorted[((n - 1) as f64 * p) as usize];
    let sum: f64 = t.iter().map(|&x| x as f64).sum();
    let mean = sum / n as f64;
    let sq: f64 = t.iter().map(|&x| (x as f64 - mean).powi(2)).sum();
    Summary {
        min: sorted[0],
        p50: pct(0.50),
        p95: pct(0.95),
        p99: pct(0.99),
        p999: pct(0.999),
        max: sorted[n - 1],
        mean,
        stddev: (sq / n as f64).sqrt(),
    }
}

#[derive(Serialize)]
pub struct Output<'a> {
    pub schema_version: u32,
    pub status: &'a str,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub skip_reason: Option<&'a str>,
    pub driver: &'a str,
    pub language: &'a str,
    pub library: &'a str,
    pub library_version: &'a str,
    pub runtime_version: &'a str,
    pub scenario: &'a str,
    pub scenario_resolved: &'a Scenario,
    pub actual_result_format: &'a str,
    pub iterations: usize,
    pub warmup: usize,
    pub measured_iterations: usize,
    pub host: &'a str,
    pub port: u16,
    pub started_at: String,
    pub wall_seconds: f64,
    pub summary_ns: Summary,
    #[serde(skip_serializing_if = "Option::is_none")]
    pub timings_ns: Option<&'a [u64]>,
}

pub struct Meta<'a> {
    pub driver: &'a str,
    pub library: &'a str,
    pub library_version: &'a str,
    pub actual_format: &'a str,
}

pub fn rustc_version() -> &'static str {
    // injected by build script if available; otherwise "rust"
    option_env!("RUSTC_VERSION").unwrap_or("rust")
}

pub fn emit_ok(
    flags: &Flags,
    scen: &Scenario,
    meta: &Meta,
    timings: &[u64],
    wall: Duration,
    started: chrono::DateTime<chrono::Utc>,
) -> std::io::Result<()> {
    let summary = summarize(timings);
    let out = Output {
        schema_version: 1,
        status: "ok",
        skip_reason: None,
        driver: meta.driver,
        language: "rust",
        library: meta.library,
        library_version: meta.library_version,
        runtime_version: rustc_version(),
        scenario: &scen.name,
        scenario_resolved: scen,
        actual_result_format: meta.actual_format,
        iterations: scen.iterations,
        warmup: scen.warmup,
        measured_iterations: timings.len(),
        host: &flags.host,
        port: flags.port,
        started_at: started.to_rfc3339_opts(chrono::SecondsFormat::Nanos, true),
        wall_seconds: wall.as_secs_f64(),
        summary_ns: summary,
        timings_ns: if flags.emit_raw { Some(timings) } else { None },
    };
    write_json(&flags.output, &out)
}

pub fn emit_skipped(
    flags: &Flags,
    scen: &Scenario,
    meta: &Meta,
    reason: &str,
) -> std::io::Result<()> {
    let zero = summarize(&[0u64; 1]);
    let out = Output {
        schema_version: 1,
        status: "skipped",
        skip_reason: Some(reason),
        driver: meta.driver,
        language: "rust",
        library: meta.library,
        library_version: meta.library_version,
        runtime_version: rustc_version(),
        scenario: &scen.name,
        scenario_resolved: scen,
        actual_result_format: meta.actual_format,
        iterations: scen.iterations,
        warmup: scen.warmup,
        measured_iterations: 0,
        host: &flags.host,
        port: flags.port,
        started_at: chrono::Utc::now().to_rfc3339_opts(chrono::SecondsFormat::Nanos, true),
        wall_seconds: 0.0,
        summary_ns: zero,
        timings_ns: None,
    };
    write_json(&flags.output, &out)
}

fn write_json<T: Serialize>(path: &str, v: &T) -> std::io::Result<()> {
    let data = serde_json::to_string_pretty(v).unwrap() + "\n";
    if path == "-" {
        use std::io::Write;
        std::io::stdout().write_all(data.as_bytes())
    } else {
        fs::write(path, data)
    }
}

pub struct TimerLoop {
    pub timings: Vec<u64>,
    pub wall: Duration,
}

pub fn run_sync<F: FnMut() -> Result<(), String>>(
    iterations: usize,
    warmup: usize,
    mut do_one: F,
    mut mark: Option<Box<dyn FnMut() -> Result<(), String>>>,
) -> Result<TimerLoop, String> {
    for _ in 0..warmup {
        do_one()?;
    }
    if let Some(m) = mark.as_mut() {
        m()?;
    }
    let measured = iterations - warmup;
    let mut timings = vec![0u64; measured];
    let wall_start = Instant::now();
    for i in 0..measured {
        let t = Instant::now();
        do_one()?;
        timings[i] = t.elapsed().as_nanos() as u64;
    }
    let wall = wall_start.elapsed();
    Ok(TimerLoop { timings, wall })
}

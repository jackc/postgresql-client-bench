//! rust-postgres benchmark (sync `postgres` crate).
//!
//! Default mode: `client.query("SELECT 1", &[])` — extended protocol with
//! an unnamed Parse on every call.
//! Prepared mode: `client.prepare(...)` once, then `client.query(&stmt, &[])`.

use bench_common::{apply_overrides, emit_ok, emit_skipped, load_scenario, Flags, Meta};
use clap::Parser;
use postgres::{Client, NoTls, Statement};
use std::time::Instant;

fn main() -> Result<(), Box<dyn std::error::Error>> {
    let flags = Flags::parse();
    let scen = load_scenario(&flags.catalog, &flags.scenario)?;
    let scen = apply_overrides(&flags, scen);

    let meta = Meta {
        driver: "rust-postgres",
        library: "postgres",
        library_version: "0.19",
        actual_format: "binary",
    };

    if scen.result_format == "text" {
        emit_skipped(&flags, &scen, &meta, "rust-postgres always uses binary format")?;
        return Ok(());
    }

    let conn_str = format!(
        "host={} port={} user={} password={} dbname={} sslmode=disable",
        flags.host, flags.port, flags.user, flags.password, flags.db,
    );
    let mut client = Client::connect(&conn_str, NoTls)?;
    let prepared: Option<Statement> = if scen.mode == "prepared" {
        Some(client.prepare(&scen.sql)?)
    } else {
        None
    };

    let do_one = |c: &mut Client| -> Result<(), postgres::Error> {
        let rows = if let Some(s) = &prepared {
            c.query(s, &[])?
        } else {
            c.query(scen.sql.as_str(), &[])?
        };
        match scen.scan.as_str() {
            "discard" => {}
            "read-mixed" => {
                use chrono::{DateTime, NaiveDate, Utc};
                for r in &rows {
                    let i: i32 = r.get(0);
                    let s: &str = r.get(1);
                    let f: f64 = r.get(2);
                    let d: NaiveDate = r.get(3);
                    let ts: DateTime<Utc> = r.get(4);
                    std::hint::black_box((i, s.len(), f, d, ts));
                }
            }
            _ => {
                for r in &rows {
                    let _: i32 = r.get(0);
                }
            }
        }
        Ok(())
    };

    for _ in 0..scen.warmup {
        do_one(&mut client)?;
    }
    if flags.proxy_mark {
        client.execute("SELECT 'PROXY_MARK_BEGIN'", &[])?;
    }

    let measured = scen.iterations - scen.warmup;
    let mut timings = vec![0u64; measured];
    let started = chrono::Utc::now();
    let wall_start = Instant::now();
    for i in 0..measured {
        let t = Instant::now();
        do_one(&mut client)?;
        timings[i] = t.elapsed().as_nanos() as u64;
    }
    let wall = wall_start.elapsed();

    emit_ok(&flags, &scen, &meta, &timings, wall, started)?;
    Ok(())
}

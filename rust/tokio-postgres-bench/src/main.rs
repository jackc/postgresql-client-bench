//! tokio-postgres benchmark on a current-thread runtime.
//!
//! Default mode: `client.query("SELECT 1", &[]).await` — extended protocol,
//! unnamed Parse each call.
//! Prepared mode: `client.prepare(...).await` once, then `query(&stmt, &[])`.

use bench_common::{apply_overrides, emit_ok, emit_skipped, load_scenario, Flags, Meta};
use clap::Parser;
use std::time::Instant;
use tokio_postgres::{Client, NoTls, Statement};

fn main() -> Result<(), Box<dyn std::error::Error>> {
    let flags = Flags::parse();
    let scen = load_scenario(&flags.catalog, &flags.scenario)?;
    let scen = apply_overrides(&flags, scen);

    let meta = Meta {
        driver: "tokio-postgres",
        library: "tokio-postgres",
        library_version: "0.7",
        actual_format: "binary",
    };
    if scen.result_format == "text" {
        emit_skipped(&flags, &scen, &meta, "tokio-postgres always uses binary format")?;
        return Ok(());
    }

    let rt = tokio::runtime::Builder::new_current_thread()
        .enable_all()
        .build()?;

    rt.block_on(async move {
        let conn_str = format!(
            "host={} port={} user={} password={} dbname={} sslmode=disable",
            flags.host, flags.port, flags.user, flags.password, flags.db,
        );
        let (client, connection) = tokio_postgres::connect(&conn_str, NoTls).await?;
        tokio::spawn(async move {
            let _ = connection.await;
        });

        run(flags, scen, meta, client).await
    })
}

async fn run(
    flags: Flags,
    scen: bench_common::Scenario,
    meta: Meta<'_>,
    client: Client,
) -> Result<(), Box<dyn std::error::Error>> {
    let prepared: Option<Statement> = if scen.mode == "prepared" {
        Some(client.prepare(&scen.sql).await?)
    } else {
        None
    };

    let do_one = || async {
        let rows = if let Some(s) = &prepared {
            client.query(s, &[]).await?
        } else {
            client.query(scen.sql.as_str(), &[]).await?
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
        Ok::<_, tokio_postgres::Error>(())
    };

    for _ in 0..scen.warmup {
        do_one().await?;
    }
    if flags.proxy_mark {
        client.execute("SELECT 'PROXY_MARK_BEGIN'", &[]).await?;
    }

    let measured = scen.iterations - scen.warmup;
    let mut timings = vec![0u64; measured];
    let started = chrono::Utc::now();
    let wall_start = Instant::now();
    for i in 0..measured {
        let t = Instant::now();
        do_one().await?;
        timings[i] = t.elapsed().as_nanos() as u64;
    }
    let wall = wall_start.elapsed();

    emit_ok(&flags, &scen, &meta, &timings, wall, started)?;
    Ok(())
}

/* libpq-bench: benchmark of libpq's PQexec (default mode) and PQprepare +
 * PQexecPrepared (prepared mode), with optional binary result format. */

#include "common.h"

#include <libpq-fe.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void apply_overrides(const bench_flags *f, bench_scenario *s) {
    if (f->iterations_override > 0) s->iterations = f->iterations_override;
    if (f->warmup_override >= 0) s->warmup = f->warmup_override;
}

static int run_default(PGconn *c, const char *sql, const char *scan) {
    PGresult *r = PQexec(c, sql);
    int ok = PQresultStatus(r) == PGRES_TUPLES_OK || PQresultStatus(r) == PGRES_COMMAND_OK;
    if (ok && PQntuples(r) > 0 && strcmp(scan, "discard") != 0) {
        (void)PQgetvalue(r, 0, 0);
    }
    PQclear(r);
    return ok ? 0 : -1;
}

static int run_prepared(PGconn *c, const char *stmt, int result_format, const char *scan) {
    PGresult *r = PQexecPrepared(c, stmt, 0, NULL, NULL, NULL, result_format);
    int ok = PQresultStatus(r) == PGRES_TUPLES_OK;
    if (ok && PQntuples(r) > 0 && strcmp(scan, "discard") != 0) {
        (void)PQgetvalue(r, 0, 0);
    }
    PQclear(r);
    return ok ? 0 : -1;
}

int main(int argc, char **argv) {
    bench_flags f;
    bench_parse_flags(argc, argv, &f);

    bench_scenario s;
    if (bench_load_scenario(f.catalog, f.scenario, &s) != 0) {
        fprintf(stderr, "scenario %s not found in %s\n", f.scenario, f.catalog);
        return 1;
    }
    apply_overrides(&f, &s);

    /* Map result_format: libpq supports both text and binary. */
    int prepared_result_format = 0; /* text */
    const char *actual_format = "text";
    if (strcmp(s.result_format, "binary") == 0) {
        prepared_result_format = 1;
        actual_format = "binary";
    } else if (strcmp(s.result_format, "text") == 0 || strcmp(s.result_format, "driver-default") == 0) {
        prepared_result_format = 0;
        actual_format = "text";
    }

    bench_meta m = {
        .driver = "libpq",
        .language = "c",
        .library = "libpq",
        .library_version = "18",
        .runtime_version = "C",
        .actual_result_format = actual_format,
    };

    /* PQexec is always text — if user requested binary in default mode, skip. */
    if (strcmp(s.mode, "default") == 0 && strcmp(s.result_format, "binary") == 0) {
        return bench_emit_skipped(&f, &s, &m, "PQexec only supports text result format");
    }

    char conninfo[512];
    snprintf(conninfo, sizeof conninfo,
             "host=%s port=%d user=%s password=%s dbname=%s sslmode=disable",
             f.host, f.port, f.user, f.password, f.db);
    PGconn *c = PQconnectdb(conninfo);
    if (PQstatus(c) != CONNECTION_OK) {
        fprintf(stderr, "connect: %s\n", PQerrorMessage(c));
        PQfinish(c);
        return 1;
    }

    const char *stmt_name = "stmt1";
    if (strcmp(s.mode, "prepared") == 0) {
        PGresult *r = PQprepare(c, stmt_name, s.sql, 0, NULL);
        if (PQresultStatus(r) != PGRES_COMMAND_OK) {
            fprintf(stderr, "prepare: %s\n", PQerrorMessage(c));
            PQclear(r);
            PQfinish(c);
            return 1;
        }
        PQclear(r);
    }

    /* Warmup. */
    for (int i = 0; i < s.warmup; i++) {
        int rc;
        if (strcmp(s.mode, "prepared") == 0)
            rc = run_prepared(c, stmt_name, prepared_result_format, s.scan);
        else
            rc = run_default(c, s.sql, s.scan);
        if (rc != 0) { fprintf(stderr, "warmup failed\n"); PQfinish(c); return 1; }
    }

    /* Proxy mark. */
    if (f.proxy_mark) {
        PGresult *r = PQexec(c, "SELECT 'PROXY_MARK_BEGIN'");
        PQclear(r);
    }

    /* Measured. */
    int measured = s.iterations - s.warmup;
    int64_t *timings = malloc((size_t)measured * sizeof(int64_t));
    if (!timings) { PQfinish(c); return 1; }

    char started[64];
    bench_format_started(started, sizeof started);
    int64_t wall_start = bench_now_ns();
    for (int i = 0; i < measured; i++) {
        int64_t t = bench_now_ns();
        int rc;
        if (strcmp(s.mode, "prepared") == 0)
            rc = run_prepared(c, stmt_name, prepared_result_format, s.scan);
        else
            rc = run_default(c, s.sql, s.scan);
        timings[i] = bench_now_ns() - t;
        if (rc != 0) { fprintf(stderr, "iter %d failed\n", i); free(timings); PQfinish(c); return 1; }
    }
    double wall = (double)(bench_now_ns() - wall_start) / 1e9;

    int rc = bench_emit_ok(&f, &s, &m, timings, measured, wall, started);
    free(timings);
    PQfinish(c);
    return rc;
}

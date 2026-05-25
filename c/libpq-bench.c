/* libpq-bench: benchmark of libpq's PQexec (default mode) and PQprepare +
 * PQexecPrepared (prepared mode), with optional binary result format. */

#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
#include "common.h"

#include <libpq-fe.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* PG wire format is big-endian. Use compiler intrinsics so we don't depend on
 * glibc-only <endian.h>. On a little-endian host these become a single bswap. */
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
#define BE32_TO_H(x) (x)
#define BE64_TO_H(x) (x)
#else
#define BE32_TO_H(x) __builtin_bswap32(x)
#define BE64_TO_H(x) __builtin_bswap64(x)
#endif

/* Volatile sink prevents the optimizer from eliding the parsing work. */
static volatile uint64_t sink;

static void apply_overrides(const bench_flags *f, bench_scenario *s) {
    if (f->iterations_override > 0) s->iterations = f->iterations_override;
    if (f->warmup_override >= 0) s->warmup = f->warmup_override;
}

/* Parse all rows of an (int4, text, float8, date, timestamptz) result in text
 * format, forcing each column through a real native-type parser. */
static void consume_mixed_text(PGresult *r) {
    int n = PQntuples(r);
    uint64_t acc = 0;
    for (int row = 0; row < n; row++) {
        long iv = strtol(PQgetvalue(r, row, 0), NULL, 10);
        int tlen = PQgetlength(r, row, 1);
        double fv = strtod(PQgetvalue(r, row, 2), NULL);
        int y, mo, d, h, mi;
        double sec;
        sscanf(PQgetvalue(r, row, 3), "%d-%d-%d", &y, &mo, &d);
        uint64_t dpack = (uint64_t)y * 10000u + (uint64_t)mo * 100u + (uint64_t)d;
        sscanf(PQgetvalue(r, row, 4), "%d-%d-%d %d:%d:%lf", &y, &mo, &d, &h, &mi, &sec);
        uint64_t tpack = ((uint64_t)y * 10000u + (uint64_t)mo * 100u + (uint64_t)d) * 1000000u
                       + (uint64_t)h * 10000u + (uint64_t)mi * 100u + (uint64_t)sec;
        union { double f; uint64_t u; } fb = { .f = fv };
        acc ^= (uint64_t)iv ^ (uint64_t)tlen ^ fb.u ^ dpack ^ tpack;
    }
    sink ^= acc;
}

/* Same, binary format. PG wire encodings:
 *   int4:        big-endian int32
 *   text:        raw bytes (no NUL); length from PQgetlength
 *   float8:      big-endian IEEE-754 double
 *   date:        big-endian int32 days since 2000-01-01
 *   timestamptz: big-endian int64 microseconds since 2000-01-01 00:00:00 UTC */
static void consume_mixed_binary(PGresult *r) {
    int n = PQntuples(r);
    uint64_t acc = 0;
    for (int row = 0; row < n; row++) {
        uint32_t u32;
        uint64_t u64;
        memcpy(&u32, PQgetvalue(r, row, 0), 4);
        int32_t iv = (int32_t)BE32_TO_H(u32);
        int tlen = PQgetlength(r, row, 1);
        memcpy(&u64, PQgetvalue(r, row, 2), 8);
        uint64_t fbits = BE64_TO_H(u64);
        double fv;
        memcpy(&fv, &fbits, 8);
        memcpy(&u32, PQgetvalue(r, row, 3), 4);
        int32_t days = (int32_t)BE32_TO_H(u32);
        memcpy(&u64, PQgetvalue(r, row, 4), 8);
        int64_t micros = (int64_t)BE64_TO_H(u64);
        union { double f; uint64_t u; } fb = { .f = fv };
        acc ^= (uint64_t)iv ^ (uint64_t)tlen ^ fb.u ^ (uint64_t)days ^ (uint64_t)micros;
    }
    sink ^= acc;
}

static void consume(PGresult *r, const char *scan, int binary_format) {
    if (strcmp(scan, "discard") == 0) return;
    if (strcmp(scan, "read-mixed") == 0) {
        if (binary_format) consume_mixed_binary(r);
        else consume_mixed_text(r);
        return;
    }
    /* read-int: actually decode the first column into a native int so the
     * timing reflects real text->int / big-endian->host work, matching the
     * other drivers' Scan/get/fetchone behaviour. */
    if (PQntuples(r) > 0) {
        if (binary_format) {
            uint32_t u32;
            memcpy(&u32, PQgetvalue(r, 0, 0), 4);
            sink ^= (uint64_t)(int32_t)BE32_TO_H(u32);
        } else {
            sink ^= (uint64_t)atol(PQgetvalue(r, 0, 0));
        }
    }
}

static int run_default(PGconn *c, const char *sql, const char *scan) {
    PGresult *r = PQexec(c, sql);
    int ok = PQresultStatus(r) == PGRES_TUPLES_OK || PQresultStatus(r) == PGRES_COMMAND_OK;
    if (ok) consume(r, scan, 0); /* PQexec is always text */
    PQclear(r);
    return ok ? 0 : -1;
}

static int run_prepared(PGconn *c, const char *stmt, int result_format, const char *scan) {
    PGresult *r = PQexecPrepared(c, stmt, 0, NULL, NULL, NULL, result_format);
    int ok = PQresultStatus(r) == PGRES_TUPLES_OK;
    if (ok) consume(r, scan, result_format);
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

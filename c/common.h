#ifndef PGBENCH_COMMON_H
#define PGBENCH_COMMON_H

#include <stdint.h>
#include <stdio.h>

typedef struct {
    const char *scenario;
    const char *catalog;
    int   iterations_override;   /* 0 = use catalog */
    int   warmup_override;       /* -1 = use catalog */
    const char *host;
    int   port;
    const char *user;
    const char *password;
    const char *db;
    const char *output;
    int   emit_raw;
    int   proxy_mark;
} bench_flags;

typedef struct {
    char  name[64];
    char  sql[256];
    char  mode[16];               /* default | prepared */
    char  result_format[24];      /* driver-default | text | binary */
    char  scan[24];               /* read-int | read-text | discard | read-rows-int */
    int   expected_rows;
    int   iterations;
    int   warmup;
} bench_scenario;

void bench_parse_flags(int argc, char **argv, bench_flags *out);
int  bench_load_scenario(const char *path, const char *name, bench_scenario *out);
int64_t bench_now_ns(void);

typedef struct {
    const char *driver;
    const char *language;
    const char *library;
    const char *library_version;
    const char *runtime_version;
    const char *actual_result_format;
} bench_meta;

/* Writes JSON output for an OK run. timings is array of measured_iterations
 * latencies in ns. wall_seconds is total measured wall time. */
int bench_emit_ok(const bench_flags *f, const bench_scenario *s, const bench_meta *m,
                  const int64_t *timings, int n, double wall_seconds, const char *started_iso);

int bench_emit_skipped(const bench_flags *f, const bench_scenario *s, const bench_meta *m,
                       const char *reason);

void bench_format_started(char *buf, size_t bufsz);

#endif

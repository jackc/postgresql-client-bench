#define _POSIX_C_SOURCE 200809L
#include "common.h"

#include <getopt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <math.h>

static const char *env_or(const char *k, const char *d) {
    const char *v = getenv(k);
    return (v && *v) ? v : d;
}

void bench_parse_flags(int argc, char **argv, bench_flags *out) {
    static const struct option opts[] = {
        {"scenario",   required_argument, 0, 's'},
        {"catalog",    required_argument, 0, 'c'},
        {"iterations", required_argument, 0, 'i'},
        {"warmup",     required_argument, 0, 'w'},
        {"host",       required_argument, 0, 'H'},
        {"port",       required_argument, 0, 'P'},
        {"user",       required_argument, 0, 'U'},
        {"password",   required_argument, 0, 'X'},
        {"db",         required_argument, 0, 'D'},
        {"output",     required_argument, 0, 'o'},
        {"emit-raw",   no_argument,       0, 'R'},
        {"proxy-mark", no_argument,       0, 'M'},
        {0,0,0,0}
    };
    out->scenario = NULL;
    out->catalog = "scripts/scenarios.json";
    out->iterations_override = 0;
    out->warmup_override = -1;
    out->host = env_or("PGHOST", "localhost");
    out->port = 5432;
    out->user = env_or("PGUSER", "postgres");
    out->password = env_or("PGPASSWORD", "postgres");
    out->db = env_or("PGDATABASE", "postgres");
    out->output = "-";
    out->emit_raw = 0;
    out->proxy_mark = 0;
    int idx;
    int c;
    while ((c = getopt_long(argc, argv, "", opts, &idx)) != -1) {
        switch (c) {
            case 's': out->scenario = optarg; break;
            case 'c': out->catalog = optarg; break;
            case 'i': out->iterations_override = atoi(optarg); break;
            case 'w': out->warmup_override = atoi(optarg); break;
            case 'H': out->host = optarg; break;
            case 'P': out->port = atoi(optarg); break;
            case 'U': out->user = optarg; break;
            case 'X': out->password = optarg; break;
            case 'D': out->db = optarg; break;
            case 'o': out->output = optarg; break;
            case 'R': out->emit_raw = 1; break;
            case 'M': out->proxy_mark = 1; break;
            default:
                fprintf(stderr, "usage: %s --scenario=NAME [opts]\n", argv[0]);
                exit(2);
        }
    }
    if (!out->scenario) {
        fprintf(stderr, "--scenario is required\n");
        exit(2);
    }
}

/* Minimal JSON catalog loader: streams the file and pulls the named scenario
 * by scanning for "name": "<name>" inside a scenario object. Not a general
 * JSON parser — works because we control the schema. */
static int find_str(const char *src, const char *key, char *out, size_t outsz) {
    char needle[64];
    snprintf(needle, sizeof needle, "\"%s\"", key);
    const char *p = strstr(src, needle);
    if (!p) return -1;
    p = strchr(p + strlen(needle), ':');
    if (!p) return -1;
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\n') p++;
    if (*p != '"') return -1;
    p++;
    size_t i = 0;
    while (*p && *p != '"' && i + 1 < outsz) {
        if (*p == '\\' && *(p+1)) p++;
        out[i++] = *p++;
    }
    out[i] = '\0';
    return 0;
}

static int find_int(const char *src, const char *key, int *out) {
    char needle[64];
    snprintf(needle, sizeof needle, "\"%s\"", key);
    const char *p = strstr(src, needle);
    if (!p) return -1;
    p = strchr(p + strlen(needle), ':');
    if (!p) return -1;
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\n') p++;
    *out = atoi(p);
    return 0;
}

int bench_load_scenario(const char *path, const char *name, bench_scenario *out) {
    FILE *fp = fopen(path, "rb");
    if (!fp) { perror(path); return -1; }
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    char *buf = malloc((size_t)sz + 1);
    if (!buf) { fclose(fp); return -1; }
    if (fread(buf, 1, (size_t)sz, fp) != (size_t)sz) { free(buf); fclose(fp); return -1; }
    buf[sz] = 0;
    fclose(fp);

    /* Find the scenario object whose "name": is `name`. Each scenario object
     * starts with `{`; we search for `"name": "<name>"` and then back up to
     * the enclosing `{`. */
    char needle[128];
    snprintf(needle, sizeof needle, "\"name\": \"%s\"", name);
    const char *hit = strstr(buf, needle);
    if (!hit) { free(buf); return -1; }
    const char *start = hit;
    while (start > buf && *start != '{') start--;
    const char *end = strchr(hit, '}');
    if (!end) { free(buf); return -1; }
    size_t objlen = (size_t)(end - start + 1);
    char *obj = malloc(objlen + 1);
    memcpy(obj, start, objlen);
    obj[objlen] = 0;

    memset(out, 0, sizeof(*out));
    if (find_str(obj, "name",          out->name,          sizeof out->name) < 0 ||
        find_str(obj, "sql",           out->sql,           sizeof out->sql) < 0 ||
        find_str(obj, "mode",          out->mode,          sizeof out->mode) < 0 ||
        find_str(obj, "result_format", out->result_format, sizeof out->result_format) < 0 ||
        find_str(obj, "scan",          out->scan,          sizeof out->scan) < 0 ||
        find_int(obj, "expected_rows", &out->expected_rows) < 0 ||
        find_int(obj, "iterations",    &out->iterations) < 0 ||
        find_int(obj, "warmup",        &out->warmup) < 0) {
        free(obj); free(buf); return -1;
    }
    free(obj);
    free(buf);
    return 0;
}

int64_t bench_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec;
}

void bench_format_started(char *buf, size_t bufsz) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    struct tm tm;
    gmtime_r(&ts.tv_sec, &tm);
    snprintf(buf, bufsz, "%04d-%02d-%02dT%02d:%02d:%02d.%09ldZ",
             tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
             tm.tm_hour, tm.tm_min, tm.tm_sec, ts.tv_nsec);
}

static int cmp64(const void *a, const void *b) {
    int64_t x = *(const int64_t*)a, y = *(const int64_t*)b;
    return (x > y) - (x < y);
}

static void summarize(const int64_t *t, int n, FILE *fp) {
    int64_t *sorted = malloc((size_t)n * sizeof(int64_t));
    memcpy(sorted, t, (size_t)n * sizeof(int64_t));
    qsort(sorted, (size_t)n, sizeof(int64_t), cmp64);
    double sum = 0;
    for (int i = 0; i < n; i++) sum += (double)t[i];
    double mean = sum / n;
    double sq = 0;
    for (int i = 0; i < n; i++) { double d = (double)t[i] - mean; sq += d*d; }
    double stddev = sqrt(sq / n);
    int64_t mn  = sorted[0];
    int64_t p50 = sorted[(int)((n-1) * 0.50)];
    int64_t p95 = sorted[(int)((n-1) * 0.95)];
    int64_t p99 = sorted[(int)((n-1) * 0.99)];
    int64_t p999= sorted[(int)((n-1) * 0.999)];
    int64_t mx  = sorted[n-1];
    free(sorted);
    fprintf(fp,
        "  \"summary_ns\": {\n"
        "    \"min\": %ld,\n"
        "    \"p50\": %ld,\n"
        "    \"p95\": %ld,\n"
        "    \"p99\": %ld,\n"
        "    \"p999\": %ld,\n"
        "    \"max\": %ld,\n"
        "    \"mean\": %.6f,\n"
        "    \"stddev\": %.6f\n"
        "  }",
        (long)mn, (long)p50, (long)p95, (long)p99, (long)p999, (long)mx, mean, stddev);
}

static FILE *open_out(const char *path) {
    if (strcmp(path, "-") == 0) return stdout;
    return fopen(path, "w");
}

int bench_emit_ok(const bench_flags *f, const bench_scenario *s, const bench_meta *m,
                  const int64_t *timings, int n, double wall_seconds, const char *started_iso) {
    FILE *fp = open_out(f->output);
    if (!fp) { perror(f->output); return -1; }
    fprintf(fp,
        "{\n"
        "  \"schema_version\": 1,\n"
        "  \"status\": \"ok\",\n"
        "  \"driver\": \"%s\",\n"
        "  \"language\": \"%s\",\n"
        "  \"library\": \"%s\",\n"
        "  \"library_version\": \"%s\",\n"
        "  \"runtime_version\": \"%s\",\n"
        "  \"scenario\": \"%s\",\n"
        "  \"scenario_resolved\": {\n"
        "    \"name\": \"%s\",\n"
        "    \"sql\": \"%s\",\n"
        "    \"mode\": \"%s\",\n"
        "    \"result_format\": \"%s\",\n"
        "    \"scan\": \"%s\",\n"
        "    \"expected_rows\": %d,\n"
        "    \"iterations\": %d,\n"
        "    \"warmup\": %d\n"
        "  },\n"
        "  \"actual_result_format\": \"%s\",\n"
        "  \"iterations\": %d,\n"
        "  \"warmup\": %d,\n"
        "  \"measured_iterations\": %d,\n"
        "  \"host\": \"%s\",\n"
        "  \"port\": %d,\n"
        "  \"started_at\": \"%s\",\n"
        "  \"wall_seconds\": %.9f,\n",
        m->driver, m->language, m->library, m->library_version, m->runtime_version,
        s->name,
        s->name, s->sql, s->mode, s->result_format, s->scan, s->expected_rows,
        s->iterations, s->warmup,
        m->actual_result_format,
        s->iterations, s->warmup, n,
        f->host, f->port, started_iso, wall_seconds);
    summarize(timings, n, fp);
    if (f->emit_raw) {
        fprintf(fp, ",\n  \"timings_ns\": [");
        for (int i = 0; i < n; i++) {
            if (i) fputc(',', fp);
            fprintf(fp, "%ld", (long)timings[i]);
        }
        fprintf(fp, "]");
    }
    fprintf(fp, "\n}\n");
    if (fp != stdout) fclose(fp);
    return 0;
}

int bench_emit_skipped(const bench_flags *f, const bench_scenario *s, const bench_meta *m,
                       const char *reason) {
    FILE *fp = open_out(f->output);
    if (!fp) { perror(f->output); return -1; }
    char started[64];
    bench_format_started(started, sizeof started);
    fprintf(fp,
        "{\n"
        "  \"schema_version\": 1,\n"
        "  \"status\": \"skipped\",\n"
        "  \"skip_reason\": \"%s\",\n"
        "  \"driver\": \"%s\",\n"
        "  \"language\": \"%s\",\n"
        "  \"library\": \"%s\",\n"
        "  \"library_version\": \"%s\",\n"
        "  \"runtime_version\": \"%s\",\n"
        "  \"scenario\": \"%s\",\n"
        "  \"scenario_resolved\": {\n"
        "    \"name\": \"%s\",\n"
        "    \"sql\": \"%s\",\n"
        "    \"mode\": \"%s\",\n"
        "    \"result_format\": \"%s\",\n"
        "    \"scan\": \"%s\",\n"
        "    \"expected_rows\": %d,\n"
        "    \"iterations\": %d,\n"
        "    \"warmup\": %d\n"
        "  },\n"
        "  \"iterations\": %d,\n"
        "  \"warmup\": %d,\n"
        "  \"host\": \"%s\",\n"
        "  \"port\": %d,\n"
        "  \"started_at\": \"%s\"\n"
        "}\n",
        reason, m->driver, m->language, m->library, m->library_version, m->runtime_version,
        s->name, s->name, s->sql, s->mode, s->result_format, s->scan, s->expected_rows,
        s->iterations, s->warmup,
        s->iterations, s->warmup, f->host, f->port, started);
    if (fp != stdout) fclose(fp);
    return 0;
}

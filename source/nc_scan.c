#include "nc_scan.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define RECORD 24u                 /* u64 address, value[8], previous[8] */
#define MAX_DISK_HITS 2000000u     /* 48 MB of candidates at most */
#define WINDOW UINT64_C(0x40000000) /* one SCAN_START covers at most 1 GiB */
#define GROUP_SPAN UINT64_C(0xF0000000) /* SCAN_COUNT offsets are 32 bit */
#define MAX_CHUNK 0x40000u

static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint64_t rd64(const uint8_t *p) { return rd32(p) | ((uint64_t)rd32(p + 4) << 32); }
static void wr32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static void wr64(uint8_t *p, uint64_t v) { wr32(p, (uint32_t)v); wr32(p + 4, (uint32_t)(v >> 32)); }

static void path_of(const nc_scan *s, const char *name, char *out, size_t out_size) {
    snprintf(out, out_size, "%s/%s", s->dir, name);
}

static int fail(nc_scan *s, int code) {
    snprintf(s->err, sizeof(s->err), "%s",
             code == NC_E_CANCELLED ? "Scan cancelled"
             : s->client->err[0] ? s->client->err : nc_strerror(code));
    return code;
}

/* After an aborted exchange the stream is unusable; open a fresh connection. */
static void reconnect(nc_scan *s) {
    if (!nc_is_open(s->client)) (void)nc_connect(s->client, s->client->host, s->client->port, 1500);
}

void nc_scan_init(nc_scan *s, nc_client *client, const char *dir) {
    memset(s, 0, sizeof(*s));
    s->client = client;
    snprintf(s->dir, sizeof(s->dir), "%s", dir);
}

static void remove_files(const nc_scan *s) {
    char path[200];
    path_of(s, "cand.bin", path, sizeof(path));
    (void)remove(path);
    path_of(s, "cand.new", path, sizeof(path));
    (void)remove(path);
}

void nc_scan_reset(nc_scan *s) {
    if (s->engine == NC_ENGINE_TURBO && nc_is_open(s->client)) (void)nc_turbo_end(s->client);
    remove_files(s);
    s->engine = NC_ENGINE_NONE;
    s->active = 0;
    s->count = 0;
    s->has_previous = 0;
    s->cancel = 0;
    s->prog_done = s->prog_total = s->prog_hits = 0;
}

static int pick_engine(nc_scan *s) {
    if (nc_turbo_probe(s->client) != NC_OK) return NC_ENGINE_NONE;
    const uint32_t need = NC_TSE_SERVER_RESIDENT | NC_TSE_SNAPSHOT_SEGMENTS;
    return (s->client->turbo_engines & need) == need ? NC_ENGINE_TURBO : NC_ENGINE_ITERATIVE;
}

int nc_scan_supports_unknown(nc_scan *s) {
    return pick_engine(s) == NC_ENGINE_TURBO && (s->client->turbo_engines & NC_TSE_SNAPSHOT);
}

void nc_scan_cancel(nc_scan *s) {
    s->cancel = 1;
    /* Turbo scans stop cleanly when asked over a second connection. */
    if (s->engine == NC_ENGINE_TURBO &&
        nc_turbo_cancel(s->client->host, s->client->port, s->pid) == NC_OK) {
        return;
    }
    nc_abort(s->client);
}

static void on_progress(void *ctx, uint64_t done, uint64_t total) {
    nc_scan *s = ctx;
    s->prog_done = done;
    if (total) s->prog_total = total;
}

/* ---- iterative engine: candidates on disk ---- */

typedef struct first_sink {
    nc_scan *scan;
    FILE *out;
    uint64_t base;
    uint64_t hits;
    int overflow;
} first_sink;

static int first_block(void *ctx, const uint8_t *block, size_t size) {
    first_sink *k = ctx;
    const size_t entry = 4 + (size_t)k->scan->vsize;
    uint8_t record[RECORD];
    for (size_t o = 0; o + entry <= size; o += entry) {
        if (k->hits >= MAX_DISK_HITS) { k->overflow = 1; return 0; }
        memset(record, 0, sizeof(record));
        wr64(record, k->base + rd32(block + o));
        memcpy(record + 8, block + o + 4, (size_t)k->scan->vsize);
        if (fwrite(record, 1, RECORD, k->out) != RECORD) { k->overflow = 1; return 0; }
        ++k->hits;
    }
    k->scan->prog_hits = k->hits;
    return !k->scan->cancel;
}

static int iterative_first(nc_scan *s, const nc_region *regions, int region_count,
                           const nc_spec *spec) {
    char path[200];
    path_of(s, "cand.bin", path, sizeof(path));
    first_sink sink = {s, fopen(path, "wb"), 0, 0, 0};
    if (!sink.out) {
        snprintf(s->err, sizeof(s->err), "Cannot write %s", path);
        return NC_E_ARG;
    }

    uint64_t total = 0, done = 0;
    for (int i = 0; i < region_count; ++i) total += regions[i].length;
    s->prog_total = total;

    int rc = NC_OK;
    for (int i = 0; i < region_count && rc == NC_OK; ++i) {
        uint64_t start = regions[i].start, left = regions[i].length;
        while (left > 0 && rc == NC_OK) {
            if (s->cancel) { rc = NC_E_CANCELLED; break; }
            const uint64_t length = left < WINDOW ? left : WINDOW;
            sink.base = start;
            rc = nc_scan_start(s->client, s->pid, start, (uint32_t)length, spec, first_block, &sink);
            start += length;
            left -= length;
            done += length;
            s->prog_done = done;
        }
    }
    const int write_failed = fclose(sink.out) != 0;

    if (rc != NC_OK || write_failed) {
        reconnect(s);
        remove_files(s);
        if (sink.overflow && sink.hits >= MAX_DISK_HITS) {
            snprintf(s->err, sizeof(s->err), "Too many results - try another value or type");
            return NC_E_TOO_MANY;
        }
        if (sink.overflow || write_failed) {
            snprintf(s->err, sizeof(s->err), "Out of disk space for the results");
            return NC_E_ARG;
        }
        return fail(s, s->cancel ? NC_E_CANCELLED : rc);
    }
    s->count = sink.hits;
    return NC_OK;
}

typedef struct next_sink {
    nc_scan *scan;
    FILE *out;
    uint64_t base;
    const uint8_t *records; /* the candidates of the chunk being rescanned */
    uint32_t record_count;
    uint32_t cursor;
    uint64_t hits;
    int failed;
} next_sink;

static int next_block(void *ctx, const uint8_t *block, size_t size) {
    next_sink *k = ctx;
    const int vsize = k->scan->vsize;
    const size_t entry = 4 + (size_t)vsize;
    uint8_t record[RECORD];
    for (size_t o = 0; o + entry <= size; o += entry) {
        const uint64_t address = k->base + rd32(block + o);
        /* Survivors come back in the order sent: find each one's old value. */
        while (k->cursor < k->record_count && rd64(k->records + (size_t)k->cursor * RECORD) != address) {
            ++k->cursor;
        }
        memset(record, 0, sizeof(record));
        wr64(record, address);
        memcpy(record + 8, block + o + 4, (size_t)vsize);
        if (k->cursor < k->record_count) {
            memcpy(record + 16, k->records + (size_t)k->cursor * RECORD + 8, (size_t)vsize);
        }
        if (fwrite(record, 1, RECORD, k->out) != RECORD) { k->failed = 1; return 0; }
        ++k->hits;
    }
    k->scan->prog_hits = k->hits;
    return !k->scan->cancel;
}

static int iterative_next(nc_scan *s, const nc_spec *spec) {
    char old_path[200], new_path[200];
    path_of(s, "cand.bin", old_path, sizeof(old_path));
    path_of(s, "cand.new", new_path, sizeof(new_path));

    const int with_previous = nc_cmp_needs_previous(spec->compare);
    const uint32_t entry = 4 + (with_previous ? (uint32_t)s->vsize : 0);
    const uint32_t per_chunk = MAX_CHUNK / entry;

    FILE *in = fopen(old_path, "rb");
    FILE *out = fopen(new_path, "wb");
    uint8_t *records = malloc((size_t)per_chunk * RECORD);
    uint8_t *chunk = malloc(MAX_CHUNK);
    int rc = NC_OK;
    if (!in || !out || !records || !chunk) {
        snprintf(s->err, sizeof(s->err), "Cannot open the result files");
        rc = NC_E_ARG;
    }

    next_sink sink = {s, out, 0, records, 0, 0, 0, 0};
    s->prog_total = s->count;
    uint64_t processed = 0;
    uint32_t pending = 0; /* records read ahead that belong to the next group */

    while (rc == NC_OK && processed < s->count) {
        if (s->cancel) { rc = NC_E_CANCELLED; break; }
        if (pending == 0) {
            pending = (uint32_t)fread(records, RECORD, per_chunk, in);
            if (pending == 0) break;
        }
        const uint64_t base = rd64(records);
        rc = nc_scan_count_begin(s->client, s->pid, base, spec);
        if (rc != NC_OK) break;

        /* One exchange per group of candidates within 32-bit reach of `base`. */
        while (rc == NC_OK && pending > 0) {
            uint32_t n = 0;
            while (n < pending && rd64(records + (size_t)n * RECORD) - base < GROUP_SPAN) {
                uint8_t *e = chunk + (size_t)n * entry;
                wr32(e, (uint32_t)(rd64(records + (size_t)n * RECORD) - base));
                if (with_previous) memcpy(e + 4, records + (size_t)n * RECORD + 8, (size_t)s->vsize);
                ++n;
            }
            if (n == 0) break; /* the rest starts a new group */
            sink.base = base;
            sink.record_count = n;
            sink.cursor = 0;
            rc = nc_scan_count_chunk(s->client, chunk, n * entry, next_block, &sink);
            processed += n;
            s->prog_done = processed;
            if (n < pending) {
                memmove(records, records + (size_t)n * RECORD, (size_t)(pending - n) * RECORD);
                pending -= n;
                break;
            }
            pending = (uint32_t)fread(records, RECORD, per_chunk, in);
            if (s->cancel && rc == NC_OK) rc = NC_E_CANCELLED;
        }
        const int end_rc = nc_scan_count_end(s->client);
        if (rc == NC_OK) rc = end_rc;
    }

    if (in) fclose(in);
    const int write_failed = out ? fclose(out) != 0 : 1;
    free(records);
    free(chunk);

    if (rc == NC_OK && (sink.failed || write_failed)) {
        snprintf(s->err, sizeof(s->err), "Out of disk space for the results");
        rc = NC_E_ARG;
    } else if (rc != NC_OK && rc != NC_E_ARG) {
        rc = fail(s, s->cancel ? NC_E_CANCELLED : rc);
    }
    if (rc != NC_OK) {
        /* Keep the previous candidates: the user can simply scan again. */
        reconnect(s);
        (void)remove(new_path);
        return rc;
    }
    if (rename(new_path, old_path) != 0) {
        snprintf(s->err, sizeof(s->err), "Cannot replace the result file");
        return NC_E_ARG;
    }
    s->count = sink.hits;
    s->has_previous = 1;
    return NC_OK;
}

static int iterative_page(nc_scan *s, uint64_t start, int max, nc_hit *out) {
    char path[200];
    uint8_t record[RECORD];
    path_of(s, "cand.bin", path, sizeof(path));
    FILE *in = fopen(path, "rb");
    if (!in) return NC_E_ARG;
    int n = 0;
    if (fseek(in, (long)(start * RECORD), SEEK_SET) == 0) {
        while (n < max && fread(record, 1, RECORD, in) == RECORD) {
            out[n].address = rd64(record);
            memcpy(out[n].value, record + 8, 8);
            memcpy(out[n].previous, record + 16, 8);
            out[n].has_previous = s->has_previous;
            ++n;
        }
    }
    fclose(in);
    return n;
}

/* ---- public ---- */

int nc_scan_first(nc_scan *s, int pid, const nc_region *regions, int region_count,
                  const nc_spec *spec) {
    nc_scan_reset(s);
    s->err[0] = '\0';
    if (region_count < 1) {
        snprintf(s->err, sizeof(s->err), "No scannable memory found in this game");
        return NC_E_ARG;
    }
    if (nc_cmp_needs_previous(spec->compare)) return NC_E_ARG;

    const int engine = pick_engine(s);
    if (engine == NC_ENGINE_NONE) return fail(s, NC_E_IO);
    s->pid = pid;
    s->type = spec->type;
    s->vsize = nc_type_size(spec->type);
    s->engine = engine;

    int rc;
    uint64_t count = 0;
    if (spec->compare == NC_CMP_UNKNOWN) {
        if (engine != NC_ENGINE_TURBO || !(s->client->turbo_engines & NC_TSE_SNAPSHOT)) {
            s->engine = NC_ENGINE_NONE;
            snprintf(s->err, sizeof(s->err),
                     "Unknown initial value needs ps5debug-NG 1.3 or newer (turbo scan)");
            return NC_E_UNSUPPORTED;
        }
        rc = nc_turbo_snapshot_start(s->client, pid, regions, region_count, spec->type, on_progress,
                                     s, &count);
    } else if (engine == NC_ENGINE_TURBO) {
        rc = nc_turbo_resident_start(s->client, pid, regions, region_count, spec, &count);
    } else {
        rc = iterative_first(s, regions, region_count, spec);
        count = s->count;
        if (rc != NC_OK) { s->engine = NC_ENGINE_NONE; return rc; }
    }

    if (engine == NC_ENGINE_TURBO && (rc != NC_OK || s->cancel)) {
        /* A cancelled turbo scan leaves the session in an unknown state. */
        reconnect(s);
        if (rc == NC_OK || s->cancel) {
            (void)nc_turbo_end(s->client);
            rc = NC_E_CANCELLED;
        }
        s->engine = NC_ENGINE_NONE;
        return fail(s, rc);
    }
    s->count = count;
    s->active = 1;
    s->has_previous = 0;
    return NC_OK;
}

int nc_scan_next(nc_scan *s, const nc_spec *spec) {
    s->err[0] = '\0';
    s->cancel = 0;
    s->prog_done = s->prog_total = 0;
    s->prog_hits = 0;
    if (!s->active || spec->type != s->type || spec->compare == NC_CMP_UNKNOWN) return NC_E_ARG;

    if (s->engine == NC_ENGINE_ITERATIVE) return iterative_next(s, spec);

    uint64_t count = 0;
    int rc = nc_turbo_count(s->client, spec, on_progress, s, &count);
    if (rc != NC_OK || s->cancel) {
        const int lost = rc == NC_E_IO || rc == NC_E_PROTO || s->cancel;
        reconnect(s);
        if (s->cancel) rc = NC_E_CANCELLED;
        fail(s, rc);
        if (lost) {
            /* The console dropped (or half-finished) the session with the link. */
            const char *note = " - start a new scan";
            strncat(s->err, note, sizeof(s->err) - strlen(s->err) - 1);
            (void)nc_turbo_end(s->client);
            s->engine = NC_ENGINE_NONE;
            s->active = 0;
            s->count = 0;
        }
        return rc;
    }
    s->count = count;
    s->has_previous = 1;
    return NC_OK;
}

int nc_scan_page(nc_scan *s, uint64_t start, int max, nc_hit *out) {
    if (!s->active || start >= s->count || max < 1) return 0;
    if (s->count - start < (uint64_t)max) max = (int)(s->count - start);
    if (s->engine == NC_ENGINE_ITERATIVE) return iterative_page(s, start, max, out);

    nc_turbo_record records[64];
    if (max > 64) max = 64;
    const int n = nc_turbo_get(s->client, start, max, s->vsize, records);
    for (int i = 0; i < n; ++i) {
        out[i].address = records[i].address;
        memcpy(out[i].value, records[i].current, 8);
        memcpy(out[i].previous, records[i].previous, 8);
        out[i].has_previous = 0; /* without KEEP_PREVIOUS it only mirrors the current value */
    }
    return n;
}

/* ---- regions ---- */

static int by_start(const void *a, const void *b) {
    const nc_region *x = a, *y = b;
    return x->start < y->start ? -1 : x->start > y->start;
}

int nc_regions_select(const nc_map *maps, int map_count, const nc_region *skip, int skip_count,
                      nc_region **out, int *count) {
    *out = NULL;
    *count = 0;
    nc_region *picked = calloc(map_count > 0 ? (size_t)map_count : 1, sizeof(nc_region));
    if (!picked) return NC_E_ARG;

    int n = 0;
    for (int i = 0; i < map_count; ++i) {
        const nc_map *m = &maps[i];
        if (!(m->prot & 1) || !(m->prot & 2) || (m->prot & 4) || m->end <= m->start) continue;
        int skipped = 0;
        for (int k = 0; k < skip_count && !skipped; ++k) {
            skipped = m->start < skip[k].start + skip[k].length && skip[k].start < m->end;
        }
        if (skipped) continue;
        picked[n].start = m->start;
        picked[n].length = m->end - m->start;
        ++n;
    }
    qsort(picked, (size_t)n, sizeof(nc_region), by_start);

    /* Merge neighbours, then cut into pieces a 32-bit length can describe. */
    int merged = 0;
    for (int i = 0; i < n; ++i) {
        if (merged > 0 && picked[merged - 1].start + picked[merged - 1].length == picked[i].start) {
            picked[merged - 1].length += picked[i].length;
        } else {
            picked[merged++] = picked[i];
        }
    }
    size_t pieces = 0;
    for (int i = 0; i < merged; ++i) pieces += (size_t)((picked[i].length + WINDOW - 1) / WINDOW);
    nc_region *result = calloc(pieces ? pieces : 1, sizeof(nc_region));
    if (!result) { free(picked); return NC_E_ARG; }
    int r = 0;
    for (int i = 0; i < merged; ++i) {
        uint64_t start = picked[i].start, left = picked[i].length;
        while (left > 0) {
            const uint64_t length = left < WINDOW ? left : WINDOW;
            result[r].start = start;
            result[r].length = length;
            ++r;
            start += length;
            left -= length;
        }
    }
    free(picked);
    *out = result;
    *count = r;
    return NC_OK;
}

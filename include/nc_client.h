/*
 * Blocking client for the ps5debug-NG command port (TCP 744), ported from the
 * PS5 Nitro Cheats Android core. Every call is one request/response exchange
 * under the connection lock, so several threads may share one client.
 */
#pragma once

#include <pthread.h>
#include <stddef.h>
#include <stdint.h>

#include "nc_values.h"

#define NC_DEBUG_PORT 744
#define NC_DEBUG_HOST "127.0.0.1"
/* The port the plugin talks to; only the host tests change it. */
extern int nc_debug_port;

enum {
    NC_OK = 0,
    NC_E_IO = -1,          /* connection failed or dropped; the client is closed */
    NC_E_STATUS = -2,      /* the console answered with an error status; still connected */
    NC_E_PROTO = -3,       /* unexpected data; the client is closed */
    NC_E_ARG = -4,
    NC_E_UNSUPPORTED = -5, /* this ps5debug build lacks the feature */
    NC_E_CANCELLED = -6,
    NC_E_TOO_MANY = -7     /* more results than can be kept; narrow the scan */
};

/* Turbo-scan engine bits advertised by TURBOSCAN_CAPS. */
#define NC_TSE_SERVER_RESIDENT 0x04u
#define NC_TSE_SNAPSHOT 0x08u
#define NC_TSE_SNAPSHOT_SEGMENTS 0x10u

typedef struct nc_client {
    int fd; /* -1 when closed */
    pthread_mutex_t lock;
    int lock_ready;
    char host[32];
    int port;
    int authed;
    char version[16];
    int firmware; /* 960 for 9.60 */
    char brand[96];
    int cap_major, cap_minor; /* capability level after the NUL in the branding answer */
    int turbo_probed;
    uint32_t turbo_engines; /* 0 when the payload has no turbo scan */
    char err[160];          /* text of the last failure */
} nc_client;

typedef struct nc_fgapp {
    int pid; /* 0 when no game is in the foreground */
    char title_id[17];
    char name[41];
    char version[17];
} nc_fgapp;

typedef struct nc_map {
    char name[33];
    uint64_t start, end;
    uint16_t prot; /* 1 read, 2 write, 4 execute */
} nc_map;

typedef struct nc_region { uint64_t start; uint64_t length; } nc_region;

typedef struct nc_write_entry {
    uint64_t address;
    uint32_t size;
    uint8_t data[8];
} nc_write_entry;

/* Result block: concatenated (u32 offset, value) entries. Return 0 to abort the scan. */
typedef int (*nc_block_fn)(void *ctx, const uint8_t *block, size_t size);
typedef void (*nc_progress_fn)(void *ctx, uint64_t done, uint64_t total);

typedef struct nc_turbo_record {
    uint64_t address;
    uint8_t current[8];
    uint8_t previous[8];
} nc_turbo_record;

void nc_client_init(nc_client *c);
/* Opens the connection and reads version, firmware and branding. */
int nc_connect(nc_client *c, const char *host, int port, int timeout_ms);
void nc_close(nc_client *c);
int nc_is_open(const nc_client *c);
/* Drops the socket from another thread so a blocked call fails right away. */
void nc_abort(nc_client *c);

int nc_ping(nc_client *c, int timeout_ms);
int nc_notify(nc_client *c, const char *text);
int nc_foreground(nc_client *c, nc_fgapp *out);
/* *out is malloc'ed; the caller frees it. */
int nc_maps(nc_client *c, int pid, nc_map **out, int *count);
int nc_read(nc_client *c, int pid, uint64_t address, void *buf, uint32_t size);
int nc_write(nc_client *c, int pid, uint64_t address, const void *buf, uint32_t size);
/* One exchange for many writes; statuses (may be NULL) gets one byte per entry, 0 = ok. */
int nc_write_multi(nc_client *c, int pid, const nc_write_entry *entries, int count,
                   uint8_t *statuses);
/* Reads `count` values of `size` bytes each into out (count * size bytes). */
int nc_read_many(nc_client *c, int pid, const uint64_t *addresses, int count, int size,
                 uint8_t *out);
/* state: 0 resume, 1 stop. */
int nc_process_stop(nc_client *c, int pid, int state);

/* Staged scanner (works on every ps5debug with CC01..CC03). */
int nc_scan_start(nc_client *c, int pid, uint64_t address, uint32_t length, const nc_spec *spec,
                  nc_block_fn sink, void *ctx);
typedef struct nc_scan_count nc_scan_count; /* an open SCAN_COUNT exchange */
int nc_scan_count_begin(nc_client *c, int pid, uint64_t base, const nc_spec *spec);
int nc_scan_count_chunk(nc_client *c, const uint8_t *chunk, uint32_t size, nc_block_fn sink,
                        void *ctx);
int nc_scan_count_end(nc_client *c);

/* Turbo scan: the candidates stay on the console. */
int nc_turbo_probe(nc_client *c);
int nc_turbo_resident_start(nc_client *c, int pid, const nc_region *regions, int region_count,
                            const nc_spec *spec, uint64_t *out_count);
int nc_turbo_snapshot_start(nc_client *c, int pid, const nc_region *regions, int region_count,
                            int type, nc_progress_fn progress, void *ctx, uint64_t *out_count);
int nc_turbo_count(nc_client *c, const nc_spec *spec, nc_progress_fn progress, void *ctx,
                   uint64_t *out_count);
/* Returns the number of records read (<= max) or a negative error. */
int nc_turbo_get(nc_client *c, uint64_t start, int max, int value_size, nc_turbo_record *out);
int nc_turbo_end(nc_client *c);
/* Lists slow uncached regions (GPU memory) so they can be left out of a scan. */
int nc_turbo_slow_regions(nc_client *c, int pid, int min_mbps, nc_region **out, int *count);
/* Cancels a running turbo scan of `pid` over a second connection. */
int nc_turbo_cancel(const char *host, int port, int pid);

const char *nc_strerror(int code);

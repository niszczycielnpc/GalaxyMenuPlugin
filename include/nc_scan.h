/*
 * Cheat-Engine style scan session: first() builds the candidate set, next()
 * narrows it, page() reads candidates for display.
 *
 * Two engines, picked automatically:
 *  - turbo: ps5debug-NG keeps the candidates (fast, unknown initial value,
 *    millions of hits, no memory used by the plugin);
 *  - iterative: for payloads without turbo scan. Candidates live in a file on
 *    the console's disk, never in the plugin's RAM.
 */
#pragma once

#include <stdint.h>

#include "nc_client.h"

enum { NC_ENGINE_NONE, NC_ENGINE_TURBO, NC_ENGINE_ITERATIVE };

typedef struct nc_hit {
    uint64_t address;
    uint8_t value[8];    /* value matched by the last scan */
    uint8_t previous[8]; /* value at the scan before, when known */
    int has_previous;
} nc_hit;

typedef struct nc_scan {
    nc_client *client;
    char dir[160];
    int engine;
    int active; /* a first scan has completed */
    int pid;
    int type;
    int vsize;
    uint64_t count;
    int has_previous;
    volatile int cancel;
    /* Read by the UI thread while a scan runs on the worker thread. */
    volatile uint64_t prog_done, prog_total, prog_hits;
    char err[160];
} nc_scan;

void nc_scan_init(nc_scan *s, nc_client *client, const char *dir);
int nc_scan_first(nc_scan *s, int pid, const nc_region *regions, int region_count,
                  const nc_spec *spec);
int nc_scan_next(nc_scan *s, const nc_spec *spec);
/* Returns the number of hits copied (<= max), or a negative error. */
int nc_scan_page(nc_scan *s, uint64_t start, int max, nc_hit *out);
void nc_scan_reset(nc_scan *s);
/* Safe to call from another thread while first()/next() runs. */
void nc_scan_cancel(nc_scan *s);
/* Unknown-initial-value scans need the turbo snapshot engine. */
int nc_scan_supports_unknown(nc_scan *s);

/*
 * Turns the VM map into scan ranges: readable + writable, non-executable
 * memory (heap, .data, .bss, stacks), where game state lives. `skip` lists
 * ranges to leave out. *out is malloc'ed.
 */
int nc_regions_select(const nc_map *maps, int map_count, const nc_region *skip, int skip_count,
                      nc_region **out, int *count);

/*
 * The in-game menu: all state and logic behind what the renderer draws.
 * Platform independent (the host tests drive it against a simulated console).
 */
#pragma once

#include <pthread.h>
#include <stdint.h>

#include "nc_client.h"
#include "nc_proto.h"
#include "nc_scan.h"
#include "nc_values.h"

#define NC_MAX_SAVED 48
#define NC_PAGE NC_ROWS

typedef struct nc_settings {
    int renderer;  /* load the in-game menu module into the system UI */
    int combo;     /* NC_COMBO_* */
    int pause;     /* stop the game while the menu is open */
    int freeze_ms; /* how often frozen values are written back */
    int skip_slow; /* leave slow GPU memory out of scans */
} nc_settings;

void nc_settings_defaults(nc_settings *s);
void nc_settings_clamp(nc_settings *s);
int nc_settings_load(const char *path, nc_settings *s);
int nc_settings_save(const char *path, const nc_settings *s);

/* ---- provided by the platform (plugin main or the test harness) ---- */
uint64_t nc_platform_now_ms(void);
void nc_platform_sleep_ms(int ms);
/* stop != 0: SIGSTOP the game, else SIGCONT. Returns 0 on success. */
int nc_platform_pause(int pid, int stop);
void nc_platform_log(const char *format, ...);

/* ---- frozen values: one thread with its own connection rewrites them ---- */
typedef struct nc_freeze {
    pthread_t thread;
    pthread_mutex_t lock;
    int started;
    volatile int quit;
    int pid;
    int interval_ms;
    int count;
    nc_write_entry entries[NC_MAX_SAVED];
    volatile int rejected; /* writes the console refused in the last round */
    volatile int offline;  /* could not reach ps5debug-NG */
} nc_freeze;

void nc_freeze_init(nc_freeze *f);
void nc_freeze_set(nc_freeze *f, int pid, const nc_write_entry *entries, int count, int interval_ms);
void nc_freeze_shutdown(nc_freeze *f);

/* ---- starting ps5debug-NG ---- */
/* Looks for a ps5debug ELF in the usual folders. Returns 0 and the path when found. */
int nc_loader_find(char *out, size_t out_size);
/* Sends the ELF to the local ELF loader (OnionHEN's on 9020, else 9021). */
int nc_loader_send(const char *path, char *err, size_t err_size);
extern const char *nc_loader_dirs[]; /* NULL-terminated; the host tests repoint it */
extern int nc_loader_ports[2];

typedef struct nc_saved {
    uint64_t address;
    int type;
    int frozen;
    uint8_t frozen_value[8];
    uint8_t live[8];
    int live_ok;
} nc_saved;

enum { NC_SCR_OFFLINE, NC_SCR_MAIN, NC_SCR_SCAN, NC_SCR_RESULTS, NC_SCR_SAVED, NC_SCR_EDIT,
       NC_SCR_COUNT };

typedef struct nc_app {
    nc_settings *settings;
    int settings_dirty; /* the menu changed a setting; the owner saves it */
    int embedded;       /* hosted by the galaxy menu hub: it owns pausing the game and the combo */
    int want_leave;     /* embedded: the user backed out of the top screen */
    char dir[128];

    nc_client client;
    nc_scan scan;
    nc_freeze freeze;

    nc_fgapp game; /* pid 0: no game */
    nc_map *maps;
    int map_count;
    int paused_pid;

    int visible;
    int screen;
    int cursor[NC_SCR_COUNT];
    char status[128];
    int status_style;
    uint64_t status_until;
    uint64_t next_refresh, next_check;

    /* scanner form */
    int type;
    int compare;
    uint8_t v1[8], v2[8];

    /* results page */
    uint64_t page_start;
    int page_count;
    nc_hit page[NC_PAGE];
    uint8_t page_live[NC_PAGE][8];
    int page_live_ok;

    nc_saved saved[NC_MAX_SAVED];
    int saved_count;
    int saved_top;

    /* number entry */
    nc_editor editor;
    int edit_target;
    int edit_index;
    int edit_return;

    /* long jobs run on a worker thread so the menu stays alive */
    pthread_t job_thread;
    int job_joinable;
    volatile int job_running;
    volatile int job_finished;
    int job_kind;
    int job_rc;
    char job_text[160];
    nc_spec job_spec;
    uint64_t job_started;
} nc_app;

void nc_app_init(nc_app *app, nc_settings *settings, const char *dir);
/* Embedded use (galaxy menu): the hub opens/closes the Nitro tab instead of the combo. */
void nc_app_embed_open(nc_app *app);
void nc_app_embed_close(nc_app *app);
void nc_app_key(nc_app *app, int key);
void nc_app_tick(nc_app *app);
/* Fills everything except magic/version/size/sequence. */
void nc_app_render(nc_app *app, nc_screen_v1 *screen);
/* Call after the settings were changed from outside the menu (Toolbox page). */
void nc_app_settings_changed(nc_app *app);
/* True once after anything visible changed: time to render and publish. */
int nc_app_take_dirty(void);
/* Resumes the game, stops freezing and ends the scan session. */
void nc_app_shutdown(nc_app *app);

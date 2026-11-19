/*
 * In-game menu logic. Keys come in through nc_app_key(), time passes in
 * nc_app_tick(), and nc_app_render() describes what the renderer should draw.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "nc_app.h"

#define STATUS_MS 5000
#define LIVE_REFRESH_MS 500
#define SLOW_REGION_MBPS 120

enum { JOB_START_DEBUGGER, JOB_FIRST_SCAN, JOB_NEXT_SCAN };
enum { EDIT_V1, EDIT_V2, EDIT_RESULT, EDIT_SAVED };
enum { IT_TYPE, IT_COMPARE, IT_V1, IT_V2, IT_GO, IT_RESULTS, IT_NEW, IT_SKIP };
enum { MAIN_SCANNER, MAIN_LIST, MAIN_PAUSE, MAIN_CLOSE, MAIN_COUNT };
enum { OFF_START, OFF_RETRY, OFF_CLOSE, OFF_COUNT };

/* Job hand-over: written by the worker, read by the UI thread once it finished. */
static struct {
    volatile int stage;
    nc_map *maps;
    int map_count;
    char loader_path[160];
    char error[160];
} g_job;

static volatile int g_quit;     /* the plugin is stopping: give up waiting */
static char g_loader_path[160]; /* ps5debug ELF found for the "not running" screen */
static char g_page_address[NC_PAGE][48];
static char g_saved_address[NC_MAX_SAVED][48];
static int g_dirty = 1;

static void set_status(nc_app *app, int style, const char *format, ...) {
    va_list args;
    va_start(args, format);
    vsnprintf(app->status, sizeof(app->status), format, args);
    va_end(args);
    app->status_style = style;
    app->status_until = nc_platform_now_ms() + STATUS_MS;
    g_dirty = 1;
}

/* ---- addresses and modules ---- */

static int is_module_name(const char *name) {
    static const char *const exts[] = {".bin", ".elf", ".sprx", ".prx", ".self"};
    const size_t length = strlen(name);
    for (size_t i = 0; i < sizeof(exts) / sizeof(exts[0]); ++i) {
        const size_t e = strlen(exts[i]);
        if (length > e && strcmp(name + length - e, exts[i]) == 0) return 1;
    }
    return 0;
}

/* Lowest mapping that carries `name`: cheat offsets are relative to it. */
static int module_base(const nc_app *app, const char *name, uint64_t *base) {
    int found = 0;
    for (int i = 0; i < app->map_count; ++i) {
        if (strcmp(app->maps[i].name, name) != 0) continue;
        if (!found || app->maps[i].start < *base) *base = app->maps[i].start;
        found = 1;
    }
    return found;
}

static const nc_map *module_of(const nc_app *app, uint64_t address) {
    for (int i = 0; i < app->map_count; ++i) {
        const nc_map *m = &app->maps[i];
        if (address >= m->start && address < m->end && is_module_name(m->name)) return m;
    }
    return NULL;
}

/* "eboot.bin+1A2B3C" inside a module, plain hex elsewhere (heap, stack). */
static void format_address(const nc_app *app, uint64_t address, char *out, size_t out_size) {
    const nc_map *m = module_of(app, address);
    uint64_t base = 0;
    if (m && module_base(app, m->name, &base)) {
        snprintf(out, out_size, "%.24s+%llX", m->name, (unsigned long long)(address - base));
    } else {
        snprintf(out, out_size, "0x%llX", (unsigned long long)address);
    }
}

/* ---- saved address list ---- */

static void list_path(const nc_app *app, char *out, size_t out_size) {
    snprintf(out, out_size, "%s/lists/%s.txt", app->dir, app->game.title_id);
}

/* Only module-relative entries survive a restart of the game, so only those are kept. */
static void save_list(const nc_app *app) {
    if (!app->game.pid || !app->game.title_id[0]) return;
    char path[224], dir[176];
    snprintf(dir, sizeof(dir), "%s/lists", app->dir);
    (void)mkdir(dir, 0777);
    list_path(app, path, sizeof(path));
    FILE *f = fopen(path, "w");
    if (!f) return;
    for (int i = 0; i < app->saved_count; ++i) {
        const nc_map *m = module_of(app, app->saved[i].address);
        uint64_t base = 0;
        if (!m || !module_base(app, m->name, &base)) continue;
        fprintf(f, "%s+%llX %d\n", m->name, (unsigned long long)(app->saved[i].address - base),
                app->saved[i].type);
    }
    fclose(f);
}

static void load_list(nc_app *app) {
    char path[224], line[128];
    app->saved_count = 0;
    if (!app->game.title_id[0]) return;
    list_path(app, path, sizeof(path));
    FILE *f = fopen(path, "r");
    if (!f) return;
    while (app->saved_count < NC_MAX_SAVED && fgets(line, sizeof(line), f)) {
        char *plus = strrchr(line, '+');
        unsigned long long offset = 0;
        int type = 0;
        uint64_t base = 0;
        if (!plus || sscanf(plus + 1, "%llx %d", &offset, &type) != 2) continue;
        *plus = '\0';
        if (type < 0 || type >= NC_TYPE_COUNT || !module_base(app, line, &base)) continue;
        nc_saved *s = &app->saved[app->saved_count];
        memset(s, 0, sizeof(*s));
        s->address = base + offset;
        s->type = type;
        format_address(app, s->address, g_saved_address[app->saved_count], sizeof(g_saved_address[0]));
        ++app->saved_count;
    }
    fclose(f);
}

static void sync_freeze(nc_app *app) {
    nc_write_entry entries[NC_MAX_SAVED];
    int n = 0;
    for (int i = 0; i < app->saved_count; ++i) {
        if (!app->saved[i].frozen) continue;
        entries[n].address = app->saved[i].address;
        entries[n].size = (uint32_t)nc_type_size(app->saved[i].type);
        memcpy(entries[n].data, app->saved[i].frozen_value, 8);
        ++n;
    }
    nc_freeze_set(&app->freeze, app->game.pid, entries, n, app->settings->freeze_ms);
}

static int frozen_count(const nc_app *app) {
    int n = 0;
    for (int i = 0; i < app->saved_count; ++i) n += app->saved[i].frozen;
    return n;
}

static int find_saved(const nc_app *app, uint64_t address, int type) {
    for (int i = 0; i < app->saved_count; ++i) {
        if (app->saved[i].address == address && app->saved[i].type == type) return i;
    }
    return -1;
}

static int add_saved(nc_app *app, uint64_t address, int type) {
    if (find_saved(app, address, type) >= 0) return 0;
    if (app->saved_count >= NC_MAX_SAVED) return -1;
    nc_saved *s = &app->saved[app->saved_count];
    memset(s, 0, sizeof(*s));
    s->address = address;
    s->type = type;
    format_address(app, address, g_saved_address[app->saved_count], sizeof(g_saved_address[0]));
    ++app->saved_count;
    return 1;
}

/* ---- the game ---- */

static void pause_game(nc_app *app) {
    if (app->embedded) return; /* the hub freezes the game for every tab */
    if (!app->settings->pause || !app->game.pid || app->paused_pid) return;
    int rc = nc_platform_pause(app->game.pid, 1);
    if (rc != 0 && nc_is_open(&app->client)) rc = nc_process_stop(&app->client, app->game.pid, 1);
    if (rc == 0) app->paused_pid = app->game.pid;
}

static void resume_game(nc_app *app) {
    if (app->embedded || !app->paused_pid) return;
    if (nc_platform_pause(app->paused_pid, 0) != 0 && nc_is_open(&app->client)) {
        (void)nc_process_stop(&app->client, app->paused_pid, 0);
    }
    app->paused_pid = 0;
}

static void install_maps(nc_app *app, nc_map *maps, int count) {
    free(app->maps);
    app->maps = maps;
    app->map_count = count;
}

static void game_changed(nc_app *app, const nc_fgapp *game) {
    resume_game(app);
    nc_scan_reset(&app->scan);
    app->saved_count = 0;
    app->saved_top = 0;
    app->page_count = 0;
    app->page_start = 0;
    app->game = *game;
    sync_freeze(app);
    install_maps(app, NULL, 0);
    if (game->pid) {
        nc_map *maps = NULL;
        int count = 0;
        if (nc_maps(&app->client, game->pid, &maps, &count) == NC_OK) install_maps(app, maps, count);
        load_list(app);
    }
    if (app->screen == NC_SCR_RESULTS || app->screen == NC_SCR_SAVED || app->screen == NC_SCR_EDIT ||
        app->screen == NC_SCR_SCAN) {
        app->screen = NC_SCR_MAIN;
    }
    g_dirty = 1;
}

static void refresh_game(nc_app *app) {
    nc_fgapp game;
    if (nc_foreground(&app->client, &game) != NC_OK) return;
    if (game.pid != app->game.pid) game_changed(app, &game);
}

static void go_offline(nc_app *app) {
    resume_game(app);
    app->screen = NC_SCR_OFFLINE;
    app->cursor[NC_SCR_OFFLINE] = 0;
    if (nc_loader_find(g_loader_path, sizeof(g_loader_path)) != 0) g_loader_path[0] = '\0';
    g_dirty = 1;
}

static int ensure_connected(nc_app *app) {
    if (nc_is_open(&app->client) && nc_ping(&app->client, 1500) == NC_OK) return 1;
    return nc_connect(&app->client, NC_DEBUG_HOST, nc_debug_port, 400) == NC_OK;
}

static void menu_open(nc_app *app) {
    app->visible = 1;
    app->status[0] = '\0';
    app->next_refresh = 0;
    app->next_check = nc_platform_now_ms() + 2000;
    if (!ensure_connected(app)) {
        go_offline(app);
        return;
    }
    if (app->screen == NC_SCR_OFFLINE) app->screen = NC_SCR_MAIN;
    refresh_game(app);
    pause_game(app);
    g_dirty = 1;
}

static void menu_close(nc_app *app) {
    if (app->screen == NC_SCR_EDIT) app->screen = app->edit_return;
    resume_game(app);
    app->visible = 0;
    g_dirty = 1;
}

/* ---- worker jobs ---- */

static int job_start_debugger(nc_app *app) {
    if (nc_loader_find(g_job.loader_path, sizeof(g_job.loader_path)) != 0) {
        snprintf(g_job.error, sizeof(g_job.error),
                 "No ps5debug ELF found - copy it to /data/OnionHEN/nitro/");
        return NC_E_ARG;
    }
    nc_platform_log("loading %s\n", g_job.loader_path);
    if (nc_loader_send(g_job.loader_path, g_job.error, sizeof(g_job.error)) != 0) return NC_E_IO;
    g_job.stage = 1;
    for (int attempt = 0; attempt < 50 && !g_quit; ++attempt) { /* ~25 s */
        nc_platform_sleep_ms(500);
        if (nc_connect(&app->client, NC_DEBUG_HOST, nc_debug_port, 400) == NC_OK) return NC_OK;
    }
    snprintf(g_job.error, sizeof(g_job.error), "ps5debug-NG was loaded but does not answer");
    return NC_E_IO;
}

static int job_first_scan(nc_app *app) {
    nc_region *skip = NULL, *regions = NULL;
    int skip_count = 0, region_count = 0;

    int rc = nc_maps(&app->client, app->game.pid, &g_job.maps, &g_job.map_count);
    if (rc != NC_OK) {
        snprintf(g_job.error, sizeof(g_job.error), "%s", app->client.err);
        return rc;
    }
    if (app->settings->skip_slow) {
        g_job.stage = 1;
        /* Not available without turbo scan; then everything is scanned. */
        (void)nc_turbo_slow_regions(&app->client, app->game.pid, SLOW_REGION_MBPS, &skip, &skip_count);
    }
    rc = nc_regions_select(g_job.maps, g_job.map_count, skip, skip_count, &regions, &region_count);
    free(skip);
    if (rc == NC_OK) {
        g_job.stage = 2;
        rc = nc_scan_first(&app->scan, app->game.pid, regions, region_count, &app->job_spec);
        if (rc != NC_OK) snprintf(g_job.error, sizeof(g_job.error), "%s", app->scan.err);
    }
    free(regions);
    return rc;
}

static void *job_main(void *arg) {
    nc_app *app = arg;
    int rc;
    switch (app->job_kind) {
    case JOB_START_DEBUGGER: rc = job_start_debugger(app); break;
    case JOB_FIRST_SCAN: rc = job_first_scan(app); break;
    default:
        g_job.stage = 2;
        rc = nc_scan_next(&app->scan, &app->job_spec);
        if (rc != NC_OK) snprintf(g_job.error, sizeof(g_job.error), "%s", app->scan.err);
        break;
    }
    app->job_rc = rc;
    app->job_finished = 1;
    return NULL;
}

static void start_job(nc_app *app, int kind) {
    if (app->job_running) return;
    g_job.stage = 0;
    g_job.maps = NULL;
    g_job.map_count = 0;
    g_job.error[0] = '\0';
    app->job_kind = kind;
    app->job_finished = 0;
    app->job_started = nc_platform_now_ms();
    app->job_running = 1;
    app->status[0] = '\0';
    if (pthread_create(&app->job_thread, NULL, job_main, app) != 0) {
        app->job_running = 0;
        set_status(app, NC_STYLE_WARN, "Could not start the worker thread");
    }
    g_dirty = 1;
}

static void compare_list(const nc_app *app, int *out, int *count);

static void job_done(nc_app *app) {
    pthread_join(app->job_thread, NULL);
    app->job_running = 0;
    const int rc = app->job_rc;

    if (app->job_kind == JOB_START_DEBUGGER) {
        if (rc == NC_OK) {
            app->screen = NC_SCR_MAIN;
            refresh_game(app);
            pause_game(app);
            set_status(app, NC_STYLE_ACCENT, "ps5debug-NG is running");
        } else {
            set_status(app, NC_STYLE_WARN, "%s", g_job.error);
        }
        return;
    }

    if (g_job.maps) install_maps(app, g_job.maps, g_job.map_count);
    g_job.maps = NULL;
    app->page_count = 0;
    app->page_start = 0;
    if (rc == NC_OK) {
        char count[32];
        nc_format_count(app->scan.count, count, sizeof(count));
        set_status(app, NC_STYLE_ACCENT, "%s result%s", count, app->scan.count == 1 ? "" : "s");
        /* "Unknown initial value" cannot narrow a scan; move on to a compare that can. */
        int list[NC_CMP_COUNT], n;
        compare_list(app, list, &n);
        int valid = 0;
        for (int i = 0; i < n; ++i) valid |= list[i] == app->compare;
        if (!valid) app->compare = NC_CMP_CHANGED;
    } else {
        set_status(app, rc == NC_E_CANCELLED ? NC_STYLE_NORMAL : NC_STYLE_WARN, "%s",
                   g_job.error[0] ? g_job.error : nc_strerror(rc));
        if (!nc_is_open(&app->client) && !ensure_connected(app)) go_offline(app);
    }
    if (app->cursor[NC_SCR_SCAN] > 7) app->cursor[NC_SCR_SCAN] = 0;
}

/* ---- scanner form ---- */

static void compare_list(const nc_app *app, int *out, int *count) {
    int n = 0;
    out[n++] = NC_CMP_EXACT;
    out[n++] = NC_CMP_BIGGER;
    out[n++] = NC_CMP_SMALLER;
    out[n++] = NC_CMP_BETWEEN;
    if (app->scan.active) {
        out[n++] = NC_CMP_INCREASED;
        out[n++] = NC_CMP_INCREASED_BY;
        out[n++] = NC_CMP_DECREASED;
        out[n++] = NC_CMP_DECREASED_BY;
        out[n++] = NC_CMP_CHANGED;
        out[n++] = NC_CMP_UNCHANGED;
    } else {
        out[n++] = NC_CMP_UNKNOWN;
    }
    *count = n;
}

static int scan_items(const nc_app *app, int *items) {
    int n = 0;
    items[n++] = IT_TYPE;
    items[n++] = IT_COMPARE;
    if (nc_cmp_needs_value(app->compare)) items[n++] = IT_V1;
    if (app->compare == NC_CMP_BETWEEN) items[n++] = IT_V2;
    items[n++] = IT_GO;
    if (app->scan.active) {
        items[n++] = IT_RESULTS;
        items[n++] = IT_NEW;
    } else {
        items[n++] = IT_SKIP;
    }
    return n;
}

static void cycle_compare(nc_app *app, int delta) {
    int list[NC_CMP_COUNT], n, at = 0;
    compare_list(app, list, &n);
    for (int i = 0; i < n; ++i) {
        if (list[i] == app->compare) at = i;
    }
    app->compare = list[(at + delta + n) % n];
}

static void open_editor(nc_app *app, int target, int index, int type, const uint8_t *value) {
    nc_editor_init(&app->editor, type, value);
    app->edit_target = target;
    app->edit_index = index;
    app->edit_return = app->screen;
    app->screen = NC_SCR_EDIT;
}

static void start_scan(nc_app *app) {
    if (!app->game.pid) {
        set_status(app, NC_STYLE_WARN, "Start a game first");
        return;
    }
    memset(&app->job_spec, 0, sizeof(app->job_spec));
    app->job_spec.type = app->type;
    app->job_spec.compare = app->compare;
    memcpy(app->job_spec.v1, app->v1, 8);
    memcpy(app->job_spec.v2, app->v2, 8);
    start_job(app, app->scan.active ? JOB_NEXT_SCAN : JOB_FIRST_SCAN);
}

/* ---- results and live values ---- */

static void refresh_live(nc_app *app) {
    if (!app->game.pid || !nc_is_open(&app->client)) return;
    if (app->screen == NC_SCR_RESULTS && app->page_count > 0) {
        uint64_t addresses[NC_PAGE];
        uint8_t values[NC_PAGE * 8];
        const int size = app->scan.vsize;
        for (int i = 0; i < app->page_count; ++i) addresses[i] = app->page[i].address;
        app->page_live_ok = nc_read_many(&app->client, app->game.pid, addresses, app->page_count,
                                         size, values) == NC_OK;
        for (int i = 0; app->page_live_ok && i < app->page_count; ++i) {
            memset(app->page_live[i], 0, 8);
            memcpy(app->page_live[i], values + i * size, (size_t)size);
        }
    } else if (app->screen == NC_SCR_SAVED) {
        for (int i = 0; i < app->saved_count; ++i) {
            nc_saved *s = &app->saved[i];
            if (i < app->saved_top || i >= app->saved_top + NC_ROWS) continue;
            memset(s->live, 0, 8);
            s->live_ok = nc_read(&app->client, app->game.pid, s->address, s->live,
                                 (uint32_t)nc_type_size(s->type)) == NC_OK;
        }
    }
}

static void load_page(nc_app *app, uint64_t start) {
    const int n = nc_scan_page(&app->scan, start, NC_PAGE, app->page);
    app->page_start = start;
    app->page_count = n > 0 ? n : 0;
    app->page_live_ok = 0;
    if (n < 0) set_status(app, NC_STYLE_WARN, "%s", app->client.err);
    for (int i = 0; i < app->page_count; ++i) {
        format_address(app, app->page[i].address, g_page_address[i], sizeof(g_page_address[0]));
    }
    if (app->cursor[NC_SCR_RESULTS] >= app->page_count) {
        app->cursor[NC_SCR_RESULTS] = app->page_count > 0 ? app->page_count - 1 : 0;
    }
    refresh_live(app);
}

static void turn_page(nc_app *app, int direction) {
    if (direction > 0) {
        if (app->page_start + NC_PAGE >= app->scan.count) return;
        app->cursor[NC_SCR_RESULTS] = 0;
        load_page(app, app->page_start + NC_PAGE);
    } else {
        if (app->page_start == 0) return;
        load_page(app, app->page_start >= NC_PAGE ? app->page_start - NC_PAGE : 0);
    }
}

static int write_value(nc_app *app, uint64_t address, int type, const uint8_t *value) {
    const int rc = nc_write(&app->client, app->game.pid, address, value, (uint32_t)nc_type_size(type));
    if (rc == NC_OK) set_status(app, NC_STYLE_ACCENT, "Value written");
    else set_status(app, NC_STYLE_WARN, "Write failed: %s", app->client.err);
    return rc;
}

/* ---- keys ---- */

static void move_cursor(int *cursor, int count, int delta) {
    if (count <= 0) { *cursor = 0; return; }
    *cursor = (*cursor + delta + count) % count;
}

static void leave_menu(nc_app *app) {
    if (app->embedded) { app->want_leave = 1; g_dirty = 1; return; }
    menu_close(app);
}

static void key_offline(nc_app *app, int key) {
    int *cursor = &app->cursor[NC_SCR_OFFLINE];
    if (key == NC_KEY_UP) move_cursor(cursor, OFF_COUNT, -1);
    else if (key == NC_KEY_DOWN) move_cursor(cursor, OFF_COUNT, 1);
    else if (key == NC_KEY_CIRCLE) leave_menu(app);
    else if (key == NC_KEY_CROSS) {
        if (*cursor == OFF_START) {
            start_job(app, JOB_START_DEBUGGER);
        } else if (*cursor == OFF_RETRY) {
            if (ensure_connected(app)) {
                app->screen = NC_SCR_MAIN;
                refresh_game(app);
                pause_game(app);
            } else {
                go_offline(app);
                set_status(app, NC_STYLE_WARN, "ps5debug-NG is still not answering on port 744");
            }
        } else {
            leave_menu(app);
        }
    }
}

static void key_main(nc_app *app, int key) {
    int *cursor = &app->cursor[NC_SCR_MAIN];
    if (key == NC_KEY_UP) move_cursor(cursor, MAIN_COUNT, -1);
    else if (key == NC_KEY_DOWN) move_cursor(cursor, MAIN_COUNT, 1);
    else if (key == NC_KEY_CIRCLE) leave_menu(app);
    else if (key == NC_KEY_CROSS || key == NC_KEY_LEFT || key == NC_KEY_RIGHT) {
        if (*cursor == MAIN_PAUSE) {
            app->settings->pause = !app->settings->pause;
            app->settings_dirty = 1;
            if (app->settings->pause) pause_game(app);
            else resume_game(app);
            return;
        }
        if (key != NC_KEY_CROSS) return;
        if (*cursor == MAIN_CLOSE) { leave_menu(app); return; }
        if (!app->game.pid) {
            refresh_game(app);
            if (!app->game.pid) { set_status(app, NC_STYLE_WARN, "Start a game first"); return; }
            pause_game(app);
        }
        app->screen = *cursor == MAIN_SCANNER ? NC_SCR_SCAN : NC_SCR_SAVED;
        app->next_refresh = 0;
    }
}

static void key_scan(nc_app *app, int key) {
    int items[8];
    const int count = scan_items(app, items);
    int *cursor = &app->cursor[NC_SCR_SCAN];
    if (*cursor >= count) *cursor = count - 1;
    const int item = items[*cursor];
    const int step = key == NC_KEY_LEFT ? -1 : 1;

    switch (key) {
    case NC_KEY_UP: move_cursor(cursor, count, -1); break;
    case NC_KEY_DOWN: move_cursor(cursor, count, 1); break;
    case NC_KEY_CIRCLE: app->screen = NC_SCR_MAIN; break;
    case NC_KEY_SQUARE: start_scan(app); break;
    case NC_KEY_LEFT:
    case NC_KEY_RIGHT:
    case NC_KEY_CROSS:
        if (item == IT_TYPE) {
            if (app->scan.active) {
                set_status(app, NC_STYLE_NORMAL, "The type is fixed until you start a new scan");
            } else {
                app->type = (app->type + step + NC_TYPE_COUNT) % NC_TYPE_COUNT;
                memset(app->v1, 0, 8);
                memset(app->v2, 0, 8);
            }
        } else if (item == IT_COMPARE) {
            cycle_compare(app, step);
        } else if (item == IT_SKIP) {
            app->settings->skip_slow = !app->settings->skip_slow;
            app->settings_dirty = 1;
        } else if (key != NC_KEY_CROSS) {
            break;
        } else if (item == IT_V1) {
            open_editor(app, EDIT_V1, 0, app->type, app->v1);
        } else if (item == IT_V2) {
            open_editor(app, EDIT_V2, 0, app->type, app->v2);
        } else if (item == IT_GO) {
            start_scan(app);
        } else if (item == IT_RESULTS) {
            if (app->scan.count == 0) {
                set_status(app, NC_STYLE_NORMAL, "No results - start a new scan");
            } else {
                app->screen = NC_SCR_RESULTS;
                app->cursor[NC_SCR_RESULTS] = 0;
                load_page(app, 0);
            }
        } else if (item == IT_NEW) {
            nc_scan_reset(&app->scan);
            app->page_count = 0;
            app->compare = NC_CMP_EXACT;
            *cursor = 0;
            set_status(app, NC_STYLE_NORMAL, "Scan cleared");
        }
        break;
    default: break;
    }
}

static void key_results(nc_app *app, int key) {
    int *cursor = &app->cursor[NC_SCR_RESULTS];
    const nc_hit *hit = app->page_count > 0 ? &app->page[*cursor] : NULL;
    switch (key) {
    case NC_KEY_UP:
        if (*cursor > 0) --*cursor;
        else if (app->page_start > 0) { turn_page(app, -1); *cursor = app->page_count - 1; }
        break;
    case NC_KEY_DOWN:
        if (*cursor + 1 < app->page_count) ++*cursor;
        else turn_page(app, 1);
        break;
    case NC_KEY_L1: case NC_KEY_LEFT: turn_page(app, -1); break;
    case NC_KEY_R1: case NC_KEY_RIGHT: turn_page(app, 1); break;
    case NC_KEY_CIRCLE: app->screen = NC_SCR_SCAN; break;
    case NC_KEY_CROSS:
        if (!hit) break;
        switch (add_saved(app, hit->address, app->scan.type)) {
        case 1:
            save_list(app);
            set_status(app, NC_STYLE_ACCENT, "Added to the address list (%d)", app->saved_count);
            break;
        case 0: set_status(app, NC_STYLE_NORMAL, "Already in the address list"); break;
        default: set_status(app, NC_STYLE_WARN, "The address list is full (%d)", NC_MAX_SAVED); break;
        }
        break;
    case NC_KEY_TRIANGLE: {
        int added = 0;
        for (int i = 0; i < app->page_count; ++i) {
            added += add_saved(app, app->page[i].address, app->scan.type) == 1;
        }
        save_list(app);
        set_status(app, NC_STYLE_ACCENT, "Added %d address%s to the list", added, added == 1 ? "" : "es");
        break;
    }
    case NC_KEY_SQUARE:
        if (hit) {
            open_editor(app, EDIT_RESULT, *cursor, app->scan.type,
                        app->page_live_ok ? app->page_live[*cursor] : hit->value);
        }
        break;
    default: break;
    }
}

static void key_saved(nc_app *app, int key) {
    int *cursor = &app->cursor[NC_SCR_SAVED];
    if (key == NC_KEY_CIRCLE) { app->screen = NC_SCR_MAIN; return; }
    if (app->saved_count == 0) return;
    if (*cursor >= app->saved_count) *cursor = app->saved_count - 1;
    nc_saved *s = &app->saved[*cursor];

    switch (key) {
    case NC_KEY_UP: move_cursor(cursor, app->saved_count, -1); break;
    case NC_KEY_DOWN: move_cursor(cursor, app->saved_count, 1); break;
    case NC_KEY_CROSS:
        open_editor(app, EDIT_SAVED, *cursor, s->type, s->frozen ? s->frozen_value : s->live);
        break;
    case NC_KEY_SQUARE:
        if (!s->frozen) {
            uint8_t now[8] = {0};
            if (nc_read(&app->client, app->game.pid, s->address, now,
                        (uint32_t)nc_type_size(s->type)) != NC_OK) {
                set_status(app, NC_STYLE_WARN, "Cannot read this address");
                break;
            }
            memcpy(s->frozen_value, now, 8);
        }
        s->frozen = !s->frozen;
        sync_freeze(app);
        set_status(app, NC_STYLE_ACCENT, s->frozen ? "Frozen" : "Unfrozen");
        break;
    case NC_KEY_TRIANGLE: {
        const int at = *cursor;
        for (int i = at; i + 1 < app->saved_count; ++i) {
            app->saved[i] = app->saved[i + 1];
            memcpy(g_saved_address[i], g_saved_address[i + 1], sizeof(g_saved_address[0]));
        }
        --app->saved_count;
        if (*cursor >= app->saved_count && *cursor > 0) --*cursor;
        sync_freeze(app);
        save_list(app);
        set_status(app, NC_STYLE_NORMAL, "Removed");
        break;
    }
    default: break;
    }
    if (*cursor < app->saved_top) app->saved_top = *cursor;
    if (*cursor >= app->saved_top + NC_ROWS) app->saved_top = *cursor - NC_ROWS + 1;
    if (key == NC_KEY_UP || key == NC_KEY_DOWN) app->next_refresh = 0;
}

static void key_edit(nc_app *app, int key) {
    uint8_t value[8];
    switch (key) {
    case NC_KEY_LEFT: nc_editor_move(&app->editor, -1); break;
    case NC_KEY_RIGHT: nc_editor_move(&app->editor, 1); break;
    case NC_KEY_UP: nc_editor_step(&app->editor, 1); break;
    case NC_KEY_DOWN: nc_editor_step(&app->editor, -1); break;
    case NC_KEY_SQUARE: nc_editor_toggle_sign(&app->editor); break;
    case NC_KEY_TRIANGLE: nc_editor_clear(&app->editor); break;
    case NC_KEY_CIRCLE: app->screen = app->edit_return; break;
    case NC_KEY_CROSS:
        nc_editor_value(&app->editor, value);
        app->screen = app->edit_return;
        if (app->edit_target == EDIT_V1) {
            memcpy(app->v1, value, 8);
        } else if (app->edit_target == EDIT_V2) {
            memcpy(app->v2, value, 8);
        } else if (app->edit_target == EDIT_RESULT) {
            if (app->edit_index < app->page_count) {
                write_value(app, app->page[app->edit_index].address, app->scan.type, value);
            }
        } else if (app->edit_index < app->saved_count) {
            nc_saved *s = &app->saved[app->edit_index];
            if (write_value(app, s->address, s->type, value) == NC_OK && s->frozen) {
                memcpy(s->frozen_value, value, 8);
                sync_freeze(app);
            }
        }
        app->next_refresh = 0;
        break;
    default: break;
    }
}

void nc_app_key(nc_app *app, int key) {
    g_dirty = 1;
    if (app->job_running) {
        /* Only cancelling is possible while a job runs. */
        if (key == NC_KEY_CIRCLE && app->job_kind != JOB_START_DEBUGGER) nc_scan_cancel(&app->scan);
        return;
    }
    if (key == NC_KEY_COMBO) {
        if (app->visible) menu_close(app);
        else menu_open(app);
        return;
    }
    if (!app->visible) return;
    switch (app->screen) {
    case NC_SCR_OFFLINE: key_offline(app, key); break;
    case NC_SCR_MAIN: key_main(app, key); break;
    case NC_SCR_SCAN: key_scan(app, key); break;
    case NC_SCR_RESULTS: key_results(app, key); break;
    case NC_SCR_SAVED: key_saved(app, key); break;
    case NC_SCR_EDIT: key_edit(app, key); break;
    default: break;
    }
}

/* ---- time ---- */

void nc_app_tick(nc_app *app) {
    const uint64_t now = nc_platform_now_ms();
    if (app->job_running) {
        if (app->job_finished) {
            job_done(app);
            g_dirty = 1;
        } else if (now >= app->next_refresh) {
            app->next_refresh = now + 250; /* progress */
            g_dirty = 1;
        }
        return;
    }
    if (app->status_until && now >= app->status_until) {
        app->status[0] = '\0';
        app->status_until = 0;
        g_dirty = 1;
    }
    if (app->visible) {
        if (app->screen != NC_SCR_OFFLINE && now >= app->next_check) {
            app->next_check = now + 2000;
            if (!ensure_connected(app)) go_offline(app); /* pings: notices a dead payload */
        }
        if ((app->screen == NC_SCR_RESULTS || app->screen == NC_SCR_SAVED) &&
            now >= app->next_refresh) {
            app->next_refresh = now + LIVE_REFRESH_MS;
            refresh_live(app);
            g_dirty = 1;
        }
    } else if (frozen_count(app) > 0 && now >= app->next_check) {
        /* Stop writing into a game that is gone. */
        app->next_check = now + 3000;
        if (ensure_connected(app)) refresh_game(app);
    }
}

/* ---- drawing ---- */

static void row(nc_screen_v1 *screen, int index, int style, const char *c0, const char *c1,
                const char *c2) {
    if (index < 0 || index >= NC_ROWS) return;
    nc_row *r = &screen->rows[index];
    r->style = (uint8_t)style;
    snprintf(r->c0, sizeof(r->c0), "%s", c0 ? c0 : "");
    snprintf(r->c1, sizeof(r->c1), "%s", c1 ? c1 : "");
    snprintf(r->c2, sizeof(r->c2), "%s", c2 ? c2 : "");
}

static void render_busy(nc_app *app, nc_screen_v1 *screen) {
    char text[44], count[32];
    const unsigned seconds = (unsigned)((nc_platform_now_ms() - app->job_started) / 1000);
    snprintf(text, sizeof(text), "%u s", seconds);

    if (app->job_kind == JOB_START_DEBUGGER) {
        row(screen, 0, NC_STYLE_ACCENT,
            g_job.stage == 0 ? "Loading ps5debug-NG..." : "Waiting for ps5debug-NG to answer...", text, "");
        row(screen, 2, NC_STYLE_DIM, g_job.loader_path, "", "");
        snprintf(screen->footer, sizeof(screen->footer), "Please wait");
        return;
    }
    const uint64_t done = app->scan.prog_done, total = app->scan.prog_total;
    row(screen, 0, NC_STYLE_ACCENT,
        g_job.stage == 0 ? "Reading the memory map..."
        : g_job.stage == 1 ? "Checking for slow memory regions..." : "Scanning memory...",
        text, "");
    if (g_job.stage == 2 && total > 0 && done <= total) {
        snprintf(text, sizeof(text), "%u%%", (unsigned)(done * 100 / total));
        row(screen, 1, NC_STYLE_NORMAL, "Progress", text, "");
    }
    if (app->scan.prog_hits > 0) {
        nc_format_count(app->scan.prog_hits, count, sizeof(count));
        row(screen, 2, NC_STYLE_NORMAL, "Results so far", count, "");
    }
    row(screen, 4, NC_STYLE_DIM, "Big games can take a minute or two.", "", "");
    snprintf(screen->footer, sizeof(screen->footer), "Circle: cancel");
}

static void render_offline(nc_app *app, nc_screen_v1 *screen) {
    snprintf(screen->title, sizeof(screen->title), "Nitro Cheats");
    snprintf(screen->subtitle, sizeof(screen->subtitle), "ps5debug-NG is not running");
    row(screen, OFF_START, NC_STYLE_ACCENT, "Start ps5debug-NG", "", "");
    row(screen, OFF_RETRY, NC_STYLE_NORMAL, "Check again", "", "");
    row(screen, OFF_CLOSE, NC_STYLE_NORMAL, app->embedded ? "Back to the menu" : "Close menu", "", "");
    row(screen, 4, NC_STYLE_DIM, "Nitro Cheats needs the ps5debug-NG payload to read game memory.", "", "");
    if (g_loader_path[0]) {
        row(screen, 5, NC_STYLE_DIM, "Start loads this file:", "", "");
        row(screen, 6, NC_STYLE_NORMAL, g_loader_path, "", "");
    } else {
        row(screen, 5, NC_STYLE_WARN, "No ps5debug ELF found on the console.", "", "");
        row(screen, 6, NC_STYLE_NORMAL, "Copy ps5debug-NG.elf to /data/OnionHEN/nitro/", "", "");
    }
    screen->selected = (uint8_t)app->cursor[NC_SCR_OFFLINE];
    snprintf(screen->footer, sizeof(screen->footer), "Cross: select    Circle: close");
}

static void render_main(nc_app *app, nc_screen_v1 *screen) {
    char text[44], count[32];
    const int has_game = app->game.pid != 0;
    snprintf(screen->title, sizeof(screen->title), "Nitro Cheats");

    text[0] = '\0';
    if (app->scan.active) {
        nc_format_count(app->scan.count, count, sizeof(count));
        snprintf(text, sizeof(text), "%s results", count);
    }
    row(screen, MAIN_SCANNER, has_game ? NC_STYLE_NORMAL : NC_STYLE_DIM, "Memory scanner", text, "");
    snprintf(text, sizeof(text), "%d saved, %d frozen", app->saved_count, frozen_count(app));
    row(screen, MAIN_LIST, has_game ? NC_STYLE_NORMAL : NC_STYLE_DIM, "Address list", text, "");
    row(screen, MAIN_PAUSE, NC_STYLE_NORMAL, "Pause game while this menu is open",
        app->settings->pause ? "On" : "Off", "");
    row(screen, MAIN_CLOSE, NC_STYLE_NORMAL, app->embedded ? "Back to the menu" : "Close menu", "", "");

    row(screen, 5, NC_STYLE_DIM, "Payload", app->client.brand, "");
    snprintf(text, sizeof(text), "%d.%02d", app->client.firmware / 100, app->client.firmware % 100);
    row(screen, 6, NC_STYLE_DIM, "Firmware", app->client.firmware > 0 ? text : "?", "");
    if (app->client.turbo_probed) {
        row(screen, 7, NC_STYLE_DIM, "Scan engine",
            app->client.turbo_engines ? "Turbo (results stay in ps5debug-NG)" : "Classic", "");
    }
    screen->selected = (uint8_t)app->cursor[NC_SCR_MAIN];
    snprintf(screen->footer, sizeof(screen->footer), "Cross: select    Circle: close");
}

static void render_scan(nc_app *app, nc_screen_v1 *screen) {
    int items[8];
    char text[44], count[32];
    const int n = scan_items(app, items);
    if (app->cursor[NC_SCR_SCAN] >= n) app->cursor[NC_SCR_SCAN] = n - 1;
    snprintf(screen->title, sizeof(screen->title), "Nitro Cheats - Scanner");

    for (int i = 0; i < n; ++i) {
        switch (items[i]) {
        case IT_TYPE:
            snprintf(text, sizeof(text), "< %s >", nc_type_name(app->type));
            row(screen, i, app->scan.active ? NC_STYLE_DIM : NC_STYLE_NORMAL, "Value type", text, "");
            break;
        case IT_COMPARE:
            snprintf(text, sizeof(text), "< %s >", nc_cmp_name(app->compare));
            row(screen, i, NC_STYLE_NORMAL, "Scan type", text, "");
            break;
        case IT_V1:
            nc_value_format(app->type, app->v1, text, sizeof(text));
            row(screen, i, NC_STYLE_NORMAL, app->compare == NC_CMP_BETWEEN ? "From" : "Value", text, "");
            break;
        case IT_V2:
            nc_value_format(app->type, app->v2, text, sizeof(text));
            row(screen, i, NC_STYLE_NORMAL, "To", text, "");
            break;
        case IT_GO:
            row(screen, i, NC_STYLE_ACCENT, app->scan.active ? "Next scan" : "First scan", "", "");
            break;
        case IT_RESULTS:
            nc_format_count(app->scan.count, count, sizeof(count));
            row(screen, i, NC_STYLE_NORMAL, "Show results", count, "");
            break;
        case IT_NEW: row(screen, i, NC_STYLE_NORMAL, "New scan", "", ""); break;
        case IT_SKIP:
            row(screen, i, NC_STYLE_NORMAL, "Skip slow graphics memory",
                app->settings->skip_slow ? "< On >" : "< Off >", "");
            break;
        default: break;
        }
    }
    row(screen, n + 1, NC_STYLE_DIM,
        app->scan.active ? "Change the value in the game, then run Next scan."
                         : "Pick a type and a value, then run First scan.", "", "");
    if (app->scan.active && app->settings->pause) {
        row(screen, n + 2, NC_STYLE_DIM, "Close this menu to let the game run in between.", "", "");
    }
    screen->selected = (uint8_t)app->cursor[NC_SCR_SCAN];
    snprintf(screen->footer, sizeof(screen->footer),
             "Cross: select    Left/Right: change    Square: scan    Circle: back");
}

static void render_results(nc_app *app, nc_screen_v1 *screen) {
    char value[44], was[28], previous[20], total[32];
    nc_format_count(app->scan.count, total, sizeof(total));
    if (app->page_count > 0) {
        snprintf(screen->title, sizeof(screen->title), "Results %llu - %llu of %s  (%s)",
                 (unsigned long long)app->page_start + 1,
                 (unsigned long long)app->page_start + (unsigned)app->page_count, total,
                 nc_type_name(app->scan.type));
    } else {
        snprintf(screen->title, sizeof(screen->title), "Results (%s)", nc_type_name(app->scan.type));
    }
    for (int i = 0; i < app->page_count; ++i) {
        const nc_hit *hit = &app->page[i];
        nc_value_format(app->scan.type, app->page_live_ok ? app->page_live[i] : hit->value, value,
                        sizeof(value));
        was[0] = '\0';
        if (find_saved(app, hit->address, app->scan.type) >= 0) {
            snprintf(was, sizeof(was), "in list");
        } else if (hit->has_previous) {
            nc_value_format(app->scan.type, hit->previous, previous, sizeof(previous));
            snprintf(was, sizeof(was), "was %s", previous);
        }
        row(screen, i, NC_STYLE_NORMAL, g_page_address[i], value, was);
    }
    screen->selected = app->page_count > 0 ? (uint8_t)app->cursor[NC_SCR_RESULTS] : 0xFF;
    snprintf(screen->footer, sizeof(screen->footer),
             "Cross: add to list   Square: edit   Triangle: add page   L1/R1: page   Circle: back");
}

static void render_saved(nc_app *app, nc_screen_v1 *screen) {
    char value[44], kind[28];
    snprintf(screen->title, sizeof(screen->title), "Nitro Cheats - Address list");
    if (app->saved_count == 0) {
        row(screen, 0, NC_STYLE_DIM, "Nothing saved yet.", "", "");
        row(screen, 1, NC_STYLE_DIM, "Find a value with the scanner and press Cross on a result.", "", "");
        screen->selected = 0xFF;
        snprintf(screen->footer, sizeof(screen->footer), "Circle: back");
        return;
    }
    for (int r = 0; r < NC_ROWS && app->saved_top + r < app->saved_count; ++r) {
        const int index = app->saved_top + r;
        const nc_saved *s = &app->saved[index];
        if (s->frozen) nc_value_format(s->type, s->frozen_value, value, sizeof(value));
        else if (s->live_ok) nc_value_format(s->type, s->live, value, sizeof(value));
        else snprintf(value, sizeof(value), "...");
        snprintf(kind, sizeof(kind), "%s%s", nc_type_name(s->type), s->frozen ? "  FROZEN" : "");
        row(screen, r, s->frozen ? NC_STYLE_ACCENT : NC_STYLE_NORMAL, g_saved_address[index], value, kind);
    }
    if (!app->status[0]) {
        if (app->freeze.offline) {
            snprintf(screen->status, sizeof(screen->status), "Freezing paused: ps5debug-NG is not answering");
        } else if (app->freeze.rejected > 0) {
            snprintf(screen->status, sizeof(screen->status), "%d frozen value(s) rejected by the console",
                     (int)app->freeze.rejected);
        } else {
            snprintf(screen->status, sizeof(screen->status), "%d saved, %d frozen", app->saved_count,
                     frozen_count(app));
        }
    }
    screen->selected = (uint8_t)(app->cursor[NC_SCR_SAVED] - app->saved_top);
    snprintf(screen->footer, sizeof(screen->footer),
             "Cross: edit value    Square: freeze on/off    Triangle: remove    Circle: back");
}

static void render_edit(nc_app *app, nc_screen_v1 *screen) {
    char text[56], value[44];
    uint8_t bytes[8];
    snprintf(screen->title, sizeof(screen->title), "Nitro Cheats - Enter value");
    nc_editor_format(&app->editor, text, sizeof(text));
    row(screen, 0, NC_STYLE_ACCENT, text, "", "");
    row(screen, 2, NC_STYLE_DIM, "Type", nc_type_name(app->editor.type), "");
    nc_editor_value(&app->editor, bytes);
    nc_value_format(app->editor.type, bytes, value, sizeof(value));
    row(screen, 3, NC_STYLE_DIM, "Result", value, "");
    if (app->edit_target == EDIT_RESULT || app->edit_target == EDIT_SAVED) {
        row(screen, 5, NC_STYLE_DIM, "Cross writes this value into the game.", "", "");
    }
    screen->selected = 0;
    snprintf(screen->footer, sizeof(screen->footer),
             "Left/Right: digit   Up/Down: change   Square: +/-   Triangle: zero   Cross: OK   Circle: cancel");
}

void nc_app_render(nc_app *app, nc_screen_v1 *screen) {
    const uint32_t sequence = screen->sequence;
    memset(screen, 0, sizeof(*screen));
    screen->sequence = sequence;
    screen->combo = (uint8_t)app->settings->combo;
    screen->visible = (uint8_t)(app->visible && app->settings->renderer);
    screen->selected = 0xFF;
    if (!screen->visible) return;

    if (app->game.pid) {
        snprintf(screen->subtitle, sizeof(screen->subtitle), "%.40s  [%s]  v%s%s", app->game.name,
                 app->game.title_id, app->game.version, app->paused_pid ? "  -  paused" : "");
    } else {
        snprintf(screen->subtitle, sizeof(screen->subtitle), "No game is running");
    }

    switch (app->screen) {
    case NC_SCR_OFFLINE: render_offline(app, screen); break;
    case NC_SCR_MAIN: render_main(app, screen); break;
    case NC_SCR_SCAN: render_scan(app, screen); break;
    case NC_SCR_RESULTS: render_results(app, screen); break;
    case NC_SCR_SAVED: render_saved(app, screen); break;
    default: render_edit(app, screen); break;
    }
    if (app->job_running) {
        memset(screen->rows, 0, sizeof(screen->rows));
        screen->selected = 0xFF;
        screen->status[0] = '\0';
        render_busy(app, screen);
    }
    if (app->status[0]) {
        snprintf(screen->status, sizeof(screen->status), "%s", app->status);
        screen->status_style = (uint8_t)app->status_style;
    }
}

/* ---- lifetime ---- */

void nc_app_init(nc_app *app, nc_settings *settings, const char *dir) {
    memset(app, 0, sizeof(*app));
    app->settings = settings;
    snprintf(app->dir, sizeof(app->dir), "%s", dir);
    nc_client_init(&app->client);
    nc_scan_init(&app->scan, &app->client, dir);
    nc_freeze_init(&app->freeze);
    app->screen = NC_SCR_MAIN;
    app->type = NC_I32;
    app->compare = NC_CMP_EXACT;
    /* Candidate files of an earlier run mean nothing to a new session. */
    nc_scan_reset(&app->scan);
}

void nc_app_embed_open(nc_app *app) {
    if (!app->visible) menu_open(app);
    app->want_leave = 0;
    g_dirty = 1;
}

void nc_app_embed_close(nc_app *app) {
    if (app->visible && !app->job_running) menu_close(app);
    g_dirty = 1;
}

void nc_app_shutdown(nc_app *app) {
    g_quit = 1;
    if (app->job_running) {
        nc_scan_cancel(&app->scan);
        pthread_join(app->job_thread, NULL);
        app->job_running = 0;
    }
    resume_game(app);
    nc_freeze_shutdown(&app->freeze);
    nc_scan_reset(&app->scan);
    nc_close(&app->client);
    install_maps(app, NULL, 0);
    app->visible = 0;
}

void nc_app_settings_changed(nc_app *app) {
    sync_freeze(app); /* picks up a new freeze speed */
    if (!app->settings->pause) resume_game(app);
    if (!app->settings->renderer && app->visible && !app->job_running) menu_close(app);
    g_dirty = 1;
}

int nc_app_take_dirty(void) {
    const int dirty = g_dirty;
    g_dirty = 0;
    return dirty;
}

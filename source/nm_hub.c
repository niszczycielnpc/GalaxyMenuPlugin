#include <time.h>
#include "nm_hub.h"

#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#include "plugin_config.h"

#define STATUS_MS 4000
#define CONFIRM_MS 5000
#define SYS_REFRESH_MS 2000
#define CHECK_MS 2000
#define MUSIC_ROWS 9
#define MUSIC_FIRST_ROW 3

static const char *const k_tab_names[NM_TAB_COUNT] = {"Main", "Nitro Cheats", "ScreenFX", "Music",
                                                      "System", "Settings", "Credits"};
const char *nm_tab_name(int tab) { return tab >= 0 && tab < NM_TAB_COUNT ? k_tab_names[tab] : "?"; }

static void set_status(nm_hub *h, int style, const char *format, ...) {
    va_list args;
    va_start(args, format);
    vsnprintf(h->status, sizeof(h->status), format, args);
    va_end(args);
    h->status_style = style;
    h->status_until = nc_platform_now_ms() + STATUS_MS;
    h->dirty = 1;
}

static int wrap(int value, int count) { return count <= 0 ? 0 : (value % count + count) % count; }
static void move_cursor(int *cursor, int count, int delta) { *cursor = wrap(*cursor + delta, count); }

/* ---- freezing the game ---- */

static void freeze_game(nm_hub *h) {
    if (!h->settings->nc.pause || h->frozen_pid) return;
    const int pid = nm_sys_game_pid();
    if (pid > 1 && nc_platform_pause(pid, 1) == 0) h->frozen_pid = pid;
}

static void unfreeze_game(nm_hub *h) {
    if (!h->frozen_pid) return;
    (void)nc_platform_pause(h->frozen_pid, 0);
    h->frozen_pid = 0;
}

/* ---- opening, closing, tabs ---- */

static void enter_tab(nm_hub *h, int tab) {
    if (h->tab == NM_TAB_NITRO && tab != NM_TAB_NITRO) nc_app_embed_close(h->nitro);
    h->tab = wrap(tab, NM_TAB_COUNT);
    h->confirm = 0;
    h->status[0] = '\0';
    if (h->tab == NM_TAB_NITRO) nc_app_embed_open(h->nitro);
    else if (h->tab == NM_TAB_MUSIC) (void)nm_music_rescan(h->music);
    else if (h->tab == NM_TAB_SYSTEM || h->tab == NM_TAB_MAIN) {
        nm_sys_read(&h->sys);
        h->next_sys = nc_platform_now_ms() + SYS_REFRESH_MS;
    }
    if (h->settings->last_tab != h->tab) { h->settings->last_tab = h->tab; h->settings_dirty = 1; }
    h->dirty = 1;
}

static void open_menu(nm_hub *h) {
    h->visible = 1;
    h->next_check = nc_platform_now_ms() + CHECK_MS;
    freeze_game(h);
    nm_sys_read(&h->sys);
    h->next_sys = nc_platform_now_ms() + SYS_REFRESH_MS;
    const int tab = h->settings->last_tab;
    h->tab = -1; /* force enter_tab to run its entry work */
    enter_tab(h, tab >= 0 && tab < NM_TAB_COUNT ? tab : NM_TAB_MAIN);
}

static void close_menu(nm_hub *h) {
    if (h->tab == NM_TAB_NITRO) nc_app_embed_close(h->nitro);
    h->visible = 0;
    h->confirm = 0;
    unfreeze_game(h);
    h->dirty = 1;
}

/* ---- Main tab ---- */

enum { MAIN_FREEZE, MAIN_MAC, MAIN_QUIT, MAIN_REST, MAIN_RESTART, MAIN_SAFE, MAIN_SHUTDOWN,
       MAIN_CLOSE, MAIN_COUNT };

static int main_action(int row) {
    switch (row) {
    case MAIN_REST: return NM_POWER_REST;
    case MAIN_RESTART: return NM_POWER_RESTART;
    case MAIN_SAFE: return NM_POWER_SAFE_MODE;
    case MAIN_SHUTDOWN: return NM_POWER_SHUTDOWN;
    default: return -1;
    }
}

static void run_power(nm_hub *h, int action) {
    char err[96] = "";
    unfreeze_game(h); /* a stopped game must not be what the console tries to suspend */
    if (nm_sys_power(action, err, sizeof(err)) != 0) {
        set_status(h, NC_STYLE_WARN, "%s", err[0] ? err : "Request failed");
        freeze_game(h);
        return;
    }
    set_status(h, NC_STYLE_ACCENT, "%s...", nm_power_name(action));
}

static void key_main(nm_hub *h, int key) {
    int *cursor = &h->cursor[NM_TAB_MAIN];
    if (key == NC_KEY_UP) { move_cursor(cursor, MAIN_COUNT, -1); h->confirm = 0; return; }
    if (key == NC_KEY_DOWN) { move_cursor(cursor, MAIN_COUNT, 1); h->confirm = 0; return; }
    if (key == NC_KEY_CIRCLE) { if (h->confirm) h->confirm = 0; else close_menu(h); return; }
    if (key != NC_KEY_CROSS && key != NC_KEY_LEFT && key != NC_KEY_RIGHT) return;

    if (*cursor == MAIN_FREEZE) {
        h->settings->nc.pause = !h->settings->nc.pause;
        h->settings_dirty = 1;
        if (h->settings->nc.pause) freeze_game(h); else unfreeze_game(h);
        nc_app_settings_changed(h->nitro);
        return;
    }
    if (*cursor == MAIN_MAC) {
        h->settings->hide_mac = !h->settings->hide_mac;
        h->settings_dirty = 1;
        return;
    }
    if (key != NC_KEY_CROSS) return;
    if (*cursor == MAIN_CLOSE) { close_menu(h); return; }

    const int action = *cursor == MAIN_QUIT ? 100 : main_action(*cursor);
    if (action == NM_POWER_REST) { run_power(h, action); return; } /* harmless: no confirmation */
    if (*cursor == MAIN_QUIT && !nm_sys_game_pid()) {
        set_status(h, NC_STYLE_WARN, "No game is running");
        return;
    }
    if (h->confirm != action + 1 || nc_platform_now_ms() > h->confirm_until) {
        h->confirm = action + 1;
        h->confirm_until = nc_platform_now_ms() + CONFIRM_MS;
        set_status(h, NC_STYLE_WARN, "Press Cross again to confirm, Circle to cancel");
        return;
    }
    h->confirm = 0;
    if (action == 100) {
        char err[96] = "";
        unfreeze_game(h);
        if (nm_sys_quit_game(err, sizeof(err)) != 0) set_status(h, NC_STYLE_WARN, "%s", err);
        else { set_status(h, NC_STYLE_ACCENT, "Closing the game..."); }
        return;
    }
    run_power(h, action);
}

/* ---- ScreenFX tab ---- */

typedef struct fxrow {
    const char *label;
    size_t offset;
    const int *values;
    int count;
    const char *const *names; /* NULL: print "<value>%" */
} fxrow;

static const int k_off_on[] = {0, 1};
static const char *const k_off_on_names[] = {"Off", "On"};
static const int k_strength[] = {15, 30, 45, 60, 75, 90};
static const int k_pitch[] = {2, 3, 4, 6, 8};
static const char *const k_pitch_names[] = {"Fine (2 px)", "Medium (3 px)", "Classic (4 px)",
                                            "Chunky (6 px)", "Huge (8 px)"};
static const int k_tint[] = {FX_TINT_NONE, FX_TINT_WARM, FX_TINT_NIGHT, FX_TINT_GREEN, FX_TINT_AMBER};
static const char *const k_tint_names[] = {"Off", "Warm", "Night (blue light cut)", "Green phosphor", "Amber"};
static const int k_bars[] = {FX_BARS_OFF, FX_BARS_21_9, FX_BARS_4_3};
static const char *const k_bars_names[] = {"Off", "Cinema 21:9", "Retro 4:3"};
static const int k_dim[] = {0, 10, 20, 35, 50, 65, 80};
static const char *const k_dim_names[] = {"Off", "10%", "20%", "35%", "50%", "65%", "80%"};

#define N(a) (int)(sizeof(a) / sizeof(a[0]))
#define FXO(f) offsetof(fx_settings, f)
enum { FX_ROW_ENABLED, FX_ROW_PRESET, FX_ROW_SCAN, FX_ROW_SCAN_STR, FX_ROW_SCAN_SIZE, FX_ROW_VIG,
       FX_ROW_VIG_STR, FX_ROW_TINT, FX_ROW_TINT_STR, FX_ROW_BARS, FX_ROW_DIM, FX_ROW_COUNT };

static const fxrow k_fxrows[FX_ROW_COUNT] = {
    {"Screen effects", FXO(enabled), k_off_on, 2, k_off_on_names},
    {"Preset", FXO(preset), NULL, 0, NULL}, /* special */
    {"Scanlines", FXO(scanlines), k_off_on, 2, k_off_on_names},
    {"Scanline strength", FXO(scan_strength), k_strength, N(k_strength), NULL},
    {"Scanline size", FXO(scan_pitch), k_pitch, N(k_pitch), k_pitch_names},
    {"Vignette", FXO(vignette), k_off_on, 2, k_off_on_names},
    {"Vignette strength", FXO(vig_strength), k_strength, N(k_strength), NULL},
    {"Colour tint", FXO(tint), k_tint, N(k_tint), k_tint_names},
    {"Tint strength", FXO(tint_strength), k_strength, N(k_strength), NULL},
    {"Black bars", FXO(bars), k_bars, N(k_bars), k_bars_names},
    {"Dim picture", FXO(dim), k_dim, N(k_dim), k_dim_names},
};

static int *fx_field(fx_settings *s, const fxrow *r) { return (int *)((char *)s + r->offset); }

static int nearest_index(const fxrow *r, int value) {
    int best = 0;
    for (int i = 1; i < r->count; ++i) {
        const int a = r->values[i] > value ? r->values[i] - value : value - r->values[i];
        const int b = r->values[best] > value ? r->values[best] - value : value - r->values[best];
        if (a < b) best = i;
    }
    return best;
}

static void key_fx(nm_hub *h, int key) {
    int *cursor = &h->cursor[NM_TAB_FX];
    if (key == NC_KEY_UP) { move_cursor(cursor, FX_ROW_COUNT, -1); return; }
    if (key == NC_KEY_DOWN) { move_cursor(cursor, FX_ROW_COUNT, 1); return; }
    if (key == NC_KEY_CIRCLE) { close_menu(h); return; }
    int step = 0;
    if (key == NC_KEY_RIGHT || key == NC_KEY_CROSS) step = 1;
    else if (key == NC_KEY_LEFT) step = -1;
    if (!step) return;

    fx_settings *fx = h->fx;
    const fxrow *r = &k_fxrows[*cursor];
    if (*cursor == FX_ROW_PRESET) {
        int next = fx->preset;
        do {
            next = wrap(next + step, FX_PRESET_COUNT);
        } while (next == FX_PRESET_CUSTOM && !fx->has_custom);
        fx_settings_apply_preset(fx, next);
        fx->enabled = 1;
    } else {
        int *field = fx_field(fx, r);
        *field = r->values[wrap(nearest_index(r, *field) + step, r->count)];
        if (*cursor != FX_ROW_ENABLED) {
            fx->preset = FX_PRESET_CUSTOM; /* a hand edit leaves the preset */
            fx_settings_remember_custom(fx);
        }
    }
    fx_settings_clamp(fx);
    h->fx_dirty = 1;
}

/* ---- Music tab ---- */

static void music_follow_cursor(nm_hub *h) {
    int *cursor = &h->cursor[NM_TAB_MUSIC];
    if (h->music->count <= 0) { *cursor = 0; h->music_top = 0; return; }
    *cursor = wrap(*cursor, h->music->count);
    if (*cursor < h->music_top) h->music_top = *cursor;
    if (*cursor >= h->music_top + MUSIC_ROWS) h->music_top = *cursor - MUSIC_ROWS + 1;
}

static void key_music(nm_hub *h, int key) {
    int *cursor = &h->cursor[NM_TAB_MUSIC];
    nm_music *m = h->music;
    switch (key) {
    case NC_KEY_UP: --*cursor; music_follow_cursor(h); break;
    case NC_KEY_DOWN: ++*cursor; music_follow_cursor(h); break;
    case NC_KEY_CROSS: nm_music_play(m, *cursor); break;
    case NC_KEY_SQUARE: nm_music_toggle_pause(m); break;
    case NC_KEY_TRIANGLE: nm_music_stop(m); break;
    case NC_KEY_L1: nm_music_skip(m, -1); break;
    case NC_KEY_R1: nm_music_skip(m, 1); break;
    case NC_KEY_LEFT: case NC_KEY_RIGHT: {
        const int step = key == NC_KEY_RIGHT ? 5 : -5;
        nm_music_set_volume(m, m->volume + step);
        h->settings->volume = m->volume;
        h->settings_dirty = 1;
        break;
    }
    case NC_KEY_OPTIONS:
        h->settings->repeat = wrap(h->settings->repeat + 1, NM_REPEAT_COUNT);
        m->repeat = h->settings->repeat;
        h->settings_dirty = 1;
        break;
    case NC_KEY_CIRCLE: close_menu(h); break;
    default: break;
    }
}

/* ---- Settings tab ---- */

enum { SET_THEME, SET_SCALE, SET_OPACITY, SET_COMBO, SET_HOME, SET_FREEZE, SET_FREEZE_MS, SET_SKIP_SLOW,
       SET_RESCAN, SET_RESET, SET_COUNT };
static const int k_freeze_ms[] = {30, 50, 100, 250, 500};
static const char *const k_combo_names[NC_COMBO_COUNT] = {
    "Off", "L1 + R1 + Touchpad", "L2 + R2 + Options", "L3 + R3 + Touchpad", "L3 + R3"};

static const char *const k_home_names[NM_HOME_COUNT] = {"Toolbox page", "Window (experimental)", "Off"};

static void key_settings(nm_hub *h, int key) {
    int *cursor = &h->cursor[NM_TAB_SETTINGS];
    nm_settings *s = h->settings;
    if (key == NC_KEY_UP) { move_cursor(cursor, SET_COUNT, -1); h->confirm = 0; return; }
    if (key == NC_KEY_DOWN) { move_cursor(cursor, SET_COUNT, 1); h->confirm = 0; return; }
    if (key == NC_KEY_CIRCLE) { if (h->confirm) h->confirm = 0; else close_menu(h); return; }
    int step = 0;
    if (key == NC_KEY_RIGHT || key == NC_KEY_CROSS) step = 1;
    else if (key == NC_KEY_LEFT) step = -1;
    if (!step) return;

    switch (*cursor) {
    case SET_THEME: s->theme = wrap(s->theme + step, NM_THEME_COUNT); break;
    case SET_SCALE: s->scale += step * 10; break;
    case SET_OPACITY: s->opacity += step * 5; break;
    case SET_COMBO: {
        /* Changing the combo while it is held open is fine: the renderer follows screen.bin. */
        s->nc.combo = wrap(s->nc.combo + step, NC_COMBO_COUNT);
        if (s->nc.combo == NC_COMBO_OFF) s->nc.combo = step > 0 ? NC_COMBO_L1_R1_TOUCHPAD : NC_COMBO_L3_R3;
        break;
    }
    case SET_HOME: s->home_mode = wrap(s->home_mode + step, NM_HOME_COUNT); break;
    case SET_FREEZE:
        s->nc.pause = !s->nc.pause;
        if (s->nc.pause) freeze_game(h); else unfreeze_game(h);
        break;
    case SET_FREEZE_MS: {
        int index = 0;
        for (int i = 0; i < N(k_freeze_ms); ++i) if (k_freeze_ms[i] == s->nc.freeze_ms) index = i;
        s->nc.freeze_ms = k_freeze_ms[wrap(index + step, N(k_freeze_ms))];
        break;
    }
    case SET_SKIP_SLOW: s->nc.skip_slow = !s->nc.skip_slow; break;
    case SET_RESCAN:
        if (key != NC_KEY_CROSS) return;
        set_status(h, NC_STYLE_ACCENT, "%d MP3 file(s) in %s", nm_music_rescan(h->music), NM_MUSIC_DIR);
        return;
    case SET_RESET:
        if (key != NC_KEY_CROSS) return;
        if (!h->confirm || nc_platform_now_ms() > h->confirm_until) {
            h->confirm = 1;
            h->confirm_until = nc_platform_now_ms() + CONFIRM_MS;
            set_status(h, NC_STYLE_WARN, "Press Cross again to reset all settings");
            return;
        }
        h->confirm = 0;
        {
            const int tab = s->last_tab;
            nm_settings_defaults(s);
            s->last_tab = tab;
        }
        set_status(h, NC_STYLE_ACCENT, "Settings reset");
        break;
    default: break;
    }
    nm_settings_clamp(s);
    h->settings_dirty = 1;
    nm_music_set_volume(h->music, s->volume);
    nc_app_settings_changed(h->nitro);
}

/* ---- keys and time ---- */

void nm_hub_key(nm_hub *h, int key) {
    h->dirty = 1;
    if (key == NC_KEY_COMBO) {
        if (h->visible && h->nitro->job_running) return; /* finish or cancel the scan first */
        if (h->visible) close_menu(h); else open_menu(h);
        return;
    }
    if (!h->visible) return;

    const int busy = h->tab == NM_TAB_NITRO && h->nitro->job_running;
    if (!busy && (key == NC_KEY_L2 || key == NC_KEY_R2)) {
        enter_tab(h, h->tab + (key == NC_KEY_R2 ? 1 : -1));
        return;
    }
    if (key != NC_KEY_CROSS && key != NC_KEY_CIRCLE) { /* anything else cancels a pending confirmation */
        if (h->confirm) h->confirm = 0;
    }

    switch (h->tab) {
    case NM_TAB_MAIN: key_main(h, key); break;
    case NM_TAB_NITRO:
        nc_app_key(h->nitro, key);
        if (h->nitro->want_leave) { h->nitro->want_leave = 0; enter_tab(h, NM_TAB_MAIN); }
        break;
    case NM_TAB_FX: key_fx(h, key); break;
    case NM_TAB_MUSIC: key_music(h, key); break;
    case NM_TAB_SYSTEM: if (key == NC_KEY_CIRCLE) close_menu(h); break;
    case NM_TAB_SETTINGS: key_settings(h, key); break;
    case NM_TAB_CREDITS: if (key == NC_KEY_CIRCLE || key == NC_KEY_CROSS) close_menu(h); break;
    default: break;
    }
}

void nm_hub_tick(nm_hub *h) {
    const uint64_t now = nc_platform_now_ms();
    nc_app_tick(h->nitro);
    if (h->visible && h->tab == NM_TAB_NITRO && h->nitro->want_leave) {
        h->nitro->want_leave = 0;
        enter_tab(h, NM_TAB_MAIN);
    }
    if (h->status_until && now >= h->status_until) {
        h->status[0] = '\0';
        h->status_until = 0;
        h->dirty = 1;
    }
    if (h->confirm && now > h->confirm_until) { h->confirm = 0; h->dirty = 1; }
    if (nm_music_take_dirty(h->music) && h->visible && h->tab == NM_TAB_MUSIC) h->dirty = 1;
    if (!h->visible) return;

    if (now >= h->next_check) {
        /* The game may have been closed or replaced while the menu is open. */
        h->next_check = now + CHECK_MS;
        const int pid = nm_sys_game_pid();
        if (h->frozen_pid && pid != h->frozen_pid) unfreeze_game(h);
        if (!h->frozen_pid) freeze_game(h);
    }
    if ((h->tab == NM_TAB_SYSTEM || h->tab == NM_TAB_MAIN) && now >= h->next_sys) {
        h->next_sys = now + SYS_REFRESH_MS;
        nm_sys_read(&h->sys);
        h->dirty = 1;
    }
}

void nm_hub_settings_changed(nm_hub *h) {
    nm_settings_clamp(h->settings);
    nm_music_set_volume(h->music, h->settings->volume);
    h->music->repeat = h->settings->repeat;
    if (!h->settings->nc.pause) unfreeze_game(h);
    else if (h->visible) freeze_game(h);
    nc_app_settings_changed(h->nitro);
    if (!h->settings->nc.renderer && h->visible && !h->nitro->job_running) close_menu(h);
    h->dirty = 1;
}

int nm_hub_take_dirty(nm_hub *h) {
    const int nitro = nc_app_take_dirty();
    const int dirty = h->dirty || (nitro && h->tab == NM_TAB_NITRO);
    h->dirty = 0;
    return dirty;
}

void nm_hub_init(nm_hub *h, nm_settings *settings, nc_app *nitro, fx_settings *fx, nm_music *music) {
    memset(h, 0, sizeof(*h));
    h->settings = settings;
    h->nitro = nitro;
    h->fx = fx;
    h->music = music;
    h->tab = NM_TAB_MAIN;
    h->dirty = 1;
    nitro->embedded = 1;
    nm_sys_read(&h->sys);
}

void nm_hub_shutdown(nm_hub *h) {
    if (h->visible) close_menu(h);
    unfreeze_game(h);
}

/* ---- drawing ---- */

static void row(nm_screen_v1 *screen, int index, int style, const char *c0, const char *c1, const char *c2) {
    if (index < 0 || index >= NC_ROWS) return;
    nc_row *r = &screen->rows[index];
    r->style = (uint8_t)style;
    snprintf(r->c0, sizeof(r->c0), "%s", c0 ? c0 : "");
    snprintf(r->c1, sizeof(r->c1), "%s", c1 ? c1 : "");
    snprintf(r->c2, sizeof(r->c2), "%s", c2 ? c2 : "");
}

static const char *on_off(int v) { return v ? "On" : "Off"; }

static void format_time(uint32_t ms, char *out, size_t n) {
    const uint32_t s = ms / 1000;
    snprintf(out, n, "%u:%02u", (unsigned)(s / 60), (unsigned)(s % 60));
}

static void render_main(nm_hub *h, nm_screen_v1 *screen) {
    char text[64], mac[32];
    snprintf(screen->title, sizeof(screen->title), "Main");
    row(screen, MAIN_FREEZE, NC_STYLE_NORMAL, "Freeze the game while this menu is open", on_off(h->settings->nc.pause), "");
    row(screen, MAIN_MAC, NC_STYLE_NORMAL, "Hide MAC address", on_off(h->settings->hide_mac), "");
    row(screen, MAIN_QUIT, h->sys.game_pid ? NC_STYLE_NORMAL : NC_STYLE_DIM, "Close the running game", "", "");
    row(screen, MAIN_REST, NC_STYLE_NORMAL, "Rest mode", "", "");
    row(screen, MAIN_RESTART, NC_STYLE_NORMAL, "Restart console", "", "");
    row(screen, MAIN_SAFE, NC_STYLE_NORMAL, "Restart into Safe Mode", "experimental", "");
    row(screen, MAIN_SHUTDOWN, NC_STYLE_NORMAL, "Shut down console", "experimental", "");
    row(screen, MAIN_CLOSE, NC_STYLE_NORMAL, "Close menu", "", "");

    if (h->sys.game_pid) snprintf(text, sizeof(text), "%s", h->sys.title_id[0] ? h->sys.title_id : "running");
    else snprintf(text, sizeof(text), "home screen");
    row(screen, 9, NC_STYLE_DIM, "Now", text, "");
    nm_mask_mac(h->sys.mac, mac, sizeof(mac));
    row(screen, 10, NC_STYLE_DIM, "MAC address",
        h->settings->hide_mac ? mac : (h->sys.mac[0] ? h->sys.mac : "unknown"), "");
    screen->selected = (uint8_t)h->cursor[NM_TAB_MAIN];
    snprintf(screen->footer, sizeof(screen->footer), "Cross: select    L2/R2: tab    Circle: close");
}

static void fx_value_text(const fxrow *r, int value, char *out, size_t n) {
    const int index = nearest_index(r, value);
    if (r->names) snprintf(out, n, "%s", r->names[index]);
    else snprintf(out, n, "%d%%", r->values[index]);
}

static void render_fx(nm_hub *h, nm_screen_v1 *screen) {
    char text[48];
    snprintf(screen->title, sizeof(screen->title), "ScreenFX");
    for (int i = 0; i < FX_ROW_COUNT; ++i) {
        const fxrow *r = &k_fxrows[i];
        if (i == FX_ROW_PRESET) snprintf(text, sizeof(text), "%s", fx_preset_name(h->fx->preset));
        else fx_value_text(r, *fx_field(h->fx, r), text, sizeof(text));
        const int dim = i != FX_ROW_ENABLED && !h->fx->enabled;
        row(screen, i, dim ? NC_STYLE_DIM : NC_STYLE_NORMAL, r->label, text, "");
    }
    screen->selected = (uint8_t)h->cursor[NM_TAB_FX];
    snprintf(screen->footer, sizeof(screen->footer),
             "Left/Right: change    Up/Down: move    L2/R2: tab    Circle: close");
}

static void render_music(nm_hub *h, nm_screen_v1 *screen) {
    nm_music *m = h->music;
    char name[96], t1[16], t2[16], time[48], vol[24], bar[64];
    static const char *const repeat_names[] = {"Repeat off", "Repeat all", "Repeat one", "Shuffle"};
    snprintf(screen->title, sizeof(screen->title), "Music");

    const int current = m->current;
    const int has_current = current >= 0 && current < m->count;
    const int state = m->state;
    snprintf(name, sizeof(name), "%s%s", state == NM_MUSIC_PLAYING ? "Playing:  " : state == NM_MUSIC_PAUSED ? "Paused:  " : "Stopped",
             has_current && state != NM_MUSIC_STOPPED ? m->tracks[current].name : "");
    format_time(m->pos_ms, t1, sizeof(t1));
    format_time(m->len_ms, t2, sizeof(t2));
    snprintf(time, sizeof(time), "%s / %s", t1, t2);
    snprintf(vol, sizeof(vol), "Vol %d%%", m->volume);
    row(screen, 0, state == NM_MUSIC_STOPPED ? NC_STYLE_DIM : NC_STYLE_ACCENT, name, time, vol);

    const int width = 40;
    int filled = m->len_ms ? (int)((uint64_t)m->pos_ms * width / m->len_ms) : 0;
    if (filled > width) filled = width;
    for (int i = 0; i < width; ++i) bar[i] = i < filled ? '#' : '-';
    bar[width] = '\0';
    char bar_text[80];
    snprintf(bar_text, sizeof(bar_text), "[%s]", bar);
    row(screen, 1, NC_STYLE_DIM, bar_text, "", repeat_names[m->repeat >= 0 && m->repeat < NM_REPEAT_COUNT ? m->repeat : 0]);

    char folder[96];
    snprintf(folder, sizeof(folder), "%d track(s) in %s", m->count, NM_MUSIC_DIR);
    row(screen, 2, NC_STYLE_DIM, folder, "", "");
    screen->selected = 0xFF;

    if (m->count == 0) {
        row(screen, MUSIC_FIRST_ROW, NC_STYLE_NORMAL, "No MP3 files found.", "", "");
        row(screen, MUSIC_FIRST_ROW + 1, NC_STYLE_DIM, "Copy .mp3 files to " NM_MUSIC_DIR " over FTP,", "", "");
        row(screen, MUSIC_FIRST_ROW + 2, NC_STYLE_DIM, "then switch to this tab again.", "", "");
    } else {
        music_follow_cursor(h);
        for (int i = 0; i < MUSIC_ROWS; ++i) {
            const int index = h->music_top + i;
            if (index >= m->count) break;
            const int playing = index == current && state != NM_MUSIC_STOPPED;
            row(screen, MUSIC_FIRST_ROW + i, playing ? NC_STYLE_ACCENT : NC_STYLE_NORMAL, m->tracks[index].name, "",
                playing ? (state == NM_MUSIC_PAUSED ? "paused" : "playing") : "");
        }
        screen->selected = (uint8_t)(MUSIC_FIRST_ROW + h->cursor[NM_TAB_MUSIC] - h->music_top);
    }
    if (m->error[0]) {
        snprintf(screen->status, sizeof(screen->status), "%s", m->error);
        screen->status_style = NC_STYLE_WARN;
    }
    snprintf(screen->footer, sizeof(screen->footer),
             "Cross: play  Square: pause  Triangle: stop  L1/R1: track  Left/Right: volume  Options: repeat");
}

static void render_system(nm_hub *h, nm_screen_v1 *screen) {
    char text[64], mac[32];
    const nm_sysinfo *s = &h->sys;
    snprintf(screen->title, sizeof(screen->title), "System");
    const char *firmware = s->firmware[0] ? s->firmware : "unknown";
    char payload_fw[32] = "";
    if (!s->firmware[0] && h->nitro->client.firmware > 0) {
        snprintf(payload_fw, sizeof(payload_fw), "%d.%02d", h->nitro->client.firmware / 100, h->nitro->client.firmware % 100);
        firmware = payload_fw;
    }
    row(screen, 0, NC_STYLE_NORMAL, "Firmware", firmware, "");
    if (s->game_pid) snprintf(text, sizeof(text), "%s (pid %d)", s->title_id[0] ? s->title_id : "game", s->game_pid);
    else snprintf(text, sizeof(text), "none (home screen)");
    row(screen, 1, NC_STYLE_NORMAL, "Running game", text, "");
    if (s->cpu_temp >= 0) snprintf(text, sizeof(text), "%d C", s->cpu_temp); else snprintf(text, sizeof(text), "unknown");
    row(screen, 2, NC_STYLE_NORMAL, "CPU temperature", text, "");
    if (s->soc_temp >= 0) snprintf(text, sizeof(text), "%d C", s->soc_temp); else snprintf(text, sizeof(text), "unknown");
    row(screen, 3, NC_STYLE_NORMAL, "SoC temperature", text, "");
    row(screen, 4, NC_STYLE_NORMAL, "IP address", s->ip[0] ? s->ip : "not connected", "");
    nm_mask_mac(s->mac, mac, sizeof(mac));
    row(screen, 5, NC_STYLE_NORMAL, "MAC address", h->settings->hide_mac ? mac : (s->mac[0] ? s->mac : "unknown"), "");
    if (s->data_free_mb >= 0) snprintf(text, sizeof(text), "%d.%d GB free", s->data_free_mb >> 10, (s->data_free_mb & 1023) * 10 >> 10);
    else snprintf(text, sizeof(text), "unknown");
    row(screen, 6, NC_STYLE_NORMAL, "Storage (/data)", text, "");
    row(screen, 7, NC_STYLE_NORMAL, "ps5debug-NG", nc_is_open(&h->nitro->client) ? "running" : "not running", "");
    {
        struct timespec ts;
        long up = clock_gettime(CLOCK_MONOTONIC, &ts) == 0 ? (long)ts.tv_sec : -1;
        if (up >= 0) snprintf(text, sizeof(text), "%ldh %02ldm", up / 3600, up / 60 % 60);
        else snprintf(text, sizeof(text), "unknown");
        row(screen, 8, NC_STYLE_NORMAL, "Uptime", text, "");
    }
    row(screen, 9, NC_STYLE_NORMAL, "Menu build", PLUGIN_VERSION " (" NM_BUILD_TAG ")", "");
    row(screen, 11, NC_STYLE_DIM, "Values refresh every two seconds", "", "");
    screen->selected = 0xFF;
    snprintf(screen->footer, sizeof(screen->footer), "L2/R2: tab    Circle: close");
}

static void render_settings(nm_hub *h, nm_screen_v1 *screen) {
    char text[48];
    const nm_settings *s = h->settings;
    snprintf(screen->title, sizeof(screen->title), "Settings");
    row(screen, SET_THEME, NC_STYLE_NORMAL, "Menu colour", nm_themes[s->theme].name, "");
    snprintf(text, sizeof(text), "%d%%", s->scale);
    row(screen, SET_SCALE, NC_STYLE_NORMAL, "Window size", text, "");
    snprintf(text, sizeof(text), "%d%%", s->opacity);
    row(screen, SET_OPACITY, NC_STYLE_NORMAL, "Window opacity", text, "");
    row(screen, SET_COMBO, NC_STYLE_NORMAL, "Button combo", k_combo_names[s->nc.combo], "");
    row(screen, SET_HOME, NC_STYLE_NORMAL, "Combo on the home screen opens", k_home_names[s->home_mode], "");
    row(screen, SET_FREEZE, NC_STYLE_NORMAL, "Freeze the game while this menu is open", on_off(s->nc.pause), "");
    snprintf(text, sizeof(text), "%d ms", s->nc.freeze_ms);
    row(screen, SET_FREEZE_MS, NC_STYLE_NORMAL, "Nitro Cheats: freeze speed", text, "");
    row(screen, SET_SKIP_SLOW, NC_STYLE_NORMAL, "Nitro Cheats: skip slow graphics memory", on_off(s->nc.skip_slow), "");
    row(screen, SET_RESCAN, NC_STYLE_NORMAL, "Look for new MP3 files", "", "");
    row(screen, SET_RESET, NC_STYLE_NORMAL, "Reset all settings", "", "");
    row(screen, 11, NC_STYLE_DIM, "Changes are saved straight away.", "", "");
    screen->selected = (uint8_t)h->cursor[NM_TAB_SETTINGS];
    snprintf(screen->footer, sizeof(screen->footer), "Left/Right: change    Up/Down: move    L2/R2: tab    Circle: close");
}

static void render_credits(nm_hub *h, nm_screen_v1 *screen) {
    (void)h;
    snprintf(screen->title, sizeof(screen->title), "Credits");
    row(screen, 0, NC_STYLE_ACCENT, PLUGIN_NAME " " PLUGIN_VERSION, "", "");
    row(screen, 1, NC_STYLE_DIM, "All-in-one menu for PS5 consoles running OnionHEN", "", "");
    row(screen, 3, NC_STYLE_NORMAL, "Holendersky", "assisting Claude", "");
    row(screen, 4, NC_STYLE_NORMAL, "Claude (Anthropic)", "AI developer", "");
    row(screen, 6, NC_STYLE_NORMAL, "OnionHEN and its plugin SDK", "plugin host, loader", "");
    row(screen, 7, NC_STYLE_NORMAL, "Pharaoh2k", "ps5debug-NG", "");
    row(screen, 8, NC_STYLE_NORMAL, "John Tornblom and contributors", "PS5 Payload SDK", "");
    row(screen, 9, NC_STYLE_NORMAL, "lieff", "minimp3 (CC0)", "");
    row(screen, 11, NC_STYLE_DIM, "Use at your own risk. Not affiliated with Sony.", "", "");
    screen->selected = 0xFF;
    snprintf(screen->footer, sizeof(screen->footer), "L2/R2: tab    Circle: close");
}

void nm_hub_render(nm_hub *h, nm_screen_v1 *screen) {
    const uint32_t sequence = screen->sequence;
    memset(screen, 0, sizeof(*screen));
    screen->sequence = sequence;
    screen->combo = (uint8_t)h->settings->nc.combo;
    screen->home_mode = (uint8_t)h->settings->home_mode;
    screen->visible = (uint8_t)(h->visible && h->settings->nc.renderer);
    screen->selected = 0xFF;
    if (!screen->visible) return;

    screen->tab_count = NM_TAB_COUNT;
    screen->tab_selected = (uint8_t)h->tab;
    screen->scale_pct = (uint8_t)h->settings->scale;
    screen->opacity_pct = (uint8_t)h->settings->opacity;
    memcpy(screen->theme, nm_themes[h->settings->theme].rgb, 3);
    for (int i = 0; i < NM_TAB_COUNT; ++i) snprintf(screen->tabs[i], NM_TAB_NAME, "%s", k_tab_names[i]);

    if (h->sys.game_pid) {
        snprintf(screen->subtitle, sizeof(screen->subtitle), "%s%s", h->sys.title_id[0] ? h->sys.title_id : "Game running",
                 h->frozen_pid ? "  -  game frozen" : "");
    } else {
        snprintf(screen->subtitle, sizeof(screen->subtitle), "Home screen");
    }

    switch (h->tab) {
    case NM_TAB_MAIN: render_main(h, screen); break;
    case NM_TAB_NITRO: {
        static nc_screen_v1 inner;
        memset(&inner, 0, sizeof(inner));
        inner.sequence = 0;
        nc_app_render(h->nitro, &inner);
        snprintf(screen->title, sizeof(screen->title), "%s", inner.title);
        if (inner.subtitle[0] && h->nitro->game.pid) {
            snprintf(screen->subtitle, sizeof(screen->subtitle), "%.100s%s", inner.subtitle, h->frozen_pid ? "  -  game frozen" : "");
        }
        memcpy(screen->rows, inner.rows, sizeof(screen->rows));
        screen->selected = inner.selected;
        snprintf(screen->footer, sizeof(screen->footer), "%s", inner.footer);
        snprintf(screen->status, sizeof(screen->status), "%s", inner.status);
        screen->status_style = inner.status_style;
        break;
    }
    case NM_TAB_FX: render_fx(h, screen); break;
    case NM_TAB_MUSIC: render_music(h, screen); break;
    case NM_TAB_SYSTEM: render_system(h, screen); break;
    case NM_TAB_SETTINGS: render_settings(h, screen); break;
    default: render_credits(h, screen); break;
    }
    /* the full name is shown only on the Main tab; other tabs keep their own title */
    if (h->tab == NM_TAB_MAIN) snprintf(screen->title, sizeof(screen->title), "%s", PLUGIN_NAME);
    if (h->status[0]) {
        snprintf(screen->status, sizeof(screen->status), "%s", h->status);
        screen->status_style = (uint8_t)h->status_style;
    }
}

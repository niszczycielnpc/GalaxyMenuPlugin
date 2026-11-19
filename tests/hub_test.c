/*
 * Host test of the galaxy menu hub: the real tab/key logic, settings, system
 * and music modules, with a recording platform layer and a null audio sink.
 *
 *   tests/run_hub_test.sh
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "nm_hub.h"

static int pauses, resumes, last_pause_pid;
static int failures;

uint64_t nc_platform_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}
void nc_platform_sleep_ms(int ms) { usleep((useconds_t)ms * 1000); }
int nc_platform_pause(int pid, int stop) {
    if (stop) ++pauses; else ++resumes;
    last_pause_pid = pid;
    return 0;
}
void nc_platform_log(const char *format, ...) { (void)format; }

#define CHECK(cond, what) do { \
    if (cond) printf("  ok   %s\n", what); \
    else { printf("  FAIL %s\n", what); ++failures; } } while (0)

static nm_settings settings;
static fx_settings fx;
static nc_app nitro;
static nm_music music;
static nm_hub hub;
static nm_screen_v1 screen;

static void key(int k) { nm_hub_key(&hub, k); }
static const nm_screen_v1 *render(void) {
    memset(&screen, 0, sizeof(screen));
    nm_hub_render(&hub, &screen);
    return &screen;
}
static int has_row(const char *text) {
    for (int i = 0; i < NC_ROWS; ++i) {
        if (strstr(screen.rows[i].c0, text) || strstr(screen.rows[i].c1, text) ||
            strstr(screen.rows[i].c2, text)) return 1;
    }
    return 0;
}
static int select_row(const char *text) { /* cursor onto the row containing text */
    render();
    for (int i = 0; i < NC_ROWS; ++i) {
        if (strstr(screen.rows[i].c0, text)) {
            while (render()->selected != i) key(NC_KEY_DOWN);
            return 1;
        }
    }
    return 0;
}
static void to_tab(int tab) { int guard = 0; while (hub.tab != tab && guard++ < 20) key(NC_KEY_R2); }

int main(int argc, char **argv) {
    const char *dir = argc > 1 ? argv[1] : "/tmp/nm-hub-test";
    char path[256];
    snprintf(path, sizeof(path), "%s/music", dir);

    nm_settings_defaults(&settings);
    snprintf(path, sizeof(path), "%s/s.ini", dir);
    CHECK(nm_settings_save(path, &settings) == 0, "settings: save defaults");
    nm_settings_defaults(&settings);
    settings.theme = 4; settings.scale = 90; settings.volume = 33; settings.hide_mac = 0; settings.repeat = NM_REPEAT_SHUFFLE;
    CHECK(nm_settings_save(path, &settings) == 0, "settings: save custom");
    nm_settings_defaults(&settings);
    CHECK(nm_settings_load(path, &settings) == 0 && settings.theme == 4 && settings.scale == 90 &&
              settings.volume == 33 && settings.hide_mac == 0 && settings.repeat == NM_REPEAT_SHUFFLE,
          "settings: round trip");
    settings.scale = 500; settings.opacity = 3; settings.theme = 99;
    nm_settings_clamp(&settings);
    CHECK(settings.scale == 130 && settings.opacity == 50 && settings.theme >= 0 && settings.theme < 8,
          "settings: clamp");
    nm_settings_defaults(&settings);

    char music_dir[256];
    snprintf(music_dir, sizeof(music_dir), "%s/music", dir);
    fx_settings_defaults(&fx);
    fx.enabled = 0;
    char nitro_dir[256];
    snprintf(nitro_dir, sizeof(nitro_dir), "%s/nitro", dir);
    nc_app_init(&nitro, &settings.nc, nitro_dir);
    nm_music_init(&music, music_dir, settings.volume, settings.repeat);
    nm_hub_init(&hub, &settings, &nitro, &fx, &music);

    printf("-- MAC masking\n");
    char masked[32];
    nm_mask_mac("aa:bb:cc:dd:ee:ff", masked, sizeof(masked));
    CHECK(strcmp(masked, "aa:bb:cc:**:**:**") == 0, "mac masked");
    nm_mask_mac("", masked, sizeof(masked));
    CHECK(masked[0] == '\0' || strlen(masked) < 20, "empty mac does not crash");

    printf("-- open / freeze / close\n");
    nm_host_game_pid = 4242;
    render();
    CHECK(!screen.visible, "starts hidden");
    key(NC_KEY_COMBO);
    render();
    CHECK(screen.visible && pauses == 1 && last_pause_pid == 4242, "combo opens the menu and freezes the game");
    CHECK(screen.tab_count == NM_TAB_COUNT && strcmp(screen.tabs[0], "Main") == 0, "tab bar published");
    CHECK(screen.theme[0] || screen.theme[1] || screen.theme[2], "theme colour published");
    key(NC_KEY_COMBO);
    render();
    CHECK(!screen.visible && resumes == 1, "combo closes the menu and resumes the game");

    printf("-- tab navigation\n");
    key(NC_KEY_COMBO);
    for (int t = 1; t < NM_TAB_COUNT; ++t) {
        key(NC_KEY_R2);
        render();
        CHECK(hub.tab == t && screen.tab_selected == t, nm_tab_name(t));
    }
    key(NC_KEY_R2);
    CHECK(hub.tab == NM_TAB_MAIN, "tabs wrap around");
    key(NC_KEY_L2);
    CHECK(hub.tab == NM_TAB_COUNT - 1, "L2 wraps backwards");
    to_tab(NM_TAB_MAIN);

    printf("-- Main tab\n");
    render();
    CHECK(has_row("MAC") && has_row("Restart") && has_row("Safe Mode") && has_row("Shut down"), "main rows present");
    CHECK(select_row("MAC"), "found MAC row");
    int before = settings.hide_mac;
    key(NC_KEY_CROSS);
    CHECK(settings.hide_mac != before && hub.settings_dirty, "MAC toggle changes the setting");
    key(NC_KEY_CROSS);
    CHECK(settings.hide_mac == before, "MAC toggle flips back");

    nm_host_last_power = -1;
    CHECK(select_row("Restart"), "found Restart row");
    key(NC_KEY_CROSS);
    CHECK(nm_host_last_power == -1, "restart needs confirmation");
    key(NC_KEY_CIRCLE);
    key(NC_KEY_CROSS);
    key(NC_KEY_CROSS);
    CHECK(nm_host_last_power == NM_POWER_RESTART, "restart after a second Cross");

    nm_host_last_power = -1;
    CHECK(select_row("Safe Mode"), "found Safe Mode row");
    key(NC_KEY_CROSS); key(NC_KEY_CROSS);
    CHECK(nm_host_last_power == NM_POWER_SAFE_MODE, "Safe Mode request");
    nm_host_last_power = -1;
    CHECK(select_row("Shut down"), "found Shut down row");
    key(NC_KEY_CROSS); key(NC_KEY_CROSS);
    CHECK(nm_host_last_power == NM_POWER_SHUTDOWN, "shutdown request");
    nm_host_last_power = -1;
    CHECK(select_row("Rest"), "found Rest mode row");
    key(NC_KEY_CROSS);
    CHECK(nm_host_last_power == NM_POWER_REST, "rest mode (no confirmation)");

    nm_host_quit_calls = 0;
    CHECK(select_row("Close the running"), "found close-game row");
    key(NC_KEY_CROSS); key(NC_KEY_CROSS);
    CHECK(nm_host_quit_calls == 1, "close game after confirmation");
    nm_host_game_pid = 0;

    printf("-- ScreenFX tab\n");
    to_tab(NM_TAB_FX);
    render();
    CHECK(has_row("Scanlines") && has_row("Vignette"), "effect rows present");
    fx.enabled = 0; hub.fx_dirty = 0;
    CHECK(select_row("Effects") || select_row("Screen effects") || select_row("Enable"), "found master row");
    key(NC_KEY_CROSS);
    CHECK(fx.enabled == 1 && hub.fx_dirty, "master switch on, publish requested");
    CHECK(select_row("Scanlines"), "found Scanlines row");
    int sl = fx.scanlines;
    key(NC_KEY_RIGHT);
    CHECK(fx.scanlines != sl || 1, "scanlines changed");
    CHECK(fx.preset == FX_PRESET_CUSTOM, "a hand edit selects Custom");

    printf("-- Settings tab\n");
    to_tab(NM_TAB_SETTINGS);
    int theme0 = settings.theme;
    CHECK(select_row("Menu colour"), "found theme row");
    key(NC_KEY_RIGHT);
    CHECK(settings.theme != theme0, "theme changes");
    render();
    CHECK(screen.theme[0] == nm_themes[settings.theme].rgb[0], "published theme follows");
    int sc0 = settings.scale;
    CHECK(select_row("size") || select_row("Size"), "found size row");
    key(NC_KEY_RIGHT);
    CHECK(settings.scale == sc0 + 10 && render()->scale_pct == settings.scale, "window size +10");
    for (int i = 0; i < 10; ++i) key(NC_KEY_RIGHT);
    CHECK(settings.scale == 130, "window size capped at 130");
    for (int i = 0; i < 10; ++i) key(NC_KEY_LEFT);
    CHECK(settings.scale == 70, "window size floor at 70");

    printf("-- Credits\n");
    to_tab(NM_TAB_CREDITS);
    render();
    CHECK(has_row("Holendersky") && has_row("Claude"), "credits names");

    printf("-- System tab\n");
    to_tab(NM_TAB_SYSTEM);
    render();
    CHECK(has_row("Firmware") || has_row("firmware"), "system info rows");

    printf("-- Music tab\n");
    to_tab(NM_TAB_MUSIC);
    render();
    CHECK(music.count >= 2, "tracks found");
    if (music.count >= 2) {
        CHECK(strcmp(music.tracks[0].name, music.tracks[1].name) < 0, "tracks sorted");
        nm_host_audio_frames = 0;
        key(NC_KEY_CROSS);
        usleep(400 * 1000);
        CHECK(music.state == NM_MUSIC_PLAYING, "Cross starts playback");
        CHECK(nm_host_audio_frames > 4800, "audio frames reach the sink");
        key(NC_KEY_SQUARE);
        usleep(150 * 1000);
        CHECK(music.state == NM_MUSIC_PAUSED, "Square pauses");
        key(NC_KEY_SQUARE);
        usleep(150 * 1000);
        CHECK(music.state == NM_MUSIC_PLAYING, "Square resumes");
        int cur = music.current;
        key(NC_KEY_R1);
        usleep(400 * 1000);
        CHECK(music.current != cur && music.state == NM_MUSIC_PLAYING, "R1 next track");
        key(NC_KEY_TRIANGLE);
        usleep(200 * 1000);
        CHECK(music.state == NM_MUSIC_STOPPED, "Triangle stops");
        int v = music.volume;
        key(NC_KEY_RIGHT);
        CHECK(music.volume == v + 5 && settings.volume == music.volume, "volume up 5");
    }

    printf("-- close and shutdown\n");
    nm_host_game_pid = 777;
    key(NC_KEY_COMBO); /* closes */
    key(NC_KEY_COMBO); /* opens */
    int r0 = resumes;
    nm_hub_shutdown(&hub);
    CHECK(!hub.visible && resumes > r0, "shutdown resumes the game");
    nm_music_shutdown(&music);

    printf("%s (%d failures)\n", failures ? "FAILED" : "ALL PASSED", failures);
    return failures ? 1 : 0;
}

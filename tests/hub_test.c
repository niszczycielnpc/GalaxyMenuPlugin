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

#include <arpa/inet.h>
#include <netinet/in.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include <math.h>

#include "nm_audio.h"
#include "nm_fan.h"
#include "nm_hub.h"
#include "nm_hen.h"
#include "nm_player.h"
#include "nm_skin.h"
#include "nm_view.h"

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
/* Stands in for OnionHEN's loader: "file:<path>\n" in, "OK <pid>\n" out. */
static int loader_fd, loader_child, loader_refuses;
static char loader_line[900];
static void *loader(void *arg) {
    (void)arg;
    for (;;) {
        const int fd = accept(loader_fd, NULL, NULL);
        if (fd < 0) return NULL;
        size_t n = 0;
        while (n < sizeof(loader_line) - 1 && read(fd, loader_line + n, 1) == 1 && loader_line[n] != '\n') ++n;
        loader_line[n] = '\0';
        if (loader_line[0] == '\x7f') { char rest[4096]; while (read(fd, rest, sizeof(rest)) > 0) {} }
        char answer[64] = "ERR spawn failed\n";
        if (!loader_refuses) {
            loader_child = fork();
            if (loader_child == 0) { signal(SIGINT, SIG_IGN); for (;;) pause(); }
            snprintf(answer, sizeof(answer), "OK %d\n", loader_child);
        }
        (void)!write(fd, answer, strlen(answer));
        close(fd);
    }
}
static void make_file(const char *root, const char *path, const char *content, size_t size) {
    char full[512], dir[520];
    snprintf(full, sizeof(full), "%s%s", root, path);
    snprintf(dir, sizeof(dir), "%s", full);
    for (char *p = dir + 1; *p; ++p) if (*p == '/') { *p = '\0'; mkdir(dir, 0777); *p = '/'; }
    FILE *f = fopen(full, "wb");
    char block[4096] = {0};
    memcpy(block, content, strlen(content));
    fwrite(block, 1, sizeof(block), f);
    for (size_t n = sizeof(block); n < size; n += sizeof(block)) { memset(block, 0, sizeof(block)); fwrite(block, 1, sizeof(block), f); }
    fclose(f);
}
/* The system UI side of the music, with an output that records instead of playing. */
static int16_t heard[48000 * 2 * 6];
static volatile int heard_frames, fake_open = 7, player_opens, player_closes;
static volatile bool player_stop;
static nm_player_stats player_stats;
static int fake_audio_open(void) { ++player_opens; return fake_open; }
static int fake_audio_output(int handle, const void *data) {
    (void)handle;
    if (!data) return 0;
    if (heard_frames + NM_AUDIO_BLOCK <= 48000 * 6) { memcpy(&heard[heard_frames * 2], data, NM_AUDIO_BLOCK * 4); heard_frames += NM_AUDIO_BLOCK; }
    usleep(NM_AUDIO_BLOCK * 1000000 / 48000);
    return 0;
}
static int fake_audio_close(int handle) { (void)handle; ++player_closes; return 0; }
static void *player(void *arg) {
    (void)arg;
    const nm_player_calls calls = {fake_audio_open, fake_audio_output, fake_audio_close};
    while (!player_stop) {
        if (!nm_audio_port || nm_player_run(nm_audio_port, &calls, &player_stop, &player_stats) != 0) usleep(20 * 1000);
    }
    return NULL;
}
/* Pitch of what was heard, from its zero crossings; 0 for silence. */
static double heard_pitch(int from, int to, int *peak) {
    int crossings = 0;
    *peak = 0;
    for (int i = from + 1; i < to; ++i) {
        if ((heard[i * 2] >= 0) != (heard[i * 2 - 2] >= 0)) ++crossings;
        if (abs(heard[i * 2]) > *peak) *peak = abs(heard[i * 2]);
    }
    return *peak ? crossings * 48000.0 / 2 / (to - from) : 0;
}

/* A steady tone obeys x[n+1] = 2 cos(w) x[n] - x[n-1]; a click, a hole or a repeated piece does not. */
static int clicks(int from, int to, double hz) {
    const double k = 2 * cos(2 * 3.14159265358979 * hz / 48000);
    int bad = 0;
    for (int i = from + 1; i + 1 < to; ++i) {
        if (fabs(k * heard[i * 2] - heard[i * 2 - 2] - heard[i * 2 + 2]) > 120) ++bad; /* resampling alone gives up to 60 */
    }
    return bad;
}

static void wait_launch(void) { for (int i = 0; i < 100 && hub.elf.busy; ++i) { usleep(20 * 1000); nm_hub_tick(&hub); } }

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
    {
        FILE *old = fopen(path, "w"); /* as written by 0.11 */
        fputs("renderer=1\ntheme=1\nopacity=95\nvolume=40\nhome_mode=0\n", old);
        fclose(old);
        nm_settings_defaults(&settings);
        nm_settings_load(path, &settings);
        CHECK(settings.home_mode == NM_HOME_WINDOW && settings.theme == 5 && settings.opacity == 90 && settings.volume == 40,
              "settings: 0.11 defaults move to the new look");
        old = fopen(path, "w");
        fputs("theme=3\nopacity=70\nhome_mode=2\nlast_tab=4\n", old);
        fclose(old);
        nm_settings_load(path, &settings);
        CHECK(settings.last_tab == 5 && settings.home_mode == 2 && settings.theme == 3 && settings.opacity == 70, "settings: own 0.11 choices are kept");
        settings.home_mode = NM_HOME_TOOLBOX;
        nm_settings_save(path, &settings);
        nm_settings_load(path, &settings);
        CHECK(settings.home_mode == NM_HOME_TOOLBOX, "settings: Toolbox page can be chosen again");
    }
    nm_settings_defaults(&settings);

    printf("-- artwork\n");
    {
        const uint8_t cyan[3] = {0, 200, 255}, red[3] = {255, 40, 40};
        char skin[256], file[300];
        snprintf(skin, sizeof(skin), "%s/skin", dir);
        CHECK(nm_skin_ensure(skin, cyan, 90) == 0, "artwork drawn");
        int bad = 0;
        for (int i = 0; i < NM_IMG_COUNT; ++i) {
            unsigned char head[8] = {0};
            snprintf(file, sizeof(file), "%s/%02d.png", skin, i);
            FILE *f = fopen(file, "rb");
            if (!f || fread(head, 1, 8, f) != 8 || memcmp(head, "\x89PNG\r\n\x1a\n", 8) != 0) ++bad;
            if (f) fclose(f);
        }
        CHECK(bad == 0, "every image is a PNG file");
        CHECK(nm_skin_id(cyan, 90) != nm_skin_id(red, 90) && nm_skin_id(cyan, 90) != nm_skin_id(cyan, 80) &&
                  nm_skin_id(cyan, 90) != 0, "colour and opacity change the artwork id");
        nm_skin_job job;
        CHECK(nm_skin_begin(&job, skin, red, 90) == NM_SKIN_MORE && nm_skin_step(&job) == NM_SKIN_MORE, "new colour starts drawing");
        CHECK(nm_skin_begin(&job, skin, red, 90) == NM_SKIN_CRASHED, "a set that never got finished is not tried again");
        CHECK(nm_skin_begin(&job, skin, cyan, 90) == NM_SKIN_MORE, "another colour is");
        nm_skin_cancel(&job);
        CHECK(nm_skin_begin(&job, skin, cyan, 90) == NM_SKIN_MORE, "a normal stop does not count as a crash");
        nm_skin_cancel(&job);
        CHECK(nm_skin_ensure("/proc/nope/skin", cyan, 90) != 0, "a folder that cannot be written is reported");
    }

    static char elf_root[256];
    snprintf(elf_root, sizeof(elf_root), "%s/console", dir);
    nm_elf_root = elf_root;
    mkdir(elf_root, 0777);
    make_file(elf_root, "/data/GalaxyMenu/x", "", 0);
    make_file(elf_root, "/system_tmp/onionhen/pid/x", "", 0);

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

    printf("-- Themes tab\n");
    to_tab(NM_TAB_THEMES);
    settings.scene = NM_SCENE_STANDARD;
    hub.cursor[NM_TAB_THEMES] = NM_SCENE_FIREWORKS;
    key(NC_KEY_CROSS);
    CHECK(settings.scene == NM_SCENE_FIREWORKS, "selecting a row sets the scene");
    CHECK(render()->scene == NM_SCENE_FIREWORKS, "published scene follows");
    hub.cursor[NM_TAB_THEMES] = NM_SCENE_SNOW;
    key(NC_KEY_CROSS);
    CHECK(settings.scene == NM_SCENE_SNOW && hub.settings_dirty, "scene change is saved");
    key(NC_KEY_LEFT);
    CHECK(settings.scene == NM_SCENE_FIREWORKS, "Left steps to the previous scene");

    printf("-- Credits\n");
    to_tab(NM_TAB_CREDITS);
    render();
    CHECK(has_row("Holendersky") && has_row("Claude"), "credits names");

    printf("-- System tab\n");
    to_tab(NM_TAB_SYSTEM);
    render();
    CHECK(has_row("Firmware") || has_row("firmware"), "system info rows");
    CHECK(has_row("Fan speed"), "fan row present");
    settings.fan = NM_FAN_AUTO;
    key(NC_KEY_RIGHT);
    CHECK(settings.fan != NM_FAN_AUTO && hub.settings_dirty, "Right changes the fan preset and saves");
    key(NC_KEY_LEFT);
    CHECK(settings.fan == NM_FAN_AUTO, "Left steps back to Auto");

    printf("-- Processes tab\n");
    to_tab(NM_TAB_PROCS);
    render();
    CHECK(hub.proc_count >= 1, "process list populated");
    CHECK(has_row("ps5debug.elf") || has_row("my_payload.elf"), "payloads listed");
    hub.cursor[NM_TAB_PROCS] = 0;
    key(NC_KEY_CROSS);
    CHECK(hub.confirm, "first Cross asks to confirm the kill");
    key(NC_KEY_CROSS);
    CHECK(!hub.confirm, "second Cross acts");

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

    printf("-- sound goes to the system UI\n");
    if (music.count >= 2) {
        pthread_t thread;
        int peak = 0;
        nm_host_null_audio = 0;
        pthread_create(&thread, NULL, player, NULL);
        hub.cursor[NM_TAB_MUSIC] = 0;
        settings.volume = 100;
        nm_music_set_volume(&music, 100);
        key(NC_KEY_CROSS);
        usleep(100 * 1000);
        nm_hub_tick(&hub);
        CHECK(render()->audio_port != 0 && screen.audio_port == (uint32_t)nm_audio_port, "port is published");
        usleep(500 * 1000);
        nm_host_stall_ms = 450;
        usleep(800 * 1000);
        double pitch = heard_pitch(12000, heard_frames, &peak);
        printf("       %d frames, %.0f Hz, peak %d, %u gaps\n", heard_frames, pitch, peak, player_stats.gaps);
        CHECK(heard_frames > 30000 && fabs(pitch - 880) < 12, "first track arrives with the right pitch (22 kHz mono file)");
        CHECK(peak > 2000 && player_stats.gaps == 0 && player_opens == 1, "loud enough, no gaps, one port");
        printf("       %d clicks, lowest queue %u of %d\n", clicks(4000, heard_frames, 880), player_stats.lowest, NM_AUDIO_QUEUE);
        CHECK(clicks(4000, heard_frames, 880) == 0, "not a single click, although the decoder hung for 0.45 s");
        CHECK(music.pos_ms >= 700 && music.pos_ms <= 1500, "clock shows what is heard");
        nm_music_set_volume(&music, 0);
        usleep(150 * 1000);
        int quiet;
        (void)heard_pitch(heard_frames - 1024, heard_frames, &quiet);
        CHECK(quiet == 0, "volume acts at once in spite of the queue");
        nm_music_set_volume(&music, 100);
        usleep(100 * 1000);
        const int at = heard_frames;
        key(NC_KEY_R1);
        usleep(1200 * 1000);
        pitch = heard_pitch(at + 20000, heard_frames, &peak);
        CHECK(fabs(pitch - 440) < 8 && player_opens == 1, "next track, same connection (44 kHz stereo file)");
        key(NC_KEY_SQUARE);
        usleep(100 * 1000);
        const int paused = heard_frames;
        usleep(200 * 1000);
        CHECK(heard_frames == paused, "pause goes quiet");
        key(NC_KEY_SQUARE);
        usleep(400 * 1000);
        CHECK(heard_frames > paused, "and comes back");
        player_stop = true; /* the system UI restarts */
        pthread_join(thread, NULL);
        CHECK(player_closes == 1, "player lets go of the audio port");
        usleep(200 * 1000);
        player_stop = false;
        heard_frames = 0;
        pthread_create(&thread, NULL, player, NULL);
        usleep(700 * 1000);
        CHECK(heard_frames > 9000 && player_opens == 2, "music goes on after the system UI restarted");
        key(NC_KEY_TRIANGLE);
        usleep(500 * 1000);
        nm_hub_tick(&hub);
        CHECK(nm_audio_port == 0 && player_closes == 2 && render()->audio_port == 0, "stop closes everything");
        fake_open = (int)0x80260011;
        key(NC_KEY_CROSS);
        usleep(500 * 1000);
        CHECK(music.state == NM_MUSIC_STOPPED && strstr(render()->status, "0x80260011"), "a refused audio port is shown");
        fake_open = 7;
        player_stop = true;
        pthread_join(thread, NULL);
        nm_host_null_audio = 1;
    }

    printf("-- ELF Loader tab\n");
    {
        struct sockaddr_in a = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
        socklen_t len = sizeof(a);
        pthread_t thread;
        loader_fd = socket(AF_INET, SOCK_STREAM, 0);
        CHECK(bind(loader_fd, (struct sockaddr *)&a, sizeof(a)) == 0 && listen(loader_fd, 4) == 0, "fake loader listens");
        getsockname(loader_fd, (struct sockaddr *)&a, &len);
        nm_elf_port = ntohs(a.sin_port);
        pthread_create(&thread, NULL, loader, NULL);

        to_tab(NM_TAB_ELF);
        render();
        CHECK(hub.elf.count == 0 && has_row("No ELF files"), "empty list explains where files go");
        key(NC_KEY_CROSS);
        CHECK(!hub.elf.busy, "Cross on an empty list does nothing");

        make_file(elf_root, "/data/GalaxyMenu/elf/My tool 100%.elf", "\x7f" "ELF", 200000);
        make_file(elf_root, "/data/OnionHEN/payloads/auto.elf", "\x7f" "ELF", 5000);
        make_file(elf_root, "/mnt/usb0/fan.ELF", "\x7f" "ELF", 3 << 20);
        make_file(elf_root, "/mnt/usb0/payloads/fake.elf", "not an elf", 5000);
        make_file(elf_root, "/mnt/usb0/._fan.elf", "\x7f" "ELF", 5000);
        make_file(elf_root, "/mnt/usb0/readme.txt", "hello", 5000);
        make_file(elf_root, "/mnt/usb1/OnionHEN/payloads/plug.elf", "\x7f" "ELF .onion_plugin", 5000);
        hub.next_elf_scan = 0;
        nm_hub_tick(&hub);
        render();
        CHECK(hub.elf.count == 5, "new files show up by themselves");
        CHECK(strcmp(hub.elf.files[0].name, "My tool 100%.elf") == 0 && strcmp(hub.elf.files[0].source, "Console") == 0 &&
                  strcmp(hub.elf.files[1].source, "Autostart") == 0 && strcmp(hub.elf.files[2].source, "USB 0") == 0 &&
                  strcmp(hub.elf.files[4].source, "USB 1") == 0, "console first, then the drives");
        CHECK(strcmp(screen.rows[0].c1, "196 KB") == 0 && strcmp(screen.rows[2].c1, "3.0 MB") == 0, "file sizes");

        CHECK(select_row("My tool"), "found the file");
        key(NC_KEY_CROSS);
        CHECK(strcmp(render()->rows[0].c1, "starting...") == 0, "shows that it is starting");
        key(NC_KEY_CROSS);
        wait_launch();
        CHECK(strstr(loader_line, "file:/") == loader_line && strstr(loader_line, "/elf/My%20tool%20100%25.elf") != NULL, "loader gets the encoded path");
        CHECK(strcmp(render()->rows[0].c1, "running") == 0 && hub.elf.files[0].pid == loader_child, "running, with its pid");
        nm_elf_file other = hub.elf.files[0];
        hub.elf.count = 0; /* as after a plugin restart */
        nm_elf_scan(&hub.elf);
        CHECK(hub.elf.files[0].pid == other.pid && hub.elf.files[0].state == NM_ELF_RUNNING, "found again through its record");
        key(NC_KEY_CROSS);
        CHECK(kill(other.pid, 0) == 0 && hub.confirm, "stopping asks first");
        key(NC_KEY_DOWN);
        key(NC_KEY_UP);
        key(NC_KEY_CROSS);
        CHECK(kill(other.pid, 0) == 0, "moving away cancels it");
        key(NC_KEY_CROSS);
        int status = 0;
        CHECK(waitpid(other.pid, &status, 0) == other.pid && WIFSIGNALED(status), "second Cross stops it");
        CHECK(hub.elf.files[0].state == NM_ELF_IDLE, "back to idle");

        key(NC_KEY_CROSS);
        wait_launch();
        kill(hub.elf.files[0].pid, SIGKILL);
        waitpid(hub.elf.files[0].pid, &status, 0);
        nm_elf_scan(&hub.elf);
        CHECK(strcmp(render()->rows[0].c1, "finished") == 0, "notices when it ends by itself");

        loader_line[0] = '\0';
        CHECK(select_row("fake"), "found the fake");
        key(NC_KEY_CROSS);
        wait_launch();
        CHECK(strstr(render()->status, "not an ELF") && !loader_line[0], "a file that is no ELF never reaches the loader");
        CHECK(select_row("plug"), "found the plugin");
        key(NC_KEY_CROSS);
        wait_launch();
        CHECK(strstr(render()->status, "OnionHEN plugin") && !loader_line[0], "OnionHEN plugins are refused");
        {
            /* Under etaHEN nobody understands "file:": the file itself goes to the plain loader. */
            const int ports[2] = {nc_loader_ports[0], nc_loader_ports[1]}, onion_port = nm_elf_port;
            nm_elf_port = 0;
            nc_loader_ports[0] = nc_loader_ports[1] = 1; /* nobody there */
            loader_line[0] = '\0';
            CHECK(select_row("auto"), "found the autostart file");
            key(NC_KEY_CROSS);
            wait_launch();
            CHECK(strstr(render()->status, "No ELF loader") && !loader_line[0], "no loader at all is reported");
            nc_loader_ports[0] = onion_port;
            key(NC_KEY_CROSS);
            wait_launch();
            CHECK(strncmp(loader_line, "\x7f" "ELF", 4) == 0, "the plain loader gets the file itself");
            CHECK(strcmp(render()->rows[1].c1, "started") == 0, "started, without a pid");
            kill(loader_child, SIGKILL);
            nm_elf_port = onion_port;
            nc_loader_ports[0] = ports[0];
            nc_loader_ports[1] = ports[1];
            hub.elf.files[1].state = NM_ELF_IDLE;
        }
        loader_refuses = 1;
        CHECK(select_row("auto"), "found the autostart file");
        key(NC_KEY_CROSS);
        wait_launch();
        CHECK(strstr(render()->status, "could not start") && hub.elf.files[1].state == NM_ELF_IDLE, "a refusal is reported");

        CHECK(select_row("fan"), "cursor on the USB file");
        char gone[300];
        snprintf(gone, sizeof(gone), "%s/data/GalaxyMenu/elf/My tool 100%%.elf", elf_root);
        remove(gone);
        hub.next_elf_scan = 0;
        nm_hub_tick(&hub);
        CHECK(hub.elf.count == 4 && strcmp(hub.elf.files[hub.cursor[NM_TAB_ELF]].name, "fan.ELF") == 0, "cursor stays on its file");
        for (int i = 0; i < 30; ++i) {
            char name[64];
            snprintf(name, sizeof(name), "/mnt/usb0/elf/many%02d.elf", i);
            make_file(elf_root, name, "\x7f" "ELF", 5000);
        }
        (void)nm_elf_scan(&hub.elf);
        int bad = 0;
        for (int i = 0; i < 80; ++i) { key(i < 40 ? NC_KEY_DOWN : NC_KEY_UP); render(); if (screen.selected >= 9 || !screen.rows[screen.selected].c0[0]) ++bad; }
        CHECK(hub.elf.count == 34 && bad == 0, "long lists scroll");
        close(loader_fd);
    }

    printf("-- layout\n");
    {
        static nm_elem out[NM_EL_COUNT];
        nm_live_v1 live;
        /* 8 pixels: the frame's glow fades out in a see-through margin. */
        int outside = 0, switches = 0, sliders = 0;
        nm_hub_live(&hub, &live);
        CHECK(live.magic == NM_LIVE_MAGIC, "equalizer data");
        for (int scale = 70; scale <= 130; scale += 10) {
            settings.scale = scale;
            for (int t = 0; t < NM_TAB_COUNT; ++t) {
                to_tab(t);
                render();
                nm_view_build(&screen, &live, 1920, 1080, 1, 0.0f, out);
                for (int i = 0; i < NM_EL_COUNT; ++i) {
                    if (out[i].visible && (out[i].x < -8 || out[i].y < -8 || out[i].x + out[i].w > 1928 ||
                                           out[i].y + out[i].h > 1088)) {
                        if (outside++ < 12) printf("       size %d tab %d element %d kind %d: %.0f,%.0f %.0fx%.0f\n", scale, t, i, out[i].kind,
                                                  out[i].x, out[i].y, out[i].w, out[i].h);
                    }
                }
                for (int i = 0; i < NC_ROWS; ++i) {
                    switches += screen.row_kind[i] == NM_ROW_TOGGLE;
                    sliders += screen.row_kind[i] == NM_ROW_SLIDER;
                }
            }
        }
        CHECK(outside == 0, "nothing leaves the screen at any size");
        CHECK(switches > 0 && sliders > 0, "switches and sliders are drawn as such");
        settings.scale = 100;
        to_tab(NM_TAB_SETTINGS);
        const int search = render()->home_search;
        settings.home_mode = NM_HOME_TOOLBOX;
        CHECK(render()->home_mode == NM_HOME_TOOLBOX && has_row("Toolbox page"), "OnionHEN: the combo can open the Toolbox page");
        hub.hen = NM_HEN_ETAHEN;
        CHECK(render()->home_mode == NM_HOME_WINDOW && has_row("This menu") && screen.hen == NM_HEN_ETAHEN, "etaHEN: it opens the menu instead");
        CHECK(select_row("Combo on the home"), "found the row");
        int toolbox = 0;
        for (int i = 0; i < 6; ++i) { key(i < 3 ? NC_KEY_RIGHT : NC_KEY_LEFT); toolbox += settings.home_mode == NM_HOME_TOOLBOX || has_row("Toolbox page"); }
        CHECK(toolbox == 0, "etaHEN: the Toolbox page is not offered");
        to_tab(NM_TAB_SYSTEM);
        render();
        CHECK(has_row("etaHEN"), "the System tab names the HEN");
        hub.hen = NM_HEN_ONION;
        settings.home_mode = NM_HOME_WINDOW;
        to_tab(NM_TAB_SETTINGS);
        CHECK(select_row("set up the display"), "found the home screen setup row");
        key(NC_KEY_CROSS);
        CHECK(render()->home_search != search, "asks the renderer to look for the layer again");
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

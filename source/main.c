/*
 * Holendersky's galaxy menu - plugin for OnionHEN and etaHEN.
 *
 * This process owns everything: the tab logic (nm_hub.c), the Nitro Cheats
 * scanner (nc_*.c), the screen effects settings, the music player and the
 * settings. The window is drawn by a small renderer module this process loads
 * into SceShellUI (nm_inject.c); it shows what we publish in NM_SCREEN_PATH,
 * draws the screen effects from FX_STATE_PATH and reports pad presses through
 * NM_INPUT_PATH.
 */
#include <onion/client.h>
#include <onion/plugin.h>
#include <onion/status.h>
#include <onion/transport.h>
#include <onion/ui.h>

#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

#include "fx_settings.h"
#include "fx_state.h"
#include "nc_app.h"
#include "nc_ui.h"
#include "nm_elf.h"
#include "nm_fan.h"
#include "nm_hen.h"
#include "nm_hub.h"
#include "nm_inject.h"
#include "nm_music.h"
#include "nm_proto.h"
#include "nm_session.h"
#include "nm_settings.h"
#include "nm_skin.h"
#include "plugin_config.h"

#define CONNECT_ATTEMPTS 480
#define CONNECT_RETRY_US (250 * 1000)
#define NO_ONION 60 /* ... and this many without a trace of OnionHEN: some HEN like etaHEN */
#define ETAHEN_SEEN 8 /* this many looks in a row: etaHEN is there and OnionHEN is not */
#define LOOP_US (16 * 1000)
#define UI_POLL_TICKS 6       /* Toolbox events every ~100 ms */
#define INJECT_POLL_TICKS 125 /* every ~2 s */
#define LIVE_TICKS 5          /* equalizer bars, ~12 times a second */

extern const onion_plugin_descriptor_v1 onion_plugin_descriptor;

typedef struct NotifyRequest {
    char useless[45];
    char message[3075];
} NotifyRequest;

int sceKernelSendNotificationRequest(int device, NotifyRequest *request, size_t size, int unused);

typedef struct plugin_app {
    nm_session session;
    onion_client client;
    onion_host_services_v1 services;
    onion_ui_document *document;
    onion_ui_handle ui_handle;
    nm_settings settings;
    fx_settings fx;
    int client_initialized;
    int hen; /* NM_HEN_* */
    nm_screen_v1 screen;
    uint32_t input_session;
    uint32_t input_count;
    int input_synced;
    int hint_shown;
    uint32_t skin; /* artwork set the files in NM_SKIN_DIR belong to */
    int live_playing;
} plugin_app;

static nc_app g_nitro;
static nm_music g_music;
static nm_hub g_hub;
static FILE *g_log_file;
static volatile sig_atomic_t running = 1;

static void request_stop(int signal_number) {
    (void)signal_number;
    running = 0;
}

/* ---- what the menu logic needs from the platform ---- */

uint64_t nc_platform_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

void nc_platform_sleep_ms(int ms) { usleep((useconds_t)ms * 1000); }

int nc_platform_pause(int pid, int stop) {
    return pid > 1 ? kill(pid, stop ? SIGSTOP : SIGCONT) : -1;
}

void nc_platform_log(const char *format, ...) {
    va_list arguments;
    va_start(arguments, format);
    vprintf(format, arguments);
    va_end(arguments);
    fflush(stdout);
    if (!g_log_file) return;
    va_start(arguments, format);
    vfprintf(g_log_file, format, arguments);
    va_end(arguments);
    fflush(g_log_file);
}

static void send_notification(plugin_app *app, const char *text) {
    if (app->client_initialized && onion_services_validate(&app->services) == ONION_OK &&
        app->services.notify && onion_service_notify(&app->services, text) == ONION_OK) {
        return;
    }
    /* The host notify service is not implemented in every OnionHEN build. */
    NotifyRequest request;
    memset(&request, 0, sizeof(request));
    snprintf(request.message, sizeof(request.message), "%s", text);
    (void)sceKernelSendNotificationRequest(0, &request, sizeof(request), 0);
}

/* ---- screen out, pad in ---- */

static int publish_screen(plugin_app *app) {
    app->screen.magic = NM_SCREEN_MAGIC;
    app->screen.version = NM_SCREEN_VERSION;
    app->screen.size = sizeof(app->screen);
    ++app->screen.sequence;
    const int fd = open(NM_SCREEN_PATH ".tmp", O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0) return -1;
    const ssize_t written = write(fd, &app->screen, sizeof(app->screen));
    close(fd);
    if (written != (ssize_t)sizeof(app->screen)) return -1;
    return rename(NM_SCREEN_PATH ".tmp", NM_SCREEN_PATH);
}

/* ---- crash notes: say in the log where it happened, instead of just vanishing ---- */

static const char *volatile g_step = "start";
static volatile int g_step_number;

static void step(const char *name) {
    g_step = name;
    g_step_number = 0;
}

static void on_crash(int signal_number, siginfo_t *info, void *context) {
    static const char hex[] = "0123456789abcdef";
    extern unsigned char __image_start[];
    const ucontext_t *uc = context;
    const uint64_t values[2] = {uc ? (uint64_t)uc->uc_mcontext.mc_rip - (uint64_t)__image_start : 0,
                                info ? (uint64_t)info->si_addr : 0};
    char line[200] = "[" PLUGIN_ID "] CRASH signal ";
    size_t n = strlen(line);
    line[n++] = (char)('0' + signal_number / 10 % 10);
    line[n++] = (char)('0' + signal_number % 10);
    for (int v = 0; v < 2; ++v) {
        for (const char *t = v ? " address 0x" : " code +0x"; *t;) line[n++] = *t++;
        for (int shift = 60; shift >= 0; shift -= 4) line[n++] = hex[values[v] >> shift & 15];
    }
    for (const char *t = " during: "; *t;) line[n++] = *t++;
    for (const char *t = g_step; *t && n < 180;) line[n++] = *t++;
    line[n++] = ' ';
    line[n++] = (char)('0' + g_step_number / 10 % 10);
    line[n++] = (char)('0' + g_step_number % 10);
    line[n++] = '\n';
    const int fd = open(PLUGIN_LOG_PATH, O_WRONLY | O_CREAT | O_APPEND, 0666);
    if (fd >= 0) { (void)!write(fd, line, n); close(fd); }
    signal(signal_number, SIG_DFL);
    (void)kill(getpid(), signal_number);
}

static void watch_for_crashes(void) {
    static const int signals[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT};
    struct sigaction action;
    memset(&action, 0, sizeof(action));
    action.sa_sigaction = on_crash;
    action.sa_flags = SA_SIGINFO;
    for (size_t i = 0; i < sizeof(signals) / sizeof(signals[0]); ++i) (void)sigaction(signals[i], &action, NULL);
}

/* ---- artwork: drawn one image per loop, only after the plugin is up ---- */

static nm_skin_job g_skin_job;
static uint32_t g_skin_wanted; /* set being drawn or in use */
static int g_skin_state = NM_SKIN_DONE;
static uint64_t g_skin_started;

static void skin_result(plugin_app *app) {
    if (g_skin_state == NM_SKIN_MORE) return;
    app->skin = g_skin_state == NM_SKIN_DONE ? g_skin_wanted : NM_SKIN_NONE;
    if (g_skin_state == NM_SKIN_DONE) {
        nc_platform_log("[%s] artwork: ready (%d drawn, %llu ms)\n", PLUGIN_ID, g_skin_job.next,
                        (unsigned long long)(nc_platform_now_ms() - g_skin_started));
    } else {
        nc_platform_log("[%s] artwork: %s, using the plain look. Pick another colour or opacity to try again.\n", PLUGIN_ID,
                        g_skin_state == NM_SKIN_CRASHED ? "an earlier run stopped while drawing it"
                                                        : "cannot draw or write it");
    }
    g_hub.dirty = 1; /* tell the renderer */
}

/* Call once per loop. Starts over when the colour or the opacity changed. */
static void update_skin(plugin_app *app) {
    const uint8_t *theme = nm_themes[app->settings.theme].rgb;
    const uint32_t id = nm_skin_id(theme, app->settings.opacity);
    if (id != g_skin_wanted) {
        step("artwork check");
        g_skin_wanted = id;
        g_skin_started = nc_platform_now_ms();
        app->skin = 0;
        g_skin_state = nm_skin_begin(&g_skin_job, NM_SKIN_DIR, theme, app->settings.opacity);
        if (g_skin_state == NM_SKIN_MORE) nc_platform_log("[%s] artwork: drawing\n", PLUGIN_ID);
        g_hub.dirty = 1;
        skin_result(app);
    } else if (g_skin_state == NM_SKIN_MORE) {
        step("artwork image");
        g_step_number = g_skin_job.next;
        g_skin_state = nm_skin_step(&g_skin_job);
        skin_result(app);
    }
}

static void render_and_publish(plugin_app *app) {
    nm_hub_render(&g_hub, &app->screen);
    app->screen.skin = app->skin;
    if (publish_screen(app) != 0) nc_platform_log("[%s] cannot write %s\n", PLUGIN_ID, NM_SCREEN_PATH);
}

static void publish_live(plugin_app *app) {
    nm_live_v1 live;
    nm_hub_live(&g_hub, &live);
    if (!live.playing && !app->live_playing) return;
    app->live_playing = live.playing;
    const int fd = open(NM_LIVE_PATH ".tmp", O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0) return;
    const ssize_t written = write(fd, &live, sizeof(live));
    close(fd);
    if (written == (ssize_t)sizeof(live)) (void)rename(NM_LIVE_PATH ".tmp", NM_LIVE_PATH);
}

static void poll_input(plugin_app *app) {
    nc_input_v1 input;
    const int fd = open(NM_INPUT_PATH, O_RDONLY);
    if (fd < 0) return;
    const ssize_t n = read(fd, &input, sizeof(input));
    close(fd);
    if (n != (ssize_t)sizeof(input) || input.magic != NC_INPUT_MAGIC ||
        input.version != NC_INPUT_VERSION) {
        return;
    }
    if (!app->input_synced) {
        /* Presses from before this plugin started are not ours to act on. */
        app->input_synced = 1;
        app->input_session = input.session;
        app->input_count = input.count;
        return;
    }
    if (input.session != app->input_session) {
        app->input_session = input.session; /* a new renderer starts counting at zero */
        app->input_count = 0;
    }
    if (input.count - app->input_count > NC_INPUT_RING) app->input_count = input.count - NC_INPUT_RING;
    while (app->input_count != input.count) {
        nm_hub_key(&g_hub, input.events[app->input_count % NC_INPUT_RING]);
        ++app->input_count;
    }
}

/* ---- settings ---- */

static void save_settings(plugin_app *app) {
    if (nm_settings_save(PLUGIN_SETTINGS_PATH, &app->settings) != 0) {
        nc_platform_log("[%s] failed to save %s\n", PLUGIN_ID, PLUGIN_SETTINGS_PATH);
    }
}

static void commit_fx(plugin_app *app) {
    if (fx_settings_save(NM_FX_SETTINGS_PATH, &app->fx) != 0) {
        nc_platform_log("[%s] failed to save %s\n", PLUGIN_ID, NM_FX_SETTINGS_PATH);
    }
    if (fx_state_publish(&app->fx) != 0) nc_platform_log("[%s] failed to publish %s\n", PLUGIN_ID, FX_STATE_PATH);
}

static void poll_renderer(plugin_app *app) {
    char detail[160];
    const nm_inject_result result = nm_inject_poll(app->hen, detail, sizeof(detail));
    if (result == NM_INJECT_NOTHING) return;
    nc_platform_log("[%s] renderer: %s\n", PLUGIN_ID, detail);
    if (result == NM_INJECT_GUARD_TRIPPED) {
        /* The system UI restarted right after we loaded into it: stop trying. */
        app->settings.nc.renderer = 0;
        if (nm_hen_chains_like_etahen(app->hen)) { /* nowhere to switch it on again there, so only until the next start */
            nm_hub_settings_changed(&g_hub);
            send_notification(app, "Holendersky's galaxy menu: stopped (system UI restarted). Start the plugin again to retry.");
            return;
        }
        save_settings(app);
        nm_hub_settings_changed(&g_hub);
        nc_ui_sync(&app->services, app->ui_handle, &app->settings.nc);
        send_notification(app, "Holendersky's galaxy menu: switched off (system UI restarted). Switch it on again in the Toolbox.");
    } else if (result == NM_INJECT_NO_TOOLBOX) {
        send_notification(app, "Holendersky's galaxy menu is waiting: it needs the etaHEN Toolbox. Switch the Toolbox on and the menu follows by itself.");
    } else if (result == NM_INJECT_LOADED && !app->hint_shown && app->settings.nc.combo != NC_COMBO_OFF &&
               strstr(detail, "hooked")) {
        char text[128];
        app->hint_shown = 1;
        snprintf(text, sizeof(text), "Holendersky's galaxy menu ready: hold %s", nc_combo_name(app->settings.nc.combo));
        send_notification(app, text);
    }
}

/* etaHEN has no plugin service: nothing to sign in to, only a few things to set differently. */
static onion_status start_under_etahen(plugin_app *app) {
    const int hen = nm_hen_nexhen_running() ? NM_HEN_NEXHEN : NM_HEN_ETAHEN;
    app->hen = hen;
    g_hub.hen = hen;
    nm_elf_port = 0; /* OnionHEN's loader; here the one on 9021 does it */
    nc_loader_ports[0] = 9021;
    nc_loader_ports[1] = 9020;
    /* The switch for this is on OnionHEN's Toolbox page; do not get stuck without it. */
    app->settings.nc.renderer = 1;
    nc_platform_log("[%s] no OnionHEN here, %s running\n", PLUGIN_ID,
                    nm_hen_etahen_running() || nm_hen_nexhen_running() ? nm_hen_name(hen) : "no known etaHEN/nexHEN process either; trying anyway");
    nm_hen_log_processes();
    send_notification(app, "Holendersky's galaxy menu " PLUGIN_VERSION " started. It can take a minute until it is ready.");
    return ONION_OK;
}

/* No HEN at all: no plugin service, no Toolbox, and no existing hooks to chain onto -
 * A plain ELF loader on 9021 started us, but hooking the system UI needs a HEN's kernel access. */
static onion_status start_standalone(plugin_app *app) {
    app->hen = NM_HEN_NONE;
    g_hub.hen = NM_HEN_NONE;
    nm_elf_port = 0;
    nc_loader_ports[0] = 9021;
    nc_loader_ports[1] = 9020;
    app->settings.nc.renderer = 1; /* the renderer hooks through kstuff's userland mprotect (HV bypass) */
    nc_platform_log("[%s] no HEN running; the renderer uses kstuff's HV mprotect to hook the system UI\n", PLUGIN_ID);
    nm_hen_log_processes();
    send_notification(app, "Holendersky's galaxy menu " PLUGIN_VERSION
                           " started without a HEN. Give it a moment, then hold the combo.");
    return ONION_OK;
}

static onion_status start_plugin(plugin_app *app) {
    onion_status status = ONION_E_IO;
    int etahen_seen = 0, no_onion = 0;
    for (int attempt = 1; attempt <= CONNECT_ATTEMPTS && running; ++attempt) {
        status = nm_session_open(&app->session, &app->client, ONION_PLUGIN_IPC_SOCKET_PATH, &onion_plugin_descriptor);
        if (status == ONION_OK) break;
        /* An OnionHEN that is still starting has its socket there before it answers. */
        const int no_service = access(ONION_PLUGIN_IPC_SOCKET_PATH, F_OK) != 0;
        const int etahen_like = nm_hen_etahen_running() || nm_hen_nexhen_running();
        etahen_seen = no_service && etahen_like ? etahen_seen + 1 : 0;
        no_onion = no_service && !nm_hen_onion_running() ? no_onion + 1 : 0;
        if (etahen_seen >= ETAHEN_SEEN) return start_under_etahen(app);
        if (no_onion >= NO_ONION) return etahen_like ? start_under_etahen(app) : start_standalone(app);
        if (attempt < CONNECT_ATTEMPTS) usleep(CONNECT_RETRY_US);
    }
    if (status != ONION_OK) {
        send_notification(app, "Holendersky's galaxy menu: OnionHEN does not answer.");
        return status;
    }
    app->client_initialized = 1;
    nc_platform_log("[%s] signed in to OnionHEN (%s plugin protocol)\n", PLUGIN_ID,
                    app->session.old_format ? "pre-1.0.0-beta2" : "1.0.0-beta2");
    status = onion_client_make_services(&app->client, &app->services);
    if (status != ONION_OK) return status;

    status = nc_ui_create(&app->settings.nc, &app->document);
    if (status == ONION_OK) {
        status = onion_ui_register(&app->services, app->document, &app->ui_handle);
    }
    return status;
}

static void stop_plugin(plugin_app *app) {
    if (g_skin_state == NM_SKIN_MORE) nm_skin_cancel(&g_skin_job);
    /* Resume the game and take the window off the screen before anything else. */
    nm_hub_shutdown(&g_hub);
    nm_music_shutdown(&g_music);
    nc_app_shutdown(&g_nitro);
    render_and_publish(app);
    fx_settings off = app->fx; /* leave the screen clean */
    off.enabled = 0;
    (void)fx_state_publish(&off);

    if (app->ui_handle != 0) (void)onion_ui_unregister(&app->services, app->ui_handle);
    if (app->document) onion_ui_document_destroy(app->document);
    if (app->client_initialized) nm_session_close(&app->session, &app->client);
}

#define FAN_TICKS (2000 / (LOOP_US / 1000)) /* re-apply the fan threshold every ~2 s */

static int run_event_loop(plugin_app *app) {
    int inject_ticks = INJECT_POLL_TICKS; /* check right away on start */
    int ui_ticks = 0, live_ticks = 0, fan_ticks = 0, last_fan = -999;
    while (running) {
        step("menu");
        if (app->settings.nc.renderer) poll_input(app);
        nm_hub_tick(&g_hub);

        /* Hold the chosen fan threshold: the system reasserts its own every few
         * seconds, so a manual value has to be written again on a timer. Auto is
         * applied once (as the system's own value) and then left alone. */
        if (app->settings.fan != last_fan) {
            nm_fan_write(app->settings.fan == NM_FAN_AUTO ? NM_FAN_SYSTEM_AUTO : app->settings.fan);
            last_fan = app->settings.fan;
            fan_ticks = 0;
        } else if (app->settings.fan != NM_FAN_AUTO && ++fan_ticks >= FAN_TICKS) {
            fan_ticks = 0;
            nm_fan_write(app->settings.fan);
        }
        update_skin(app);
        step("window");

        if (g_hub.settings_dirty || g_nitro.settings_dirty) {
            /* A menu tab changed a setting: store it and update the Toolbox page. */
            g_hub.settings_dirty = g_nitro.settings_dirty = 0;
            save_settings(app);
            nc_ui_sync(&app->services, app->ui_handle, &app->settings.nc);
        }
        if (g_hub.fx_dirty) {
            g_hub.fx_dirty = 0;
            commit_fx(app);
        }
        if (nm_hub_take_dirty(&g_hub)) render_and_publish(app);
        if (g_hub.visible && ++live_ticks >= LIVE_TICKS) {
            live_ticks = 0;
            publish_live(app);
        }

        if (app->settings.nc.renderer && ++inject_ticks >= INJECT_POLL_TICKS) {
            inject_ticks = 0;
            step("renderer");
            poll_renderer(app);
        }

        if (app->client_initialized && ++ui_ticks >= UI_POLL_TICKS) {
            ui_ticks = 0;
            step("Toolbox page");
            onion_ui_event_v1 event;
            onion_status status = onion_client_poll_ui_event(&app->client, &event);
            if (status == ONION_OK) {
                status = nc_ui_apply_event(app->ui_handle, &event, &app->settings.nc);
                if (status == ONION_OK) {
                    save_settings(app);
                    nm_hub_settings_changed(&g_hub);
                } else if (status != ONION_E_NOT_FOUND) {
                    nc_platform_log("[%s] action %s failed: %s\n", PLUGIN_ID, event.node_id,
                                    onion_status_string(status));
                }
                continue; /* more events may be queued */
            }
            if (status != ONION_E_NOT_FOUND) {
                nc_platform_log("[%s] UI event poll failed: %s\n", PLUGIN_ID, onion_status_string(status));
                return 1;
            }
        }
        usleep(LOOP_US);
    }
    return 0;
}

int main(void) {
    static plugin_app app;
    memset(&app, 0, sizeof(app));

    nm_settings_defaults(&app.settings);
    (void)mkdir(NM_SHARED_DIR, 0777); /* everything galaxy menu writes lives here now */
    (void)chmod(NM_SHARED_DIR, 0777);
    if (nm_settings_load(PLUGIN_SETTINGS_PATH, &app.settings) != 0)
        (void)nm_settings_load(NM_LEGACY_SETTINGS_PATH, &app.settings); /* migrate pre-0.45 settings */
    fx_settings_defaults(&app.fx);
    app.fx.enabled = 0; /* effects stay off until the user switches them on */
    (void)fx_settings_load(NM_FX_SETTINGS_PATH, &app.fx);
    g_log_file = fopen(PLUGIN_LOG_PATH, "a");

    signal(SIGINT, request_stop);
    signal(SIGTERM, request_stop);
    signal(SIGPIPE, SIG_IGN);

    nc_platform_log("[%s] starting %s %s\n", PLUGIN_ID, PLUGIN_NAME, PLUGIN_VERSION);
    nm_hen_end_older_menus("galaxymenu.elf"); /* before taking that name ourselves */
    (void)syscall(SYS_thr_set_name, -1, "galaxymenu.elf");
    watch_for_crashes();
    (void)mkdir(NC_SHARED_DIR, 0777);
    (void)chmod(NC_SHARED_DIR, 0777);
    (void)mkdir(NM_SHARED_DIR, 0777);
    (void)chmod(NM_SHARED_DIR, 0777); /* the renderer writes input.bin and its log here */
    (void)mkdir(NM_MUSIC_DIR, 0777);
    {
        /* Tells an older renderer still hooked in ShellUI to step aside for ours. */
        FILE *want = fopen(NM_SHARED_DIR "/" NM_WANT_FILE, "w");
        if (want) { fputs(NM_BUILD_TAG, want); fclose(want); }
        (void)chmod(NM_SHARED_DIR "/" NM_WANT_FILE, 0666);
    }
    if (fx_state_prepare() != 0 || fx_state_publish(&app.fx) != 0) {
        nc_platform_log("[%s] cannot write %s\n", PLUGIN_ID, FX_STATE_PATH);
    }

    step("menu setup");
    nc_app_init(&g_nitro, &app.settings.nc, NC_SHARED_DIR);
    nm_music_init(&g_music, NM_MUSIC_DIR, app.settings.volume, app.settings.repeat);
    nm_hub_init(&g_hub, &app.settings, &g_nitro, &app.fx, &g_music);
    /* A renderer left over from an earlier run compares sequence numbers:
     * start somewhere it has not seen. */
    app.screen.sequence = (uint32_t)time(NULL);

    /* Sign in first: whatever goes wrong with the window later, the Toolbox page is there. */
    step("sign in");
    const onion_status status = start_plugin(&app);
    int exit_code = 1;
    if (status == ONION_OK) {
        nc_platform_log("[%s] ready; combo=%s freeze=%d tracks=%d\n", PLUGIN_ID,
                        nc_combo_name(app.settings.nc.combo), app.settings.nc.pause, g_music.count);
        if (access("/data/OnionHEN/plugins/SCFX00001.elf", F_OK) == 0 ||
            access("/data/OnionHEN/plugins/NTRO00001.elf", F_OK) == 0 ||
            access("/data/OnionHEN/plugins/NMNU00001.elf", F_OK) == 0) {
            send_notification(&app, "Holendersky's galaxy menu replaces ScreenFX, Nitro Cheats and the old NMNU00001 test build: delete SCFX00001.elf, NTRO00001.elf, NMNU00001.elf");
        }
        step("first window");
        render_and_publish(&app);
        exit_code = run_event_loop(&app);
    } else {
        nc_platform_log("[%s] startup failed: %s\n", PLUGIN_ID, onion_status_string(status));
    }

    step("stop");
    stop_plugin(&app);
    nc_platform_log("[%s] stopped with exit_code=%d\n", PLUGIN_ID, exit_code);
    if (g_log_file) fclose(g_log_file);
    return exit_code;
}

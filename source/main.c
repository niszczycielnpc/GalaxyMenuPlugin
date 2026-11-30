/*
 * Holendersky's galaxy menu - OnionHEN plugin.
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
#include <unistd.h>

#include "fx_settings.h"
#include "fx_state.h"
#include "nc_app.h"
#include "nc_ui.h"
#include "nm_hub.h"
#include "nm_inject.h"
#include "nm_music.h"
#include "nm_proto.h"
#include "nm_settings.h"
#include "plugin_config.h"

#define CONNECT_ATTEMPTS 480
#define CONNECT_RETRY_US (250 * 1000)
#define LOOP_US (16 * 1000)
#define UI_POLL_TICKS 6       /* Toolbox events every ~100 ms */
#define INJECT_POLL_TICKS 125 /* every ~2 s */

extern const onion_plugin_descriptor_v1 onion_plugin_descriptor;

typedef struct NotifyRequest {
    char useless[45];
    char message[3075];
} NotifyRequest;

int sceKernelSendNotificationRequest(int device, NotifyRequest *request, size_t size, int unused);

typedef struct plugin_app {
    onion_transport transport;
    onion_socket_transport socket;
    onion_client client;
    onion_host_services_v1 services;
    onion_ui_document *document;
    onion_ui_handle ui_handle;
    nm_settings settings;
    fx_settings fx;
    int transport_connected;
    int client_initialized;
    nm_screen_v1 screen;
    uint32_t input_session;
    uint32_t input_count;
    int input_synced;
    int hint_shown;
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

static void render_and_publish(plugin_app *app) {
    nm_hub_render(&g_hub, &app->screen);
    if (publish_screen(app) != 0) nc_platform_log("[%s] cannot write %s\n", PLUGIN_ID, NM_SCREEN_PATH);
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
    const nm_inject_result result = nm_inject_poll(detail, sizeof(detail));
    if (result == NM_INJECT_NOTHING) return;
    nc_platform_log("[%s] renderer: %s\n", PLUGIN_ID, detail);
    if (result == NM_INJECT_GUARD_TRIPPED) {
        /* The system UI restarted right after we loaded into it: stop trying. */
        app->settings.nc.renderer = 0;
        save_settings(app);
        nm_hub_settings_changed(&g_hub);
        nc_ui_sync(&app->services, app->ui_handle, &app->settings.nc);
        send_notification(app, "Holendersky's galaxy menu: switched off (system UI restarted). Switch it on again in the Toolbox.");
    } else if (result == NM_INJECT_LOADED && !app->hint_shown && app->settings.nc.combo != NC_COMBO_OFF &&
               strstr(detail, "hooked")) {
        char text[128];
        app->hint_shown = 1;
        snprintf(text, sizeof(text), "Holendersky's galaxy menu ready: hold %s", nc_combo_name(app->settings.nc.combo));
        send_notification(app, text);
    }
}

static onion_status connect_to_daemon(plugin_app *app) {
    for (int attempt = 1; attempt <= CONNECT_ATTEMPTS && running; ++attempt) {
        if (onion_socket_transport_connect(&app->transport, &app->socket,
                                           ONION_PLUGIN_IPC_SOCKET_PATH) == ONION_OK) {
            app->transport_connected = 1;
            return ONION_OK;
        }
        if (attempt < CONNECT_ATTEMPTS) usleep(CONNECT_RETRY_US);
    }
    return ONION_E_IO;
}

static onion_status start_plugin(plugin_app *app) {
    onion_status status = connect_to_daemon(app);
    if (status != ONION_OK) return status;

    status = onion_client_init(&app->client, &app->transport);
    if (status != ONION_OK) return status;
    app->client_initialized = 1;

    status = onion_client_open_session(&app->client, &onion_plugin_descriptor);
    if (status == ONION_OK) status = onion_client_make_services(&app->client, &app->services);
    if (status != ONION_OK) return status;

    status = nc_ui_create(&app->settings.nc, &app->document);
    if (status == ONION_OK) {
        status = onion_ui_register(&app->services, app->document, &app->ui_handle);
    }
    return status;
}

static void stop_plugin(plugin_app *app) {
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
    if (app->client_initialized) onion_client_deinit(&app->client);
    if (app->transport_connected) onion_socket_transport_deinit(&app->transport);
}

static int run_event_loop(plugin_app *app) {
    int inject_ticks = INJECT_POLL_TICKS; /* check right away on start */
    int ui_ticks = 0;
    while (running) {
        if (app->settings.nc.renderer) poll_input(app);
        nm_hub_tick(&g_hub);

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

        if (app->settings.nc.renderer && ++inject_ticks >= INJECT_POLL_TICKS) {
            inject_ticks = 0;
            poll_renderer(app);
        }

        if (++ui_ticks >= UI_POLL_TICKS) {
            ui_ticks = 0;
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
    (void)nm_settings_load(PLUGIN_SETTINGS_PATH, &app.settings);
    fx_settings_defaults(&app.fx);
    app.fx.enabled = 0; /* effects stay off until the user switches them on */
    (void)fx_settings_load(NM_FX_SETTINGS_PATH, &app.fx);
    g_log_file = fopen(PLUGIN_LOG_PATH, "a");

    signal(SIGINT, request_stop);
    signal(SIGTERM, request_stop);
    signal(SIGPIPE, SIG_IGN);
    (void)syscall(SYS_thr_set_name, -1, "galaxymenu.elf");

    nc_platform_log("[%s] starting %s %s\n", PLUGIN_ID, PLUGIN_NAME, PLUGIN_VERSION);
    (void)mkdir("/data/OnionHEN", 0777);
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

    nc_app_init(&g_nitro, &app.settings.nc, NC_SHARED_DIR);
    nm_music_init(&g_music, NM_MUSIC_DIR, app.settings.volume, app.settings.repeat);
    nm_hub_init(&g_hub, &app.settings, &g_nitro, &app.fx, &g_music);
    /* A renderer left over from an earlier run compares sequence numbers:
     * start somewhere it has not seen. */
    app.screen.sequence = (uint32_t)time(NULL);
    render_and_publish(&app);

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
        exit_code = run_event_loop(&app);
    } else {
        nc_platform_log("[%s] startup failed: %s\n", PLUGIN_ID, onion_status_string(status));
    }

    stop_plugin(&app);
    nc_platform_log("[%s] stopped with exit_code=%d\n", PLUGIN_ID, exit_code);
    if (g_log_file) fclose(g_log_file);
    return exit_code;
}

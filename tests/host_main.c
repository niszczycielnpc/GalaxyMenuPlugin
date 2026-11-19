/*
 * Host harness: runs the real menu logic against a simulated ps5debug-NG
 * (tests/mock_ps5.py). Commands on stdin: key NAME | tick MS | wait | dump | quit
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "nc_app.h"

uint64_t nc_platform_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}
void nc_platform_sleep_ms(int ms) { usleep((useconds_t)ms * 1000); }
int nc_platform_pause(int pid, int stop) {
    printf("PLATFORM %s pid=%d\n", stop ? "stop" : "resume", pid);
    return 0;
}
void nc_platform_log(const char *format, ...) {
    va_list args;
    va_start(args, format);
    printf("LOG ");
    vprintf(format, args);
    va_end(args);
}

static const char *const k_keys[] = {"NONE", "COMBO", "UP", "DOWN", "LEFT", "RIGHT", "CROSS",
                                     "CIRCLE", "SQUARE", "TRIANGLE", "L1", "R1", "L2", "R2", "OPTIONS"};

static void dump(nc_app *app) {
    nc_screen_v1 screen;
    memset(&screen, 0, sizeof(screen));
    nc_app_render(app, &screen);
    printf("=== visible=%d title=[%s] sub=[%s]\n", screen.visible, screen.title, screen.subtitle);
    for (int i = 0; i < NC_ROWS; ++i) {
        const nc_row *r = &screen.rows[i];
        if (!r->c0[0] && !r->c1[0] && !r->c2[0]) continue;
        printf("%c%d %-46s | %-24s | %s\n", screen.selected == i ? '>' : ' ', r->style, r->c0, r->c1, r->c2);
    }
    printf("--- status(%d)=[%s] footer=[%s]\n", screen.status_style, screen.status, screen.footer);
    fflush(stdout);
}

int main(int argc, char **argv) {
    static nc_app app;
    static const char *dirs[2];
    nc_settings settings;
    char line[128];
    if (argc < 5) return 2;
    nc_debug_port = atoi(argv[1]);
    nc_loader_ports[0] = atoi(argv[2]);
    nc_loader_ports[1] = atoi(argv[2]);
    dirs[0] = argv[3];
    nc_loader_dirs[0] = dirs[0];
    nc_loader_dirs[1] = NULL;
    nc_settings_defaults(&settings);
    nc_app_init(&app, &settings, argv[4]);
    setvbuf(stdout, NULL, _IOLBF, 0);

    while (fgets(line, sizeof(line), stdin)) {
        line[strcspn(line, "\r\n")] = '\0';
        if (strncmp(line, "key ", 4) == 0) {
            int key = 0;
            for (int i = 0; i < (int)(sizeof(k_keys) / sizeof(k_keys[0])); ++i) {
                if (strcmp(line + 4, k_keys[i]) == 0) key = i;
            }
            nc_app_key(&app, key);
            nc_app_tick(&app);
        } else if (strncmp(line, "tick ", 5) == 0) {
            const uint64_t end = nc_platform_now_ms() + (uint64_t)atoi(line + 5);
            while (nc_platform_now_ms() < end) { nc_app_tick(&app); usleep(10000); }
        } else if (strcmp(line, "wait") == 0) {
            const uint64_t end = nc_platform_now_ms() + 60000;
            while (app.job_running && nc_platform_now_ms() < end) { nc_app_tick(&app); usleep(5000); }
            if (app.job_running) printf("TIMEOUT\n");
        } else if (strcmp(line, "dump") == 0) {
            dump(&app);
        } else if (strncmp(line, "set ", 4) == 0) {
            (void)sscanf(line + 4, "pause=%d skip=%d", &settings.pause, &settings.skip_slow);
        } else if (strcmp(line, "quit") == 0) {
            break;
        }
        printf("OK\n");
        fflush(stdout);
    }
    nc_app_shutdown(&app);
    printf("BYE\n");
    return 0;
}

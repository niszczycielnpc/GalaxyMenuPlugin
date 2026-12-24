/*
 * Prints what the renderer would put on screen for each tab, using the real
 * hub logic and view code; tests/preview.py turns that into pictures.
 *
 *   preview <out dir> <theme> <scale> <music dir>
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "nm_hub.h"
#include "nm_skin.h"
#include "nm_view.h"

uint64_t nc_platform_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}
void nc_platform_sleep_ms(int ms) { usleep((useconds_t)ms * 1000); }
int nc_platform_pause(int pid, int stop) { (void)pid; (void)stop; return 0; }
void nc_platform_log(const char *format, ...) { (void)format; }

int main(int argc, char **argv) {
    static nm_settings settings;
    static fx_settings fx;
    static nc_app nitro;
    static nm_music music;
    static nm_hub hub;
    static nm_screen_v1 screen;
    static nm_elem elems[NM_EL_COUNT];
    if (argc < 5) return 2;
    nm_settings_defaults(&settings);
    static char root[256];
    snprintf(root, sizeof(root), "%s/console", argv[1]);
    nm_elf_root = root;
    settings.theme = atoi(argv[2]);
    settings.scale = atoi(argv[3]);
    const int want_scene = argc > 5 ? atoi(argv[5]) : 0;
    const float anim_t = argc > 6 ? (float)atof(argv[6]) : 0.0f;
    settings.scene = want_scene;
    fx_settings_defaults(&fx);
    nc_app_init(&nitro, &settings.nc, argv[1]);
    nm_music_init(&music, argv[4], settings.volume, settings.repeat);
    nm_hub_init(&hub, &settings, &nitro, &fx, &music);
    nm_hub_key(&hub, NC_KEY_COMBO);
    nm_music_play(&music, 0);
    usleep(1300 * 1000);

    char dir[256];
    snprintf(dir, sizeof(dir), "%s/skin", argv[1]);
    const uint64_t start = nc_platform_now_ms();
    if (nm_skin_ensure(dir, nm_themes[settings.theme].rgb, settings.opacity) != 0) return 1;
    fprintf(stderr, "artwork: %u ms\n", (unsigned)(nc_platform_now_ms() - start));

    for (int tab = 0; tab < NM_TAB_COUNT; ++tab) {
        nm_live_v1 live;
        while (hub.tab != tab) nm_hub_key(&hub, NC_KEY_R2);
        if (tab != NM_TAB_SYSTEM && tab != NM_TAB_CREDITS && tab != NM_TAB_NITRO) nm_hub_key(&hub, NC_KEY_DOWN);
        nm_hub_live(&hub, &live);
        if (tab == NM_TAB_ELF && hub.elf.count > 1) hub.elf.files[1].state = NM_ELF_RUNNING;
        /* A PC has no console sensors: made-up readings, for the picture only. */
        hub.sys.cpu_temp = 61; hub.sys.soc_temp = 54; hub.sys.data_free_mb = 319800;
        snprintf(hub.sys.firmware, sizeof(hub.sys.firmware), "12.00");
        for (int i = 0; i < NM_HISTORY; ++i) hub.history[i] = (uint8_t)(52 + (i * 7 % 5) + i / 4);
        nm_hub_render(&hub, &screen);
        nm_view_build(&screen, &live, 1920, 1080, 1, anim_t, elems);
        printf("PAGE %d\n", tab);
        for (int i = 0; i < NM_EL_COUNT; ++i) {
            const nm_elem *e = &elems[i];
            if (!e->visible) continue;
            printf("%d|%d|%.2f|%.2f|%.2f|%.2f|%d|%d|%d|%d|%.2f|%s\n", e->kind, e->image, (double)e->x, (double)e->y, (double)e->w,
                   (double)e->h, e->rgba[0], e->rgba[1], e->rgba[2], e->rgba[3], (double)e->font, e->text);
        }
    }
    nm_music_shutdown(&music);
    return 0;
}

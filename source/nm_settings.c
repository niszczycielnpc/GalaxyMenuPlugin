#include "nm_settings.h"
#include "nm_fan.h"
#include "nm_proto.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const nm_theme nm_themes[NM_THEME_COUNT] = {
    {"Blue", {72, 160, 255}},   {"Green", {72, 208, 132}}, {"Red", {255, 96, 96}},
    {"Purple", {176, 128, 255}}, {"Orange", {255, 160, 64}}, {"Cyan", {64, 220, 230}},
    {"Pink", {255, 120, 190}},  {"White", {235, 235, 240}}};

void nm_settings_defaults(nm_settings *s) {
    memset(s, 0, sizeof(*s));
    nc_settings_defaults(&s->nc);
    s->theme = 5;
    s->scene = NM_SCENE_STANDARD;
    s->fan = NM_FAN_AUTO;
    s->scale = 100;
    s->opacity = 90;
    s->hide_mac = 1;
    s->volume = 60;
    s->repeat = NM_REPEAT_ALL;
    s->last_tab = 0;
    s->home_mode = NM_HOME_WINDOW;
    s->version = NM_SETTINGS_VERSION;
}

void nm_settings_clamp(nm_settings *s) {
    nc_settings_clamp(&s->nc);
    if (s->theme < 0 || s->theme >= NM_THEME_COUNT) s->theme = 1;
    if (s->scene < 0 || s->scene >= NM_SCENE_COUNT) s->scene = NM_SCENE_STANDARD;
    if (s->fan != NM_FAN_AUTO && (s->fan < NM_FAN_MIN || s->fan > NM_FAN_MAX)) s->fan = NM_FAN_AUTO;
    if (s->scale < NM_SCALE_MIN) s->scale = NM_SCALE_MIN;
    if (s->scale > NM_SCALE_MAX) s->scale = NM_SCALE_MAX;
    if (s->opacity < NM_OPACITY_MIN) s->opacity = NM_OPACITY_MIN;
    if (s->opacity > 100) s->opacity = 100;
    s->hide_mac = !!s->hide_mac;
    if (s->volume < 0) s->volume = 0;
    if (s->volume > 100) s->volume = 100;
    if (s->repeat < 0 || s->repeat >= NM_REPEAT_COUNT) s->repeat = NM_REPEAT_ALL;
    if (s->last_tab < 0) s->last_tab = 0;
    if (s->home_mode < 0 || s->home_mode >= NM_HOME_COUNT) s->home_mode = NM_HOME_TOOLBOX;
}

static const struct { const char *key; size_t offset; } k_fields[] = {
#define NC(name) {#name, offsetof(nm_settings, nc) + offsetof(nc_settings, name)}
#define NM(name) {#name, offsetof(nm_settings, name)}
    NC(renderer), NC(combo), NC(pause), NC(freeze_ms), NC(skip_slow),
    NM(theme), NM(scene), NM(fan), NM(scale), NM(opacity), NM(hide_mac), NM(volume), NM(repeat), NM(last_tab),
    NM(home_mode), NM(version),
#undef NC
#undef NM
};
#define FIELD_COUNT (sizeof(k_fields) / sizeof(k_fields[0]))

int nm_settings_load(const char *path, nm_settings *s) {
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    char line[128];
    s->version = 1; /* files from before 0.20 have no version line */
    while (fgets(line, sizeof(line), f)) {
        char *eq = strchr(line, '=');
        if (!eq || line[0] == '#' || line[0] == ';' || line[0] == '[') continue;
        *eq = '\0';
        for (size_t i = 0; i < FIELD_COUNT; ++i) {
            if (strcmp(line, k_fields[i].key) == 0) {
                *(int *)((char *)s + k_fields[i].offset) = atoi(eq + 1);
                break;
            }
        }
    }
    fclose(f);
    if (s->version < 2) {
        /* 0.20: the menu works on the home screen and has a new look. Move the old
         * defaults along, keep anything the user picked. */
        if (s->home_mode == NM_HOME_TOOLBOX) s->home_mode = NM_HOME_WINDOW;
        if (s->theme == 1) s->theme = 5;
        if (s->opacity == 95) s->opacity = 90;
    }
    if (s->version < 3 && s->last_tab >= 4) ++s->last_tab; /* 0.30: ELF Loader was put in after Music */
    if (s->version < 4 && s->last_tab >= 7) ++s->last_tab; /* 0.45: Themes was put in before Credits */
    if (s->version < 5 && s->last_tab >= 6) ++s->last_tab; /* 0.45: Processes was put in after System */
    s->version = NM_SETTINGS_VERSION;
    nm_settings_clamp(s);
    return 0;
}

int nm_settings_save(const char *path, const nm_settings *s) {
    char tmp[256];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = fopen(tmp, "w");
    if (!f) return -1;
    for (size_t i = 0; i < FIELD_COUNT; ++i) {
        fprintf(f, "%s=%d\n", k_fields[i].key, *(const int *)((const char *)s + k_fields[i].offset));
    }
    if (fclose(f) != 0) { remove(tmp); return -1; }
    if (rename(tmp, path) != 0) { remove(tmp); return -1; }
    return 0;
}

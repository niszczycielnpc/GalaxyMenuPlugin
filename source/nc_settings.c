#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nc_app.h"

void nc_settings_defaults(nc_settings *s) {
    s->renderer = 1;
    s->combo = NC_COMBO_L1_R1_TOUCHPAD;
    s->pause = 1;
    s->freeze_ms = 100;
    s->skip_slow = 1;
}

void nc_settings_clamp(nc_settings *s) {
    s->renderer = !!s->renderer;
    s->pause = !!s->pause;
    s->skip_slow = !!s->skip_slow;
    if (s->combo < 0 || s->combo >= NC_COMBO_COUNT) s->combo = NC_COMBO_L1_R1_TOUCHPAD;
    if (s->freeze_ms < 30) s->freeze_ms = 30;
    if (s->freeze_ms > 1000) s->freeze_ms = 1000;
}

static const struct { const char *key; size_t offset; } k_fields[] = {
#define F(name) {#name, offsetof(nc_settings, name)}
    F(renderer), F(combo), F(pause), F(freeze_ms), F(skip_slow),
#undef F
};

int nc_settings_load(const char *path, nc_settings *s) {
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    char line[128];
    while (fgets(line, sizeof(line), f)) {
        char *eq = strchr(line, '=');
        if (!eq || line[0] == '#' || line[0] == ';' || line[0] == '[') continue;
        *eq = '\0';
        for (size_t i = 0; i < sizeof(k_fields) / sizeof(k_fields[0]); ++i) {
            if (strcmp(line, k_fields[i].key) == 0) {
                *(int *)((char *)s + k_fields[i].offset) = atoi(eq + 1);
                break;
            }
        }
    }
    fclose(f);
    nc_settings_clamp(s);
    return 0;
}

int nc_settings_save(const char *path, const nc_settings *s) {
    char tmp[256];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = fopen(tmp, "w");
    if (!f) return -1;
    for (size_t i = 0; i < sizeof(k_fields) / sizeof(k_fields[0]); ++i) {
        fprintf(f, "%s=%d\n", k_fields[i].key,
                *(const int *)((const char *)s + k_fields[i].offset));
    }
    if (fclose(f) != 0) { remove(tmp); return -1; }
    if (rename(tmp, path) != 0) { remove(tmp); return -1; }
    return 0;
}

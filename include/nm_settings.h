/* Galaxy menu settings: the Nitro Cheats block plus appearance, system and music. */
#pragma once

#include "nc_app.h"

enum { NM_REPEAT_OFF, NM_REPEAT_ALL, NM_REPEAT_ONE, NM_REPEAT_SHUFFLE, NM_REPEAT_COUNT };

#define NM_THEME_COUNT 8
#define NM_SCALE_MIN 70
#define NM_SCALE_MAX 130
#define NM_OPACITY_MIN 50
#define NM_SETTINGS_VERSION 5

typedef struct nm_theme { const char *name; uint8_t rgb[3]; } nm_theme;
extern const nm_theme nm_themes[NM_THEME_COUNT];

typedef struct nm_settings {
    nc_settings nc;  /* renderer, combo, pause, freeze_ms, skip_slow (Nitro Cheats) */
    int theme;       /* index into nm_themes (accent colour) */
    int scene;       /* NM_SCENE_* (nm_proto.h): animated background theme */
    int fan;         /* fan threshold in Celsius, 0 = automatic (nm_fan.h) */
    int scale;       /* window size in percent */
    int opacity;     /* window background opacity in percent */
    int hide_mac;    /* show the MAC address as xx:xx:xx:**:**:** in this menu */
    int volume;      /* music volume, 0..100 */
    int repeat;      /* NM_REPEAT_* */
    int last_tab;    /* tab shown when the menu opens */
    int home_mode;   /* NM_HOME_* (nm_proto.h) */
    int version;     /* layout of the saved file: NM_SETTINGS_VERSION */
} nm_settings;

void nm_settings_defaults(nm_settings *s);
void nm_settings_clamp(nm_settings *s);
int nm_settings_load(const char *path, nm_settings *s);
int nm_settings_save(const char *path, const nm_settings *s);

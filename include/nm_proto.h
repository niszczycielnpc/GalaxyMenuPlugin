/*
 * Shared between the plugin process and the ShellUI renderer module.
 * The plugin publishes the whole galaxy menu window (screen.bin); the renderer
 * draws it centred on the screen and reports pad presses back (input.bin, the
 * nc_input_v1 record from nc_proto.h). Screen effects use fx.bin (fx_state.h).
 * Records are fixed little-endian and replaced atomically with rename().
 */
#pragma once

#include <stdint.h>

#include "nc_proto.h"

#define NM_SCREEN_MAGIC 0x4353494Du /* "MICS" */
#define NM_SCREEN_VERSION 6u

/* Background theme selected on the Themes tab. Standard is the current look, untouched. */
enum { NM_SCENE_STANDARD = 0, NM_SCENE_WAIFU, NM_SCENE_FIREWORKS, NM_SCENE_SNOW, NM_SCENE_COUNT };
#define NM_SKIN_NONE 0xffffffffu
#define NM_TABS 10
#define NM_TAB_NAME 16
#define NM_EQ_BANDS 14
#define NM_HISTORY 30    /* temperature samples in the graph */
#define NM_SIDE_LINES 7

/* How a row is drawn. */
enum { NM_ROW_NONE = 0, NM_ROW_TEXT, NM_ROW_ITEM, NM_ROW_TOGGLE, NM_ROW_SLIDER };

typedef struct nm_screen_v1 {
    uint32_t magic;
    uint32_t version;
    uint32_t size;
    uint32_t sequence;     /* bumped on every publish */
    uint8_t visible;       /* 0: nothing is drawn, only the combo is watched */
    uint8_t combo;         /* NC_COMBO_* */
    uint8_t selected;      /* highlighted row, 0xFF for none */
    uint8_t status_style;  /* NC_STYLE_* of the status line */
    uint8_t tab_count;     /* tabs shown in the bar, 0..NM_TABS */
    uint8_t tab_selected;
    uint8_t scale_pct;     /* window size, 70..130 */
    uint8_t opacity_pct;   /* window background opacity, 50..100 */
    uint8_t theme[3];      /* accent colour r, g, b */
    uint8_t hen;           /* NM_HEN_* (nm_hen.h) */
    uint8_t scene;         /* NM_SCENE_*: background theme (standard, waifu, fireworks, snow) */
    uint8_t home_mode;     /* NM_HOME_*: what the combo does on the home screen */
    uint8_t home_search;   /* bumped to look for the home screen layer again */
    uint8_t volume;        /* music volume, percent */
    uint8_t music_pct;     /* position in the track, percent */
    uint32_t skin;         /* artwork set in skin/, 0 while it is being drawn, NM_SKIN_NONE: there is none */
    uint32_t audio_port;   /* where to fetch the music (nm_audio.h), 0: nothing to play */
    uint8_t row_kind[NC_ROWS];  /* NM_ROW_* */
    uint8_t row_value[NC_ROWS]; /* toggle 0/1, slider percent */
    uint8_t gauge[2];           /* CPU / SoC temperature, 0..10 */
    uint8_t history[NM_HISTORY]; /* CPU degrees C, oldest first, 0 = none */
    char gauge_text[2][8];
    char side[NM_SIDE_LINES][32];
    char info_title[3][24];
    char info[3][3][48];
    char tabs[NM_TABS][NM_TAB_NAME];
    char title[64];
    char subtitle[112];
    char status[128];
    char footer[160];
    nc_row rows[NC_ROWS];
} nm_screen_v1;

/* Equalizer bars: changes many times a second, so it has its own small file. */
#define NM_LIVE_MAGIC 0x56494C4Du /* "MLIV" */
typedef struct nm_live_v1 {
    uint32_t magic;
    uint8_t playing;
    uint8_t reserved;
    uint8_t eq[NM_EQ_BANDS];
} nm_live_v1;

enum { NM_HOME_TOOLBOX = 0, /* open the plugin's Toolbox page (works on the home screen) */
       NM_HOME_WINDOW = 1,  /* draw the window over the home screen */
       NM_HOME_OFF = 2,     /* the combo does nothing on the home screen */
       NM_HOME_COUNT };

/* Set by CMake for each build: the plugin and its renderer always carry the same tag. */
#ifndef NM_BUILD_TAG
#define NM_BUILD_TAG "dev"
#endif

/* onion_ready marker holding the pid of the ShellUI instance that has a renderer.
 * The build tag is part of the name, so a new plugin build loads its own renderer
 * without a console restart; the old renderer retires when renderer.want changes. */
#define NM_READY_NAME "galaxymenu_r_" NM_BUILD_TAG
/* Same, with "_wait" added: a renderer is loaded and waits for the HEN's hooks. */
#define NM_WAIT_NAME NM_READY_NAME "_wait"
#define NM_WANT_FILE "renderer.want"

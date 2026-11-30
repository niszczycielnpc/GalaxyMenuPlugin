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
#define NM_SCREEN_VERSION 3u
#define NM_TABS 8
#define NM_TAB_NAME 16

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
    uint8_t theme[4];      /* accent colour r, g, b, unused */
    uint8_t home_mode;     /* NM_HOME_*: what the combo does on the home screen */
    uint8_t reserved[3];
    char tabs[NM_TABS][NM_TAB_NAME];
    char title[64];
    char subtitle[112];
    char status[128];
    char footer[160];
    nc_row rows[NC_ROWS];
} nm_screen_v1;

enum { NM_HOME_TOOLBOX = 0, /* open the plugin's Toolbox page (works on the home screen) */
       NM_HOME_WINDOW = 1,  /* draw the window on the root container (experimental) */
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
#define NM_WANT_FILE "renderer.want"

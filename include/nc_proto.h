/*
 * Shared between the plugin process and the ShellUI renderer module.
 * The plugin publishes what the in-game menu shows (screen.bin); the renderer
 * draws it and reports pad input back (input.bin). Both are small fixed
 * little-endian records replaced atomically with rename().
 */
#pragma once

#include <stdint.h>

#define NC_SCREEN_MAGIC 0x5352544Eu /* "NTRS" */
#define NC_SCREEN_VERSION 1u
#define NC_ROWS 12

enum {
    NC_STYLE_NORMAL = 0,
    NC_STYLE_DIM,    /* disabled / secondary */
    NC_STYLE_ACCENT, /* actions, frozen values */
    NC_STYLE_WARN    /* errors */
};

enum { NC_COMBO_OFF, NC_COMBO_L1_R1_TOUCHPAD, NC_COMBO_L2_R2_OPTIONS, NC_COMBO_L3_R3_TOUCHPAD,
       NC_COMBO_L3_R3, NC_COMBO_COUNT };

typedef struct nc_row {
    uint8_t style; /* NC_STYLE_* */
    uint8_t reserved[3];
    char c0[64]; /* left column */
    char c1[44]; /* middle column */
    char c2[28]; /* right column */
} nc_row;

typedef struct nc_screen_v1 {
    uint32_t magic;
    uint32_t version;
    uint32_t size;
    uint32_t sequence;    /* bumped on every publish */
    uint8_t visible;      /* 0: nothing is drawn, only the combo is watched */
    uint8_t combo;        /* NC_COMBO_* */
    uint8_t selected;     /* highlighted row, 0xFF for none */
    uint8_t status_style; /* NC_STYLE_* of the status line */
    char title[64];
    char subtitle[112];
    char status[128];
    char footer[160];
    nc_row rows[NC_ROWS];
} nc_screen_v1;

#define NC_INPUT_MAGIC 0x4E49544Eu /* "NTIN" */
#define NC_INPUT_VERSION 1u
#define NC_INPUT_RING 32

enum {
    NC_KEY_NONE = 0,
    NC_KEY_COMBO, /* the open/close combo */
    NC_KEY_UP, NC_KEY_DOWN, NC_KEY_LEFT, NC_KEY_RIGHT,
    NC_KEY_CROSS, NC_KEY_CIRCLE, NC_KEY_SQUARE, NC_KEY_TRIANGLE,
    NC_KEY_L1, NC_KEY_R1, NC_KEY_L2, NC_KEY_R2, NC_KEY_OPTIONS
};

typedef struct nc_input_v1 {
    uint32_t magic;
    uint32_t version;
    uint32_t session; /* changes when a new renderer instance starts */
    uint32_t count;   /* events written so far; event i sits in events[i % NC_INPUT_RING] */
    uint16_t events[NC_INPUT_RING];
} nc_input_v1;

/* onion_ready marker holding the pid of the ShellUI instance that has a renderer. */
#define NC_READY_NAME "nitro_renderer_v1"

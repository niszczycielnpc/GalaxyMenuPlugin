/*
 * What the menu window looks like: every image, bar and text with its place,
 * colour and content, worked out from the record the plugin publishes. Plain C
 * with no platform calls, shared by the renderer inside the system UI, the
 * artwork generator and the preview tool, so all three always agree.
 *
 * Positions are design units: 1 unit = 1 pixel on a 1920 x 1080 screen at 100 %.
 */
#pragma once

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "nm_proto.h"

#define NM_VIEW_TABS 8
#define NM_W 1420.0f
#define NM_H 800.0f

#define NM_TAB_W 170.0f
#define NM_TAB_H 56.0f
#define NM_MAIN_X 0.0f
#define NM_MAIN_Y 76.0f
#define NM_MAIN_W 1040.0f
#define NM_MAIN_H 662.0f
#define NM_INFO_X 1062.0f
#define NM_INFO_Y 92.0f
#define NM_INFO_W 358.0f
#define NM_INFO_H 612.0f
#define NM_FOOT_Y 752.0f
#define NM_FOOT_H 48.0f

#define NM_ROW_X 232.0f
#define NM_ROW_Y 142.0f
#define NM_ROW_W 788.0f
#define NM_ROW_H 46.0f
#define NM_ROW_BOX 41.0f
#define NM_SWITCH_W 52.0f
#define NM_SWITCH_H 26.0f
#define NM_EMBLEM 156.0f
#define NM_GAUGE 96.0f
#define NM_GAUGE_Y 284.0f
#define NM_GAUGE_LEVELS 10
#define NM_GRAPH_X 1088.0f
#define NM_GRAPH_Y 566.0f
#define NM_GRAPH_W 306.0f
#define NM_GRAPH_H 86.0f
#define NM_HUD_W 120.0f
#define NM_HUD_H 940.0f

enum { NM_ICON_MAIN, NM_ICON_NITRO, NM_ICON_FX, NM_ICON_MUSIC, NM_ICON_ELF, NM_ICON_SYSTEM, NM_ICON_SETTINGS, NM_ICON_CREDITS };

/* Artwork files, in the order they are numbered. */
enum { NM_IMG_BASE, NM_IMG_HUD_L, NM_IMG_HUD_R, NM_IMG_ROW, NM_IMG_ROW_SEL, NM_IMG_ON, NM_IMG_OFF, NM_IMG_TAB,
       NM_IMG_EMBLEM = NM_IMG_TAB + NM_VIEW_TABS,
       NM_IMG_GAUGE = NM_IMG_EMBLEM + NM_VIEW_TABS,
       NM_IMG_COUNT = NM_IMG_GAUGE + NM_GAUGE_LEVELS + 1 };

static inline float nm_tab_x(int i) { return (float)i * (NM_TAB_W + (NM_W - NM_TAB_W * NM_VIEW_TABS) / (NM_VIEW_TABS - 1)); }
static inline float nm_info_y(int section) { return section == 0 ? 112.0f : section == 1 ? 262.0f : 466.0f; }

/* Drawing size and the margin around it that holds the glow. */
static inline void nm_image_size(int image, float *w, float *h, float *margin) {
    *margin = 20;
    if (image == NM_IMG_BASE) { *w = NM_W; *h = NM_H; *margin = 26; }
    else if (image == NM_IMG_HUD_L || image == NM_IMG_HUD_R) { *w = NM_HUD_W; *h = NM_HUD_H; *margin = 0; }
    else if (image == NM_IMG_ROW) { *w = NM_ROW_W; *h = NM_ROW_BOX; *margin = 2; }
    else if (image == NM_IMG_ROW_SEL) { *w = NM_ROW_W; *h = NM_ROW_BOX; }
    else if (image == NM_IMG_ON || image == NM_IMG_OFF) { *w = NM_SWITCH_W; *h = NM_SWITCH_H; *margin = 12; }
    else if (image < NM_IMG_EMBLEM) { *w = NM_TAB_W; *h = NM_TAB_H; }
    else if (image < NM_IMG_GAUGE) { *w = *h = NM_EMBLEM; *margin = 0; }
    else { *w = *h = NM_GAUGE; *margin = 0; }
}

/* The second accent: warm orange, or cyan when the theme itself is warm. */
static inline void nm_second_color(const uint8_t t[3], uint8_t out[3]) {
    static const uint8_t warm[3] = {255, 110, 48}, cool[3] = {64, 220, 230};
    memcpy(out, t[0] > 200 && t[1] < 200 && t[2] < 120 ? cool : warm, 3);
}

/* ---- elements ---- */

enum { NM_E_IMAGE, NM_E_PANEL, NM_E_TEXT };

typedef struct nm_elem {
    uint8_t kind;    /* NM_E_* */
    uint8_t visible;
    uint8_t image;   /* NM_IMG_* */
    uint8_t rgba[4]; /* panel fill or text colour */
    float x, y, w, h; /* screen pixels */
    float font;       /* text size in pixels */
    char text[164];
} nm_elem;

enum {
    NM_EL_BACK0, NM_EL_BACK1, NM_EL_BACK2, /* plain backgrounds, only when images cannot be used */
    NM_EL_HUD_L, NM_EL_HUD_R, NM_EL_BASE,
    NM_EL_TAB,
    NM_EL_EMBLEM = NM_EL_TAB + NM_VIEW_TABS,
    NM_EL_ROW = NM_EL_EMBLEM + NM_VIEW_TABS,
    NM_EL_ROW_SEL = NM_EL_ROW + NC_ROWS,
    NM_EL_TRACK,
    NM_EL_FILL = NM_EL_TRACK + NC_ROWS,
    NM_EL_KNOB = NM_EL_FILL + NC_ROWS,
    NM_EL_ON = NM_EL_KNOB + NC_ROWS,
    NM_EL_OFF = NM_EL_ON + NC_ROWS,
    NM_EL_GAUGE = NM_EL_OFF + NC_ROWS, /* two gauges, one image per level each */
    NM_EL_EQ = NM_EL_GAUGE + 2 * (NM_GAUGE_LEVELS + 1),
    NM_EL_GRAPH = NM_EL_EQ + NM_EQ_BANDS,
    NM_EL_MUSIC_TRACK = NM_EL_GRAPH + NM_HISTORY,
    NM_EL_MUSIC_FILL, NM_EL_VOL_TRACK, NM_EL_VOL_FILL,
    NM_EL_T_TITLE, NM_EL_T_SUB, NM_EL_T_STATUS, NM_EL_T_FOOT,
    NM_EL_T_TAB,
    NM_EL_T_ROW = NM_EL_T_TAB + NM_VIEW_TABS, /* three per row */
    NM_EL_T_SIDE = NM_EL_T_ROW + NC_ROWS * 3,
    NM_EL_T_CPU = NM_EL_T_SIDE + NM_SIDE_LINES, NM_EL_T_SOC,
    NM_EL_T_INFO_TITLE,
    NM_EL_T_INFO = NM_EL_T_INFO_TITLE + 3,
    NM_EL_COUNT = NM_EL_T_INFO + 9
};

typedef struct nm_frame { float x, y, k; } nm_frame; /* window origin and pixels per unit */

static inline nm_frame nm_view_frame(const nm_screen_v1 *s, float W, float H) {
    const int pct = s->scale_pct < 70 ? 70 : s->scale_pct > 130 ? 130 : s->scale_pct;
    float k = H / 1080.0f * (float)pct / 100.0f;
    if (k > H * 0.95f / NM_H) k = H * 0.95f / NM_H; /* never leave the screen */
    if (k > W * 0.95f / NM_W) k = W * 0.95f / NM_W;
    const nm_frame f = {(W - NM_W * k) / 2, (H - NM_H * k) / 2, k};
    return f;
}

static inline void nm_put(nm_elem *e, const nm_frame *f, int kind, int visible, float x, float y, float w, float h,
                          const uint8_t *rgb, uint8_t a) {
    e->kind = (uint8_t)kind;
    e->visible = (uint8_t)(visible != 0);
    e->x = f->x + x * f->k; e->y = f->y + y * f->k;
    e->w = w * f->k; e->h = h * f->k;
    if (rgb) memcpy(e->rgba, rgb, 3);
    e->rgba[3] = a;
}

static inline void nm_put_image(nm_elem *e, const nm_frame *f, int image, int visible, float x, float y) {
    float w, h, m;
    nm_image_size(image, &w, &h, &m);
    nm_put(e, f, NM_E_IMAGE, visible, x - m, y - m, w + 2 * m, h + 2 * m, NULL, 255);
    e->image = (uint8_t)image;
}

/* Text is centred vertically in a box of height h. */
static inline void nm_put_text(nm_elem *e, const nm_frame *f, const char *text, float x, float y, float w, float h,
                               float size, const uint8_t *rgb) {
    nm_put(e, f, NM_E_TEXT, text[0] != '\0', x, y + (h - size * 1.3f) / 2, w, size * 1.5f, rgb, 255);
    e->font = size * f->k;
    snprintf(e->text, sizeof(e->text), "%s", text);
}

/* Fills out[NM_EL_COUNT], in drawing order. images = 0: draw without artwork. */
static inline void nm_view_build(const nm_screen_v1 *s, const nm_live_v1 *live, float W, float H, int images, nm_elem *out) {
    const nm_frame frame = nm_view_frame(s, W, H);
    const nm_frame *f = &frame;
    static const uint8_t white[3] = {240, 244, 250}, dim[3] = {146, 160, 178}, warn[3] = {255, 160, 80};
    static const uint8_t ink[3] = {10, 15, 24}, groove[3] = {44, 60, 78};
    uint8_t accent[3], second[3];
    nm_second_color(s->theme, second);
    for (int i = 0; i < 3; ++i) accent[i] = (uint8_t)(s->theme[i] + (255 - s->theme[i]) / 5); /* readable as text */
    const uint8_t *const styles[4] = {white, dim, accent, warn};
    memset(out, 0, sizeof(*out) * NM_EL_COUNT);

    const int through = 100 - s->opacity_pct; /* squared: the PS5 blends in linear light (see nm_skin.c) */
    const uint8_t back = (uint8_t)(255 - through * through * 255 / 10000);
    nm_put(&out[NM_EL_BACK0], f, NM_E_PANEL, !images, 0, 0, NM_W, 738, ink, back);
    nm_put(&out[NM_EL_BACK1], f, NM_E_PANEL, !images, 0, NM_FOOT_Y, NM_W, NM_FOOT_H, ink, back);
    nm_put(&out[NM_EL_BACK2], f, NM_E_PANEL, !images, nm_tab_x(s->tab_selected), 0, NM_TAB_W, NM_TAB_H, s->theme, 110);
    nm_put_image(&out[NM_EL_BASE], f, NM_IMG_BASE, images, 0, 0);

    /* The brackets hug the screen edges, whatever the window size; no room beside a big window. */
    for (int i = 0; i < 2; ++i) {
        nm_elem *e = &out[NM_EL_HUD_L + i];
        const float k = H / 1080.0f;
        nm_put_image(e, f, NM_IMG_HUD_L + i, images && f->x > 130 * k, 0, 0);
        e->w = NM_HUD_W * k; e->h = NM_HUD_H * k;
        e->x = i ? W - e->w - 12 * k : 12 * k;
        e->y = (H - e->h) / 2;
    }

    for (int i = 0; i < NM_VIEW_TABS; ++i) {
        const int on = i == s->tab_selected;
        nm_put_image(&out[NM_EL_TAB + i], f, NM_IMG_TAB + i, images && on, nm_tab_x(i), 0);
        nm_put_image(&out[NM_EL_EMBLEM + i], f, NM_IMG_EMBLEM + i, images && on, 32, 108);
        char name[NM_TAB_NAME] = "";
        for (int c = 0; i < s->tab_count && c < NM_TAB_NAME - 1 && s->tabs[i][c]; ++c) {
            const char ch = s->tabs[i][c];
            name[c] = (char)(ch >= 'a' && ch <= 'z' ? ch - 'a' + 'A' : ch);
            name[c + 1] = '\0';
        }
        nm_put_text(&out[NM_EL_T_TAB + i], f, name, nm_tab_x(i) + 42, 0, NM_TAB_W - 44, NM_TAB_H, 16, on ? white : dim);
    }

    nm_put_text(&out[NM_EL_T_TITLE], f, s->title, NM_ROW_X, 84, 780, 34, 25, white);
    nm_put_text(&out[NM_EL_T_SUB], f, s->subtitle, NM_ROW_X, 114, 780, 24, 16, dim);
    nm_put_text(&out[NM_EL_T_STATUS], f, s->status, NM_ROW_X, 698, 780, 30, 19, styles[s->status_style & 3]);
    nm_put_text(&out[NM_EL_T_FOOT], f, s->footer, 24, NM_FOOT_Y, NM_W - 48, NM_FOOT_H, 18, dim);

    for (int r = 0; r < NC_ROWS; ++r) {
        const nc_row *row = &s->rows[r];
        const int kind = s->row_kind[r];
        const float y = NM_ROW_Y + (float)r * NM_ROW_H, mid = y + NM_ROW_BOX / 2;
        const int slider = kind == NM_ROW_SLIDER, toggle = kind == NM_ROW_TOGGLE;
        nm_put_image(&out[NM_EL_ROW + r], f, NM_IMG_ROW, images && kind > NM_ROW_TEXT && r != s->selected, NM_ROW_X, y);
        const float sx = NM_ROW_X + NM_ROW_W - 16 - NM_SWITCH_W, sy = mid - NM_SWITCH_H / 2;
        nm_put_image(&out[NM_EL_ON + r], f, NM_IMG_ON, images && toggle && s->row_value[r], sx, sy);
        nm_put_image(&out[NM_EL_OFF + r], f, NM_IMG_OFF, images && toggle && !s->row_value[r], sx, sy);

        const float tx = NM_ROW_X + 410, tw = 270, v = (float)(s->row_value[r] > 100 ? 100 : s->row_value[r]) / 100.0f;
        nm_put(&out[NM_EL_TRACK + r], f, NM_E_PANEL, slider, tx, mid - 2.5f, tw, 5, groove, 255);
        nm_put(&out[NM_EL_FILL + r], f, NM_E_PANEL, slider && v > 0, tx, mid - 2.5f, tw * v, 5, second, 255);
        nm_put(&out[NM_EL_KNOB + r], f, NM_E_PANEL, slider, tx + tw * v - 4, mid - 9, 8, 18, white, 255);

        const int wide = !row->c1[0] && !row->c2[0] && !slider && !toggle;
        const char *c1 = row->c1, *c2 = row->c2;
        if (slider) { c2 = row->c1[0] ? row->c1 : row->c2; c1 = ""; } /* the number moves to the end */
        if (toggle && !images) c1 = s->row_value[r] ? "On" : "Off";
        const uint8_t *col = styles[row->style & 3];
        const uint8_t *value = row->style == NC_STYLE_NORMAL ? accent : col;
        nm_put_text(&out[NM_EL_T_ROW + r * 3], f, row->c0, NM_ROW_X + 18, y, wide ? 754 : 388, NM_ROW_BOX, 19, col);
        nm_put_text(&out[NM_EL_T_ROW + r * 3 + 1], f, c1, NM_ROW_X + 410, y, c2[0] ? 226 : 364, NM_ROW_BOX, 19, value);
        nm_put_text(&out[NM_EL_T_ROW + r * 3 + 2], f, c2, NM_ROW_X + (slider ? 694 : 640), y, slider ? 90 : 142, NM_ROW_BOX, 18, slider ? value : dim);
    }
    nm_put_image(&out[NM_EL_ROW_SEL], f, NM_IMG_ROW_SEL, images && s->selected < NC_ROWS, NM_ROW_X,
                 NM_ROW_Y + (float)(s->selected < NC_ROWS ? s->selected : 0) * NM_ROW_H);
    if (!images) nm_put(&out[NM_EL_ROW_SEL], f, NM_E_PANEL, s->selected < NC_ROWS, NM_ROW_X,
                        NM_ROW_Y + (float)(s->selected < NC_ROWS ? s->selected : 0) * NM_ROW_H, NM_ROW_W, NM_ROW_BOX, s->theme, 80);

    /* Side column: temperatures, volume, a few facts. */
    for (int g = 0; g < 2; ++g) {
        const float gx = 10 + (float)g * 102;
        for (int l = 0; l <= NM_GAUGE_LEVELS; ++l) {
            nm_put_image(&out[NM_EL_GAUGE + g * (NM_GAUGE_LEVELS + 1) + l], f, NM_IMG_GAUGE + l, images && l == s->gauge[g], gx, NM_GAUGE_Y);
        }
        nm_put_text(&out[NM_EL_T_CPU + g], f, s->gauge_text[g], gx + 31, NM_GAUGE_Y, 50, NM_GAUGE, 21, white);
    }
    static const float side_y[NM_SIDE_LINES] = {380, 380, 424, 496, 524, 552, 580};
    for (int i = 0; i < NM_SIDE_LINES; ++i) {
        nm_put_text(&out[NM_EL_T_SIDE + i], f, s->side[i], i == 0 ? 42 : i == 1 ? 144 : 20, side_y[i], i < 2 ? 60 : 190, 26,
                    i < 3 ? 16 : 15, i < 3 ? white : dim);
    }
    const float vol = (float)(s->volume > 100 ? 100 : s->volume) / 100.0f;
    nm_put(&out[NM_EL_VOL_TRACK], f, NM_E_PANEL, 1, 20, 458, 180, 5, groove, 255);
    nm_put(&out[NM_EL_VOL_FILL], f, NM_E_PANEL, vol > 0, 20, 458, 180 * vol, 5, s->theme, 255);

    /* Info panel. */
    for (int i = 0; i < 3; ++i) {
        const float y = nm_info_y(i);
        nm_put_text(&out[NM_EL_T_INFO_TITLE + i], f, s->info_title[i], NM_INFO_X + 76, y - 2, 270, 28, 19, accent);
        for (int l = 0; l < 3; ++l) {
            nm_put_text(&out[NM_EL_T_INFO + i * 3 + l], f, s->info[i][l], NM_INFO_X + 76, y + 28 + (float)l * 27, 272, 26, 17, l ? dim : white);
        }
    }
    const float ex = NM_INFO_X + 78, eb = nm_info_y(1) + 150;
    for (int i = 0; i < NM_EQ_BANDS; ++i) {
        const float level = live && live->playing ? (float)live->eq[i] / 255.0f : 0, bar = 4 + 50 * level;
        nm_put(&out[NM_EL_EQ + i], f, NM_E_PANEL, 1, ex + (float)i * 18, eb - bar, 12, bar, i < NM_EQ_BANDS / 2 ? s->theme : second, 235);
    }
    const float mp = (float)(s->music_pct > 100 ? 100 : s->music_pct) / 100.0f;
    nm_put(&out[NM_EL_MUSIC_TRACK], f, NM_E_PANEL, 1, NM_INFO_X + 24, eb + 16, 310, 4, groove, 255);
    nm_put(&out[NM_EL_MUSIC_FILL], f, NM_E_PANEL, mp > 0, NM_INFO_X + 24, eb + 16, 310 * mp, 4, second, 255);
    const float step = NM_GRAPH_W / NM_HISTORY;
    for (int i = 0; i < NM_HISTORY; ++i) {
        const int t = s->history[i]; /* degrees; the graph runs from 30 to 90 */
        float v = t ? (float)(t - 30) / 60.0f : 0;
        v = v < 0.03f ? 0.03f : v > 1 ? 1 : v;
        nm_put(&out[NM_EL_GRAPH + i], f, NM_E_PANEL, t != 0, NM_GRAPH_X + (float)i * step, NM_GRAPH_Y + NM_GRAPH_H * (1 - v), step - 3,
               NM_GRAPH_H * v, t >= 75 ? warn : s->theme, 225);
    }
}

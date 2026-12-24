/*
 * Draws the menu's artwork (neon frames, tabs, icons, switches, gauges) in
 * software and saves it as PNG files, in the colours the user picked. The
 * renderer inside the system UI shows them as image widgets.
 *
 * Everything is a signed distance field: one distance per pixel gives an
 * antialiased edge, a stroke and a glow at once. No artwork files are needed.
 *
 * Memory is tight for a plugin process, so an image is never held as a whole:
 * it is drawn, compressed and written in bands of BAND_ROWS lines (under 1 MB).
 */
#include "nm_skin.h"
#include "nm_theme_data.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "nm_view.h"

typedef struct canvas { int w, h; float ox, oy; float *px; } canvas; /* premultiplied RGBA, 0..1 */
typedef struct rgb { float r, g, b; } rgb;
typedef struct pt { float x, y; } pt;
#define BAND_ROWS 16

static float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }
static float minf(float a, float b) { return a < b ? a : b; }
static float maxf(float a, float b) { return a > b ? a : b; }

static void over(float *p, rgb c, float a) {
    if (a <= 0) return;
    if (a > 1) a = 1;
    const float k = 1 - a;
    p[0] = c.r * a + p[0] * k; p[1] = c.g * a + p[1] * k; p[2] = c.b * a + p[2] * k; p[3] = a + p[3] * k;
}

/* Light: adds colour, and just enough coverage to keep the pixel valid. */
static void glow(float *p, rgb c, float a) {
    if (a <= 0.003f) return;
    p[0] = minf(1, p[0] + c.r * a); p[1] = minf(1, p[1] + c.g * a); p[2] = minf(1, p[2] + c.b * a);
    p[3] = minf(1, maxf(p[3], maxf(p[0], maxf(p[1], p[2]))));
}

typedef struct area { int x0, y0, x1, y1; } area;
static area clip(const canvas *c, float x0, float y0, float x1, float y1) {
    area a = {(int)floorf(x0 - c->ox), (int)floorf(y0 - c->oy), (int)ceilf(x1 - c->ox), (int)ceilf(y1 - c->oy)};
    if (a.x0 < 0) a.x0 = 0;
    if (a.y0 < 0) a.y0 = 0;
    if (a.x1 > c->w) a.x1 = c->w;
    if (a.y1 > c->h) a.y1 = c->h;
    return a;
}
#define EACH(c, a) for (int iy = (a).y0; iy < (a).y1; ++iy) for (int ix = (a).x0; ix < (a).x1; ++ix)
#define PX(c) (&(c)->px[((size_t)iy * (size_t)(c)->w + (size_t)ix) * 4])
#define X(c) ((float)ix + 0.5f + (c)->ox)
#define Y(c) ((float)iy + 0.5f + (c)->oy)

/* ---- distances ---- */

static float length2(float x, float y) { return sqrtf(x * x + y * y); }

static float seg_dist(float x, float y, pt a, pt b) {
    const float ex = b.x - a.x, ey = b.y - a.y, wx = x - a.x, wy = y - a.y;
    const float len = ex * ex + ey * ey;
    const float t = len > 0 ? clampf((wx * ex + wy * ey) / len, 0, 1) : 0;
    const float dx = wx - ex * t, dy = wy - ey * t;
    return sqrtf(dx * dx + dy * dy);
}

static float poly_dist(float x, float y, const pt *v, int n) { /* negative inside */
    float d = 1e18f;
    int inside = 0;
    for (int i = 0, j = n - 1; i < n; j = i++) {
        const float ex = v[j].x - v[i].x, ey = v[j].y - v[i].y, wx = x - v[i].x, wy = y - v[i].y;
        const float t = clampf((wx * ex + wy * ey) / (ex * ex + ey * ey), 0, 1);
        const float bx = wx - ex * t, by = wy - ey * t, q = bx * bx + by * by;
        if (q < d) d = q;
        if ((v[i].y > y) != (v[j].y > y) && x < (v[j].x - v[i].x) * (y - v[i].y) / (v[j].y - v[i].y) + v[i].x) inside = !inside;
    }
    d = sqrtf(d);
    return inside ? -d : d;
}

/* ---- shapes ---- */

static void stroke_px(float *p, float d, float half, rgb c, float alpha, float spread, float strength) {
    if (spread > 0) {
        const float g = maxf(0, 1 - maxf(0, d - half) / spread);
        glow(p, c, strength * g * g * g);
    }
    over(p, c, alpha * clampf(half + 0.5f - d, 0, 1));
}

static void line(canvas *c, pt a, pt b, float width, rgb col, float alpha, float spread, float strength) {
    const float m = width + spread + 1;
    const area r = clip(c, minf(a.x, b.x) - m, minf(a.y, b.y) - m, maxf(a.x, b.x) + m, maxf(a.y, b.y) + m);
    EACH(c, r) stroke_px(PX(c), seg_dist(X(c), Y(c), a, b), width / 2, col, alpha, spread, strength);
}

static void poly_line(canvas *c, const pt *v, int n, int closed, float width, rgb col, float alpha, float spread, float strength) {
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    for (int i = 0; i < n; ++i) { x0 = minf(x0, v[i].x); y0 = minf(y0, v[i].y); x1 = maxf(x1, v[i].x); y1 = maxf(y1, v[i].y); }
    const float m = width + spread + 1;
    const area r = clip(c, x0 - m, y0 - m, x1 + m, y1 + m);
    EACH(c, r) {
        float d = 1e9f;
        for (int i = 0; i + 1 < n + (closed ? 1 : 0); ++i) d = minf(d, seg_dist(X(c), Y(c), v[i], v[(i + 1) % n]));
        if (d < m) stroke_px(PX(c), d, width / 2, col, alpha, spread, strength);
    }
}

static void poly_fill(canvas *c, const pt *v, int n, rgb top, rgb bottom, float alpha) {
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    for (int i = 0; i < n; ++i) { x0 = minf(x0, v[i].x); y0 = minf(y0, v[i].y); x1 = maxf(x1, v[i].x); y1 = maxf(y1, v[i].y); }
    const area r = clip(c, x0 - 1, y0 - 1, x1 + 1, y1 + 1);
    EACH(c, r) {
        const float cover = clampf(0.5f - poly_dist(X(c), Y(c), v, n), 0, 1);
        if (cover <= 0) continue;
        const float t = clampf((Y(c) - y0) / (y1 - y0), 0, 1);
        const rgb col = {top.r + (bottom.r - top.r) * t, top.g + (bottom.g - top.g) * t, top.b + (bottom.b - top.b) * t};
        over(PX(c), col, alpha * cover);
    }
}

static void disc(canvas *c, float cx, float cy, float radius, rgb col, float alpha, float spread, float strength) {
    const float m = radius + spread + 1;
    const area r = clip(c, cx - m, cy - m, cx + m, cy + m);
    EACH(c, r) {
        const float d = length2(X(c) - cx, Y(c) - cy) - radius;
        stroke_px(PX(c), d, 0, col, alpha, spread, strength);
    }
}

/* Arc from a0 to a1 (radians, clockwise on screen, 0 = right). */
static void arc(canvas *c, float cx, float cy, float radius, float a0, float a1, float width, rgb col, float alpha, float spread, float strength) {
    const float m = radius + width + spread + 1;
    const area r = clip(c, cx - m, cy - m, cx + m, cy + m);
    const float mid = (a0 + a1) / 2, half = (a1 - a0) / 2;
    const pt e0 = {cx + cosf(a0) * radius, cy + sinf(a0) * radius}, e1 = {cx + cosf(a1) * radius, cy + sinf(a1) * radius};
    EACH(c, r) {
        const float x = X(c), y = Y(c);
        float d = fabsf(length2(x - cx, y - cy) - radius);
        if (d > width + spread + 1) continue;
        if (fabsf(remainderf(atan2f(y - cy, x - cx) - mid, 6.2831853f)) > half) {
            d = minf(length2(x - e0.x, y - e0.y), length2(x - e1.x, y - e1.y));
        }
        stroke_px(PX(c), d, width / 2, col, alpha, spread, strength);
    }
}

/* Rectangle with cut corners: tl, tr, br, bl say how much each corner loses. */
static int cut_rect(pt *v, float x, float y, float w, float h, float tl, float tr, float br, float bl) {
    int n = 0;
    if (tl > 0) { v[n++] = (pt){x, y + tl}; v[n++] = (pt){x + tl, y}; } else v[n++] = (pt){x, y};
    if (tr > 0) { v[n++] = (pt){x + w - tr, y}; v[n++] = (pt){x + w, y + tr}; } else v[n++] = (pt){x + w, y};
    if (br > 0) { v[n++] = (pt){x + w, y + h - br}; v[n++] = (pt){x + w - br, y + h}; } else v[n++] = (pt){x + w, y + h};
    if (bl > 0) { v[n++] = (pt){x + bl, y + h}; v[n++] = (pt){x, y + h - bl}; } else v[n++] = (pt){x, y + h};
    return n;
}

/* ---- palette ---- */

typedef struct palette { rgb a, b, white, dark0, dark1, line; float opacity; } palette;

static rgb from_bytes(const uint8_t *c) { return (rgb){c[0] / 255.0f, c[1] / 255.0f, c[2] / 255.0f}; }
static rgb mix(rgb a, rgb b, float t) { return (rgb){a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t}; }

static palette make_palette(const uint8_t theme[3], int opacity) {
    uint8_t second[3];
    nm_second_color(theme, second);
    palette p;
    p.a = from_bytes(theme);
    p.b = from_bytes(second);
    p.white = (rgb){1, 1, 1};
    p.dark0 = mix((rgb){0.045f, 0.085f, 0.13f}, p.a, 0.05f);
    p.dark1 = mix((rgb){0.020f, 0.035f, 0.065f}, p.a, 0.015f);
    p.line = mix(p.a, (rgb){0.15f, 0.22f, 0.30f}, 0.62f);
    /* The PS5 blends in linear light, where 10 % see-through looks like 35 %. */
    const float through = 1 - (float)opacity / 100.0f;
    p.opacity = 1 - through * through;
    return p;
}

/* ---- icons, drawn on a 100 x 100 grid around (cx, cy) ---- */

static void icon(canvas *c, int id, float cx, float cy, float size, rgb col, rgb col2, float spread, float strength) {
    const float s = size / 100.0f;
#define P(px_, py_) ((pt){cx + ((px_) - 50) * s, cy + ((py_) - 50) * s})
#define L(x0, y0, x1, y1, w) line(c, P(x0, y0), P(x1, y1), (w) * s, col, 1, spread, strength)
#define L2(x0, y0, x1, y1, w) line(c, P(x0, y0), P(x1, y1), (w) * s, col2, 1, spread, strength)
    switch (id) {
    case NM_ICON_MAIN: /* power symbol */
        arc(c, cx, cy + 4 * s, 34 * s, -0.95f, 4.09f, 9 * s, col, 1, spread, strength);
        L2(50, 10, 50, 46, 9);
        break;
    case NM_ICON_NITRO: { /* flame */
        const pt outer[] = {P(52, 4), P(60, 16), P(63, 28), P(70, 24), P(72, 18), P(82, 34), P(87, 50), P(86, 66), P(78, 82),
                            P(64, 93), P(48, 96), P(32, 91), P(20, 79), P(14, 64), P(16, 48), P(24, 36), P(30, 44), P(35, 47),
                            P(37, 34), P(42, 20)};
        const pt inner[] = {P(52, 46), P(60, 57), P(66, 68), P(65, 79), P(58, 88), P(48, 90), P(39, 85), P(35, 75), P(38, 66),
                            P(43, 70), P(47, 60)};
        poly_line(c, outer, 20, 1, 2 * s, col2, 1, spread, strength);
        poly_fill(c, outer, 20, col2, mix(col2, (rgb){1, 0.2f, 0.1f}, 0.5f), 1);
        poly_fill(c, inner, 11, (rgb){1, 0.93f, 0.72f}, col, 1);
        break;
    }
    case NM_ICON_FX: /* sliders */
        L(12, 24, 88, 24, 7); L(12, 50, 88, 50, 7); L(12, 76, 88, 76, 7);
        disc(c, P(66, 24).x, P(66, 24).y, 11 * s, col2, 1, spread, strength);
        disc(c, P(32, 50).x, P(32, 50).y, 11 * s, col2, 1, spread, strength);
        disc(c, P(58, 76).x, P(58, 76).y, 11 * s, col2, 1, spread, strength);
        break;
    case NM_ICON_MUSIC: /* two joined notes */
        L(36, 20, 36, 76, 8); L(80, 12, 80, 68, 8); L(36, 20, 80, 12, 14);
        disc(c, P(26, 78).x, P(26, 78).y, 14 * s, col2, 1, spread, strength);
        disc(c, P(70, 70).x, P(70, 70).y, 14 * s, col2, 1, spread, strength);
        break;
    case NM_ICON_ELF: /* arrow into a tray */
        L2(50, 8, 50, 56, 9); L2(31, 40, 50, 59, 9); L2(69, 40, 50, 59, 9);
        L(12, 58, 12, 88, 8); L(12, 88, 88, 88, 8); L(88, 88, 88, 58, 8);
        break;
    case NM_ICON_SYSTEM: { /* chip */
        pt v[8];
        const int n = cut_rect(v, P(22, 22).x, P(22, 22).y, 56 * s, 56 * s, 8 * s, 8 * s, 8 * s, 8 * s);
        poly_line(c, v, n, 1, 7 * s, col, 1, spread, strength);
        for (int i = 0; i < 3; ++i) {
            const float o = 34 + 16.0f * i;
            L(o, 6, o, 16, 6); L(o, 84, o, 94, 6); L(6, o, 16, o, 6); L(84, o, 94, o, 6);
        }
        pt core[8];
        const int m = cut_rect(core, P(39, 39).x, P(39, 39).y, 22 * s, 22 * s, 3 * s, 3 * s, 3 * s, 3 * s);
        poly_fill(c, core, m, col2, col2, 1);
        break;
    }
    case NM_ICON_SETTINGS: /* gear */
        for (int i = 0; i < 8; ++i) {
            const float a = (float)i * 0.7853982f;
            line(c, (pt){cx + cosf(a) * 30 * s, cy + sinf(a) * 30 * s}, (pt){cx + cosf(a) * 40 * s, cy + sinf(a) * 40 * s}, 13 * s, col, 1, spread, strength);
        }
        arc(c, cx, cy, 26 * s, -3.15f, 3.15f, 11 * s, col, 1, spread, strength);
        disc(c, cx, cy, 8 * s, col2, 1, spread, strength);
        break;
    case NM_ICON_PROCS: /* a task list: bullets and lines */
        L2(30, 28, 76, 28, 8); L2(30, 50, 76, 50, 8); L2(30, 72, 76, 72, 8);
        disc(c, P(18, 28).x, P(18, 28).y, 6 * s, col, 1, spread, strength);
        disc(c, P(18, 50).x, P(18, 50).y, 6 * s, col, 1, spread, strength);
        disc(c, P(18, 72).x, P(18, 72).y, 6 * s, col, 1, spread, strength);
        break;
    case NM_ICON_THEMES: /* paint palette with blobs */
        arc(c, cx, cy, 34 * s, -3.0f, 3.0f, 6 * s, col, 1, spread, strength);
        disc(c, P(38, 40).x, P(38, 40).y, 7 * s, col2, 1, spread, strength);
        disc(c, P(58, 32).x, P(58, 32).y, 7 * s, col2, 1, spread, strength);
        disc(c, P(70, 52).x, P(70, 52).y, 7 * s, col2, 1, spread, strength);
        disc(c, P(44, 66).x, P(44, 66).y, 7 * s, col, 1, spread, strength);
        break;
    default: { /* star */
        pt v[10];
        for (int i = 0; i < 10; ++i) {
            const float a = -1.5707963f + (float)i * 0.62831853f, r = (i & 1) ? 19 * s : 45 * s;
            v[i] = (pt){cx + cosf(a) * r, cy + 4 * s + sinf(a) * r};
        }
        poly_line(c, v, 10, 1, 6 * s, col, 1, spread, strength);
        disc(c, cx, cy + 4 * s, 7 * s, col2, 1, spread, strength);
        break;
    }
    }
#undef P
#undef L
#undef L2
}

/* ---- panels ---- */

static void glass(canvas *c, const pt *v, int n, const palette *p) {
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    for (int i = 0; i < n; ++i) { x0 = minf(x0, v[i].x); y0 = minf(y0, v[i].y); x1 = maxf(x1, v[i].x); y1 = maxf(y1, v[i].y); }
    poly_fill(c, v, n, p->dark0, p->dark1, p->opacity * 0.96f);
    /* Faint grid plus a soft light along the rim. */
    const area r = clip(c, x0, y0, x1, y1);
    EACH(c, r) {
        const float d = -poly_dist(X(c), Y(c), v, n);
        if (d <= 0) continue;
        const int gx = (int)(X(c) - x0) % 28, gy = (int)(Y(c) - y0) % 28;
        if (gx == 0 || gy == 0) glow(PX(c), p->a, 0.026f);
        if (d < 34) { const float k = 1 - d / 34; glow(PX(c), p->a, 0.10f * k * k); }
    }
    poly_line(c, v, n, 1, 1.6f, p->line, 0.95f, 0, 0);
}

/* Bright corner pieces over a panel outline. */
static void corner(canvas *c, float x, float y, float dx, float dy, float cut, float lx, float ly, rgb col) {
    const pt v[] = {{x, y + dy * ly}, {x, y + dy * cut}, {x + dx * cut, y}, {x + dx * lx, y}};
    poly_line(c, v, 4, 0, 4, col, 1, 16, 0.75f);
}

static void ticks(canvas *c, float x, float y, float dx, int count, rgb col) {
    for (int i = 0; i < count; ++i) {
        line(c, (pt){x + dx * i, y}, (pt){x + dx * i + 7, y - 9}, 4, col, 0.95f, 7, 0.35f);
    }
}

static void draw_base(canvas *c, const palette *p) {
    pt v[8];
    int n = cut_rect(v, NM_MAIN_X, NM_MAIN_Y, NM_MAIN_W, NM_MAIN_H, 26, 26, 26, 26);
    glass(c, v, n, p);
    n = cut_rect(v, NM_INFO_X, NM_INFO_Y, NM_INFO_W, NM_INFO_H, 0, 22, 22, 22);
    glass(c, v, n, p);
    n = cut_rect(v, 0, NM_FOOT_Y, NM_W, NM_FOOT_H, 14, 14, 14, 14);
    glass(c, v, n, p);

    const float mx1 = NM_MAIN_X + NM_MAIN_W, my1 = NM_MAIN_Y + NM_MAIN_H;
    corner(c, NM_MAIN_X, NM_MAIN_Y, 1, 1, 26, 170, 96, p->b);
    corner(c, mx1, NM_MAIN_Y, -1, 1, 26, 74, 88, p->b);
    corner(c, NM_MAIN_X, my1, 1, -1, 26, 74, 88, p->b);
    corner(c, mx1, my1, -1, -1, 26, 220, 96, p->b);
    line(c, (pt){NM_MAIN_X + 190, NM_MAIN_Y}, (pt){mx1 - 230, NM_MAIN_Y}, 3, p->a, 0.9f, 14, 0.5f);
    line(c, (pt){NM_MAIN_X, NM_MAIN_Y + 120}, (pt){NM_MAIN_X, my1 - 120}, 2.4f, p->a, 0.85f, 12, 0.4f);
    line(c, (pt){mx1, NM_MAIN_Y + 120}, (pt){mx1, my1 - 130}, 2.4f, p->a, 0.85f, 12, 0.4f);
    ticks(c, NM_MAIN_X + 108, my1 - 8, 13, 6, p->b);

    const float ix1 = NM_INFO_X + NM_INFO_W, iy1 = NM_INFO_Y + NM_INFO_H;
    corner(c, ix1, NM_INFO_Y, -1, 1, 22, 130, 70, p->a);
    corner(c, NM_INFO_X, iy1, 1, -1, 22, 60, 60, p->a);
    corner(c, ix1, iy1, -1, -1, 22, 90, 80, p->a);
    line(c, (pt){NM_INFO_X, NM_INFO_Y}, (pt){NM_INFO_X + 90, NM_INFO_Y}, 3, p->b, 1, 12, 0.5f);
    line(c, (pt){0, NM_FOOT_Y + 14}, (pt){0, NM_FOOT_Y + NM_FOOT_H - 14}, 3, p->b, 1, 10, 0.5f);
    line(c, (pt){NM_W, NM_FOOT_Y + 14}, (pt){NM_W, NM_FOOT_Y + NM_FOOT_H - 14}, 3, p->b, 1, 10, 0.5f);

    /* Side column: divider lines. */
    line(c, (pt){NM_ROW_X - 14, NM_MAIN_Y + 24}, (pt){NM_ROW_X - 14, my1 - 26}, 1.4f, p->line, 0.9f, 0, 0);
    for (int i = 0; i < 3; ++i) {
        static const float ys[3] = {NM_GAUGE_Y - 12, NM_GAUGE_Y + NM_GAUGE + 32, NM_GAUGE_Y + NM_GAUGE + 104};
        line(c, (pt){NM_MAIN_X + 18, ys[i]}, (pt){NM_ROW_X - 28, ys[i]}, 1.4f, p->line, 0.9f, 0, 0);
    }
    /* Info panel: icons and dividers. */
    static const int icons[3] = {NM_ICON_FX, NM_ICON_MUSIC, NM_ICON_SYSTEM};
    for (int i = 0; i < 3; ++i) {
        const float y = nm_info_y(i);
        icon(c, icons[i], NM_INFO_X + 40, y + 24, 42, p->a, p->b, 9, 0.35f);
        if (i) line(c, (pt){NM_INFO_X + 18, y - 14}, (pt){ix1 - 18, y - 14}, 1.4f, p->line, 0.9f, 0, 0);
    }
    /* Graph frame. */
    n = cut_rect(v, NM_GRAPH_X - 8, NM_GRAPH_Y - 8, NM_GRAPH_W + 16, NM_GRAPH_H + 16, 0, 8, 0, 8);
    poly_fill(c, v, n, (rgb){0, 0, 0}, (rgb){0, 0, 0}, 0.28f);
    poly_line(c, v, n, 1, 1.4f, p->line, 0.9f, 0, 0);
    for (int i = 1; i < 4; ++i) {
        const float y = NM_GRAPH_Y + NM_GRAPH_H * i / 4.0f;
        line(c, (pt){NM_GRAPH_X - 6, y}, (pt){NM_GRAPH_X + NM_GRAPH_W + 6, y}, 1, p->line, 0.35f, 0, 0);
    }
    /* Tab bar: rail and end brackets. */
    const pt left[] = {{-2, NM_TAB_H - 2}, {-14, NM_TAB_H - 16}, {-14, 18}, {2, -6}, {60, -6}};
    const pt right[] = {{NM_W + 2, NM_TAB_H - 2}, {NM_W + 14, NM_TAB_H - 16}, {NM_W + 14, 18}, {NM_W - 2, -6}, {NM_W - 90, -6}};
    poly_line(c, left, 5, 0, 3, p->a, 1, 12, 0.55f);
    poly_line(c, right, 5, 0, 3, p->a, 1, 12, 0.55f);
    for (int i = 0; i < NM_VIEW_TABS; ++i) {
        const float x = nm_tab_x(i);
        n = cut_rect(v, x, 0, NM_TAB_W, NM_TAB_H, 12, 0, 12, 0);
        poly_fill(c, v, n, p->dark0, p->dark1, p->opacity * 0.96f);
        poly_line(c, v, n, 1, 1.6f, p->line, 1, 0, 0);
        icon(c, i, x + 24, NM_TAB_H / 2, 24, mix(p->a, p->line, 0.35f), mix(p->a, p->line, 0.35f), 0, 0);
    }
}

static void draw_tab(canvas *c, const palette *p, int tab) {
    pt v[8];
    const int n = cut_rect(v, 0, 0, NM_TAB_W, NM_TAB_H, 12, 0, 12, 0);
    poly_line(c, v, n, 1, 3, p->a, 1, 20, 0.8f);
    poly_fill(c, v, n, mix(p->dark0, p->a, 0.42f), mix(p->dark1, p->a, 0.16f), 1);
    poly_line(c, v, n, 1, 3, p->a, 1, 0, 0);
    line(c, (pt){40, NM_TAB_H + 5}, (pt){NM_TAB_W - 30, NM_TAB_H + 5}, 3, p->b, 1, 10, 0.6f);
    icon(c, tab, 24, NM_TAB_H / 2, 26, p->white, p->b, 7, 0.4f);
}

static void draw_emblem(canvas *c, const palette *p, int tab) {
    const float r = NM_EMBLEM / 2;
    for (int i = 0; i < 40; ++i) {
        const float a = (float)i * 0.15707963f;
        line(c, (pt){r + cosf(a) * 68, r + sinf(a) * 68}, (pt){r + cosf(a) * (i % 5 ? 71 : 74), r + sinf(a) * (i % 5 ? 71 : 74)}, 1.6f, p->line, 1, 0, 0);
    }
    arc(c, r, r, 60, -2.7f, -0.5f, 4, p->a, 1, 14, 0.6f);
    arc(c, r, r, 60, 0.45f, 2.65f, 4, p->b, 1, 14, 0.6f);
    arc(c, r, r, 52, -3.15f, 3.15f, 1.2f, p->line, 1, 0, 0);
    icon(c, tab, r, r, 66, p->a, p->b, 16, 0.5f);
}

static void draw_row(canvas *c, const palette *p, int selected) {
    pt v[8];
    const int n = cut_rect(v, 0, 0, NM_ROW_W, NM_ROW_BOX, 8, 0, 8, 0);
    if (selected) {
        poly_line(c, v, n, 1, 2.6f, p->a, 1, 16, 0.7f);
        poly_fill(c, v, n, mix(p->dark0, p->a, 0.34f), mix(p->dark1, p->a, 0.18f), 1);
        poly_line(c, v, n, 1, 2.6f, p->a, 1, 0, 0);
        line(c, (pt){5, 13}, (pt){5, NM_ROW_BOX - 9}, 4, p->b, 1, 8, 0.6f);
    } else {
        poly_fill(c, v, n, mix(p->dark0, p->a, 0.08f), p->dark1, 0.72f);
        poly_line(c, v, n, 1, 1.4f, p->line, 0.85f, 0, 0);
    }
}

static void draw_switch(canvas *c, const palette *p, int on) {
    const pt a = {NM_SWITCH_H / 2, NM_SWITCH_H / 2}, b = {NM_SWITCH_W - NM_SWITCH_H / 2, NM_SWITCH_H / 2};
    const rgb green = {0.20f, 0.86f, 0.47f}, grey = {0.42f, 0.49f, 0.56f};
    line(c, a, b, NM_SWITCH_H - 2, on ? green : grey, 1, on ? 12 : 0, on ? 0.5f : 0);
    line(c, a, b, NM_SWITCH_H - 5.5f, on ? mix(p->dark1, green, 0.55f) : p->dark1, 1, 0, 0);
    const pt k = on ? b : a;
    disc(c, k.x, k.y, NM_SWITCH_H / 2 - 5, on ? (rgb){0.93f, 1, 0.95f} : grey, 1, on ? 6 : 0, 0.5f);
}

static void draw_gauge(canvas *c, const palette *p, int level) {
    const float r = NM_GAUGE / 2, a0 = 2.45f, span = 4.52f; /* open at the bottom */
    const int segments = 20;
    for (int i = 0; i < segments; ++i) {
        const float a = a0 + span * ((float)i + 0.12f) / segments, b = a0 + span * ((float)i + 0.72f) / segments;
        const float t = (float)i / (segments - 1);
        const rgb lit = t < 0.55f ? mix(p->a, (rgb){0.35f, 0.95f, 0.55f}, t / 0.55f * 0.7f)
                                  : mix((rgb){1, 0.78f, 0.25f}, (rgb){1, 0.25f, 0.2f}, (t - 0.55f) / 0.45f);
        const int on = i < level * segments / NM_GAUGE_LEVELS;
        arc(c, r, r, r - 12, a, b, 7, on ? lit : p->line, on ? 1 : 0.45f, on ? 7 : 0, 0.4f);
    }
    arc(c, r, r, r - 22, -3.15f, 3.15f, 1.2f, p->line, 0.8f, 0, 0);
}

/* Bracket at the screen edge; side = 0 left, 1 right (mirrored). */
static void draw_hud(canvas *c, const palette *p, int side) {
    const float w = NM_HUD_W, h = NM_HUD_H;
#define M(px_, py_) ((pt){side ? w - (px_) : (px_), py_})
    const pt top[] = {M(74, 12), M(38, 48), M(38, 250), M(24, 264), M(24, h * 0.42f)};
    const pt bottom[] = {M(24, h * 0.58f), M(24, h - 264), M(38, h - 250), M(38, h - 48), M(74, h - 12), M(w - 8, h - 12)};
    poly_line(c, top, 5, 0, 4, p->a, 1, 18, 0.6f);
    poly_line(c, bottom, 6, 0, 4, p->a, 1, 18, 0.6f);
    const pt warm[] = {M(56, 84), M(56, 190), M(64, 198), M(64, 300)};
    poly_line(c, warm, 4, 0, 2.6f, p->b, 1, 10, 0.5f);
    line(c, M(22, h * 0.45f), M(22, h * 0.55f), 5, p->b, 1, 16, 0.7f);
    line(c, M(48, h * 0.46f), M(48, h * 0.54f), 3, p->b, 0.8f, 8, 0.4f);
    for (int i = 0; i < 7; ++i) line(c, M(12, h * 0.62f + 16 * i), M(26, h * 0.62f + 16 * i - 12), 5, p->a, 0.9f, 7, 0.35f);
    for (int i = 0; i < 14; ++i) line(c, M(50, 330 + 12 * i), M(i % 4 ? 56 : 62, 330 + 12 * i), 1.6f, p->line, 1, 0, 0);
#undef M
}

/* ---- PNG ---- */

typedef struct bits { uint8_t *out; size_t n, cap; uint32_t acc; int count; int failed; } bits;

static void byte_out(bits *b, uint8_t v) {
    if (b->n >= b->cap) { b->failed = 1; return; } /* cannot happen: cap covers the worst case */
    b->out[b->n++] = v;
}
static void put_bits(bits *b, uint32_t v, int n) {
    b->acc |= v << b->count; b->count += n;
    while (b->count >= 8) { byte_out(b, (uint8_t)b->acc); b->acc >>= 8; b->count -= 8; }
}
static void put_code(bits *b, uint32_t code, int n) { /* Huffman codes go out most significant bit first */
    uint32_t r = 0;
    for (int i = 0; i < n; ++i) r |= ((code >> i) & 1u) << (n - 1 - i);
    put_bits(b, r, n);
}
static void literal(bits *b, int v) {
    if (v < 144) put_code(b, 0x30u + (uint32_t)v, 8);
    else if (v < 256) put_code(b, 0x190u + (uint32_t)(v - 144), 9);
    else if (v < 280) put_code(b, (uint32_t)(v - 256), 7);
    else put_code(b, 0xC0u + (uint32_t)(v - 280), 8);
}

/* Deflate with the fixed code table: a small LZ77 matcher is plenty for flat artwork.
 * One call per band; matches stay inside the band. */
enum { HASH = 1 << 15 };
static void deflate_band(bits *b, const uint8_t *d, size_t n, int32_t *head) {
    static const uint16_t len_base[] = {3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258};
    static const uint8_t len_extra[] = {0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0};
    static const uint16_t dist_base[] = {1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577};
    static const uint8_t dist_extra[] = {0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13};
    for (int i = 0; i < HASH; ++i) head[i] = -1;
    size_t i = 0;
    while (i < n) {
        size_t best = 0, distance = 0;
        if (i + 4 <= n) {
            const uint32_t key = (uint32_t)d[i] | (uint32_t)d[i + 1] << 8 | (uint32_t)d[i + 2] << 16 | (uint32_t)d[i + 3] << 24;
            const uint32_t h = (key * 2654435761u) >> 17;
            const int32_t at = head[h];
            head[h] = (int32_t)i;
            if (at >= 0 && i - (size_t)at <= 32768) {
                while (best < 258 && i + best < n && d[(size_t)at + best] == d[i + best]) ++best;
                distance = i - (size_t)at;
            }
        }
        if (best >= 4) {
            int l = 28, k = 29;
            while (len_base[l] > best) --l;
            while (dist_base[k] > distance) --k;
            literal(b, 257 + l);
            put_bits(b, (uint32_t)(best - len_base[l]), len_extra[l]);
            put_code(b, (uint32_t)k, 5);
            put_bits(b, (uint32_t)(distance - dist_base[k]), dist_extra[k]);
            i += best;
        } else {
            literal(b, d[i++]);
        }
    }
}

static uint32_t g_crc[256];
static uint32_t crc_of(uint32_t crc, const uint8_t *d, size_t n) {
    if (!g_crc[1]) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            g_crc[i] = c;
        }
    }
    crc = ~crc;
    while (n--) crc = g_crc[(crc ^ *d++) & 255] ^ (crc >> 8);
    return ~crc;
}
static void be32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static int chunk(FILE *f, const char *type, const uint8_t *d, size_t n) {
    uint8_t h[8], t[4];
    be32(h, (uint32_t)n);
    memcpy(h + 4, type, 4);
    be32(t, crc_of(crc_of(0, h + 4, 4), d, n));
    return fwrite(h, 1, 8, f) == 8 && fwrite(d, 1, n, f) == n && fwrite(t, 1, 4, f) == 4;
}

static void draw_image(canvas *c, const palette *p, int i) {
    if (i == NM_IMG_BASE) draw_base(c, p);
    else if (i == NM_IMG_HUD_L || i == NM_IMG_HUD_R) draw_hud(c, p, i == NM_IMG_HUD_R);
    else if (i == NM_IMG_ROW || i == NM_IMG_ROW_SEL) draw_row(c, p, i == NM_IMG_ROW_SEL);
    else if (i == NM_IMG_ON || i == NM_IMG_OFF) draw_switch(c, p, i == NM_IMG_ON);
    else if (i < NM_IMG_EMBLEM) draw_tab(c, p, i - NM_IMG_TAB);
    else if (i < NM_IMG_GAUGE) draw_emblem(c, p, i - NM_IMG_EMBLEM);
    else if (i >= NM_IMG_SNOW_TL) { /* finished PNGs, written as data; nothing to draw */ }
    else draw_gauge(c, p, i - NM_IMG_GAUGE);
}

/* Draws image i into an open file, band by band. */
static int write_image(FILE *f, const palette *p, int i) {
    static const uint8_t magic[8] = {0x89, 'P', 'N', 'G', 13, 10, 26, 10};
    float iw, ih, margin;
    nm_image_size(i, &iw, &ih, &margin);
    const int w = (int)(iw + 2 * margin), h = (int)(ih + 2 * margin);
    const size_t stride = (size_t)w * 4 + 1, band = stride * BAND_ROWS;
    const size_t px_size = (size_t)w * BAND_ROWS * 4 * sizeof(float);
    float *px = malloc(px_size);
    uint8_t *raw = malloc(band), *up = calloc(1, stride), *keep = malloc(stride);
    int32_t *head = malloc(HASH * sizeof(int32_t));
    bits b = {.cap = band + band / 4 + 64};
    b.out = malloc(b.cap);
    int ok = px && raw && up && keep && head && b.out;
    if (ok) {
        uint8_t ihdr[13];
        be32(ihdr, (uint32_t)w); be32(ihdr + 4, (uint32_t)h);
        ihdr[8] = 8; ihdr[9] = 6; ihdr[10] = ihdr[11] = ihdr[12] = 0;
        ok = fwrite(magic, 1, 8, f) == 8 && chunk(f, "IHDR", ihdr, 13);
        byte_out(&b, 0x78); byte_out(&b, 0x01);
        put_bits(&b, 1, 1); put_bits(&b, 1, 2); /* one final block, fixed codes */
    }
    uint32_t s1 = 1, s2 = 0;
    for (int top = 0; ok && top < h; top += BAND_ROWS) {
        const int rows = h - top < BAND_ROWS ? h - top : BAND_ROWS;
        canvas c = {w, rows, -margin, (float)top - margin, px};
        memset(px, 0, px_size);
        draw_image(&c, p, i);
        for (int y = 0; y < rows; ++y) {
            uint8_t *row = raw + (size_t)y * stride;
            row[0] = 0;
            for (int x = 0; x < w; ++x) {
                const float *v = &px[((size_t)y * (size_t)w + (size_t)x) * 4];
                uint8_t *q = row + 1 + x * 4;
                const float a = clampf(v[3], 0, 1);
                if (a < 0.002f) { q[0] = q[1] = q[2] = q[3] = 0; continue; }
                for (int k = 0; k < 3; ++k) q[k] = (uint8_t)(clampf(v[k] / a, 0, 1) * 255 + 0.5f); /* PNG wants straight alpha */
                q[3] = (uint8_t)(a * 255 + 0.5f);
            }
        }
        /* Filter type 2 (difference to the row above) flattens gradients. */
        memcpy(keep, raw + (size_t)(rows - 1) * stride, stride);
        for (int y = rows - 1; y >= 0; --y) {
            uint8_t *row = raw + (size_t)y * stride;
            const uint8_t *above = y > 0 ? row - stride : up;
            for (size_t x = 1; x < stride; ++x) row[x] = (uint8_t)(row[x] - above[x]);
            row[0] = 2;
        }
        memcpy(up, keep, stride);
        const size_t size = (size_t)rows * stride;
        for (size_t k = 0; k < size; ++k) { s1 = (s1 + raw[k]) % 65521; s2 = (s2 + s1) % 65521; }
        deflate_band(&b, raw, size, head);
        if (top + BAND_ROWS >= h) {
            uint8_t adler[4];
            literal(&b, 256);
            if (b.count) put_bits(&b, 0, 8 - b.count);
            be32(adler, s2 << 16 | s1);
            for (int k = 0; k < 4; ++k) byte_out(&b, adler[k]);
        }
        ok = !b.failed && chunk(f, "IDAT", b.out, b.n);
        b.n = 0;
    }
    if (ok) ok = chunk(f, "IEND", (const uint8_t *)"", 0);
    free(px); free(raw); free(up); free(keep); free(head); free(b.out);
    return ok ? 0 : -1;
}

static int save_image(const char *dir, const palette *p, int i) {
    char path[256], tmp[264];
    snprintf(path, sizeof(path), "%s/%02d.png", dir, i);
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) return -1;
    int ok;
    const unsigned char *png = NULL;
    unsigned int png_len = 0;
    switch (i) {
    case NM_IMG_SNOW_TL: png = nm_snow_tl_png; png_len = nm_snow_tl_png_len; break;
    case NM_IMG_SNOW_TR: png = nm_snow_tr_png; png_len = nm_snow_tr_png_len; break;
    case NM_IMG_SNOW_BL: png = nm_snow_bl_png; png_len = nm_snow_bl_png_len; break;
    case NM_IMG_SNOW_BR: png = nm_snow_br_png; png_len = nm_snow_br_png_len; break;
    case NM_IMG_WAIFU_L: png = nm_waifu_l_png; png_len = nm_waifu_l_png_len; break;
    case NM_IMG_WAIFU_R: png = nm_waifu_r_png; png_len = nm_waifu_r_png_len; break;
    default: break;
    }
    if (png) ok = fwrite(png, 1, png_len, f) == png_len; /* finished PNG, written as-is */
    else ok = write_image(f, p, i) == 0;
    ok = fclose(f) == 0 && ok;
    (void)chmod(tmp, 0666);
    if (ok) ok = rename(tmp, path) == 0;
    if (!ok) (void)remove(tmp);
    return ok ? 0 : -1;
}

/* ---- the whole set, one image per step ---- */

uint32_t nm_skin_id(const uint8_t theme[3], int opacity) {
    /* Bump the leading number when the artwork changes, so consoles redraw it. */
    return 9u << 28 ^ (uint32_t)opacity << 24 ^ (uint32_t)theme[0] << 16 ^ (uint32_t)theme[1] << 8 ^ theme[2];
}

static void small_file(const char *dir, const char *name, char *out, size_t size) {
    char path[256];
    out[0] = '\0';
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE *f = fopen(path, "r");
    if (!f) return;
    if (!fgets(out, (int)size, f)) out[0] = '\0';
    fclose(f);
}
static int put_file(const char *dir, const char *name, const char *text) {
    char path[256];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE *f = fopen(path, "w");
    if (!f) return -1;
    const int ok = fputs(text, f) >= 0;
    return fclose(f) == 0 && ok ? 0 : -1;
}
static void drop_file(const char *dir, const char *name) {
    char path[256];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    (void)remove(path);
}

int nm_skin_begin(nm_skin_job *job, const char *dir, const uint8_t theme[3], int opacity) {
    char text[24], want[24];
    memset(job, 0, sizeof(*job));
    snprintf(job->dir, sizeof(job->dir), "%s", dir);
    memcpy(job->theme, theme, 3);
    job->opacity = opacity;
    snprintf(want, sizeof(want), "%08x", (unsigned)nm_skin_id(theme, opacity));
    small_file(dir, "skin.id", text, sizeof(text));
    if (strcmp(text, want) == 0) return NM_SKIN_DONE;
    small_file(dir, "drawing", text, sizeof(text));
    if (strcmp(text, want) == 0) {
        /* We never came back from drawing exactly this set. Do not try it again. */
        return NM_SKIN_CRASHED;
    }
    drop_file(dir, "skin.id"); /* half-written sets must not look finished */
    (void)mkdir(dir, 0777);
    (void)chmod(dir, 0777);
    if (put_file(dir, "drawing", want) != 0) return NM_SKIN_FAILED;
    return NM_SKIN_MORE;
}

int nm_skin_step(nm_skin_job *job) {
    const palette p = make_palette(job->theme, job->opacity);
    if (job->next < NM_IMG_COUNT) {
        if (save_image(job->dir, &p, job->next) != 0) { drop_file(job->dir, "drawing"); return NM_SKIN_FAILED; }
        ++job->next;
    }
    if (job->next < NM_IMG_COUNT) return NM_SKIN_MORE;
    char id[24];
    snprintf(id, sizeof(id), "%08x", (unsigned)nm_skin_id(job->theme, job->opacity));
    drop_file(job->dir, "drawing");
    return put_file(job->dir, "skin.id", id) == 0 ? NM_SKIN_DONE : NM_SKIN_FAILED;
}

void nm_skin_cancel(const nm_skin_job *job) {
    if (job->dir[0]) drop_file(job->dir, "drawing"); /* a normal stop is not a crash */
}

int nm_skin_ensure(const char *dir, const uint8_t theme[3], int opacity) {
    nm_skin_job job;
    int state = nm_skin_begin(&job, dir, theme, opacity);
    while (state == NM_SKIN_MORE) state = nm_skin_step(&job);
    return state == NM_SKIN_DONE ? 0 : -1;
}

/*
 * Galaxy menu renderer - runs inside SceShellUI.
 *
 * A dumb terminal for the plugin process: it draws the window that
 * screen.bin describes (title, tab bar, twelve three-column rows, status line
 * and footer) as PUI panels and labels on the "Game" scene, centred on the
 * screen, in the theme colour / size / opacity the plugin asks for. It also
 * draws the screen effects (scanlines, vignette, tint, bars, dim) from fx.bin
 * and reports pad presses back through input.bin. All menu logic lives in the
 * plugin process.
 *
 * Loaded with the same remote ELF loader OnionHEN uses for its Toolbox. All
 * Mono/PUI work happens on the ShellUI UI thread: this module chains onto
 * OnionHEN's detour of PUI Application.Update (it swaps the jump target and
 * calls the previous one first) instead of patching the code again.
 */
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

extern "C" {
#include <onion/proc.h>
#include <onion/ready.h>
#include <onion/ucred.h>
#include <ps5/kernel.h>
}

#include "fx_state.h"
#include "nm_proto.h"

#ifndef NM_PLUGIN_ID
#define NM_PLUGIN_ID "GLXY00001"
#endif

namespace {

/* ShellUI is sandboxed: the plugin's /data/OnionHEN is /user/data/OnionHEN here. */
const char *const kDirCandidates[] = {"/user/data/OnionHEN/galaxymenu", "/data/OnionHEN/galaxymenu"};
char g_dir[64], g_scene_path[48] = "Game";
char g_log_path[96], g_screen_path[96], g_input_path[96], g_input_tmp_path[96], g_fx_path[96];

bool pick_directory() {
  for (const char *dir : kDirCandidates) {
    char probe[96];
    snprintf(probe, sizeof(probe), "%s/screen.bin", dir);
    const int fd = open(probe, O_RDONLY);
    if (fd < 0) continue;
    close(fd);
    snprintf(g_dir, sizeof(g_dir), "%s", dir);
    snprintf(g_log_path, sizeof(g_log_path), "%s/renderer.log", dir);
    snprintf(g_screen_path, sizeof(g_screen_path), "%s/screen.bin", dir);
    snprintf(g_input_path, sizeof(g_input_path), "%s/input.bin", dir);
    snprintf(g_input_tmp_path, sizeof(g_input_tmp_path), "%s/input.tmp", dir);
    snprintf(g_fx_path, sizeof(g_fx_path), "%s/fx.bin", dir);
    return true;
  }
  return false;
}

/* ---- Mono, resolved from the libmonosgen already loaded in ShellUI ---- */
using MonoObject = void;
using MonoClass = void;
using MonoImage = void;
using MonoMethod = void;
using MonoDomain = void;

MonoDomain *(*mono_get_root_domain)();
void *(*mono_thread_attach)(MonoDomain *);
void *(*mono_domain_assembly_open)(MonoDomain *, const char *);
MonoImage *(*mono_assembly_get_image)(void *);
MonoClass *(*mono_class_from_name)(MonoImage *, const char *, const char *);
MonoMethod *(*mono_class_get_method_from_name)(MonoClass *, const char *, int);
void *(*mono_class_get_property_from_name)(MonoClass *, const char *);
MonoMethod *(*mono_property_get_get_method)(void *);
MonoMethod *(*mono_property_get_set_method)(void *);
MonoObject *(*mono_runtime_invoke)(MonoMethod *, void *, void **, MonoObject **);
MonoObject *(*mono_object_new)(MonoDomain *, MonoClass *);
void (*mono_runtime_object_init)(MonoObject *);
void *(*mono_object_unbox)(MonoObject *);
MonoObject *(*mono_string_new)(MonoDomain *, const char *);
uint64_t (*mono_compile_method)(MonoMethod *);
uint32_t (*mono_gchandle_new)(MonoObject *, int);
MonoObject *(*mono_gchandle_get_target)(uint32_t);
/* Optional, only used to log what the system UI offers (scene.txt / "scenes:" lines). */
void *(*mono_class_get_methods)(MonoClass *, void **);
const char *(*mono_method_get_name)(MonoMethod *);
void *(*mono_class_get_properties)(MonoClass *, void **);
MonoClass *(*mono_object_get_class)(MonoObject *);
const char *(*mono_class_get_name)(MonoClass *);
const char *(*mono_property_get_name)(void *);

int (*sceUserServiceGetForegroundUser)(int *);
int (*sceUserServiceGetInitialUser)(int *);
int (*scePadGetHandle)(int, int, int);
int (*scePadOpen)(int, int, int, void *);
int (*scePadReadState)(int, void *);

MonoDomain *g_domain;
MonoClass *g_widget_class, *g_panel_class, *g_label_class, *g_color_class, *g_font_class, *g_scene_class;
MonoMethod *g_append_child, *g_find_by_name, *g_remove_from_parent, *g_color_ctor, *g_font_ctor;
uint32_t g_game_handle;                /* scene the window is drawn on right now */
uint32_t g_handle_game, g_handle_home; /* "Game" layer / root container (home screen) */
MonoMethod *g_is_game_focus;           /* LayerManager.IsGameLayerFullScreenFocused */
bool g_scene_fixed;                    /* scene.txt picked one scene */
int g_scene_active, g_scene_want;      /* 0: game layer, 1: root container */

void (*g_prev_update)(MonoObject *);
volatile bool g_armed;

bool g_quiet; /* mutes setup retries in the log */
bool g_home_front;       /* the home screen (not a game) is in front */
bool g_toolbox_req;      /* open the plugin's Toolbox page on the next tick */
bool g_retiring, g_retired; /* a newer renderer build took over */
MonoImage *g_legacy;     /* Sce.Vsh.ShellUI.Legacy.dll (Settings / Toolbox pages) */

void logf(const char *format, ...) {
  char line[256];
  va_list args;
  va_start(args, format);
  int n = vsnprintf(line, sizeof(line) - 1, format, args);
  va_end(args);
  if (n < 0 || !g_log_path[0] || g_quiet) return;
  if (n > (int)sizeof(line) - 2) n = sizeof(line) - 2;
  line[n++] = '\n';
  const int fd = open(g_log_path, O_WRONLY | O_CREAT | O_APPEND, 0666);
  if (fd < 0) return;
  (void)!write(fd, line, n);
  close(fd);
}

/* ---- small Mono helpers; every invoke swallows managed exceptions ---- */

MonoObject *invoke(MonoMethod *method, void *self, void **args) {
  if (!method) return nullptr;
  MonoObject *exception = nullptr;
  MonoObject *result = mono_runtime_invoke(method, self, args, &exception);
  return exception ? nullptr : result;
}

MonoMethod *setter(MonoClass *klass, const char *name) {
  void *prop = mono_class_get_property_from_name(klass, name);
  return prop ? mono_property_get_set_method(prop) : nullptr;
}

MonoMethod *getter(MonoClass *klass, const char *name) {
  void *prop = mono_class_get_property_from_name(klass, name);
  return prop ? mono_property_get_get_method(prop) : nullptr;
}

void set_float(MonoClass *klass, MonoObject *obj, const char *name, float value) {
  void *args[1] = {&value};
  invoke(setter(klass, name), obj, args);
}

void set_int(MonoClass *klass, MonoObject *obj, const char *name, int32_t value) {
  void *args[1] = {&value};
  invoke(setter(klass, name), obj, args);
}

void set_string(MonoClass *klass, MonoObject *obj, const char *name, const char *value) {
  void *args[1] = {mono_string_new(g_domain, value)};
  invoke(setter(klass, name), obj, args);
}

/* UIColor is a struct: construct it in a box and pass the unboxed data. */
void set_color(MonoClass *klass, MonoObject *obj, const char *name, const uint8_t rgba[4]) {
  MonoObject *boxed = mono_object_new(g_domain, g_color_class);
  if (!boxed) return;
  float r = rgba[0] / 255.0f, g = rgba[1] / 255.0f, b = rgba[2] / 255.0f, a = rgba[3] / 255.0f;
  void *color = mono_object_unbox(boxed);
  void *ctor_args[4] = {&r, &g, &b, &a};
  invoke(g_color_ctor, color, ctor_args);
  void *args[1] = {color};
  invoke(setter(klass, name), obj, args);
}

float get_float(MonoObject *obj, const char *name) {
  MonoObject *boxed = invoke(getter(g_widget_class, name), obj, nullptr);
  return boxed ? *static_cast<float *>(mono_object_unbox(boxed)) : 0.0f;
}

MonoObject *root_widget() {
  MonoObject *game = mono_gchandle_get_target(g_game_handle);
  return game ? invoke(getter(g_scene_class, "RootWidget"), game, nullptr) : nullptr;
}

MonoObject *find_widget(MonoObject *root, const char *name) {
  void *args[1] = {mono_string_new(g_domain, name)};
  return invoke(g_find_by_name, root, args);
}

/* ---- the window: a fixed set of widgets, created when the menu opens ---- */

enum { kPanelBg, kPanelTitle, kPanelLine, kPanelHighlight, kPanelFooter, kPanelTabBar, kPanelTabSel,
       kPanelCount };
enum { kLabelTitle, kLabelSubtitle, kLabelStatus, kLabelFooter, kLabelTabs, /* NM_TABS of them */
       kLabelRows = kLabelTabs + NM_TABS, /* then 3 per row */
       kLabelCount = kLabelRows + NC_ROWS * 3 };
constexpr int kWidgetCount = static_cast<int>(kPanelCount) + static_cast<int>(kLabelCount);
constexpr int kPerFrame = 16; /* widgets created/removed per frame, to avoid hitches */

uint8_t g_style_color[4][4] = {
    {236, 238, 242, 255}, /* normal */
    {140, 146, 158, 255}, /* dim */
    {96, 224, 150, 255},  /* accent: follows the theme colour */
    {255, 150, 90, 255}}; /* warn */
const uint8_t kTitleColor[4] = {255, 255, 255, 255};

struct Box { float x, y, w, h; };

struct Layout {
  float scale; /* pixels per design unit: screen height / 1080 * window size */
  Box window;
  Box panels[kPanelCount];
  Box labels[kLabelCount];
  int font[kLabelCount];
  float row_y0, row_h, row_wide, tab_w;
  uint8_t panel_color[kPanelCount][4];
} g_layout;

/* What the layout was built from; a change means rebuilding the whole window. */
struct LayoutKey {
  uint8_t scale, opacity, theme[3], tabs;
  bool operator!=(const LayoutKey &o) const { return memcmp(this, &o, sizeof(*this)) != 0; }
};
LayoutKey g_key;

LayoutKey key_of(const nm_screen_v1 &s) {
  LayoutKey k;
  memset(&k, 0, sizeof(k));
  k.scale = s.scale_pct;
  k.opacity = s.opacity_pct;
  k.theme[0] = s.theme[0]; k.theme[1] = s.theme[1]; k.theme[2] = s.theme[2];
  k.tabs = s.tab_count;
  return k;
}

uint8_t brighten(uint8_t v) { return v < 90 ? static_cast<uint8_t>(v + 60) : v; }

void make_layout(float W, float H, const nm_screen_v1 &s) {
  Layout &l = g_layout;
  const int pct = s.scale_pct < 70 ? 70 : (s.scale_pct > 130 ? 130 : s.scale_pct);
  float k = H / 1080.0f * pct / 100.0f;
  /* Design size is 1060 x 692; never let the window leave the screen. */
  const float max_h = (H * 0.95f) / 692.0f, max_w = (W * 0.95f) / 1060.0f;
  if (k > max_h) k = max_h;
  if (k > max_w) k = max_w;
  l.scale = k;
  const float w = 1060 * k, h = 692 * k;
  const float x = (W - w) / 2, y = (H - h) / 2; /* centred on the screen */
  l.window = {x, y, w, h};

  const uint8_t *t = s.theme;
  const int opacity = s.opacity_pct < 50 ? 50 : (s.opacity_pct > 100 ? 100 : s.opacity_pct);
  const uint8_t op = static_cast<uint8_t>(opacity * 255 / 100);
  const uint8_t op2 = static_cast<uint8_t>(op + (255 - op) / 2);
  const uint8_t bg[4] = {9, 11, 17, op}, top[4] = {24, 29, 43, op2};
  const uint8_t line[4] = {t[0], t[1], t[2], 255}, hl[4] = {t[0], t[1], t[2], 80};
  const uint8_t tabbar[4] = {16, 19, 29, op}, tabsel[4] = {t[0], t[1], t[2], 120};
  memcpy(l.panel_color[kPanelBg], bg, 4);
  memcpy(l.panel_color[kPanelTitle], top, 4);
  memcpy(l.panel_color[kPanelLine], line, 4);
  memcpy(l.panel_color[kPanelHighlight], hl, 4);
  memcpy(l.panel_color[kPanelFooter], top, 4);
  memcpy(l.panel_color[kPanelTabBar], tabbar, 4);
  memcpy(l.panel_color[kPanelTabSel], tabsel, 4);
  g_style_color[NC_STYLE_ACCENT][0] = brighten(t[0]); /* readable on the dark background */
  g_style_color[NC_STYLE_ACCENT][1] = brighten(t[1]);
  g_style_color[NC_STYLE_ACCENT][2] = brighten(t[2]);

  l.panels[kPanelBg] = {x, y, w, h};
  l.panels[kPanelTitle] = {x, y, w, 62 * k};
  l.panels[kPanelLine] = {x, y + 62 * k, w, 3 * k};
  l.panels[kPanelTabBar] = {x, y + 65 * k, w, 44 * k};
  l.tab_w = s.tab_count ? w / s.tab_count : w;
  l.panels[kPanelTabSel] = {x, y + 65 * k, l.tab_w, 44 * k};
  l.panels[kPanelFooter] = {x, y + h - 46 * k, w, 46 * k};
  l.row_y0 = y + 146 * k;
  l.row_h = 38 * k;
  l.row_wide = w - 48 * k;
  l.panels[kPanelHighlight] = {x + 10 * k, l.row_y0, w - 20 * k, l.row_h};

  const float pad = 24 * k;
  l.labels[kLabelTitle] = {x + pad, y + 12 * k, w - 2 * pad, 40 * k};
  l.font[kLabelTitle] = 27;
  l.labels[kLabelSubtitle] = {x + pad, y + 113 * k, w - 2 * pad, 30 * k};
  l.font[kLabelSubtitle] = 19;
  l.labels[kLabelStatus] = {x + pad, l.row_y0 + NC_ROWS * l.row_h + 6 * k, w - 2 * pad, 30 * k};
  l.font[kLabelStatus] = 20;
  l.labels[kLabelFooter] = {x + pad, y + h - 37 * k, w - 2 * pad, 28 * k};
  l.font[kLabelFooter] = 17;
  for (int i = 0; i < NM_TABS; ++i) {
    l.labels[kLabelTabs + i] = {x + i * l.tab_w + 14 * k, y + 65 * k, l.tab_w - 20 * k, 44 * k};
    l.font[kLabelTabs + i] = 19;
  }
  const float col_x[3] = {pad, 590 * k, 906 * k};
  const float col_w[3] = {556 * k, 306 * k, 138 * k};
  for (int r = 0; r < NC_ROWS; ++r) {
    for (int c = 0; c < 3; ++c) {
      const int i = kLabelRows + r * 3 + c;
      l.labels[i] = {x + col_x[c], l.row_y0 + r * l.row_h, col_w[c], l.row_h};
      l.font[i] = 21;
    }
  }
}

void widget_name(int index, bool cell, char *out, size_t size) {
  if (index < kPanelCount) snprintf(out, size, "id_nmnu_p%d", index);
  else snprintf(out, size, cell ? "id_nmnu_l%d_cell" : "id_nmnu_l%d", index - kPanelCount);
}

void add_window_panel(MonoObject *root, int index) {
  MonoObject *panel = mono_object_new(g_domain, g_panel_class);
  if (!panel) return;
  mono_runtime_object_init(panel);
  char name[32];
  widget_name(index, false, name, sizeof(name));
  const Box &b = g_layout.panels[index];
  set_string(g_panel_class, panel, "Name", name);
  set_float(g_panel_class, panel, "X", b.x);
  /* The highlights start off screen until something is selected. */
  set_float(g_panel_class, panel, "Y", (index == kPanelHighlight || index == kPanelTabSel) ? -4096.0f : b.y);
  set_float(g_panel_class, panel, "Width", b.w);
  set_float(g_panel_class, panel, "Height", b.h);
  set_color(g_panel_class, panel, "BackgroundColor", g_layout.panel_color[index]);
  set_int(g_panel_class, panel, "BackgroundVisibility", 1);
  set_float(g_panel_class, panel, "BackgroundOpacity", 1.0f);
  set_int(g_panel_class, panel, "BackgroundStyle", 1);
  void *args[1] = {panel};
  invoke(g_append_child, root, args);
}

/* A label sits in an invisible cell panel that fixes its position (the way
 * OnionHEN's monitor bar places its text). */
void add_label(MonoObject *root, int label) {
  const Box &b = g_layout.labels[label];
  char name[32];

  MonoObject *cell = mono_object_new(g_domain, g_panel_class);
  if (!cell) return;
  mono_runtime_object_init(cell);
  widget_name(kPanelCount + label, true, name, sizeof(name));
  set_string(g_panel_class, cell, "Name", name);
  const float font_px = g_layout.font[label] * g_layout.scale;
  set_float(g_panel_class, cell, "X", b.x);
  set_float(g_panel_class, cell, "Y", b.y + (b.h - font_px * 1.3f) / 2);
  set_float(g_panel_class, cell, "Width", b.w);
  set_float(g_panel_class, cell, "Height", b.h);
  set_int(g_panel_class, cell, "BackgroundVisibility", 0);
  void *cell_args[1] = {cell};
  invoke(g_append_child, root, cell_args);

  MonoObject *text = mono_object_new(g_domain, g_label_class);
  if (!text) return;
  mono_runtime_object_init(text);
  widget_name(kPanelCount + label, false, name, sizeof(name));
  set_string(g_label_class, text, "Name", name);
  set_int(g_label_class, text, "PositionType", 1);
  set_float(g_label_class, text, "MarginLeft", 0.0f);
  set_float(g_label_class, text, "MarginTop", 0.0f);
  set_float(g_label_class, text, "Width", b.w);
  set_string(g_label_class, text, "Text", "");

  /* UIFont is a struct like UIColor: (size, style 1 = bold, weight). */
  MonoObject *boxed = mono_object_new(g_domain, g_font_class);
  if (boxed) {
    int32_t size = static_cast<int32_t>(font_px), style = 1, weight = 700;
    void *font = mono_object_unbox(boxed);
    void *ctor_args[3] = {&size, &style, &weight};
    invoke(g_font_ctor, font, ctor_args);
    void *font_args[1] = {font};
    invoke(setter(g_label_class, "Font"), text, font_args);
  }
  set_int(g_label_class, text, "HorizontalAlignment", 0);
  set_int(g_label_class, text, "VerticalAlignment", 0);
  set_color(g_label_class, text, "TextColor", label == kLabelTitle ? kTitleColor : g_style_color[0]);
  set_int(g_label_class, text, "FitWidthToText", 0);
  set_int(g_label_class, text, "FitHeightToText", 1);
  set_int(g_label_class, text, "NumberOfLines", 1);
  void *args[1] = {text};
  invoke(g_append_child, cell, args);
}

void remove_widget(MonoObject *root, int index) {
  char name[32];
  widget_name(index, index >= kPanelCount, name, sizeof(name));
  MonoObject *widget = find_widget(root, name);
  if (widget) invoke(g_remove_from_parent, widget, nullptr);
}

/* ---- what is on screen vs. what the plugin wants ---- */

nm_screen_v1 g_want;    /* latest screen.bin */
int g_built;            /* widgets attached so far (0 .. kWidgetCount) */
bool g_relayout;        /* take the window down and build it again */
char g_shown_text[kLabelCount][168];
uint8_t g_shown_style[kLabelCount];
uint8_t g_shown_wide[NC_ROWS];
int g_shown_selected = -2, g_shown_tab = -2;
bool g_dirty;

void forget_shown() {
  memset(g_shown_text, 0, sizeof(g_shown_text));
  memset(g_shown_style, 0xff, sizeof(g_shown_style));
  memset(g_shown_wide, 0xff, sizeof(g_shown_wide));
  g_shown_selected = g_shown_tab = -2;
}

void apply_label(MonoObject *root, int label, const char *text, uint8_t style) {
  if (style > 3) style = 0;
  const bool text_changed = strncmp(g_shown_text[label], text, sizeof(g_shown_text[0]) - 1) != 0;
  if (!text_changed && g_shown_style[label] == style) return;
  char name[32];
  widget_name(kPanelCount + label, false, name, sizeof(name));
  MonoObject *widget = find_widget(root, name);
  if (!widget) return;
  if (text_changed) {
    set_string(g_label_class, widget, "Text", text);
    snprintf(g_shown_text[label], sizeof(g_shown_text[0]), "%s", text);
  }
  if (g_shown_style[label] != style) {
    set_color(g_label_class, widget, "TextColor", g_style_color[style]);
    g_shown_style[label] = style;
  }
}

/* A row that only uses its first column may run across the whole window. */
void apply_row_width(MonoObject *root, int row, bool wide) {
  if (g_shown_wide[row] == (wide ? 1 : 0)) return;
  g_shown_wide[row] = wide ? 1 : 0;
  const int label = kLabelRows + row * 3;
  const float width = wide ? g_layout.row_wide : g_layout.labels[label].w;
  char name[32];
  widget_name(kPanelCount + label, true, name, sizeof(name));
  MonoObject *cell = find_widget(root, name);
  if (cell) set_float(g_panel_class, cell, "Width", width);
  widget_name(kPanelCount + label, false, name, sizeof(name));
  MonoObject *text = find_widget(root, name);
  if (text) set_float(g_label_class, text, "Width", width);
}

void apply_screen(MonoObject *root) {
  const nm_screen_v1 &s = g_want;
  apply_label(root, kLabelTitle, s.title, 0);
  apply_label(root, kLabelSubtitle, s.subtitle, NC_STYLE_DIM);
  apply_label(root, kLabelStatus, s.status, s.status_style);
  apply_label(root, kLabelFooter, s.footer, NC_STYLE_DIM);
  for (int i = 0; i < NM_TABS; ++i) {
    const bool used = i < s.tab_count;
    /* The selected tab is white; the theme colour is the bar behind it. */
    apply_label(root, kLabelTabs + i, used ? s.tabs[i] : "", i == s.tab_selected ? NC_STYLE_NORMAL : NC_STYLE_DIM);
  }
  for (int r = 0; r < NC_ROWS; ++r) {
    const nc_row &row = s.rows[r];
    apply_row_width(root, r, row.c1[0] == '\0' && row.c2[0] == '\0');
    apply_label(root, kLabelRows + r * 3, row.c0, row.style);
    apply_label(root, kLabelRows + r * 3 + 1, row.c1, row.style);
    apply_label(root, kLabelRows + r * 3 + 2, row.c2, row.style == NC_STYLE_NORMAL ? NC_STYLE_DIM : row.style);
  }
  const int selected = s.selected < NC_ROWS ? s.selected : -1;
  if (selected != g_shown_selected) {
    char name[32];
    widget_name(kPanelHighlight, false, name, sizeof(name));
    MonoObject *bar = find_widget(root, name);
    if (bar) {
      set_float(g_panel_class, bar, "Y", selected < 0 ? -4096.0f : g_layout.row_y0 + selected * g_layout.row_h);
      g_shown_selected = selected;
    }
  }
  const int tab = s.tab_selected < s.tab_count ? s.tab_selected : -1;
  if (tab != g_shown_tab) {
    char name[32];
    widget_name(kPanelTabSel, false, name, sizeof(name));
    MonoObject *bar = find_widget(root, name);
    if (bar) {
      set_float(g_panel_class, bar, "X", g_layout.window.x + (tab < 0 ? 0 : tab) * g_layout.tab_w);
      set_float(g_panel_class, bar, "Y", tab < 0 ? -4096.0f : g_layout.panels[kPanelTabSel].y);
      g_shown_tab = tab;
    }
  }
}

bool read_screen(nm_screen_v1 *out) {
  const int fd = open(g_screen_path, O_RDONLY);
  if (fd < 0) return false;
  nm_screen_v1 screen;
  const ssize_t n = read(fd, &screen, sizeof(screen));
  close(fd);
  if (n != (ssize_t)sizeof(screen) || screen.magic != NM_SCREEN_MAGIC ||
      screen.version != NM_SCREEN_VERSION || screen.size != sizeof(screen)) {
    return false;
  }
  /* Strings come from another process: make sure they end. */
  screen.title[sizeof(screen.title) - 1] = '\0';
  screen.subtitle[sizeof(screen.subtitle) - 1] = '\0';
  screen.status[sizeof(screen.status) - 1] = '\0';
  screen.footer[sizeof(screen.footer) - 1] = '\0';
  if (screen.tab_count > NM_TABS) screen.tab_count = NM_TABS;
  for (auto &tab : screen.tabs) tab[sizeof(tab) - 1] = '\0';
  for (nc_row &row : screen.rows) {
    row.c0[sizeof(row.c0) - 1] = row.c1[sizeof(row.c1) - 1] = row.c2[sizeof(row.c2) - 1] = '\0';
  }
  *out = screen;
  return true;
}

void remove_named(MonoObject *root, const char *name) {
  MonoObject *widget = find_widget(root, name);
  if (widget) invoke(g_remove_from_parent, widget, nullptr);
}

/* ---- panels ---- */

/* Creates a named Panel on `root`. rgba == nullptr leaves it transparent. */
MonoObject *make_panel(MonoObject *root, const char *name, float x, float y, float w, float h,
                       const uint8_t *rgba) {
  MonoObject *panel = mono_object_new(g_domain, g_panel_class);
  if (!panel) return nullptr;
  mono_runtime_object_init(panel);
  set_string(g_panel_class, panel, "Name", name);
  set_float(g_panel_class, panel, "X", x);
  set_float(g_panel_class, panel, "Y", y);
  set_float(g_panel_class, panel, "Width", w);
  set_float(g_panel_class, panel, "Height", h);
  if (rgba) {
    set_color(g_panel_class, panel, "BackgroundColor", rgba);
    set_int(g_panel_class, panel, "BackgroundVisibility", 1);
    set_float(g_panel_class, panel, "BackgroundOpacity", 1.0f);
    set_int(g_panel_class, panel, "BackgroundStyle", 1);
  } else {
    set_int(g_panel_class, panel, "BackgroundVisibility", 0);
  }
  void *append_args[1] = {panel};
  invoke(g_append_child, root, append_args);
  return panel;
}

int g_panel_count; /* effect panels currently attached, named id_scfx_0 .. n-1 */

void add_panel(MonoObject *root, float x, float y, float w, float h, const uint8_t rgba[4]) {
  char name[32];
  snprintf(name, sizeof(name), "id_scfx_%d", g_panel_count);
  if (make_panel(root, name, x, y, w, h, rgba)) ++g_panel_count;
}

/* Removes up to `budget` panels; returns true when none are left. */
bool remove_panels(MonoObject *root, int budget) {
  while (g_panel_count > 0 && budget-- > 0) {
    char name[32];
    snprintf(name, sizeof(name), "id_scfx_%d", g_panel_count - 1);
    remove_named(root, name);
    --g_panel_count;
  }
  return g_panel_count == 0;
}

/* ---- build plan: a flat list of rectangles, emitted a few per frame ---- */

struct Rect { float x, y, w, h; uint8_t rgba[4]; };
constexpr int kMaxRects = 512;
constexpr int kMaxScanlines = 400; /* widget count ShellUI has to draw every frame */

Rect g_plan[kMaxRects];
int g_plan_size, g_plan_done;
bool g_rebuild;
fx_state_v1 g_state;

void plan_add(float x, float y, float w, float h, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
  if (g_plan_size >= kMaxRects || a == 0 || w <= 0 || h <= 0) return;
  g_plan[g_plan_size++] = {x, y, w, h, {r, g, b, a}};
}

void make_plan(float W, float H) {
  g_plan_size = g_plan_done = 0;
  const fx_state_v1 &s = g_state;
  if (!s.enabled) return;

  if (s.tint_rgba[3]) plan_add(0, 0, W, H, s.tint_rgba[0], s.tint_rgba[1], s.tint_rgba[2], s.tint_rgba[3]);
  if (s.dim_alpha) plan_add(0, 0, W, H, 0, 0, 0, s.dim_alpha);

  if (s.vignette && s.vig_alpha) {
    /* Nested frames; overlaps make corners darkest. */
    constexpr int kSteps = 6;
    const float band = H * 0.03f;
    for (int i = 0; i < kSteps; ++i) {
      const float falloff = static_cast<float>(kSteps - i) / kSteps;
      const uint8_t a = static_cast<uint8_t>(s.vig_alpha * falloff * falloff * 0.5f);
      const float inset = band * i;
      plan_add(0, inset, W, band, 0, 0, 0, a);
      plan_add(0, H - inset - band, W, band, 0, 0, 0, a);
      plan_add(inset, 0, band, H, 0, 0, 0, a);
      plan_add(W - inset - band, 0, band, H, 0, 0, 0, a);
    }
  }

  if (s.bars == FX_BARS_21_9) {
    const float bar = (H - W * 9.0f / 21.0f) / 2.0f;
    plan_add(0, 0, W, bar, 0, 0, 0, 255);
    plan_add(0, H - bar, W, bar, 0, 0, 0, 255);
  } else if (s.bars == FX_BARS_4_3) {
    const float bar = (W - H * 4.0f / 3.0f) / 2.0f;
    plan_add(0, 0, bar, H, 0, 0, 0, 255);
    plan_add(W - bar, 0, bar, H, 0, 0, 0, 255);
  }

  if (s.scanlines && s.scan_alpha) {
    /* scan_pitch is in 1080p pixels; scale to the scene and cap the line count. */
    float pitch = s.scan_pitch * H / 1080.0f;
    if (H / pitch > kMaxScanlines) pitch = H / kMaxScanlines;
    const float thickness = pitch / 2.0f;
    for (float y = 0; y < H; y += pitch) plan_add(0, y, W, thickness, 0, 0, 0, s.scan_alpha);
  }
}

bool read_state(fx_state_v1 *out) {
  const int fd = open(g_fx_path, O_RDONLY);
  if (fd < 0) return false;
  fx_state_v1 st;
  const ssize_t n = read(fd, &st, sizeof(st));
  close(fd);
  if (n != (ssize_t)sizeof(st) || st.magic != FX_STATE_MAGIC || st.version != FX_STATE_VERSION) return false;
  *out = st;
  return true;
}

/* ---- pad: the combo always, menu keys while the menu is open ---- */

nc_input_v1 g_input;
bool g_input_dirty;
int g_pad = -1;
bool g_pad_logged;
uint32_t g_prev_buttons;
int g_combo_frames, g_repeat_frames;
uint32_t g_repeat_button;
unsigned g_fast_poll; /* frames left of quick screen.bin polling after sending input */

void push_key(uint16_t key) {
  g_input.events[g_input.count % NC_INPUT_RING] = key;
  ++g_input.count;
  g_input_dirty = true;
}

void flush_input() {
  if (!g_input_dirty) return;
  g_input_dirty = false;
  g_fast_poll = 180;
  const int fd = open(g_input_tmp_path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
  if (fd < 0) return;
  (void)!write(fd, &g_input, sizeof(g_input));
  close(fd);
  rename(g_input_tmp_path, g_input_path);
}

uint32_t combo_mask(uint8_t combo) {
  switch (combo) {
  case NC_COMBO_L1_R1_TOUCHPAD: return 0x400 | 0x800 | 0x100000;
  case NC_COMBO_L2_R2_OPTIONS: return 0x100 | 0x200 | 0x8;
  case NC_COMBO_L3_R3_TOUCHPAD: return 0x2 | 0x4 | 0x100000;
  case NC_COMBO_L3_R3: return 0x2 | 0x4;
  default: return 0;
  }
}

const struct { uint32_t mask; uint16_t key; bool repeats; } kKeys[] = {
    {0x10, NC_KEY_UP, true},       {0x40, NC_KEY_DOWN, true},    {0x80, NC_KEY_LEFT, true},
    {0x20, NC_KEY_RIGHT, true},    {0x4000, NC_KEY_CROSS, false}, {0x2000, NC_KEY_CIRCLE, false},
    {0x8000, NC_KEY_SQUARE, false}, {0x1000, NC_KEY_TRIANGLE, false}, {0x400, NC_KEY_L1, true},
    {0x800, NC_KEY_R1, true},      {0x100, NC_KEY_L2, false},    {0x200, NC_KEY_R2, false},
    {0x8, NC_KEY_OPTIONS, false}};

bool open_pad() {
  int user = -1;
  if (!sceUserServiceGetForegroundUser || sceUserServiceGetForegroundUser(&user) != 0 || user <= 0) {
    if (!sceUserServiceGetInitialUser || sceUserServiceGetInitialUser(&user) != 0) user = -1;
  }
  int handle = (user > 0 && scePadGetHandle) ? scePadGetHandle(user, 0, 0) : -1;
  if (handle < 0 && user > 0 && scePadOpen) handle = scePadOpen(user, 0, 0, nullptr);
  if (!g_pad_logged) {
    g_pad_logged = true;
    logf("pad: user=0x%x handle=0x%x", user, handle);
  }
  if (handle < 0) return false;
  g_pad = handle;
  return true;
}

void poll_pad() {
  const uint32_t combo = combo_mask(g_want.combo);
  if (!scePadReadState || (!combo && !g_want.visible)) return;
  if (g_pad < 0 && !open_pad()) return;

  uint8_t data[512];
  memset(data, 0, sizeof(data));
  if (scePadReadState(g_pad, data) != 0) { g_prev_buttons = 0; g_combo_frames = 0; return; }
  uint32_t buttons;
  memcpy(&buttons, data, sizeof(buttons));

  /* The combo fires once per hold, after ~0.1 s, so a brush of the buttons does nothing. */
  if (combo && (buttons & combo) == combo) {
    if (++g_combo_frames == 6) {
      /* On the home screen the game layer is not drawn: open the Toolbox page instead. */
      if (g_home_front && g_want.home_mode == NM_HOME_TOOLBOX) g_toolbox_req = true;
      else if (!(g_home_front && g_want.home_mode == NM_HOME_OFF)) push_key(NC_KEY_COMBO);
    }
    g_prev_buttons = buttons;
    return;
  }
  const bool combo_was_held = g_combo_frames > 0;
  g_combo_frames = 0;

  if (g_want.visible && !combo_was_held) {
    const uint32_t pressed = buttons & ~g_prev_buttons;
    for (const auto &k : kKeys) {
      if (pressed & k.mask) {
        push_key(k.key);
        if (k.repeats) { g_repeat_button = k.mask; g_repeat_frames = 0; }
      }
    }
    /* Holding a direction repeats it: needed to spin digits in the number editor. */
    if (g_repeat_button && (buttons & g_repeat_button)) {
      if (++g_repeat_frames >= 24 && (g_repeat_frames - 24) % 5 == 0) {
        for (const auto &k : kKeys) {
          if (k.mask == g_repeat_button) push_key(k.key);
        }
      }
    } else {
      g_repeat_button = 0;
    }
  }
  g_prev_buttons = buttons;
}

/* ---- which scene is on screen: game layer or home (root container) ---- */

unsigned g_frame;
void describe_scene(const char *label, MonoObject *scene);
const char *class_name(MonoObject *obj);

bool game_in_front() {
  MonoObject *boxed = invoke(g_is_game_focus, nullptr, nullptr);
  return boxed ? *static_cast<uint8_t *>(mono_object_unbox(boxed)) != 0 : true;
}

/* Returns true while the window and effects are being moved to the other scene. */
bool follow_scene() {
  if (g_scene_fixed || !g_is_game_focus) return false;
  if (g_frame % 6 == 0) {
    const bool home = !game_in_front();
    if (home != g_home_front) {
      g_home_front = home;
      logf("focus: %s in front", home ? "home screen" : "game");
      static int described;
      if (home && described++ < 2 && g_handle_home) describe_scene("root container", mono_gchandle_get_target(g_handle_home));
    }
    const int want = (home && g_handle_home && g_want.home_mode == NM_HOME_WINDOW) ? 1 : 0;
    if (want != g_scene_want) {
      g_scene_want = want;
      logf("scene: %s in front, drawing on %s", want ? "home screen" : "game", want ? "the root container" : "the game layer");
    }
  }
  if (g_scene_want == g_scene_active) return false;
  MonoObject *root = root_widget();
  bool clear = true;
  if (root) {
    for (int i = 0; i < kPerFrame && g_built > 0; ++i) remove_widget(root, --g_built);
    clear = g_built == 0 && remove_panels(root, kPerFrame);
  } else {
    g_built = 0; g_panel_count = 0;
  }
  if (!clear) return true;
  g_game_handle = g_scene_want ? g_handle_home : g_handle_game;
  g_scene_active = g_scene_want;
  forget_shown();
  g_plan_size = g_plan_done = 0;
  g_rebuild = g_dirty = true;
  return true;
}

/* ---- home screen: open the plugin's page in the Toolbox (Settings) ---- */

const char *class_name(MonoObject *obj) {
  if (!obj || !mono_object_get_class || !mono_class_get_name) return "?";
  MonoClass *klass = mono_object_get_class(obj);
  const char *name = klass ? mono_class_get_name(klass) : nullptr;
  return name ? name : "?";
}

void open_toolbox_page() {
  static int logs;
  const bool log = logs < 30;
  if (log) ++logs;
  if (!g_legacy) {
    char path[160];
    snprintf(path, sizeof(path), "/system_ex/common_ex/lib/%s", "Sce.Vsh.ShellUI.Legacy.dll");
    void *assembly = mono_domain_assembly_open(g_domain, path);
    g_legacy = assembly ? mono_assembly_get_image(assembly) : nullptr;
  }
  MonoClass *manager = g_legacy ? mono_class_from_name(g_legacy, "Sce.Vsh.ShellUI.Settings.CoreUI3", "UIManager") : nullptr;
  MonoMethod *instance_m = manager ? mono_class_get_method_from_name(manager, "get_Instance", 0) : nullptr;
  MonoMethod *push = manager ? mono_class_get_method_from_name(manager, "Push", 3) : nullptr;
  MonoObject *instance = invoke(instance_m, nullptr, nullptr);
  if (!instance || !push) {
    if (log) logf("toolbox: UIManager not available (legacy=%p manager=%p instance=%p push=%p)", g_legacy, manager,
                  instance, push);
    return;
  }
  static const char kPage[] = "Sce.Vsh.ShellUI.Legacy.src.Sce.Vsh.ShellUI.Settings.Plugins.plugin_" NM_PLUGIN_ID ".xml";
  int animation = 0;
  void *args[3] = {mono_string_new(g_domain, kPage), nullptr, &animation};
  MonoObject *exception = nullptr;
  mono_runtime_invoke(push, instance, args, &exception);
  if (log) logf("toolbox: push %s -> %s", kPage, exception ? class_name(exception) : "ok");
}

/* ---- a newer build of the plugin asks this renderer to step aside ---- */

void check_retire() {
  char path[112], tag[40];
  snprintf(path, sizeof(path), "%s/%s", g_dir, NM_WANT_FILE);
  const int fd = open(path, O_RDONLY);
  if (fd < 0) return;
  const ssize_t n = read(fd, tag, sizeof(tag) - 1);
  close(fd);
  if (n <= 0) return;
  tag[n] = '\0';
  if (strcmp(tag, NM_BUILD_TAG) == 0) return;
  g_retiring = true;
  logf("retire: plugin build %s wants its own renderer (this is %s)", tag, NM_BUILD_TAG);
}

/* ---- per-frame work on the UI thread ---- */

int g_plan_logs;

void tick() {
  if (g_retired) return;
  ++g_frame;
  if (g_frame % 60 == 30 && !g_retiring) check_retire();
  if (g_retiring) {
    /* Take everything down a little per frame, then go quiet for good. */
    MonoObject *root = root_widget();
    if (root) {
      for (int i = 0; i < kPerFrame && g_built > 0; ++i) remove_widget(root, --g_built);
      if (g_built > 0 || !remove_panels(root, kPerFrame)) return;
    }
    g_retired = true;
    logf("retire: done, this renderer is idle now");
    return;
  }
  if (g_toolbox_req) {
    g_toolbox_req = false;
    open_toolbox_page();
  }
  /* Poll the screen quickly while the menu is up or input is in flight. */
  const unsigned every = (g_want.visible || g_built > 0 || g_fast_poll > 0) ? 2 : 20;
  if (g_fast_poll > 0) --g_fast_poll;
  if (g_frame % every == 0) {
    nm_screen_v1 screen;
    if (read_screen(&screen) && screen.sequence != g_want.sequence) {
      g_want = screen;
      g_dirty = true;
      if (g_built > 0 && key_of(screen) != g_key) g_relayout = true; /* theme / size / opacity changed */
    }
  }
  /* The effects change rarely. */
  if (g_frame % 30 == 0) {
    fx_state_v1 st;
    if (read_state(&st) && memcmp(&st, &g_state, sizeof(st)) != 0) {
      g_state = st;
      g_rebuild = true;
    }
  }
  /* A user may log in after boot; retry the pad a few times per second. */
  if (g_pad >= 0 || g_frame % 20 == 0) poll_pad();
  flush_input();
  if (follow_scene()) return;

  const bool effects_busy = g_rebuild || g_plan_done < g_plan_size;
  /* On the home screen the window is only drawn in "Window" mode. */
  const bool want_window = g_want.visible != 0 && !(g_home_front && g_want.home_mode != NM_HOME_WINDOW);
  if (!want_window && g_built == 0 && !effects_busy) return;
  if (want_window && g_built == kWidgetCount && !g_dirty && !g_relayout && !effects_busy) return;

  MonoObject *root = root_widget();
  if (!root) return;

  /* Effects first: they must sit below the window, so the window is rebuilt after them. */
  if (effects_busy) {
    if (g_rebuild) {
      if (!remove_panels(root, kPerFrame * 4)) return; /* keep clearing next frame */
      const float W = get_float(root, "Width"), H = get_float(root, "Height");
      if (W <= 1.0f || H <= 1.0f) return;
      make_plan(W, H);
      g_rebuild = false;
      if (g_plan_logs < 20) {
        ++g_plan_logs;
        logf("effects: %d panels on %.0fx%.0f (enabled=%d)", g_plan_size, W, H, g_state.enabled);
      }
    }
    /* Panels added now would land above the window: take the window down first. */
    if (g_built > 0 && g_plan_done < g_plan_size) g_relayout = true;
    if (!g_relayout) {
      for (int i = 0; i < kPerFrame && g_plan_done < g_plan_size; ++i) {
        const Rect &r = g_plan[g_plan_done++];
        add_panel(root, r.x, r.y, r.w, r.h, r.rgba);
      }
      if (g_plan_done < g_plan_size) return;
      if (g_built > 0) g_relayout = true; /* all in: put the window back on top */
    }
  }

  if (g_relayout || !want_window) {
    for (int i = 0; i < kPerFrame && g_built > 0; ++i) remove_widget(root, --g_built);
    if (g_built > 0) return;
    forget_shown();
    g_relayout = false;
    g_dirty = true;
  }
  if (!want_window) return;
  /* While effects are still being drawn the window waits, so it ends up on top. */
  if (g_rebuild || g_plan_done < g_plan_size) return;

  if (g_built < kWidgetCount) {
    if (g_built == 0) {
      const float W = get_float(root, "Width"), H = get_float(root, "Height");
      if (W <= 1.0f || H <= 1.0f) return;
      g_key = key_of(g_want);
      make_layout(W, H, g_want);
      forget_shown();
      logf("window: %d widgets on %.0fx%.0f size=%d%% opacity=%d%%", kWidgetCount, W, H, g_want.scale_pct,
           g_want.opacity_pct);
    }
    for (int i = 0; i < kPerFrame && g_built < kWidgetCount; ++i, ++g_built) {
      if (g_built < kPanelCount) add_window_panel(root, g_built);
      else add_label(root, g_built - kPanelCount);
    }
    if (g_built < kWidgetCount) return;
    g_dirty = true;
  }
  if (g_dirty) {
    g_dirty = false;
    apply_screen(root);
  }
}

void update_hook(MonoObject *instance) {
  g_prev_update(instance);
  if (g_armed) tick();
}

/* ---- setup ---- */

template <typename Fn>
bool sym(int handle, const char *name, Fn &out) {
  out = reinterpret_cast<Fn>(kernel_dynlib_dlsym(-1, handle, name));
  return out != nullptr;
}

bool resolve_symbols(pid_t pid) {
  const int mono = get_module_handle(pid, "libmonosgen-2.0.sprx");
  if (!mono) { logf("init: libmonosgen not loaded"); return false; }
#define MONO(name) if (!sym(mono, #name, name)) { logf("init: missing %s", #name); return false; }
  MONO(mono_get_root_domain) MONO(mono_thread_attach) MONO(mono_domain_assembly_open)
  MONO(mono_assembly_get_image) MONO(mono_class_from_name) MONO(mono_class_get_method_from_name)
  MONO(mono_class_get_property_from_name) MONO(mono_property_get_get_method)
  MONO(mono_property_get_set_method) MONO(mono_runtime_invoke) MONO(mono_object_new)
  MONO(mono_runtime_object_init) MONO(mono_object_unbox) MONO(mono_string_new)
  MONO(mono_compile_method) MONO(mono_gchandle_new) MONO(mono_gchandle_get_target)
#undef MONO

  /* Without the pad module there is no way to open the menu, but nothing breaks. */
  const int user = get_module_handle(pid, "libSceUserService.sprx");
  const int pad = get_module_handle(pid, "libScePad.sprx");
  if (user) { sym(user, "sceUserServiceGetForegroundUser", sceUserServiceGetForegroundUser);
              sym(user, "sceUserServiceGetInitialUser", sceUserServiceGetInitialUser); }
  if (pad) { sym(pad, "scePadGetHandle", scePadGetHandle); sym(pad, "scePadOpen", scePadOpen);
             sym(pad, "scePadReadState", scePadReadState); }
  sym(mono, "mono_class_get_methods", mono_class_get_methods);
  sym(mono, "mono_method_get_name", mono_method_get_name);
  sym(mono, "mono_class_get_properties", mono_class_get_properties);
  sym(mono, "mono_property_get_name", mono_property_get_name);
  sym(mono, "mono_object_get_class", mono_object_get_class);
  sym(mono, "mono_class_get_name", mono_class_get_name);
  logf("init: pad module=%d readState=%p", pad, reinterpret_cast<void *>(scePadReadState));
  return true;
}

MonoImage *open_image(const char *file) {
  char path[160];
  snprintf(path, sizeof(path), "/system_ex/common_ex/lib/%s", file);
  void *assembly = mono_domain_assembly_open(g_domain, path);
  return assembly ? mono_assembly_get_image(assembly) : nullptr;
}

/* Diagnostics for the home screen work: which scenes exist, what they are, and
 * what LayerManager / Scene / Widget offer. Written once per renderer start. */
void dump_members(MonoClass *klass, const char *label) {
  if (!klass) return;
  char line[220];
  if (mono_class_get_methods && mono_method_get_name) {
    void *iter = nullptr;
    line[0] = '\0';
    for (int n = 0; n < 300; ++n) {
      MonoMethod *method = static_cast<MonoMethod *>(mono_class_get_methods(klass, &iter));
      if (!method) break;
      const char *name = mono_method_get_name(method);
      if (!name || strncmp(name, "set_", 4) == 0) continue;
      if (strlen(line) + strlen(name) + 2 > sizeof(line) - 1) { logf("%s methods: %s", label, line); line[0] = '\0'; }
      strncat(line, name, sizeof(line) - strlen(line) - 1);
      strncat(line, " ", sizeof(line) - strlen(line) - 1);
    }
    if (line[0]) logf("%s methods: %s", label, line);
  }
  if (mono_class_get_properties && mono_property_get_name) {
    void *iter = nullptr;
    line[0] = '\0';
    for (int n = 0; n < 150; ++n) {
      void *prop = mono_class_get_properties(klass, &iter);
      if (!prop) break;
      const char *name = mono_property_get_name(prop);
      if (!name) continue;
      if (strlen(line) + strlen(name) + 2 > sizeof(line) - 1) { logf("%s properties: %s", label, line); line[0] = '\0'; }
      strncat(line, name, sizeof(line) - strlen(line) - 1);
      strncat(line, " ", sizeof(line) - strlen(line) - 1);
    }
    if (line[0]) logf("%s properties: %s", label, line);
  }
}

void describe_scene(const char *label, MonoObject *scene) {
  if (!scene) { logf("scenes: %s = none", label); return; }
  MonoObject *root = invoke(getter(g_scene_class, "RootWidget"), scene, nullptr);
  const float w = root ? get_float(root, "Width") : 0, h = root ? get_float(root, "Height") : 0;
  logf("scenes: %s = %s, root widget %s %.0fx%.0f", label, class_name(scene), root ? class_name(root) : "none", w, h);
}

void probe_scenes(MonoClass *layers, MonoMethod *find) {
  static const char *const kNames[] = {
      "Game", "Home", "HomeUI", "HomeScreen", "Shell", "ShellUI", "System", "SystemUI", "SystemOverlay",
      "Top", "TopMenu", "Overlay", "Dialog", "SystemDialog", "Popup", "Common", "Background", "Foreground",
      "Front", "Back", "Main", "Root", "Base", "Menu", "QuickMenu", "ControlCenter", "Control", "Notification",
      "Toast", "Status", "StatusBar", "Hud", "Global", "Cross", "Launcher", "Sce", "App", "Application",
      "Settings", "Legacy", "Modal", "Splash", "Boot", "Tutorial", "Store", "Video", "Browser", "Debug",
      "Game/Overlay", "System/Overlay", "Root/Game", "Root/System"};
  int found = 0;
  for (const char *name : kNames) {
    void *args[1] = {mono_string_new(g_domain, name)};
    MonoObject *scene = invoke(find, nullptr, args);
    if (!scene) continue;
    ++found;
    char label[64];
    snprintf(label, sizeof(label), "\"%s\"", name);
    describe_scene(label, scene);
  }
  logf("scenes: %d of %d candidate names exist", found, (int)(sizeof(kNames) / sizeof(kNames[0])));
  if (!layers) return;
  /* Zero-argument static LayerManager calls that hand back a scene or layer. */
  static const char *const kCalls[] = {"FindRootContainerScene", "GetFocusLayer", "GetTopLayer", "GetFrontLayer",
                                       "GetCurrentLayer", "GetFocusScene", "GetTopScene", "GetActiveScene"};
  for (const char *call : kCalls) {
    MonoMethod *method = mono_class_get_method_from_name(layers, call, 0);
    if (!method) continue;
    MonoObject *result = invoke(method, nullptr, nullptr);
    logf("LayerManager.%s() -> %s %p", call, result ? class_name(result) : "null", result);
    if (result && mono_object_get_class) {
      char label[64];
      snprintf(label, sizeof(label), "%s result (%s)", call, class_name(result));
      static int dumped;
      if (dumped++ < 3) dump_members(mono_object_get_class(result), label);
    }
  }
  dump_members(layers, "LayerManager");
  dump_members(g_scene_class, "Scene");
  dump_members(g_widget_class, "Widget");
}

bool resolve_ui(bool quiet) {
  MonoImage *pui = open_image("Sce.PlayStation.PUI.dll");
  MonoImage *app = open_image("Sce.Vsh.ShellUI.AppSystem.dll");
  if (!pui || !app) { if (!quiet) logf("init: assemblies pui=%p app=%p", pui, app); return false; }

  g_widget_class = mono_class_from_name(pui, "Sce.PlayStation.PUI.UI2", "Widget");
  g_panel_class = mono_class_from_name(pui, "Sce.PlayStation.PUI.UI2", "Panel");
  g_label_class = mono_class_from_name(pui, "Sce.PlayStation.PUI.UI2", "Label");
  g_font_class = mono_class_from_name(pui, "Sce.PlayStation.PUI.UI2", "UIFont");
  g_scene_class = mono_class_from_name(pui, "Sce.PlayStation.PUI.UI2", "Scene");
  g_color_class = mono_class_from_name(pui, "Sce.PlayStation.PUI", "UIColor");
  if (!g_widget_class || !g_panel_class || !g_label_class || !g_font_class || !g_scene_class ||
      !g_color_class) {
    if (!quiet) {
      logf("init: classes widget=%p panel=%p label=%p font=%p scene=%p color=%p", g_widget_class,
           g_panel_class, g_label_class, g_font_class, g_scene_class, g_color_class);
    }
    return false;
  }
  g_append_child = mono_class_get_method_from_name(g_widget_class, "AppendChild", 1);
  g_find_by_name = mono_class_get_method_from_name(g_widget_class, "FindWidgetByName", 1);
  g_remove_from_parent = mono_class_get_method_from_name(g_widget_class, "RemoveFromParent", 0);
  g_color_ctor = mono_class_get_method_from_name(g_color_class, ".ctor", 4);
  g_font_ctor = mono_class_get_method_from_name(g_font_class, ".ctor", 3);
  if (!g_append_child || !g_find_by_name || !g_remove_from_parent || !g_color_ctor || !g_font_ctor) {
    if (!quiet) {
      logf("init: methods append=%p find=%p remove=%p color=%p font=%p", g_append_child, g_find_by_name,
           g_remove_from_parent, g_color_ctor, g_font_ctor);
    }
    return false;
  }

  MonoClass *layers = mono_class_from_name(app, "Sce.Vsh.ShellUI.AppSystem", "LayerManager");
  MonoMethod *find = layers ? mono_class_get_method_from_name(layers, "FindContainerSceneByPath", 1) : nullptr;
  void *args[1] = {mono_string_new(g_domain, "Game")};
  /* A "scene.txt" next to screen.bin may name another container scene (one word, e.g. Game). */
  {
    char path[96];
    snprintf(path, sizeof(path), "%s/scene.txt", g_dir);
    const int fd = open(path, O_RDONLY);
    if (fd >= 0) {
      char text[48];
      const ssize_t n = read(fd, text, sizeof(text) - 1);
      close(fd);
      if (n > 0) {
        text[n] = '\0';
        size_t len = 0;
        while (len < static_cast<size_t>(n) && text[len] > ' ') ++len;
        text[len] = '\0';
        if (len > 0) snprintf(g_scene_path, sizeof(g_scene_path), "%s", text);
      }
    }
  }
  if (!quiet) probe_scenes(layers, find);
  args[0] = mono_string_new(g_domain, g_scene_path);
  MonoObject *game = invoke(find, nullptr, args);
  if (!game) { if (!quiet) logf("init: scene \"%s\" not found (layers=%p find=%p)", g_scene_path, layers, find); return false; }
  if (!quiet) logf("init: drawing on scene \"%s\"", g_scene_path);
  g_game_handle = g_handle_game = mono_gchandle_new(game, 1);
  g_scene_active = g_scene_want = 0;
  /* The game layer is only on screen while a game is in front. On the home screen use the
   * root container, and let IsGameLayerFullScreenFocused tell the two apart. */
  g_scene_fixed = strcmp(g_scene_path, "Game") != 0;
  if (!g_scene_fixed) {
    MonoMethod *find_root = layers ? mono_class_get_method_from_name(layers, "FindRootContainerScene", 0) : nullptr;
    g_is_game_focus = layers ? mono_class_get_method_from_name(layers, "IsGameLayerFullScreenFocused", 0) : nullptr;
    MonoObject *root = invoke(find_root, nullptr, nullptr);
    if (root) g_handle_home = mono_gchandle_new(root, 1);
    if (!quiet) logf("init: root container=%p game-focus check=%p", root, g_is_game_focus);
  }

  MonoClass *application = mono_class_from_name(pui, "Sce.PlayStation.PUI", "Application");
  MonoMethod *update = application ? mono_class_get_method_from_name(application, "Update", 0) : nullptr;
  if (!update) { if (!quiet) logf("init: Application.Update not found"); return false; }
  return true;
}

struct alignas(16) Block16 { uint64_t low, high; };

/*
 * OnionHEN's detour is `jmp [rip+0]` followed by the 8-byte target, written at
 * a 16-byte aligned method entry. Swap only that target, atomically, and keep
 * the old one as our "original". Refuse anything that does not look like it.
 * Other modules that chain the same way (ScreenFX) stack up cleanly.
 */
bool chain_update_hook(MonoImage *pui, bool quiet) {
  MonoClass *application = mono_class_from_name(pui, "Sce.PlayStation.PUI", "Application");
  MonoMethod *update = mono_class_get_method_from_name(application, "Update", 0);
  const uint64_t address = mono_compile_method(update);
  if (!address || (address & 15) != 0) { if (!quiet) logf("hook: bad Update address %#lx", address); return false; }

  constexpr uint64_t kPage = 0x4000;
  if (kernel_mprotect(getpid(), address & ~(kPage - 1), kPage, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
    if (!quiet) logf("hook: mprotect failed at %#lx", address);
    return false;
  }

  auto *target = reinterpret_cast<volatile Block16 *>(address);
  uint8_t current[16];
  memcpy(current, reinterpret_cast<const void *>(address), sizeof(current));
  static const uint8_t kJump[6] = {0xff, 0x25, 0, 0, 0, 0};
  if (memcmp(current, kJump, sizeof(kJump)) != 0) {
    if (!quiet) {
      logf("hook: Update is not detoured by OnionHEN yet (%02x %02x %02x %02x %02x %02x)", current[0],
           current[1], current[2], current[3], current[4], current[5]);
    }
    return false;
  }
  uint64_t previous;
  memcpy(&previous, current + 6, sizeof(previous));
  g_prev_update = reinterpret_cast<void (*)(MonoObject *)>(previous);

  uint8_t wanted[16];
  memcpy(wanted, current, sizeof(wanted));
  const uint64_t mine = reinterpret_cast<uint64_t>(&update_hook);
  memcpy(wanted + 6, &mine, sizeof(mine));

  Block16 expected, desired;
  memcpy(&expected, current, sizeof(expected));
  memcpy(&desired, wanted, sizeof(desired));
  unsigned char exchanged = 0;
  __asm__ volatile("lock; cmpxchg16b %1; sete %0"
                   : "=q"(exchanged), "+m"(*target), "+a"(expected.low), "+d"(expected.high)
                   : "b"(desired.low), "c"(desired.high)
                   : "cc", "memory");
  logf("hook: Update=%#lx previous=%#lx mine=%#lx %s", address, previous, mine,
       exchanged ? "chained" : "changed under us, not installed");
  return exchanged != 0;
}

} // namespace

int main() {
  const pid_t pid = getpid();

  /* Without the shared directory there is nothing to draw and nowhere to log;
   * leave ShellUI untouched and let the plugin report the missing marker. */
  if (!pick_directory()) {
    onion_ready_signal_pid(NM_READY_NAME "_nodir", pid);
    for (;;) sleep(0x100000);
  }
  struct stat log_stat;
  if (stat(g_log_path, &log_stat) == 0 && log_stat.st_size > 64 * 1024) unlink(g_log_path);
  logf("---- renderer start pid=%d dir=%s ----", pid, g_screen_path);

  memset(&g_input, 0, sizeof(g_input));
  g_input.magic = NC_INPUT_MAGIC;
  g_input.version = NC_INPUT_VERSION;
  g_input.session = static_cast<uint32_t>(pid) ^ static_cast<uint32_t>(time(nullptr));
  g_input_dirty = true;
  flush_input(); /* tells the plugin a new renderer (with an empty event ring) is here */
  g_fast_poll = 0;

  /* Same credential window OnionHEN's own ShellUI module uses during setup. */
  const uintptr_t old_authid = set_ucred_to_ptrace();
  bool ok = resolve_symbols(pid);
  if (ok) {
    g_domain = mono_get_root_domain();
    ok = g_domain != nullptr;
    if (ok) mono_thread_attach(g_domain);
  }

  /* Right after console start the Game scene or OnionHEN's frame hook may not
   * exist yet, so keep trying for two minutes (as ScreenFX does). Only the
   * first and the last failure are logged. */
  constexpr int kAttempts = 120;
  bool have_ui = false, hooked = false;
  for (int attempt = 1; ok && attempt <= kAttempts && !hooked; ++attempt) {
    const bool quiet = attempt != 1 && attempt != kAttempts;
    if (!have_ui) have_ui = resolve_ui(quiet);
    if (have_ui) {
      g_rebuild = true; /* the first tick draws whatever fx.bin holds */
      g_armed = true;
      hooked = chain_update_hook(open_image("Sce.PlayStation.PUI.dll"), quiet);
      if (!hooked) g_armed = false;
    }
    if (hooked) logf("init: hooked on attempt %d", attempt);
    else sleep(1);
  }
  ok = ok && hooked;
  if (old_authid) set_proc_authid(pid, old_authid);

  /* Tells the plugin this ShellUI instance already has a renderer. The marker
   * lives on tmpfs next to OnionHEN's own, so it cannot survive a reboot. */
  if (ok) onion_ready_signal_pid(NM_READY_NAME, pid);
  logf("init: %s", ok ? "ready" : "FAILED - nothing was hooked");

  /* Returning would run the payload's exit path inside ShellUI. */
  for (;;) sleep(0x100000);
}

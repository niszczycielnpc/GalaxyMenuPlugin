/*
 * Galaxy menu renderer - runs inside SceShellUI.
 *
 * A dumb terminal for the plugin process. screen.bin says what the menu holds,
 * nm_view.h turns that into images, bars and texts, and this module keeps a
 * matching set of PUI widgets up to date. In a game they live on the "Game"
 * layer; on the home screen on a system layer that lies above it (see "the
 * home screen layer" below), with the controller kept away from the home
 * screen while the menu is open. It also draws the screen effects from fx.bin
 * and reports pad presses back through input.bin. All menu logic lives in the
 * plugin process.
 *
 * Loaded with the same remote ELF loader the HENs use for their Toolbox. All
 * Mono/PUI work happens on the ShellUI UI thread: this module chains onto
 * OnionHEN's or etaHEN's detour of PUI Application.Update (it swaps the jump target and
 * calls the previous one first) instead of patching the code again.
 */
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <type_traits>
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
#include "nm_hen.h"

/* OnionHEN's own detour helper (relocation + trampoline). We use it to install our own
 * Update/GamePad.GetData hooks when no HEN has placed one for us to chain onto. It is a C++
 * header, so it stays outside the extern "C" block above. */
#include <onion/detour.h>
#include "nm_player.h"
#include "nm_proto.h"
#include "nm_view.h"

#ifndef NM_PLUGIN_ID
#define NM_PLUGIN_ID "GLXY00001"
#endif

/* Bound to the weak externs in libonion_detour (global scope, external linkage - must stay outside
 * the anonymous namespace below). With no HEN, kstuff makes sceKernelMprotect work from userland
 * (the "HV bypass"); the detour library and our own patches go through it. Filled and probed in
 * resolve_symbols. */
int (*sceKernelMprotect)(void *addr, size_t len, int prot) = nullptr;
bool has_hv_bypass = false;

namespace {

/* ShellUI is sandboxed: the plugin's /data/GalaxyMenu is /user/data/GalaxyMenu here.
 * The OnionHEN paths are kept as a fallback for a renderer meeting an older plugin. */
const char *const kDirCandidates[] = {"/user/data/GalaxyMenu", "/data/GalaxyMenu",
                                      "/user/data/OnionHEN/galaxymenu", "/data/OnionHEN/galaxymenu"};
char g_dir[64], g_scene_path[48] = "Game";
char g_log_path[96], g_screen_path[96], g_input_path[96], g_input_tmp_path[96], g_fx_path[96];
char g_live_path[96], g_layer_path[96];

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
    snprintf(g_live_path, sizeof(g_live_path), "%s/live.bin", dir);
    snprintf(g_layer_path, sizeof(g_layer_path), "%s/home_layer.txt", dir);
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
void (*mono_gchandle_free)(uint32_t); /* optional */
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
int (*sceAudioOutInit)();
int (*sceAudioOutOpen)(int, int, int, uint32_t, uint32_t, uint32_t);
int (*sceAudioOutOutput)(int, const void *);
int (*sceAudioOutClose)(int);
int (*scePthreadSetprio)(void *, int); /* optional */
void *(*scePthreadSelf)();
volatile int g_audio_port; /* from screen.bin, read by the sound thread */
volatile bool g_audio_stop;

MonoDomain *g_domain;
MonoClass *g_widget_class, *g_panel_class, *g_image_class, *g_label_class, *g_color_class, *g_font_class, *g_scene_class;
MonoMethod *g_image_load; /* ImageBox.LoadAsync(uri), null: no artwork */
MonoMethod *g_append_child, *g_find_by_name, *g_remove_from_parent, *g_color_ctor, *g_font_ctor;
uint32_t g_game_handle;                /* scene the window is drawn on right now */
uint32_t g_handle_game, g_handle_home; /* "Game" layer / layer above the home screen (0: not known yet) */
MonoClass *g_layers;                   /* LayerManager */
MonoMethod *g_find_scene;              /* LayerManager.FindContainerSceneByPath */
MonoMethod *g_is_game_focus;           /* LayerManager.IsGameLayerFullScreenFocused */
bool g_scene_fixed;                    /* scene.txt picked one scene */
int g_scene_active, g_scene_want;      /* 0: game layer, 1: home screen layer */

void (*g_prev_update)(MonoObject *);
volatile bool g_armed;

bool g_quiet; /* mutes setup retries in the log */
bool g_home_front;       /* the home screen (not a game) is in front */
int g_hen;               /* NM_HEN_*, from screen.bin */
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

void set_bool(MonoClass *klass, MonoObject *obj, const char *name, bool value) {
  uint8_t raw = value ? 1 : 0;
  void *args[1] = {&raw};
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

/* ---- artwork: skin/NN.png from the plugin, copied to where image widgets can load it ---- */

/* Image widgets hang the system UI when they are pointed at /data, so the files go
 * to ShellUI's own scratch folder first, and only a verified copy is ever used. */
const char *const kArtDirs[] = {"/Temp", "/download", "/system_tmp"};
const char *g_art_dir;
uint32_t g_art_ready, g_art_copying; /* skin ids: usable set / set being copied */
int g_art_next, g_art_dir_index;
bool g_art_failed;

void art_path(char *out, size_t size, const char *dir, uint32_t skin, int image) {
  snprintf(out, size, "%s/gxm_%08x_%02d.png", dir, skin, image);
}

bool copy_file(const char *from, const char *to) {
  static uint8_t buffer[32 * 1024];
  const int in = open(from, O_RDONLY);
  if (in < 0) return false;
  const int out = open(to, O_WRONLY | O_CREAT | O_TRUNC, 0666);
  if (out < 0) { close(in); return false; }
  ssize_t n;
  off_t total = 0;
  bool ok = true;
  while (ok && (n = read(in, buffer, sizeof(buffer))) > 0) {
    ok = write(out, buffer, n) == n;
    total += n;
  }
  close(in);
  close(out);
  struct stat st;
  return ok && n == 0 && total > 0 && stat(to, &st) == 0 && st.st_size == total;
}

/* Copies a few files per frame. Returns true once the set for `skin` is usable,
 * or when it is clear there will be no artwork (the menu then uses plain panels). */
bool prepare_art(uint32_t skin) {
  if (g_art_failed || !g_image_load || skin == NM_SKIN_NONE) return true;
  if (skin == 0) return false; /* the plugin is still drawing it */
  if (skin == g_art_ready) return true;
  if (skin != g_art_copying) { g_art_copying = skin; g_art_next = 0; }
  for (int i = 0; i < 6 && g_art_next < NM_IMG_COUNT; ++i) {
    char from[128], to[128];
    snprintf(from, sizeof(from), "%s/skin/%02d.png", g_dir, g_art_next);
    art_path(to, sizeof(to), kArtDirs[g_art_dir_index], skin, g_art_next);
    if (copy_file(from, to)) { ++g_art_next; continue; }
    unlink(to);
    logf("artwork: cannot copy %s to %s", from, to);
    g_art_next = 0;
    if (++g_art_dir_index >= static_cast<int>(sizeof(kArtDirs) / sizeof(kArtDirs[0]))) {
      g_art_failed = true;
      logf("artwork: no usable folder, drawing plain panels");
      return true;
    }
    return false;
  }
  if (g_art_next < NM_IMG_COUNT) return false;
  if (g_art_ready) {
    for (int i = 0; i < NM_IMG_COUNT; ++i) {
      char old[128];
      art_path(old, sizeof(old), g_art_dir, g_art_ready, i);
      unlink(old);
    }
  }
  g_art_dir = kArtDirs[g_art_dir_index];
  g_art_ready = skin;
  logf("artwork: %d images ready in %s", NM_IMG_COUNT, g_art_dir);
  return true;
}

/* ---- widgets for the elements of nm_view.h ---- */

constexpr float kOffScreen = -8192.0f; /* hidden widgets wait here */
constexpr int kPerFrame = 20;          /* widgets created per frame, to avoid hitches */

struct Slot {
  uint32_t outer; /* the image / panel, or the cell a label sits in */
  uint32_t label;
  nm_elem shown;
};
Slot g_slots[NM_EL_COUNT];
nm_elem g_elems[NM_EL_COUNT];
bool g_window_shown;
bool g_with_art; /* the window on screen was built with images */
uint32_t g_holder; /* one see-through panel that carries the whole window */

void drop_handle(uint32_t &handle) {
  if (handle && mono_gchandle_free) mono_gchandle_free(handle);
  handle = 0;
}

MonoObject *target_of(uint32_t handle) { return handle ? mono_gchandle_get_target(handle) : nullptr; }

/* Creates a named Panel on `root`. rgba == nullptr leaves it transparent. */
MonoObject *make_panel(MonoObject *root, const char *name, float x, float y, float w, float h, const uint8_t *rgba);

/* Points an Image widget at the artwork file for `image`. */
void load_image_source(MonoObject *box, int image) {
  char path[128], uri[144];
  art_path(path, sizeof(path), g_art_dir, g_art_ready, image);
  snprintf(uri, sizeof(uri), "file://%s", path);
  void *load_args[1] = {mono_string_new(g_domain, uri)};
  invoke(g_image_load, box, load_args);
}

MonoObject *make_image(MonoObject *parent, const char *name, const nm_elem &e, float y) {
  MonoObject *box = mono_object_new(g_domain, g_image_class);
  if (!box) return nullptr;
  mono_runtime_object_init(box);
  set_string(g_image_class, box, "Name", name);
  set_float(g_image_class, box, "X", e.x);
  set_float(g_image_class, box, "Y", y);
  set_float(g_image_class, box, "Width", e.w);
  set_float(g_image_class, box, "Height", e.h);
  /* Hidden images wait off screen. Without this the system UI drops their pictures and
   * loads them again when they come back, which shows as a blink. */
  set_bool(g_image_class, box, "SuppressResourceCacheOut", true);
  load_image_source(box, e.image);
  void *args[1] = {box};
  invoke(g_append_child, parent, args);
  return box;
}

/* A label sits in an invisible cell panel that fixes its position (the way
 * OnionHEN's monitor bar places its text). */
MonoObject *make_label(MonoObject *cell, const char *name, const nm_elem &e) {
  MonoObject *text = mono_object_new(g_domain, g_label_class);
  if (!text) return nullptr;
  mono_runtime_object_init(text);
  set_string(g_label_class, text, "Name", name);
  set_int(g_label_class, text, "PositionType", 1);
  set_float(g_label_class, text, "MarginLeft", 0.0f);
  set_float(g_label_class, text, "MarginTop", 0.0f);
  set_float(g_label_class, text, "Width", e.w);
  set_string(g_label_class, text, "Text", e.text);

  /* UIFont is a struct like UIColor: (size, style 1 = bold, weight). */
  MonoObject *boxed = mono_object_new(g_domain, g_font_class);
  if (boxed) {
    int32_t size = static_cast<int32_t>(e.font), style = 1, weight = 700;
    void *font = mono_object_unbox(boxed);
    void *ctor_args[3] = {&size, &style, &weight};
    invoke(g_font_ctor, font, ctor_args);
    void *font_args[1] = {font};
    invoke(setter(g_label_class, "Font"), text, font_args);
  }
  set_int(g_label_class, text, "HorizontalAlignment", 0);
  set_int(g_label_class, text, "VerticalAlignment", 0);
  set_color(g_label_class, text, "TextColor", e.rgba);
  set_int(g_label_class, text, "FitWidthToText", 0);
  set_int(g_label_class, text, "FitHeightToText", 1);
  set_int(g_label_class, text, "NumberOfLines", 1);
  void *args[1] = {text};
  invoke(g_append_child, cell, args);
  return text;
}

void create_element(MonoObject *holder, int index) {
  const nm_elem &e = g_elems[index];
  Slot &slot = g_slots[index];
  slot.shown = e;
  char name[32];
  snprintf(name, sizeof(name), "id_gxm_%d", index);
  const float y = e.visible ? e.y : kOffScreen;
  MonoObject *outer = nullptr;
  if (e.kind == NM_E_IMAGE) {
    if (!g_with_art) return; /* plain look: nothing to show here */
    outer = make_image(holder, name, e, y);
  } else {
    outer = make_panel(holder, name, e.x, y, e.w, e.h, e.kind == NM_E_PANEL ? e.rgba : nullptr);
  }
  if (!outer) return;
  slot.outer = mono_gchandle_new(outer, 0);
  if (e.kind != NM_E_TEXT) return;
  snprintf(name, sizeof(name), "id_gxm_t%d", index);
  MonoObject *label = make_label(outer, name, e);
  if (label) slot.label = mono_gchandle_new(label, 0);
}

int g_changed_images, g_changed_panels, g_changed_texts;

/* Brings one widget in line with what the view asks for; touches only what differs. */
void update_element(int index) {
  const nm_elem &e = g_elems[index];
  Slot &slot = g_slots[index];
  nm_elem &was = slot.shown;
  MonoObject *outer = target_of(slot.outer);
  if (!outer) return;
  MonoClass *klass = e.kind == NM_E_IMAGE ? g_image_class : g_panel_class;
  const float y = e.visible ? e.y : kOffScreen, old_y = was.visible ? was.y : kOffScreen;
  if (memcmp(&e, &was, sizeof(e)) != 0) ++(e.kind == NM_E_IMAGE ? g_changed_images : e.kind == NM_E_PANEL ? g_changed_panels : g_changed_texts);
  if (y != old_y) set_float(klass, outer, "Y", y);
  if (!e.visible) { was.visible = 0; return; } /* the rest can wait until it is shown */
  if (e.kind == NM_E_IMAGE && e.image != was.image) load_image_source(outer, e.image); /* a slot that changed picture */
  if (e.x != was.x) set_float(klass, outer, "X", e.x);
  if (e.w != was.w) set_float(klass, outer, "Width", e.w);
  if (e.h != was.h) set_float(klass, outer, "Height", e.h);
  const bool recolor = memcmp(e.rgba, was.rgba, sizeof(e.rgba)) != 0;
  if (e.kind == NM_E_PANEL && recolor) set_color(g_panel_class, outer, "BackgroundColor", e.rgba);
  if (e.kind == NM_E_TEXT) {
    MonoObject *label = target_of(slot.label);
    if (label) {
      if (e.w != was.w) set_float(g_label_class, label, "Width", e.w);
      if (strcmp(e.text, was.text) != 0) set_string(g_label_class, label, "Text", e.text);
      if (recolor) set_color(g_label_class, label, "TextColor", e.rgba);
    }
  }
  was = e;
}

/* ---- what is on screen vs. what the plugin wants ---- */

nm_screen_v1 g_want; /* latest screen.bin */
nm_live_v1 g_live;   /* latest live.bin (equalizer bars) */
int g_built;         /* elements created so far (0 .. NM_EL_COUNT) */
bool g_relayout;     /* take the window down and build it again */
bool g_dirty;
float g_width, g_height; /* size the window was laid out for */

/* What the widgets were built from; a change means building the window again. */
struct LayoutKey {
  uint32_t skin;
  uint8_t scale, opacity, theme[3];
  /* Field by field: the struct ends in padding, and memcmp would compare whatever is in there. */
  bool operator==(const LayoutKey &) const = default;
};
static_assert(std::has_unique_object_representations_v<fx_state_v1>, "compared with memcmp");
static_assert(std::has_unique_object_representations_v<nm_live_v1>, "compared with memcmp");
LayoutKey g_key;

LayoutKey key_of(const nm_screen_v1 &s) {
  LayoutKey k{};
  k.skin = s.skin;
  k.scale = s.scale_pct;
  k.opacity = s.opacity_pct;
  memcpy(k.theme, s.theme, 3);
  return k;
}

float g_anim_t; /* seconds since start, for the animated background scenes */

void build_view() {
  nm_view_build(&g_want, &g_live, g_width, g_height, g_with_art, g_anim_t, g_elems);
}

/* Takes the whole window off the screen at once: everything hangs on one panel. */
void remove_window() {
  MonoObject *holder = target_of(g_holder);
  static int logs;
  if (holder && logs < 40) { ++logs; logf("window: taken down"); }
  if (holder) invoke(g_remove_from_parent, holder, nullptr);
  drop_handle(g_holder);
  for (Slot &slot : g_slots) { drop_handle(slot.outer); drop_handle(slot.label); }
  g_built = 0;
  g_window_shown = false;
}

void note_update();

void apply_screen() {
  build_view();
  g_changed_images = g_changed_panels = g_changed_texts = 0;
  for (int i = 0; i < NM_EL_COUNT; ++i) update_element(i);
  note_update();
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
  for (auto &text : screen.gauge_text) text[sizeof(text) - 1] = '\0';
  for (auto &text : screen.side) text[sizeof(text) - 1] = '\0';
  for (auto &text : screen.info_title) text[sizeof(text) - 1] = '\0';
  for (auto &section : screen.info) for (auto &text : section) text[sizeof(text) - 1] = '\0';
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

bool read_live(nm_live_v1 *out) {
  const int fd = open(g_live_path, O_RDONLY);
  if (fd < 0) return false;
  nm_live_v1 live;
  const ssize_t n = read(fd, &live, sizeof(live));
  close(fd);
  if (n != (ssize_t)sizeof(live) || live.magic != NM_LIVE_MAGIC) return false;
  *out = live;
  return true;
}

/* ---- panels ---- */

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
int g_pad = -1, g_pad_errors;
bool g_pad_logged;
uint32_t g_prev_buttons;
int g_combo_frames, g_repeat_frames;
uint32_t g_repeat_button;
unsigned g_fast_poll; /* frames left of quick screen.bin polling after sending input */

bool g_searching;            /* looking for the home screen layer: Cross / Circle answer it */
int g_search_answer;         /* 1 yes, -1 cancel */
bool g_combo_home;           /* the combo was pressed on the home screen */
volatile bool g_block_input; /* the home screen must not see the controller */
bool g_wait_release;         /* keep blocking until the buttons that closed the menu are up */
int g_release_frames;
uint32_t g_sent_sequence;    /* screen sequence when the last key went out */
unsigned g_sent_frames;      /* frames since then without an answer */
bool g_waiting_answer, g_plugin_silent;

void push_key(uint16_t key) {
  if (!g_waiting_answer) { g_waiting_answer = true; g_sent_sequence = g_want.sequence; g_sent_frames = 0; }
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

/* False on the home screen while there is no layer for the window: a menu nobody
 * can see must not react to someone moving around the home screen. */
bool window_reachable() { return !g_home_front || g_scene_active == 1 || g_scene_fixed; }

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
  if (!scePadReadState || (!combo && !g_want.visible && !g_block_input && !g_searching)) return;
  if (g_pad < 0 && !open_pad()) return;

  uint8_t data[512];
  memset(data, 0, sizeof(data));
  if (scePadReadState(g_pad, data) != 0) {
    g_prev_buttons = 0;
    g_combo_frames = 0;
    if (g_wait_release) { g_wait_release = false; g_release_frames = 1; } /* nothing left to wait for */
    if (++g_pad_errors >= 60) { g_pad_errors = 0; g_pad = -1; } /* look the controller up again */
    return;
  }
  g_pad_errors = 0;
  uint32_t buttons;
  memcpy(&buttons, data, sizeof(buttons));
  /* The home screen gets the controller back once everything has been let go. */
  if (g_wait_release && (((buttons & 0x1fffff) == 0 && ++g_release_frames > 3) || ++g_release_frames > 180)) g_wait_release = false;

  /* The combo fires once per hold, after ~0.1 s, so a brush of the buttons does nothing. */
  if (combo && (buttons & combo) == combo) {
    if (++g_combo_frames == 6) {
      /* The home screen has its own rules (Settings > Combo on the home screen opens). */
      if (g_searching) g_search_answer = -1;
      else if (!g_home_front) push_key(NC_KEY_COMBO);
      else if (g_want.home_mode == NM_HOME_TOOLBOX) g_toolbox_req = true;
      else if (g_want.home_mode == NM_HOME_WINDOW) g_combo_home = true;
    }
    g_prev_buttons = buttons;
    return;
  }
  const bool combo_was_held = g_combo_frames > 0;
  g_combo_frames = 0;

  if (g_searching) {
    const uint32_t pressed = buttons & ~g_prev_buttons;
    if (pressed & 0x4000) g_search_answer = 1;
    else if (pressed & 0x2000) g_search_answer = -1;
  } else if (g_want.visible && window_reachable() && !combo_was_held) {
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

/* ---- notes for the log while the window is up: does something hide or rebuild it? ---- */

struct Watch { int updates, images, panels, texts, visible, attached, lines; unsigned since; };
Watch g_watch = {0, 0, 0, 0, -1, -1, 0, 0};

void note_update() {
  ++g_watch.updates;
  g_watch.images += g_changed_images;
  g_watch.panels += g_changed_panels;
  g_watch.texts += g_changed_texts;
}

bool get_bool(MonoClass *klass, MonoObject *obj, const char *name, bool fallback) {
  MonoObject *boxed = invoke(getter(klass, name), obj, nullptr);
  return boxed ? *static_cast<uint8_t *>(mono_object_unbox(boxed)) != 0 : fallback;
}

void watch_window(unsigned frame) {
  if (g_built != NM_EL_COUNT || g_watch.lines >= 80) return;
  MonoObject *scene = mono_gchandle_get_target(g_game_handle), *holder = target_of(g_holder);
  const int visible = scene ? get_bool(g_scene_class, scene, "ActualVisible", true) : 0;
  const int attached = holder && invoke(getter(g_widget_class, "ParentBase"), holder, nullptr) ? 1 : 0;
  if (visible != g_watch.visible || attached != g_watch.attached) {
    ++g_watch.lines;
    logf("watch: frame %u layer visible=%d window attached=%d", frame, visible, attached);
    g_watch.visible = visible;
    g_watch.attached = attached;
  }
  if (frame - g_watch.since < 600) return; /* ~10 s */
  if (g_watch.updates) {
    ++g_watch.lines;
    logf("watch: %d updates in %u frames: %d images, %d bars, %d texts", g_watch.updates, frame - g_watch.since,
         g_watch.images, g_watch.panels, g_watch.texts);
  }
  g_watch.updates = g_watch.images = g_watch.panels = g_watch.texts = 0;
  g_watch.since = frame;
}

/* ---- which scene is on screen: game layer or home screen layer ---- */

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
    static int differs;
    const bool home = !game_in_front();
    if (home == g_home_front) {
      if (differs > 0) logf("focus: ignored a short change (%d checks)", differs);
      differs = 0;
    } else if (++differs >= (g_built > 0 ? 5 : 1)) { /* an open window only moves when it is for real (~0.5 s) */
      differs = 0;
      g_home_front = home;
      logf("focus: %s in front", home ? "home screen" : "game");
    }
  }
  g_scene_want = (g_home_front && g_handle_home && g_want.home_mode == NM_HOME_WINDOW) ? 1 : 0;
  if (g_scene_want == g_scene_active) return false;
  MonoObject *root = root_widget();
  remove_window();
  if (root) {
    if (!remove_panels(root, 64)) return true;
  } else {
    g_panel_count = 0;
  }
  g_game_handle = g_scene_want ? g_handle_home : g_handle_game;
  g_scene_active = g_scene_want;
  logf("scene: drawing on the %s", g_scene_active ? "home screen layer" : "game layer");
  g_plan_size = g_plan_done = 0;
  g_rebuild = g_dirty = true;
  return true;
}

/* ---- the home screen layer ----
 *
 * The system UI is a stack of layers and the game layer is not shown on the home
 * screen. Which of the layers above it exists and is drawn differs between
 * firmwares, and code cannot tell whether something is really visible. So the
 * first time, a small box appears on one layer after the other and the user
 * presses Cross when it can be seen. The answer is kept in home_layer.txt.
 *
 * A name with a "+" means: not on the layer itself but on a scene of our own
 * added to it. "(root)" is the container that holds all layers. */

const char *const kLayerNames[] = {
    "SystemOverlay", "SystemFG", "SystemOverlay+", "Notification", "(root)+", "Impose", "SystemAlert", "PSMenu",
    "SystemDialog", "Overlay", "Dialog", "System", "Notification+", "SystemFG+", "TopMenu", "ShellApp", "TopMenu+", "(root)"};
constexpr int kLayerCount = static_cast<int>(sizeof(kLayerNames) / sizeof(kLayerNames[0]));
constexpr int kSearchFrames = 240; /* about four seconds per layer */

int g_search_list[kLayerCount], g_search_count, g_search_index;
unsigned g_search_frames;
uint32_t g_search_scene, g_search_previous; /* handles: layer shown now / the one before */
int g_search_shown_index, g_search_previous_index;
uint32_t g_search_box;
bool g_saved_layer_tried;
int g_seen_home_search = -1;

MonoObject *find_container(const char *name) {
  if (strncmp(name, "(root)", 6) == 0) {
    return g_layers ? invoke(mono_class_get_method_from_name(g_layers, "FindRootContainerScene", 0), nullptr, nullptr) : nullptr;
  }
  char plain[48];
  snprintf(plain, sizeof(plain), "%s", name);
  char *plus = strchr(plain, '+');
  if (plus) *plus = '\0';
  void *args[1] = {mono_string_new(g_domain, plain)};
  return invoke(g_find_scene, nullptr, args);
}

/* The scene to draw on for one entry of kLayerNames, or null. */
MonoObject *open_layer(const char *name) {
  MonoObject *container = find_container(name);
  if (!container || !strchr(name, '+')) return container;
  MonoMethod *add = mono_object_get_class
                        ? mono_class_get_method_from_name(mono_object_get_class(container), "AddScene", 1)
                        : nullptr;
  if (!add) return nullptr;
  MonoObject *scene = mono_object_new(g_domain, g_scene_class);
  if (!scene) return nullptr;
  mono_runtime_object_init(scene);
  set_bool(g_scene_class, scene, "Focusable", false); /* never take the focus from the home screen */
  void *args[1] = {scene};
  MonoObject *exception = nullptr;
  mono_runtime_invoke(add, container, args, &exception);
  if (exception) { logf("layer %s: AddScene -> %s", name, class_name(exception)); return nullptr; }
  return scene;
}

MonoObject *scene_root(uint32_t handle) {
  MonoObject *scene = target_of(handle);
  return scene ? invoke(getter(g_scene_class, "RootWidget"), scene, nullptr) : nullptr;
}

void screen_size(MonoObject *root, float *w, float *h) {
  *w = root ? get_float(root, "Width") : 0;
  *h = root ? get_float(root, "Height") : 0;
  if (*w > 1.0f && *h > 1.0f) return;
  MonoObject *game = scene_root(g_handle_game); /* a fresh scene may not know its size yet */
  *w = game ? get_float(game, "Width") : 0;
  *h = game ? get_float(game, "Height") : 0;
  if (*w <= 1.0f || *h <= 1.0f) { *w = 1920; *h = 1080; }
}

void load_saved_layer() {
  g_saved_layer_tried = true;
  const int fd = open(g_layer_path, O_RDONLY);
  if (fd < 0) return;
  char name[48];
  const ssize_t n = read(fd, name, sizeof(name) - 1);
  close(fd);
  if (n <= 0) return;
  name[n] = '\0';
  name[strcspn(name, "\r\n")] = '\0';
  MonoObject *scene = open_layer(name);
  if (scene) g_handle_home = mono_gchandle_new(scene, 1);
  logf("home layer: saved \"%s\" %s", name, scene ? "is there" : "was not found, the next combo looks for a new one");
}

void forget_layer() {
  unlink(g_layer_path);
  g_handle_home = 0; /* follow_scene moves everything back to the game layer */
  logf("home layer: forgotten on request");
}

void remove_search_box() {
  MonoObject *box = target_of(g_search_box);
  if (box) invoke(g_remove_from_parent, box, nullptr);
  drop_handle(g_search_box);
}

void search_text(MonoObject *box, int index, const char *text, float x, float y, float w, float font, const uint8_t *rgb) {
  char name[32];
  nm_elem e;
  memset(&e, 0, sizeof(e));
  snprintf(name, sizeof(name), "id_gxs_%d", index);
  MonoObject *cell = make_panel(box, name, x, y, w, font * 1.6f, nullptr);
  if (!cell) return;
  e.w = w; e.font = font;
  memcpy(e.rgba, rgb, 3); e.rgba[3] = 255;
  snprintf(e.text, sizeof(e.text), "%s", text);
  snprintf(name, sizeof(name), "id_gxs_t%d", index);
  make_label(cell, name, e);
}

/* Shows the question on candidate g_search_index; skips the ones that cannot be opened. */
bool show_search_box() {
  while (g_search_index < g_search_count) {
    const char *name = kLayerNames[g_search_list[g_search_index]];
    MonoObject *scene = open_layer(name);
    const uint32_t handle = scene ? mono_gchandle_new(scene, 1) : 0;
    MonoObject *root = scene_root(handle);
    if (!root) { logf("home layer: %s cannot be used", name); ++g_search_index; continue; }
    g_search_previous = g_search_scene;
    g_search_scene = handle;
    g_search_previous_index = g_search_shown_index;
    g_search_shown_index = g_search_index;
    g_search_frames = 0;

    float W, H;
    screen_size(root, &W, &H);
    const float k = H / 1080.0f, w = 860 * k, h = 230 * k;
    static const uint8_t ink[4] = {8, 14, 24, 245}, white[3] = {255, 255, 255}, grey[3] = {170, 182, 198};
    const uint8_t accent[4] = {g_want.theme[0], g_want.theme[1], g_want.theme[2], 255};
    MonoObject *box = make_panel(root, "id_gxs_box", (W - w) / 2, (H - h) / 2, w, h, ink);
    if (!box) { ++g_search_index; continue; }
    g_search_box = mono_gchandle_new(box, 0);
    make_panel(box, "id_gxs_line", 0, 0, w, 5 * k, accent);
    char text[96];
    search_text(box, 0, "Galaxy menu: one-time setup", 36 * k, 28 * k, w - 72 * k, 22 * k, accent);
    search_text(box, 1, "Can you see this box? Press Cross", 36 * k, 80 * k, w - 72 * k, 36 * k, white);
    snprintf(text, sizeof(text), "Test %d of %d.  Circle: cancel", g_search_index + 1, g_search_count);
    search_text(box, 2, text, 36 * k, 166 * k, w - 72 * k, 20 * k, grey);
    logf("home layer: test %d of %d on %s (%s) %.0fx%.0f", g_search_index + 1, g_search_count, name, class_name(scene), W, H);
    return true;
  }
  return false;
}

void start_search() {
  g_search_count = 0;
  for (int i = 0; i < kLayerCount; ++i) {
    MonoObject *container = find_container(kLayerNames[i]);
    if (container) g_search_list[g_search_count++] = i;
  }
  logf("home layer: %d of %d candidates exist", g_search_count, kLayerCount);
  g_search_index = 0;
  g_search_scene = g_search_previous = 0;
  g_search_answer = 0;
  g_searching = show_search_box();
  if (!g_searching) g_toolbox_req = true; /* nothing to draw on: at least open the Toolbox page */
}

void finish_search(int index, uint32_t scene) {
  remove_search_box();
  g_searching = false;
  g_search_answer = 0;
  if (!scene) return;
  const char *name = kLayerNames[g_search_list[index]];
  g_handle_home = scene;
  const int fd = open(g_layer_path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
  if (fd >= 0) { (void)!write(fd, name, strlen(name)); close(fd); }
  logf("home layer: %s it is", name);
  if (!g_want.visible) push_key(NC_KEY_COMBO); /* carry on with what the combo was for */
}

void tick_home() {
  if (!g_saved_layer_tried) load_saved_layer();
  if (g_seen_home_search != g_want.home_search && g_want.sequence) {
    if (g_seen_home_search >= 0) {
      forget_layer();
      if (g_home_front) g_combo_home = true; /* asked for on the home screen: start right away */
    }
    g_seen_home_search = g_want.home_search;
  }
  if (g_combo_home) {
    g_combo_home = false;
    if (g_handle_home) push_key(NC_KEY_COMBO);
    else if (!g_searching) start_search();
  }
  if (!g_searching) return;
  if (g_search_answer > 0) {
    /* A press right after a change was meant for the box before. */
    const bool late = g_search_frames < 30 && g_search_previous != 0;
    finish_search(late ? g_search_previous_index : g_search_index, late ? g_search_previous : g_search_scene);
    return;
  }
  if (g_search_answer < 0 || !g_home_front) { finish_search(0, 0); return; }
  if (++g_search_frames < kSearchFrames) return;
  remove_search_box();
  ++g_search_index;
  if (!show_search_box()) {
    logf("home layer: none of the candidates was confirmed");
    finish_search(0, 0);
    g_toolbox_req = true;
  }
}

/* ---- keeping the controller away from the home screen while the menu is open ----
 *
 * The system UI reads the controller through GamePad.GetData, which OnionHEN
 * already detours; this chains onto that. The menu itself reads the pad directly. */

struct GamePadData {
  bool skip;
  uint32_t buttons, previous, down, up;
  float left_x, left_y, right_x, right_y;
};
GamePadData (*g_prev_get_data)(int);
volatile bool g_input_hooked;

GamePadData get_data_hook(int device) {
  GamePadData data = g_prev_get_data(device);
  if (g_block_input) {
    data.buttons = data.previous = data.down = data.up = 0;
    data.left_x = data.left_y = data.right_x = data.right_y = 0;
  }
  return data;
}

void update_input_block() {
  /* A plugin that stopped answering must not leave the home screen without a controller. */
  if (g_waiting_answer) {
    if (g_want.sequence != g_sent_sequence) { g_waiting_answer = g_plugin_silent = false; }
    else if (++g_sent_frames == 600) { g_plugin_silent = true; logf("plugin: no answer for 10 s, hiding the menu"); }
  }
  const bool menu = g_want.visible && g_want.home_mode == NM_HOME_WINDOW && g_handle_home && !g_plugin_silent;
  const bool wanted = g_home_front && g_pad >= 0 && (g_searching || menu);
  if (g_block_input && !wanted && !g_wait_release && g_release_frames == 0) g_wait_release = true;
  if (wanted) { g_wait_release = false; g_release_frames = 0; }
  if (!wanted && !g_wait_release) g_release_frames = 0;
  g_block_input = wanted || g_wait_release;
}

/* Second lock: ask the home screen's own layer to ignore input. The calls are counted by
 * the system UI, so every suspend must get exactly one resume. */
uint32_t g_locked_scene;

void lock_home(bool lock) {
  if (lock == (g_locked_scene != 0)) return;
  static int logs;
  if (lock) {
    void *args[1] = {mono_string_new(g_domain, "TopMenu")};
    MonoObject *scene = invoke(g_find_scene, nullptr, args);
    MonoMethod *suspend = mono_class_get_method_from_name(g_scene_class, "SuspendInputEvents", 0);
    MonoMethod *resume = mono_class_get_method_from_name(g_scene_class, "ResumeInputEvents", 0);
    static bool unusable;
    if (unusable) return;
    MonoObject *exception = nullptr;
    if (scene && suspend && resume) mono_runtime_invoke(suspend, scene, nullptr, &exception);
    unusable = !scene || !suspend || !resume || exception;
    if (!unusable) g_locked_scene = mono_gchandle_new(scene, 0);
    if (logs < 20) {
      ++logs;
      logf("input: home screen %s (scene=%d suspend=%d resume=%d), pad hook %s", unusable ? "cannot be locked" : "locked",
           scene != nullptr, suspend != nullptr, resume != nullptr, g_input_hooked ? "active" : "missing");
    }
    return;
  }
  MonoObject *scene = target_of(g_locked_scene);
  if (scene) invoke(mono_class_get_method_from_name(g_scene_class, "ResumeInputEvents", 0), scene, nullptr);
  drop_handle(g_locked_scene);
  if (logs < 20) { ++logs; logf("input: home screen unlocked"); }
}

/* ---- home screen: open the plugin's page in the Toolbox (Settings) ---- */

const char *class_name(MonoObject *obj) {
  if (!obj || !mono_object_get_class || !mono_class_get_name) return "?";
  MonoClass *klass = mono_object_get_class(obj);
  const char *name = klass ? mono_class_get_name(klass) : nullptr;
  return name ? name : "?";
}

void open_toolbox_page() {
  if (nm_hen_chains_like_etahen(g_hen)) { logf("toolbox: %s has no page for this plugin", nm_hen_name(g_hen)); return; }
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
  g_anim_t = (float)g_frame / 60.0f;
  if (g_frame % 60 == 30 && !g_retiring) check_retire();
  if (g_retiring) {
    /* Take everything down a little per frame, then go quiet for good. */
    MonoObject *root = root_widget();
    g_block_input = false;
    g_audio_stop = true;
    lock_home(false);
    remove_window();
    remove_search_box();
    if (root && !remove_panels(root, kPerFrame)) return;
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
      g_audio_port = static_cast<int>(screen.audio_port);
      g_dirty = true;
      if (g_built > 0 && screen.visible && key_of(screen) != g_key) {
        g_relayout = true; /* theme / size / opacity / artwork changed */
        static int logs;
        if (logs < 20) {
          ++logs;
          logf("window: look changed (artwork %08x -> %08x, size %d%%, opacity %d%%), building it again", g_key.skin, screen.skin,
               screen.scale_pct, screen.opacity_pct);
        }
      }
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
  /* The equalizer moves on its own while music plays. */
  if (g_built == NM_EL_COUNT && g_frame % 4 == 0) {
    nm_live_v1 live;
    if (read_live(&live) && memcmp(&live, &g_live, sizeof(live)) != 0) {
      g_live = live;
      if (!g_dirty) {
        build_view();
        for (int i = 0; i < NM_EQ_BANDS; ++i) update_element(NM_EL_EQ + i);
      }
    }
  }
  /* Animated background scenes (snow, fireworks, waifu motes) move every frame. */
  if (g_built == NM_EL_COUNT && g_want.visible && g_want.scene != NM_SCENE_STANDARD && !g_dirty && g_frame % 2 == 0) {
    build_view();
    for (int i = NM_EL_PART; i < NM_EL_COUNT; ++i) update_element(i);
  }
  /* A user may log in after boot; retry the pad a few times per second. */
  if (g_pad >= 0 || g_frame % 20 == 0) poll_pad();
  tick_home();
  update_input_block();
  lock_home(g_block_input);
  flush_input();
  watch_window(g_frame);
  if (follow_scene()) return;

  const bool effects_busy = g_rebuild || g_plan_done < g_plan_size;
  /* On the home screen the window needs its own layer. */
  const bool want_window = g_want.visible != 0 && !g_plugin_silent && window_reachable();
  if (!want_window && g_built == 0 && !effects_busy) return;
  if (want_window && g_built == NM_EL_COUNT && !g_dirty && !g_relayout && !effects_busy) return;

  MonoObject *root = root_widget();
  if (!root) return;

  /* Effects first: they must sit below the window, so the window is rebuilt after them. */
  if (effects_busy) {
    if (g_rebuild) {
      if (!remove_panels(root, 80)) return; /* keep clearing next frame */
      float W, H;
      screen_size(root, &W, &H);
      make_plan(W, H);
      g_rebuild = false;
      if (g_plan_logs < 20) {
        ++g_plan_logs;
        logf("effects: %d panels on %.0fx%.0f (enabled=%d)", g_plan_size, W, H, g_state.enabled);
      }
    }
    if (g_plan_done < g_plan_size) {
      remove_window(); /* panels added now would land above it */
      for (int i = 0; i < 32 && g_plan_done < g_plan_size; ++i) {
        const Rect &r = g_plan[g_plan_done++];
        add_panel(root, r.x, r.y, r.w, r.h, r.rgba);
      }
      if (g_plan_done < g_plan_size) return;
    }
  }

  if (!want_window) { remove_window(); g_relayout = false; return; }
  if (g_relayout) {
    /* Get the new artwork first and keep the old window up until it is there. */
    if (prepare_art(g_want.skin)) {
      remove_window();
      g_relayout = false;
    }
  }

  if (g_built < NM_EL_COUNT) {
    if (g_built == 0) {
      /* Still being drawn: open with the plain look, the artwork follows by itself. */
      if (g_want.skin != 0 && !prepare_art(g_want.skin)) return;
      g_with_art = g_image_load && !g_art_failed && g_want.skin != 0 && g_want.skin == g_art_ready;
      screen_size(root, &g_width, &g_height);
      g_key = key_of(g_want);
      MonoObject *holder = make_panel(root, "id_gxm_window", 0, kOffScreen, g_width, g_height, nullptr);
      if (!holder) return;
      g_holder = mono_gchandle_new(holder, 0);
      build_view();
      static int logs;
      if (logs < 20) {
        ++logs;
        logf("window: %d widgets on %.0fx%.0f size=%d%% opacity=%d%% artwork=%s", NM_EL_COUNT, g_width, g_height,
             g_want.scale_pct, g_want.opacity_pct, g_with_art ? g_art_dir : "none");
      }
    }
    MonoObject *holder = target_of(g_holder);
    if (!holder) { remove_window(); return; }
    for (int i = 0; i < kPerFrame && g_built < NM_EL_COUNT; ++i) create_element(holder, g_built++);
    if (g_built < NM_EL_COUNT) return;
    g_dirty = true;
  }
  if (g_dirty) {
    g_dirty = false;
    apply_screen();
    if (!g_window_shown) {
      /* Put together out of sight, so it appears in one piece. */
      if (MonoObject *holder = target_of(g_holder)) set_float(g_panel_class, holder, "Y", 0.0f);
      g_window_shown = true;
    }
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
  static const char *const kernels[] = {"libkernel_sys.sprx", "libkernel_web.sprx", "libkernel.sprx"};
  for (const char *name : kernels) {
    const int kernel = (scePthreadSetprio && sceKernelMprotect) ? 0 : get_module_handle(pid, name);
    if (!kernel) continue;
    if (sym(kernel, "scePthreadSetprio", scePthreadSetprio)) sym(kernel, "scePthreadSelf", scePthreadSelf);
    if (!sceKernelMprotect) sym(kernel, "sceKernelMprotect", sceKernelMprotect);
  }
  /* Probe kstuff's userland mprotect once, exactly as OnionHEN's ShellUI does: if it can make a
   * page RWX, detours can use it - the only way to patch the system UI with no HEN. */
  if (sceKernelMprotect) {
    alignas(0x4000) static uint8_t probe[0x4000];
    has_hv_bypass = sceKernelMprotect(probe, sizeof(probe), PROT_READ | PROT_WRITE | PROT_EXEC) == 0;
  }
  logf("init: hv-bypass mprotect=%d (sceKernelMprotect=%p)", has_hv_bypass ? 1 : 0,
       reinterpret_cast<void *>(sceKernelMprotect));
  const int audio = get_module_handle(pid, "libSceAudioOut.sprx");
  if (audio) {
    sym(audio, "sceAudioOutInit", sceAudioOutInit);
    sym(audio, "sceAudioOutOpen", sceAudioOutOpen);
    sym(audio, "sceAudioOutOutput", sceAudioOutOutput);
    sym(audio, "sceAudioOutClose", sceAudioOutClose);
  }
  logf("init: sound module=%d open=%p output=%p", audio, reinterpret_cast<void *>(sceAudioOutOpen),
       reinterpret_cast<void *>(sceAudioOutOutput));
  sym(mono, "mono_gchandle_free", mono_gchandle_free);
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
/* The Mono introspection dump below is heavy: it walks every method and property of several classes
 * and takes the Mono loader lock while it does. That stalls whatever else runs on Mono in ShellUI -
 * under nexHEN, which keeps patching the React-Native home screen, it froze the UI for the whole
 * load and could take ShellUI down. It is a development aid only, so it is off unless the user drops
 * an empty "log_mono" in the menu folder. The menu itself never needs it. */
bool verbose_logging() {
  char path[96];
  snprintf(path, sizeof(path), "%s/log_mono", g_dir);
  return access(path, F_OK) == 0;
}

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
  if (!verbose_logging()) return; /* diagnostic only; skipping it keeps the load light and lock-free */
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
  g_image_class = mono_class_from_name(pui, "Sce.PlayStation.PUI.UI2", "ImageBox");
  g_image_load = g_image_class ? mono_class_get_method_from_name(g_image_class, "LoadAsync", 1) : nullptr;
  if (!g_image_load && !quiet) logf("init: no ImageBox.LoadAsync(uri), the menu uses plain panels");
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
  g_layers = layers;
  g_find_scene = find;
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
  /* The game layer is only on screen while a game is in front;
   * IsGameLayerFullScreenFocused tells when to use the home screen layer instead. */
  g_scene_fixed = strcmp(g_scene_path, "Game") != 0;
  if (!g_scene_fixed) {
    g_is_game_focus = layers ? mono_class_get_method_from_name(layers, "IsGameLayerFullScreenFocused", 0) : nullptr;
    if (!quiet) logf("init: game-focus check=%p", g_is_game_focus);
  }

  MonoClass *application = mono_class_from_name(pui, "Sce.PlayStation.PUI", "Application");
  MonoMethod *update = application ? mono_class_get_method_from_name(application, "Update", 0) : nullptr;
  if (!update) { if (!quiet) logf("init: Application.Update not found"); return false; }
  return true;
}

struct alignas(16) Block16 { uint64_t low, high; };

/* Make [addr, addr+len) readable, writable and executable. Prefer kstuff's userland mprotect (the
 * HV bypass) when it is there - it is the only path that works with no HEN. Fall back to the
 * ptrace-based kernel path only under a HEN; with no HEN that path fails and can reset ShellUI, so
 * there we report failure instead and the caller gives up cleanly. */
int rwx_protect(uint64_t addr, uint64_t len) {
  const int prot = PROT_READ | PROT_WRITE | PROT_EXEC;
  if (has_hv_bypass && sceKernelMprotect && sceKernelMprotect(reinterpret_cast<void *>(addr), len, prot) == 0) return 0;
  if (g_hen == NM_HEN_NONE) return -1;
  return kernel_mprotect(getpid(), addr, len, prot);
}

/*
 * Other ways to write a detour: a jump through a pointer elsewhere, `mov rax, target; jmp rax`,
 * or a short jump to one of these. Returns where the target is stored, 0 when it is none of them.
 */
uint64_t find_target_slot(uint64_t address) {
  constexpr uint64_t kPage = 0x4000;
  for (int hops = 0; hops < 4; ++hops) {
    /* System code can be execute-only; make it readable first. */
    const uint64_t first = address & ~(kPage - 1), last = (address + 15) & ~(kPage - 1);
    if (rwx_protect(first, last - first + kPage) != 0) return 0;
    uint8_t code[16];
    memcpy(code, reinterpret_cast<const void *>(address), sizeof(code));
    int32_t offset;
    if (code[0] == 0xff && code[1] == 0x25) {
      memcpy(&offset, code + 2, sizeof(offset));
      return address + 6 + static_cast<int64_t>(offset);
    }
    if (code[0] == 0x48 && code[1] == 0xb8 && code[10] == 0xff && code[11] == 0xe0) return address + 2;
    if (code[0] == 0x49 && code[1] == 0xbb && code[10] == 0x41 && code[11] == 0xff && code[12] == 0xe3) return address + 2;
    if (code[0] != 0xe9) return 0;
    memcpy(&offset, code + 1, sizeof(offset));
    address += 5 + static_cast<int64_t>(offset);
  }
  return 0;
}

/*
 * The detour OnionHEN and etaHEN place is `jmp [rip+0]` followed by the 8-byte target, written at
 * a 16-byte aligned method entry. Swap only that target, atomically, and keep
 * the old one as our "original". Refuse anything that does not look like it.
 * Other modules that chain the same way (ScreenFX) stack up cleanly.
 * etaHEN writes its jump in several steps instead of all at once: `seen` makes sure the same
 * target was there a second ago, so a half-written one is never taken for real.
 */
bool chain_hook(const char *label, MonoMethod *method, uint64_t mine, uint64_t *original, uint64_t *seen, bool quiet) {
  const uint64_t address = method ? mono_compile_method(method) : 0;
  if (!address || (address & 15) != 0) { if (!quiet) logf("hook: bad %s address %#lx", label, address); return false; }

  constexpr uint64_t kPage = 0x4000;
  if (rwx_protect(address & ~(kPage - 1), kPage) != 0) {
    if (!quiet) logf("hook: mprotect failed at %#lx", address);
    return false;
  }

  auto *target = reinterpret_cast<volatile Block16 *>(address);
  uint8_t current[16];
  memcpy(current, reinterpret_cast<const void *>(address), sizeof(current));
  static const uint8_t kJump[6] = {0xff, 0x25, 0, 0, 0, 0};
  if (memcmp(current, kJump, sizeof(kJump)) != 0) {
    const uint64_t slot = g_hen != NM_HEN_ONION ? find_target_slot(address) : 0;
    uint64_t target_now = 0;
    if (slot) memcpy(&target_now, reinterpret_cast<const void *>(slot), sizeof(target_now));
    if (target_now) {
      if (*seen != target_now) { *seen = target_now; return false; }
      *original = target_now;
      bool swapped;
      if (slot >= address && slot + sizeof(uint64_t) <= address + sizeof(Block16)) {
        /* The target lives inside the 16-byte method entry (mov r11,imm64; jmp r11, or mov rax,...).
         * Patch it with the same atomic 16-byte write as the jmp [rip] case: a thread running the
         * method must never read a half-updated address and jump into hyperspace (that reset
         * SceShellUI under nexHEN). cmpxchg16b also fails cleanly if the HEN rewrote it meanwhile. */
        uint8_t want[sizeof(Block16)];
        memcpy(want, current, sizeof(want));
        memcpy(want + (slot - address), &mine, sizeof(mine));
        Block16 expected, desired;
        memcpy(&expected, current, sizeof(expected));
        memcpy(&desired, want, sizeof(desired));
        unsigned char exchanged = 0;
        __asm__ volatile("lock; cmpxchg16b %1; sete %0"
                         : "=q"(exchanged), "+m"(*target), "+a"(expected.low), "+d"(expected.high)
                         : "b"(desired.low), "c"(desired.high)
                         : "cc", "memory");
        swapped = exchanged != 0;
      } else {
        swapped = __sync_bool_compare_and_swap(reinterpret_cast<uint64_t *>(slot), target_now, mine);
      }
      logf("hook: %s=%#lx (%02x %02x) slot=%#lx previous=%#lx mine=%#lx %s", label, address, current[0], current[1], slot,
           target_now, mine, swapped ? "chained" : "changed under us, not installed");
      return swapped;
    }
    if (!quiet) {
      logf("hook: %s is not detoured by %s yet (%02x %02x %02x %02x %02x %02x)", label, nm_hen_name(g_hen), current[0],
           current[1], current[2], current[3], current[4], current[5]);
    }
    return false;
  }
  uint64_t previous;
  memcpy(&previous, current + 6, sizeof(previous));
  if (g_hen != NM_HEN_ONION && *seen != previous) { *seen = previous; return false; }
  *original = previous; /* must be in place before the first call arrives */

  uint8_t wanted[16];
  memcpy(wanted, current, sizeof(wanted));
  memcpy(wanted + 6, &mine, sizeof(mine));

  Block16 expected, desired;
  memcpy(&expected, current, sizeof(expected));
  memcpy(&desired, wanted, sizeof(desired));
  unsigned char exchanged = 0;
  __asm__ volatile("lock; cmpxchg16b %1; sete %0"
                   : "=q"(exchanged), "+m"(*target), "+a"(expected.low), "+d"(expected.high)
                   : "b"(desired.low), "c"(desired.high)
                   : "cc", "memory");
  logf("hook: %s=%#lx previous=%#lx mine=%#lx %s", label, address, previous, mine,
       exchanged ? "chained" : "changed under us, not installed");
  return exchanged != 0;
}

bool chain_update_hook(MonoImage *pui, bool quiet) {
  static uint64_t seen;
  MonoClass *application = mono_class_from_name(pui, "Sce.PlayStation.PUI", "Application");
  return chain_hook("Update", application ? mono_class_get_method_from_name(application, "Update", 0) : nullptr,
                    reinterpret_cast<uint64_t>(&update_hook), reinterpret_cast<uint64_t *>(&g_prev_update), &seen, quiet);
}

/* Without this one the menu still works, but the home screen moves along underneath. */
bool chain_input_hook(bool quiet) {
  static uint64_t seen;
  MonoImage *core = open_image("Sce.PlayStation.Core.dll");
  MonoClass *pad = core ? mono_class_from_name(core, "Sce.PlayStation.Core.Input", "GamePad") : nullptr;
  if (!pad) { if (!quiet) logf("hook: GamePad class not found"); return false; }
  return chain_hook("GamePad.GetData", mono_class_get_method_from_name(pad, "GetData", 1),
                   reinterpret_cast<uint64_t>(&get_data_hook), reinterpret_cast<uint64_t *>(&g_prev_get_data), &seen, quiet);
}

/* ---- no HEN: install our own detour instead of chaining onto one ----
 *
 * DetourFunction writes `jmp [rip+0]` + target at the 16-byte aligned method entry (one atomic
 * cmpxchg16b), moving the overwritten prologue into a trampoline it returns. That trampoline is
 * our "original", so update_hook/get_data_hook keep calling the real method. This is the same code
 * OnionHEN uses to place the very hook we chain onto when a HEN is present.
 */
bool install_own_hook(const char *label, MonoMethod *method, void *mine, void **original) {
  const uint64_t address = method ? mono_compile_method(method) : 0;
  if (!address || (address & 15) != 0) { logf("hook: bad %s address %#lx", label, address); return false; }

  constexpr uint64_t kPage = 0x4000;
  if (rwx_protect(address & ~(kPage - 1), kPage) != 0) {
    logf("hook: mprotect failed at %#lx", address);
    return false;
  }
  const uint8_t *code = reinterpret_cast<const uint8_t *>(address);
  if (code[0] == 0xff && code[1] == 0x25) {
    logf("hook: %s at %#lx is already detoured; not installing our own over it", label, address);
    return false;
  }
  /* Log the live prologue first; it is on disk before the relocation that may fault ShellUI, so a
   * crash still leaves us the bytes to make the relocator handle this method next time. */
  logf("hook: own %s=%#lx prologue %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x",
       label, address, code[0], code[1], code[2], code[3], code[4], code[5], code[6], code[7], code[8], code[9],
       code[10], code[11], code[12], code[13], code[14], code[15]);
  void *trampoline = DetourFunction(address, mine);
  if (!trampoline) { logf("hook: installing our own %s at %#lx failed", label, address); return false; }
  *original = trampoline;
  logf("hook: own %s=%#lx installed (original=%p)", label, address, trampoline);
  return true;
}

/* With no HEN the plugin installs its own detour so the menu can appear - on by default, so nothing
 * has to be set up. It uses the same two-phase relocating detour OnionHEN uses to place its own
 * hooks, and fails safe (no patch, no crash) if a prologue cannot be relocated. A "no_own_hook" file
 * in the menu folder is an escape hatch to turn it off should it ever misbehave on some firmware. */
bool own_hook_disabled() {
  char path[96];
  snprintf(path, sizeof(path), "%s/no_own_hook", g_dir);
  return access(path, F_OK) == 0;
}

bool own_update_hook() {
  MonoImage *pui = open_image("Sce.PlayStation.PUI.dll");
  MonoClass *application = pui ? mono_class_from_name(pui, "Sce.PlayStation.PUI", "Application") : nullptr;
  return install_own_hook("Update", application ? mono_class_get_method_from_name(application, "Update", 0) : nullptr,
                          reinterpret_cast<void *>(&update_hook), reinterpret_cast<void **>(&g_prev_update));
}

bool own_input_hook() {
  MonoImage *core = open_image("Sce.PlayStation.Core.dll");
  MonoClass *pad = core ? mono_class_from_name(core, "Sce.PlayStation.Core.Input", "GamePad") : nullptr;
  if (!pad) { logf("hook: GamePad class not found"); return false; }
  return install_own_hook("GamePad.GetData", mono_class_get_method_from_name(pad, "GetData", 1),
                          reinterpret_cast<void *>(&get_data_hook), reinterpret_cast<void **>(&g_prev_get_data));
}

/* Dry run: just write the live method prologue to the log. Safe (no patching), so even without the
 * opt-in we learn the bytes a future own-detour must relocate. Used when nothing has detoured the
 * method to chain onto (nexHEN hooks the home screen through React Native, not this Mono method). */
void log_method_prologue(const char *label, MonoMethod *method) {
  const uint64_t address = method ? mono_compile_method(method) : 0;
  if (!address) { logf("hook: %s has no address to probe", label); return; }
  constexpr uint64_t kPage = 0x4000;
  if (rwx_protect(address & ~(kPage - 1), kPage) != 0) {
    logf("hook: %s=%#lx cannot be made readable to probe", label, address);
    return;
  }
  const uint8_t *c = reinterpret_cast<const uint8_t *>(address);
  logf("hook: %s=%#lx not detoured here; prologue %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x",
       label, address, c[0], c[1], c[2], c[3], c[4], c[5], c[6], c[7], c[8], c[9], c[10], c[11], c[12], c[13], c[14], c[15]);
}

void log_update_prologue() {
  MonoImage *pui = open_image("Sce.PlayStation.PUI.dll");
  MonoClass *application = pui ? mono_class_from_name(pui, "Sce.PlayStation.PUI", "Application") : nullptr;
  log_method_prologue("Update", application ? mono_class_get_method_from_name(application, "Update", 0) : nullptr);
}

void log_input_prologue() {
  MonoImage *core = open_image("Sce.PlayStation.Core.dll");
  MonoClass *pad = core ? mono_class_from_name(core, "Sce.PlayStation.Core.Input", "GamePad") : nullptr;
  if (pad) log_method_prologue("GamePad.GetData", mono_class_get_method_from_name(pad, "GetData", 1));
}

/* True only with no HEN at all: nothing has detoured the method, so chaining has nothing to grab and
 * the menu can appear only if we install our own detour. nexHEN does place a Mono detour (a
 * mov r11,imm64; jmp r11 one), so it chains like the others. */
static bool hen_needs_own_hook(int hen) { return hen == NM_HEN_NONE; }

/* ---- sound: plays what the plugin decodes (nm_audio.h says why it happens here) ---- */

int open_audio() {
  if (!sceAudioOutOpen || !sceAudioOutOutput || !sceAudioOutClose) return -1;
  const int init = sceAudioOutInit ? sceAudioOutInit() : 0; /* the system UI has usually done this already */
  /* system user, main port, 48 kHz, 16 bit stereo */
  const int handle = sceAudioOutOpen(0xFF, 0, 0, NM_AUDIO_BLOCK, NM_AUDIO_RATE, 1);
  logf("sound: init=0x%x open=0x%x", init, handle);
  return handle;
}

[[noreturn]] void sound_loop() {
  const nm_player_calls calls = {open_audio, sceAudioOutOutput, sceAudioOutClose};
  int logs = 0;
  /* This thread mostly sleeps, but when the console wants the next block it must not wait
   * behind the system UI's other work. Lower is more urgent; 700 is the default. */
  if (scePthreadSetprio && scePthreadSelf) logf("sound: priority -> 0x%x", scePthreadSetprio(scePthreadSelf(), 300));
  else logf("sound: priority stays as it is");
  for (;;) {
    if (g_audio_stop) sleep(0x100000);
    if (g_audio_port == 0) { usleep(100 * 1000); continue; }
    nm_player_stats stats;
    if (nm_player_run(g_audio_port, &calls, &g_audio_stop, &stats) != 0) { usleep(200 * 1000); continue; }
    if (logs < 60) {
      ++logs;
      logf("sound: done, %u blocks (%u with sound), %u gaps, %u late, slowest %u ms, lowest queue %u, %u errors (last 0x%x)",
           stats.blocks, stats.loud, stats.gaps, stats.late, stats.slowest, stats.lowest, stats.errors, stats.last_error);
    }
    if (stats.opened < 0) sleep(1);
  }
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
  /* With etaHEN the Toolbox can be switched on hours later: there it waits as long as it takes,
   * unless a newer build of the plugin turns up. */
  constexpr int kAttempts = 120;
  {
    static nm_screen_v1 first;
    if (read_screen(&first)) g_hen = first.hen;
  }
  /* Only etaHEN (2.5B) switches its Toolbox on late and needs the endless wait; nexHEN hooks at
   * boot through React Native, so there is nothing to wait for - treat it like no HEN here. */
  const bool patient = g_hen == NM_HEN_ETAHEN;
  logf("init: running under %s", nm_hen_name(g_hen));
  if (patient) onion_ready_signal_pid(NM_WAIT_NAME, pid);
  bool have_ui = false, hooked = false;
  for (int attempt = 1; ok && (patient || attempt <= kAttempts) && !hooked; ++attempt) {
    const bool quiet = attempt != 1 && attempt != kAttempts;
    if (!have_ui) have_ui = resolve_ui(quiet);
    if (have_ui) {
      g_rebuild = true; /* the first tick draws whatever fx.bin holds */
      g_armed = true;
      if (hen_needs_own_hook(g_hen)) {
        /* No HEN: chain onto an existing detour if one happens to be there (an unrecognised HEN),
         * otherwise install our own. The own detour needs a working userland mprotect - kstuff's HV
         * bypass - since there is no HEN kernel path; without it the menu needs a HEN. */
        hooked = chain_update_hook(open_image("Sce.PlayStation.PUI.dll"), true);
        if (!hooked && attempt == 1) log_update_prologue();
        if (!hooked && !has_hv_bypass) {
          if (attempt == 1) logf("hook: no HEN and no kstuff HV mprotect here; the in-game menu needs a HEN");
        } else if (!hooked && own_hook_disabled()) {
          if (attempt == 1) logf("hook: own-detour disabled by %s/no_own_hook", g_dir);
        } else if (!hooked) {
          hooked = own_update_hook();
        }
      } else {
        hooked = chain_update_hook(open_image("Sce.PlayStation.PUI.dll"), quiet);
      }
      if (!hooked) g_armed = false;
    }
    if (hooked) logf("init: hooked on attempt %d", attempt);
    else {
      /* With no HEN there is nothing to chain onto and retrying never changes that, so one try is
       * enough: give up now and let init restore the authid instead of churning ShellUI (and
       * holding it elevated) for two minutes, which could reset it. own-detour, when enabled, also
       * either takes on the first try or not at all. */
      if (g_hen == NM_HEN_NONE) break;
      sleep(attempt <= kAttempts ? 1 : 3);
      if (patient) check_retire();
      if (g_retiring) break;
    }
  }
  ok = ok && hooked;
  /* Tells the plugin this ShellUI instance already has a renderer. The marker lives on
   * tmpfs next to OnionHEN's own, so it cannot survive a reboot.
   * OnionHEN may place its own controller hook a little later than the frame hook. */
  if (ok) onion_ready_signal_pid(NM_READY_NAME, pid);
  /* nexHEN never detours GamePad.GetData, so there is nothing to chain onto; try a few times and
   * stop rather than spinning for a minute (the menu still works, the home screen just keeps moving
   * underneath it). The others may place their controller hook a little after the frame hook. */
  const int input_attempts = g_hen == NM_HEN_NEXHEN ? 3 : 60;
  for (int attempt = 1; ok && attempt <= input_attempts && !g_input_hooked; ++attempt) {
    if (hen_needs_own_hook(g_hen)) {
      g_input_hooked = chain_input_hook(true);
      if (!g_input_hooked && attempt == 1) log_input_prologue();
      if (!g_input_hooked && has_hv_bypass && !own_hook_disabled()) g_input_hooked = own_input_hook();
    } else {
      g_input_hooked = chain_input_hook(attempt != 1 && attempt != input_attempts);
    }
    if (!g_input_hooked) sleep(1);
  }
  if (old_authid) set_proc_authid(pid, old_authid);

  logf("init: %s", ok ? "ready" : "FAILED - nothing was hooked");

  /* Returning would run the payload's exit path inside ShellUI; this thread plays the music instead. */
  if (ok) sound_loop();
  for (;;) sleep(0x100000);
}

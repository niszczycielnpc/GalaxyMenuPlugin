/*
 * The galaxy menu hub: tabs (Main, Nitro Cheats, ScreenFX, Music, ELF Loader,
 * System, Settings, Credits), what each key does on each tab, and the freeze of the
 * running game while the menu is open. Platform independent: the host tests
 * drive it with the same calls the plugin's main loop makes.
 */
#pragma once

#include <stdint.h>

#include "fx_settings.h"
#include "nc_app.h"
#include "nm_elf.h"
#include "nm_music.h"
#include "nm_proc.h"
#include "nm_proto.h"
#include "nm_settings.h"
#include "nm_sys.h"

enum { NM_TAB_MAIN, NM_TAB_NITRO, NM_TAB_FX, NM_TAB_MUSIC, NM_TAB_ELF, NM_TAB_SYSTEM, NM_TAB_PROCS,
       NM_TAB_SETTINGS, NM_TAB_THEMES, NM_TAB_CREDITS, NM_TAB_COUNT };

typedef struct nm_hub {
    nm_settings *settings;
    nc_app *nitro;
    fx_settings *fx;
    nm_music *music;

    int hen; /* NM_HEN_*, set once it is known */
    int visible;
    int tab;
    int cursor[NM_TAB_COUNT];
    int music_top; /* first track row shown on the Music tab */
    nm_elf elf;
    int elf_top;
    int audio_port; /* last one published */
    uint64_t next_elf_scan;

    nm_proc_entry procs[NM_PROC_MAX]; /* Processes tab list */
    int proc_count;
    int proc_top; /* first process row shown */
    uint64_t next_proc_scan;

    char status[128];
    int status_style;
    uint64_t status_until;
    int confirm; /* 0, or 1 + action waiting for a second Cross */
    uint64_t confirm_until;

    int frozen_pid;
    uint64_t next_check;
    uint64_t next_sys;
    nm_sysinfo sys;
    uint8_t history[NM_HISTORY]; /* CPU temperature samples, oldest first */
    int home_search;             /* counts requests to find the home screen layer again */

    int dirty;
    int settings_dirty; /* the owner saves settings */
    int fx_dirty;       /* the owner saves and publishes the screen effects */
} nm_hub;

void nm_hub_init(nm_hub *h, nm_settings *settings, nc_app *nitro, fx_settings *fx, nm_music *music);
void nm_hub_key(nm_hub *h, int key);
void nm_hub_tick(nm_hub *h);
void nm_hub_render(nm_hub *h, nm_screen_v1 *screen);
/* Equalizer levels for the music bars. */
void nm_hub_live(nm_hub *h, nm_live_v1 *live);
/* True once after anything visible changed: time to render and publish. */
int nm_hub_take_dirty(nm_hub *h);
/* Resumes the game and closes the menu (plugin stopping). */
void nm_hub_shutdown(nm_hub *h);
/* Call after settings changed from outside the menu (Toolbox page, reload). */
void nm_hub_settings_changed(nm_hub *h);
const char *nm_tab_name(int tab);

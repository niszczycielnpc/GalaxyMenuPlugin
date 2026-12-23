/* MP3 player: a worker thread decodes (minimp3) and feeds the console's audio output. */
#pragma once

#include <pthread.h>
#include <stdint.h>

#define NM_MAX_TRACKS 256
#define NM_TRACK_NAME 72
#define NM_TRACK_PATH 200
#define NM_MUSIC_BANDS 14 /* equalizer bars (NM_EQ_BANDS in nm_proto.h) */

typedef struct nm_track {
    char name[NM_TRACK_NAME]; /* file name without ".mp3" */
    char path[NM_TRACK_PATH];
} nm_track;

enum { NM_MUSIC_STOPPED, NM_MUSIC_PLAYING, NM_MUSIC_PAUSED };

typedef struct nm_music {
    char dir[NM_TRACK_PATH];
    nm_track tracks[NM_MAX_TRACKS];
    int count;

    pthread_t thread;
    pthread_mutex_t lock;
    int started;
    volatile int quit;

    volatile int request;   /* track to start, -1 none */
    volatile int stop_req;  /* 1: stop and release the audio port */
    volatile int state;     /* NM_MUSIC_* */
    volatile int current;   /* playing/paused track, -1 none */
    volatile uint32_t pos_ms, len_ms; /* len_ms is an estimate for VBR files */
    volatile int volume;    /* 0..100 */
    volatile int repeat;    /* NM_REPEAT_* (nm_settings.h) */
    volatile int dirty;     /* the display should refresh */
    volatile uint8_t eq[NM_MUSIC_BANDS]; /* level per frequency band, 0..255 */
    char error[96];         /* last problem, "" when fine */
} nm_music;

void nm_music_init(nm_music *m, const char *dir, int volume, int repeat);
/* Rereads the music folder. Returns the number of tracks. The playing track keeps playing. */
int nm_music_rescan(nm_music *m);
void nm_music_play(nm_music *m, int index);
void nm_music_toggle_pause(nm_music *m);
void nm_music_stop(nm_music *m);
/* delta = +1 / -1; wraps; in shuffle mode +1 picks a random track. */
void nm_music_skip(nm_music *m, int delta);
void nm_music_set_volume(nm_music *m, int volume);
void nm_music_shutdown(nm_music *m);
int nm_music_take_dirty(nm_music *m);

#ifdef NM_HOST
extern volatile uint64_t nm_host_audio_frames; /* frames handed to the output */
extern int nm_host_null_audio;
extern volatile int nm_host_stall_ms;
#endif

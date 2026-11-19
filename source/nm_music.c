#include "nm_music.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

#define MINIMP3_IMPLEMENTATION
#include "minimp3.h"
#include "nm_settings.h"

#define OUT_RATE 48000
#define GRAIN 1024 /* sample frames per audio buffer: valid sizes are multiples of 256 */
#define MAX_FILE_BYTES (160u * 1024u * 1024u)

/* ---- audio sink ---- */

#ifdef NM_HOST
volatile uint64_t nm_host_audio_frames;
static int audio_open(char *err, size_t n) { (void)err; (void)n; return 0; }
static void audio_write(const int16_t *frames) {
    (void)frames;
    nm_host_audio_frames += GRAIN;
    if (!getenv("NM_AUDIO_FAST")) usleep((useconds_t)(GRAIN * 1000000ull / OUT_RATE));
}
static void audio_close(void) {}
#else
extern int sceAudioOutInit(void);
extern int sceAudioOutOpen(int user_id, int type, int index, uint32_t len, uint32_t freq, uint32_t param);
extern int sceAudioOutOutput(int handle, const void *ptr);
extern int sceAudioOutClose(int handle);

#define AUDIO_USER_SYSTEM 0xFF
#define AUDIO_PORT_MAIN 0
#define AUDIO_FORMAT_S16_STEREO 1

static int g_audio = -1;
static int g_audio_init;

static int audio_open(char *err, size_t n) {
    if (g_audio >= 0) return 0;
    if (!g_audio_init) { (void)sceAudioOutInit(); g_audio_init = 1; }
    const int handle = sceAudioOutOpen(AUDIO_USER_SYSTEM, AUDIO_PORT_MAIN, 0, GRAIN, OUT_RATE, AUDIO_FORMAT_S16_STEREO);
    if (handle < 0) {
        snprintf(err, n, "Audio output unavailable (0x%08x)", (unsigned)handle);
        return -1;
    }
    g_audio = handle;
    return 0;
}
static void audio_write(const int16_t *frames) { (void)sceAudioOutOutput(g_audio, frames); }
static void audio_close(void) {
    if (g_audio >= 0) { (void)sceAudioOutClose(g_audio); g_audio = -1; }
}
#endif

/* ---- track list ---- */

static int has_mp3_suffix(const char *name) {
    const size_t n = strlen(name);
    return n > 4 && strcasecmp(name + n - 4, ".mp3") == 0;
}

static int compare_tracks(const void *a, const void *b) {
    return strcasecmp(((const nm_track *)a)->name, ((const nm_track *)b)->name);
}

int nm_music_rescan(nm_music *m) {
    static nm_track found[NM_MAX_TRACKS];
    int count = 0;
    DIR *d = opendir(m->dir);
    if (d) {
        struct dirent *e;
        while (count < NM_MAX_TRACKS && (e = readdir(d)) != NULL) {
            if (e->d_name[0] == '.' || !has_mp3_suffix(e->d_name)) continue;
            nm_track *t = &found[count];
            snprintf(t->path, sizeof(t->path), "%s/%s", m->dir, e->d_name);
            snprintf(t->name, sizeof(t->name), "%.*s", (int)(strlen(e->d_name) - 4 > NM_TRACK_NAME - 1 ? NM_TRACK_NAME - 1 : strlen(e->d_name) - 4), e->d_name);
            ++count;
        }
        closedir(d);
    }
    qsort(found, (size_t)count, sizeof(found[0]), compare_tracks);

    pthread_mutex_lock(&m->lock);
    /* Keep the playing track playing: find it again by path. */
    int current = -1;
    if (m->current >= 0 && m->current < m->count) {
        for (int i = 0; i < count; ++i) {
            if (strcmp(found[i].path, m->tracks[m->current].path) == 0) { current = i; break; }
        }
    }
    memcpy(m->tracks, found, sizeof(found[0]) * (size_t)count);
    m->count = count;
    if (m->current >= 0 && current < 0 && m->state == NM_MUSIC_STOPPED) m->current = -1;
    else if (current >= 0) m->current = current;
    m->dirty = 1;
    pthread_mutex_unlock(&m->lock);
    return count;
}

/* ---- decoding ---- */

typedef struct resampler {
    double step, pos;
    int16_t prev_l, prev_r;
} resampler;

typedef struct sink {
    int16_t grain[GRAIN * 2];
    int fill;
    uint64_t played; /* frames handed to the audio output */
} sink;

static int gain_for(int volume) {
    const int v = volume < 0 ? 0 : volume > 100 ? 100 : volume;
    return v * v * 256 / 10000; /* squared: closer to how loudness is heard */
}

static int pending_request(nm_music *m) { return m->quit || m->stop_req || m->request >= 0; }

/* Pushes one resampled stereo frame; flushes a full grain. Returns 1 when playback must abort. */
static int emit(nm_music *m, sink *s, int l, int r) {
    const int gain = gain_for(m->volume);
    s->grain[s->fill * 2] = (int16_t)((l * gain) >> 8);
    s->grain[s->fill * 2 + 1] = (int16_t)((r * gain) >> 8);
    if (++s->fill < GRAIN) return 0;
    s->fill = 0;
    audio_write(s->grain);
    s->played += GRAIN;
    m->pos_ms = (uint32_t)(s->played * 1000 / OUT_RATE);
    m->dirty = 1;
    return pending_request(m);
}

static int resample_block(nm_music *m, sink *s, resampler *rs, const int16_t *pcm, int n, int channels) {
    if (n <= 0) return 0;
#define L(i) (pcm[(i) * channels])
#define R(i) (pcm[(i) * channels + (channels > 1 ? 1 : 0)])
    while (rs->pos < n - 1) {
        const int idx = (int)(rs->pos < 0 ? -1 : (int)rs->pos);
        const double frac = rs->pos - idx;
        const int al = idx >= 0 ? L(idx) : rs->prev_l, ar = idx >= 0 ? R(idx) : rs->prev_r;
        const int bl = L(idx + 1), br = R(idx + 1);
        if (emit(m, s, (int)(al + (bl - al) * frac), (int)(ar + (br - ar) * frac))) return 1;
        rs->pos += rs->step;
    }
    rs->pos -= n;
    rs->prev_l = L(n - 1);
    rs->prev_r = R(n - 1);
#undef L
#undef R
    return 0;
}

static int load_file(const char *path, uint8_t **out, size_t *size) {
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    const long length = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (length <= 0 || (unsigned long)length > MAX_FILE_BYTES) { fclose(f); return -1; }
    uint8_t *buf = malloc((size_t)length);
    if (!buf) { fclose(f); return -1; }
    const size_t got = fread(buf, 1, (size_t)length, f);
    fclose(f);
    if (got != (size_t)length) { free(buf); return -1; }
    *out = buf;
    *size = got;
    return 0;
}

enum { END_FINISHED, END_INTERRUPTED, END_FAILED };

static int play_track(nm_music *m, int index) {
    nm_track track;
    pthread_mutex_lock(&m->lock);
    if (index < 0 || index >= m->count) { pthread_mutex_unlock(&m->lock); return END_FAILED; }
    track = m->tracks[index];
    pthread_mutex_unlock(&m->lock);

    uint8_t *file = NULL;
    size_t size = 0;
    if (load_file(track.path, &file, &size) != 0) {
        snprintf(m->error, sizeof(m->error), "Cannot read %.60s", track.name);
        return END_FAILED;
    }
    if (audio_open(m->error, sizeof(m->error)) != 0) { free(file); return END_FAILED; }

    static mp3dec_t dec;
    static mp3d_sample_t pcm[MINIMP3_MAX_SAMPLES_PER_FRAME];
    static sink s;
    resampler rs = {0, 0, 0, 0};
    mp3dec_init(&dec);
    memset(&s, 0, sizeof(s));
    m->error[0] = '\0';
    m->current = index;
    m->state = NM_MUSIC_PLAYING;
    m->pos_ms = m->len_ms = 0;
    m->dirty = 1;

    size_t offset = 0;
    int result = END_FINISHED, decoded_any = 0;
    while (offset < size) {
        while (m->state == NM_MUSIC_PAUSED && !pending_request(m)) usleep(20000);
        if (pending_request(m)) { result = END_INTERRUPTED; break; }

        mp3dec_frame_info_t info;
        const int samples = mp3dec_decode_frame(&dec, file + offset, (int)(size - offset), pcm, &info);
        if (info.frame_bytes <= 0) break; /* only junk left */
        offset += (size_t)info.frame_bytes;
        if (samples <= 0 || info.hz <= 0) continue;

        if (!decoded_any) {
            decoded_any = 1;
            rs.step = (double)info.hz / OUT_RATE;
            if (info.bitrate_kbps > 0) m->len_ms = (uint32_t)((uint64_t)size * 8 / (uint32_t)info.bitrate_kbps);
        }
        if (resample_block(m, &s, &rs, pcm, samples, info.channels)) { result = END_INTERRUPTED; break; }
    }
    if (result == END_FINISHED && !decoded_any) {
        snprintf(m->error, sizeof(m->error), "Cannot decode %.58s", track.name);
        result = END_FAILED;
    }
    /* Flush the partial grain with silence so the last notes are heard. */
    if (result == END_FINISHED && s.fill > 0) {
        memset(&s.grain[s.fill * 2], 0, (size_t)(GRAIN - s.fill) * 2 * sizeof(int16_t));
        audio_write(s.grain);
    }
    free(file);
    return result;
}

static int pick_next(nm_music *m, int current, int delta, int auto_advance) {
    int count;
    pthread_mutex_lock(&m->lock);
    count = m->count;
    pthread_mutex_unlock(&m->lock);
    if (count <= 0) return -1;
    if (auto_advance) {
        if (m->repeat == NM_REPEAT_OFF) return current + 1 < count ? current + 1 : -1;
        if (m->repeat == NM_REPEAT_ONE) return current;
    }
    if (m->repeat == NM_REPEAT_SHUFFLE && delta > 0 && count > 1) {
        int next;
        do { next = rand() % count; } while (next == current);
        return next;
    }
    return ((current < 0 ? 0 : current) + delta + count) % count;
}

static void *worker(void *arg) {
    nm_music *m = arg;
    srand((unsigned)time(NULL));
    while (!m->quit) {
        if (m->stop_req) {
            m->stop_req = 0;
            m->state = NM_MUSIC_STOPPED;
            m->pos_ms = 0;
            audio_close();
            m->dirty = 1;
        }
        if (m->request < 0) { usleep(20000); continue; }

        int index = m->request;
        m->request = -1;
        while (index >= 0 && !m->quit) {
            const int result = play_track(m, index);
            if (result == END_INTERRUPTED) break; /* the loop above picks up request/stop */
            if (result == END_FAILED) { m->state = NM_MUSIC_STOPPED; audio_close(); m->dirty = 1; break; }
            index = pick_next(m, index, 1, 1);
            if (index < 0) { m->state = NM_MUSIC_STOPPED; m->pos_ms = 0; audio_close(); m->dirty = 1; }
        }
    }
    audio_close();
    return NULL;
}

/* ---- control (UI thread) ---- */

void nm_music_init(nm_music *m, const char *dir, int volume, int repeat) {
    memset(m, 0, sizeof(*m));
    snprintf(m->dir, sizeof(m->dir), "%s", dir);
    pthread_mutex_init(&m->lock, NULL);
    m->request = -1;
    m->current = -1;
    m->volume = volume;
    m->repeat = repeat;
    m->started = pthread_create(&m->thread, NULL, worker, m) == 0;
    (void)nm_music_rescan(m);
}

void nm_music_play(nm_music *m, int index) {
    if (!m->started || index < 0 || index >= m->count) return;
    m->error[0] = '\0';
    m->request = index;
    m->current = index;
    m->state = NM_MUSIC_PLAYING;
    m->dirty = 1;
}

void nm_music_toggle_pause(nm_music *m) {
    if (m->state == NM_MUSIC_PLAYING) m->state = NM_MUSIC_PAUSED;
    else if (m->state == NM_MUSIC_PAUSED) m->state = NM_MUSIC_PLAYING;
    m->dirty = 1;
}

void nm_music_stop(nm_music *m) {
    m->request = -1;
    m->stop_req = 1;
    m->dirty = 1;
}

void nm_music_skip(nm_music *m, int delta) {
    const int next = pick_next(m, m->current, delta, 0);
    if (next >= 0) nm_music_play(m, next);
}

void nm_music_set_volume(nm_music *m, int volume) {
    m->volume = volume < 0 ? 0 : volume > 100 ? 100 : volume;
    m->dirty = 1;
}

void nm_music_shutdown(nm_music *m) {
    if (!m->started) return;
    m->quit = 1;
    pthread_join(m->thread, NULL);
    m->started = 0;
}

int nm_music_take_dirty(nm_music *m) {
    const int d = m->dirty;
    m->dirty = 0;
    return d;
}

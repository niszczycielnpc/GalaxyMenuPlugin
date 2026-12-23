/*
 * Sound output, plugin side. The PS5 mutes programs that run in the background: they can
 * open an audio port and every call succeeds, but nothing is heard. The system UI is not
 * muted, not even while a game is running. So the plugin only decodes, and hands the
 * samples over a local socket to its renderer module there (nm_player.h).
 *
 * The player keeps up to NM_AUDIO_QUEUE blocks (0.7 s) so that neither side being late is
 * heard. It takes everything off the socket at once and reports each block it has played;
 * the plugin never sends more than fits. So commands do not wait behind the music, and
 * pause, skip and volume work right away in spite of the long queue.
 *
 *   plugin -> player: nm_audio_head, and after NM_AUDIO_DATA one block of samples
 *   player -> plugin: int32 result of opening the port, then a uint32 count of finished blocks
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#define NM_AUDIO_RATE 48000
#define NM_AUDIO_BLOCK 1024 /* sample frames, 21 ms; the console takes multiples of 256 */
#define NM_AUDIO_BLOCK_BYTES (NM_AUDIO_BLOCK * 4) /* 16 bit stereo */
#define NM_AUDIO_QUEUE 32
#define NM_AUDIO_START 10   /* blocks to collect before the sound starts */
#define NM_AUDIO_MAGIC 0x4F4C4741u

enum { NM_AUDIO_DATA = 1, NM_AUDIO_CLEAR, NM_AUDIO_PAUSE, NM_AUDIO_RESUME };

typedef struct nm_audio_head {
    uint32_t magic;
    uint16_t type; /* NM_AUDIO_* */
    uint16_t gain; /* volume, 0..256, applied by the player */
} nm_audio_head;

/* Port the player should connect to, 0 when there is nothing to play. Published in screen.bin. */
extern volatile int nm_audio_port;

typedef int (*nm_audio_abort)(void *context); /* return 1 to stop waiting */

int nm_audio_open(char *error, size_t size);
/* Queues one block; waits while the queue is full. Returns 0, 1 when aborted, -1 with an error text. */
int nm_audio_write(const int16_t *block, int gain, nm_audio_abort abort_now, void *context, char *error, size_t size);
/* NM_AUDIO_CLEAR (drop what is queued), NM_AUDIO_PAUSE, NM_AUDIO_RESUME. */
void nm_audio_command(int type);
/* Waits until everything queued has been heard. */
void nm_audio_drain(nm_audio_abort abort_now, void *context);
uint32_t nm_audio_sent(void);   /* blocks written since the start */
uint32_t nm_audio_played(void); /* blocks of those that have been heard (or dropped) */
void nm_audio_close(void);

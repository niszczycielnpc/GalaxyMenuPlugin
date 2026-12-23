/*
 * Sound output, system UI side: takes the samples from the plugin (see nm_audio.h) and
 * plays them. Plain C with the console calls passed in, so the host test runs it too.
 */
#pragma once

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include "nm_audio.h"

typedef struct nm_player_calls {
    int (*open)(void);                /* < 0: error code */
    int (*output)(int, const void *); /* blocks until the console wants more; NULL: play out the rest */
    int (*close)(int);
} nm_player_calls;

typedef struct nm_player_stats {
    int opened;        /* result of open() */
    unsigned blocks;   /* blocks played */
    unsigned loud;     /* of those, how many were not silence */
    unsigned gaps;     /* times the queue ran empty while playing */
    unsigned late;     /* times this thread came back too late to feed the console */
    unsigned lowest;   /* smallest queue seen while playing */
    unsigned slowest;  /* longest time between two blocks, ms */
    unsigned errors;   /* output() calls that failed */
    int last_error;
} nm_player_stats;

static inline uint64_t nm_player_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

/* Connects and plays until the plugin hangs up or *stop is set. Returns -1 when nobody listens. */
static inline int nm_player_run(int port, const nm_player_calls *calls, const volatile bool *stop, nm_player_stats *stats) {
    static int16_t queue[NM_AUDIO_QUEUE][NM_AUDIO_BLOCK * 2];
    static int16_t out[3][NM_AUDIO_BLOCK * 2]; /* the console may still be reading the last ones */
    memset(stats, 0, sizeof(*stats));
    stats->lowest = NM_AUDIO_QUEUE;

    struct sockaddr_in address;
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_port = htons((uint16_t)port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    const int buffer = 64 * 1024, on = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &buffer, sizeof(buffer));
    (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
    if (connect(fd, (struct sockaddr *)&address, sizeof(address)) != 0) { close(fd); return -1; }

    const int handle = calls->open();
    const int32_t answer = handle;
    stats->opened = handle;
    if (send(fd, &answer, sizeof(answer), 0) != (ssize_t)sizeof(answer) || handle < 0) { close(fd); return 0; }

    unsigned first = 0, count = 0, which = 0; /* queue */
    uint32_t finished = 0, reported = 0;
    nm_audio_head head;
    size_t head_fill = 0, data_fill = 0;
    int in_data = 0, primed = 0, paused = 0, gain = 256, gain_now = -1, connected = 1;
    uint64_t arrived = 0, played_at = 0;

    while (!*stop && connected) {
        /* 1. Take everything that has arrived. */
        while (connected) {
            if (in_data && count == NM_AUDIO_QUEUE) break; /* the plugin keeps to the limit, but be safe */
            char *to = in_data ? (char *)queue[(first + count) % NM_AUDIO_QUEUE] + data_fill : (char *)&head + head_fill;
            const size_t want = in_data ? NM_AUDIO_BLOCK_BYTES - data_fill : sizeof(head) - head_fill;
            const ssize_t n = recv(fd, to, want, MSG_DONTWAIT);
            if (n < 0 && errno == EINTR) continue;
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) break;
            if (n <= 0) { connected = 0; break; }
            if ((size_t)n < want) { *(in_data ? &data_fill : &head_fill) += (size_t)n; continue; }
            if (in_data) {
                in_data = 0;
                data_fill = 0;
                ++count;
                arrived = nm_player_ms();
                continue;
            }
            head_fill = 0;
            if (head.magic != NM_AUDIO_MAGIC) { connected = 0; break; }
            if (head.type == NM_AUDIO_DATA) { in_data = 1; gain = head.gain; }
            else if (head.type == NM_AUDIO_PAUSE) paused = 1;
            else if (head.type == NM_AUDIO_RESUME) paused = 0;
            else if (head.type == NM_AUDIO_CLEAR) { finished += count; first = (first + count) % NM_AUDIO_QUEUE; count = 0; primed = 0; paused = 0; }
        }
        if (reported != finished) {
            const ssize_t n = send(fd, &finished, sizeof(finished), MSG_DONTWAIT);
            if (n == (ssize_t)sizeof(finished)) reported = finished;
            else if (n >= 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) break;
        }

        /* 2. Nothing to play yet: sleep until something arrives. */
        if (primed && !paused && count == 0) { ++stats->gaps; primed = 0; }
        if (!primed && (count >= NM_AUDIO_START || (count > 0 && nm_player_ms() - arrived > 200))) primed = 1;
        if (paused || !primed) {
            struct pollfd p;
            p.fd = fd;
            p.events = POLLIN;
            p.revents = 0;
            (void)poll(&p, 1, 20);
            if (count > 0) usleep(2000); /* a full socket would make poll return at once */
            played_at = 0;
            continue;
        }

        /* 3. One block, with the volume gliding to its new value. */
        const int16_t *in = queue[first];
        int16_t *block = out[which];
        if (gain_now < 0) gain_now = gain;
        int sound = 0;
        for (int i = 0; i < NM_AUDIO_BLOCK; ++i) {
            const int g = gain_now * 1024 + (gain - gain_now) * i; /* 18 bit */
            block[i * 2] = (int16_t)(((int64_t)in[i * 2] * g) >> 18);
            block[i * 2 + 1] = (int16_t)(((int64_t)in[i * 2 + 1] * g) >> 18);
            sound |= block[i * 2] | block[i * 2 + 1];
        }
        gain_now = gain;
        if (count < stats->lowest) stats->lowest = count;
        const int result = calls->output(handle, block);
        const uint64_t now = nm_player_ms();
        if (played_at) {
            const unsigned took = (unsigned)(now - played_at);
            if (took > stats->slowest) stats->slowest = took;
            if (took > 2 * 1000 * NM_AUDIO_BLOCK / NM_AUDIO_RATE) ++stats->late;
        }
        played_at = now;
        ++stats->blocks;
        stats->loud += sound != 0;
        if (result < 0) { ++stats->errors; stats->last_error = result; usleep(10000); }
        which = (which + 1) % 3;
        first = (first + 1) % NM_AUDIO_QUEUE;
        --count;
        ++finished;
    }
    (void)calls->output(handle, NULL);
    (void)calls->close(handle);
    close(fd);
    return 0;
}

#include "nm_audio.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "nc_app.h"

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif
#define WAIT_FOR_PLAYER_MS 10000 /* also covers a restart of the system UI */
#define SOCKET_BUFFER (64 * 1024)

/* All of this belongs to the music thread, except the port number. */
volatile int nm_audio_port;
static int g_listener = -1, g_player = -1;
static uint32_t g_sent, g_played; /* totals */
static uint32_t g_base;           /* g_sent when this player connected; it counts from zero */
static uint8_t g_report[4];
static size_t g_report_fill;

uint32_t nm_audio_sent(void) { return g_sent; }
uint32_t nm_audio_played(void) { return g_played; }

static void drop_player(void) {
    if (g_player >= 0) close(g_player);
    g_player = -1;
    g_played = g_sent; /* whatever was queued there is gone */
}

int nm_audio_open(char *error, size_t size) {
    if (g_listener >= 0) return 0;
    struct sockaddr_in address;
    socklen_t length = sizeof(address);
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK); /* this console only; any free port */
    g_listener = socket(AF_INET, SOCK_STREAM, 0);
    if (g_listener < 0 || bind(g_listener, (struct sockaddr *)&address, sizeof(address)) != 0 || listen(g_listener, 1) != 0 ||
        getsockname(g_listener, (struct sockaddr *)&address, &length) != 0) {
        snprintf(error, size, "Cannot set up the sound connection (%d)", errno);
        if (g_listener >= 0) close(g_listener);
        g_listener = -1;
        return -1;
    }
    nm_audio_port = ntohs(address.sin_port);
    return 0;
}

static int wait_for_player(nm_audio_abort abort_now, void *context, char *error, size_t size) {
    for (int waited = 0; waited < WAIT_FOR_PLAYER_MS; waited += 50) {
        if (abort_now(context)) return 1;
        struct pollfd p = {.fd = g_listener, .events = POLLIN};
        if (poll(&p, 1, 50) <= 0) continue;
        g_player = accept(g_listener, NULL, NULL);
        if (g_player < 0) continue;
        const struct timeval limit = {.tv_sec = 3};
        const int buffer = SOCKET_BUFFER, on = 1;
        (void)setsockopt(g_player, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof(limit));
        (void)setsockopt(g_player, SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof(limit));
        (void)setsockopt(g_player, SOL_SOCKET, SO_SNDBUF, &buffer, sizeof(buffer));
        /* Without this a block waits until the one before is acknowledged, up to 0.1 s: stutter. */
        (void)setsockopt(g_player, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
        g_base = g_played = g_sent;
        g_report_fill = 0;
        int32_t opened = -1;
        if (recv(g_player, &opened, sizeof(opened), MSG_WAITALL) != (ssize_t)sizeof(opened)) { drop_player(); continue; }
        nc_platform_log("[music] player connected, audio port 0x%08x\n", (unsigned)opened);
        if (opened >= 0) return 0;
        drop_player();
        snprintf(error, size, "Audio output unavailable (0x%08x)", (unsigned)opened);
        return -1;
    }
    snprintf(error, size, "The sound module in the system UI does not answer");
    nc_platform_log("[music] %s\n", error);
    return -1;
}

static int send_all(const void *data, size_t size) {
    for (size_t done = 0; done < size;) {
        const ssize_t n = send(g_player, (const char *)data + done, size - done, MSG_NOSIGNAL);
        if (n > 0) { done += (size_t)n; continue; }
        if (n < 0 && errno == EINTR) continue;
        nc_platform_log("[music] player lost (%d)\n", errno);
        drop_player();
        return -1;
    }
    return 0;
}

/* Takes in the player's reports; waits up to `ms` for the first one. */
static void read_reports(int ms) {
    struct pollfd p = {.fd = g_player, .events = POLLIN};
    if (g_player < 0 || poll(&p, 1, ms) <= 0) return;
    for (;;) {
        const ssize_t n = recv(g_player, g_report + g_report_fill, sizeof(g_report) - g_report_fill, MSG_DONTWAIT);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return;
        if (n <= 0) { nc_platform_log("[music] player left\n"); drop_player(); return; }
        g_report_fill += (size_t)n;
        if (g_report_fill < sizeof(g_report)) continue;
        uint32_t finished;
        memcpy(&finished, g_report, sizeof(finished));
        g_report_fill = 0;
        if (finished <= g_sent - g_base) g_played = g_base + finished;
    }
}

int nm_audio_write(const int16_t *block, int gain, nm_audio_abort abort_now, void *context, char *error, size_t size) {
    static struct { nm_audio_head head; int16_t samples[NM_AUDIO_BLOCK * 2]; } message;
    message.head = (nm_audio_head){NM_AUDIO_MAGIC, NM_AUDIO_DATA, (uint16_t)gain};
    memcpy(message.samples, block, NM_AUDIO_BLOCK_BYTES);
    for (;;) {
        if (g_player < 0) {
            const int result = wait_for_player(abort_now, context, error, size);
            if (result != 0) return result;
        }
        read_reports(0);
        while (g_player >= 0 && g_sent - g_played >= NM_AUDIO_QUEUE) {
            if (abort_now(context)) return 1;
            read_reports(50);
        }
        if (g_player < 0) continue; /* the system UI restarted: wait for the next player */
        ++g_sent;
        if (send_all(&message, sizeof(message)) == 0) return 0;
        --g_sent;
        g_played = g_sent;
    }
}

void nm_audio_command(int type) {
    if (g_player < 0) return;
    const nm_audio_head head = {NM_AUDIO_MAGIC, (uint16_t)type, 256};
    (void)send_all(&head, sizeof(head));
}

void nm_audio_drain(nm_audio_abort abort_now, void *context) {
    for (int waited = 0; waited < 1500 && g_player >= 0 && g_played != g_sent && !abort_now(context); waited += 20) {
        read_reports(20);
    }
}

void nm_audio_close(void) {
    nm_audio_port = 0;
    drop_player();
    if (g_listener >= 0) close(g_listener);
    g_listener = -1;
}

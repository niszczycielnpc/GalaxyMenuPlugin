/*
 * ps5debug-NG wire client. Ported from the PS5 Nitro Cheats Android core
 * (Ps5Client.kt, ClientScan.kt), which follows ps5debug-NG's PROTOCOL.md.
 * All integers are little-endian; status words arrive bit-swapped and are
 * compared raw.
 */
#include "nc_client.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#define PACKET_MAGIC 0xFFAABBCCu
#define AUTH_MAGIC 0xBB40E64Du
#define ST_SUCCESS 0x80000000u
#define SENTINEL64 UINT64_MAX

#define OP_VERSION 0xBD000001u
#define OP_FW_VERSION 0xBD000500u
#define OP_BRANDING 0xBD000501u
#define OP_NOP 0xBDAACC06u
#define OP_PROC_READ 0xBDAA0002u
#define OP_PROC_WRITE 0xBDAA0003u
#define OP_PROC_MAPS 0xBDAA0004u
#define OP_PROC_AUTH 0xBDAACCFFu
#define OP_SCAN_START 0xBDAACC01u
#define OP_SCAN_COUNT 0xBDAACC02u
#define OP_SCAN_GET 0xBDAACC03u
#define OP_PROC_WRITE_MULTI 0xBDAACC04u
#define OP_TURBO_CAPS 0xBDAACC10u
#define OP_TURBO_START 0xBDAACC11u
#define OP_TURBO_COUNT 0xBDAACC12u
#define OP_TURBO_GET 0xBDAACC13u
#define OP_TURBO_END 0xBDAACC14u
#define OP_TURBO_REGIONS 0xBDAACC16u
#define OP_TURBO_CANCEL 0xBDAACC17u
#define OP_DEBUG_PROCESS_STOP 0xBDBB0500u
#define OP_CONSOLE_NOTIFY 0xBDDD0004u
#define OP_FOREGROUND_APP 0xBDDD0006u

#define TS_SERVER_RESIDENT 0x02u
#define TS_SNAPSHOT 0x04u
#define TS_SNAPSHOT_SEGMENTS 0x10u

#define DEFAULT_TIMEOUT_MS 20000
#define SCAN_TIMEOUT_MS (10 * 60 * 1000)
#define MAX_BLOCK 0x1000000u

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

int nc_debug_port = NC_DEBUG_PORT;

/* ---- little-endian packing ---- */

static uint8_t *put8(uint8_t *p, uint8_t v) { *p = v; return p + 1; }
static uint8_t *put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
    return p + 4;
}
static uint8_t *put64(uint8_t *p, uint64_t v) {
    put32(p, (uint32_t)v);
    put32(p + 4, (uint32_t)(v >> 32));
    return p + 8;
}
static uint16_t get16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t get32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint64_t get64(const uint8_t *p) { return get32(p) | ((uint64_t)get32(p + 4) << 32); }

/* ---- errors ---- */

const char *nc_strerror(int code) {
    switch (code) {
    case NC_OK: return "ok";
    case NC_E_IO: return "connection to ps5debug-NG lost";
    case NC_E_STATUS: return "the console refused the request";
    case NC_E_PROTO: return "unexpected answer from ps5debug-NG";
    case NC_E_ARG: return "invalid argument";
    case NC_E_UNSUPPORTED: return "not supported by this ps5debug build";
    case NC_E_CANCELLED: return "cancelled";
    case NC_E_TOO_MANY: return "too many results";
    default: return "error";
    }
}

static int fail(nc_client *c, int code, const char *format, ...) {
    va_list args;
    va_start(args, format);
    vsnprintf(c->err, sizeof(c->err), format, args);
    va_end(args);
    if ((code == NC_E_IO || code == NC_E_PROTO) && c->fd >= 0) {
        close(c->fd);
        c->fd = -1;
        c->authed = 0;
    }
    return code;
}

/* ---- socket helpers (caller holds the lock) ---- */

static void set_timeout(nc_client *c, int ms) {
    if (c->fd < 0) return;
    struct timeval tv = {ms / 1000, (ms % 1000) * 1000};
    (void)setsockopt(c->fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    (void)setsockopt(c->fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
}

static int send_all(nc_client *c, const void *data, size_t size) {
    if (c->fd < 0) return fail(c, NC_E_IO, "not connected");
    const uint8_t *p = data;
    size_t done = 0;
    while (done < size) {
        const ssize_t n = send(c->fd, p + done, size - done, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return fail(c, NC_E_IO, "send failed (%s)", strerror(errno));
        done += (size_t)n;
    }
    return NC_OK;
}

static int recv_all(nc_client *c, void *data, size_t size) {
    if (c->fd < 0) return fail(c, NC_E_IO, "not connected");
    uint8_t *p = data;
    size_t done = 0;
    while (done < size) {
        const ssize_t n = recv(c->fd, p + done, size - done, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n == 0) return fail(c, NC_E_IO, "connection closed by ps5debug-NG");
        if (n < 0) {
            return fail(c, NC_E_IO, errno == EAGAIN || errno == EWOULDBLOCK
                                        ? "timed out waiting for ps5debug-NG"
                                        : "receive failed");
        }
        done += (size_t)n;
    }
    return NC_OK;
}

static int send_cmd(nc_client *c, uint32_t cmd, const void *body, uint32_t size) {
    uint8_t packet[12 + 64];
    if (size > 64) return fail(c, NC_E_ARG, "request body too large");
    uint8_t *p = put32(packet, PACKET_MAGIC);
    p = put32(p, cmd);
    p = put32(p, size);
    if (size) memcpy(p, body, size);
    return send_all(c, packet, 12 + size);
}

static int recv_u32(nc_client *c, uint32_t *out) {
    uint8_t b[4];
    const int rc = recv_all(c, b, 4);
    if (rc == NC_OK) *out = get32(b);
    return rc;
}

static int recv_u64(nc_client *c, uint64_t *out) {
    uint8_t b[8];
    const int rc = recv_all(c, b, 8);
    if (rc == NC_OK) *out = get64(b);
    return rc;
}

static int expect_success(nc_client *c, const char *op) {
    uint32_t status;
    const int rc = recv_u32(c, &status);
    if (rc != NC_OK) return rc;
    if (status == ST_SUCCESS) return NC_OK;
    return fail(c, NC_E_STATUS, "%s: status 0x%08X", op, status);
}

/* Result stream: u64 length + block, repeated, ended by the sentinel. */
static int read_blocks(nc_client *c, nc_block_fn sink, void *ctx) {
    uint8_t *block = NULL;
    size_t capacity = 0;
    int rc = NC_OK;
    for (;;) {
        uint64_t length;
        rc = recv_u64(c, &length);
        if (rc != NC_OK || length == SENTINEL64) break;
        if (length > MAX_BLOCK) { rc = fail(c, NC_E_PROTO, "bad result block length"); break; }
        if (length > capacity) {
            uint8_t *grown = realloc(block, (size_t)length);
            if (!grown) { rc = fail(c, NC_E_PROTO, "out of memory"); break; }
            block = grown;
            capacity = (size_t)length;
        }
        rc = recv_all(c, block, (size_t)length);
        if (rc != NC_OK) break;
        if (sink && !sink(ctx, block, (size_t)length)) {
            /* The stream cannot be resynchronised; drop the link. */
            rc = fail(c, NC_E_IO, "scan aborted");
            rc = NC_E_CANCELLED;
            break;
        }
    }
    free(block);
    return rc;
}

/* ---- connection ---- */

void nc_client_init(nc_client *c) {
    memset(c, 0, sizeof(*c));
    c->fd = -1;
    pthread_mutex_init(&c->lock, NULL);
    c->lock_ready = 1;
}

static int open_socket(nc_client *c, const char *host, int port, int timeout_ms) {
    struct sockaddr_in address;
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, host, &address.sin_addr) != 1) return fail(c, NC_E_ARG, "bad address");

    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return fail(c, NC_E_IO, "socket() failed");

    const int flags = fcntl(fd, F_GETFL, 0);
    (void)fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    int rc = connect(fd, (struct sockaddr *)&address, sizeof(address));
    if (rc != 0 && errno == EINPROGRESS) {
        fd_set writable;
        FD_ZERO(&writable);
        FD_SET(fd, &writable);
        struct timeval tv = {timeout_ms / 1000, (timeout_ms % 1000) * 1000};
        rc = -1;
        if (select(fd + 1, NULL, &writable, NULL, &tv) > 0) {
            int error = 0;
            socklen_t length = sizeof(error);
            if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &length) == 0 && error == 0) rc = 0;
        }
    }
    if (rc != 0) {
        close(fd);
        return fail(c, NC_E_IO, "ps5debug-NG is not answering on port %d", port);
    }
    (void)fcntl(fd, F_SETFL, flags);
    int one = 1;
    (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
#ifdef SO_NOSIGPIPE
    (void)setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
    c->fd = fd;
    set_timeout(c, DEFAULT_TIMEOUT_MS);
    return NC_OK;
}

static int read_identity(nc_client *c) {
    uint8_t buf[1024];
    uint32_t n;

    int rc = send_cmd(c, OP_VERSION, NULL, 0);
    if (rc == NC_OK) rc = recv_u32(c, &n);
    if (rc != NC_OK) return rc;
    if (n > 256) return fail(c, NC_E_PROTO, "bad version length");
    if ((rc = recv_all(c, buf, n)) != NC_OK) return rc;
    buf[n] = '\0';
    snprintf(c->version, sizeof(c->version), "%s", (const char *)buf);

    if ((rc = send_cmd(c, OP_FW_VERSION, NULL, 0)) != NC_OK) return rc;
    if ((rc = recv_all(c, buf, 2)) != NC_OK) return rc;
    c->firmware = get16(buf);

    /* "<human text>\0<capability level>" */
    if ((rc = send_cmd(c, OP_BRANDING, NULL, 0)) != NC_OK) return rc;
    if ((rc = recv_u32(c, &n)) != NC_OK) return rc;
    if (n >= sizeof(buf)) return fail(c, NC_E_PROTO, "bad branding length");
    if ((rc = recv_all(c, buf, n)) != NC_OK) return rc;
    buf[n] = '\0';
    snprintf(c->brand, sizeof(c->brand), "%s", (const char *)buf);
    c->cap_major = c->cap_minor = 0;
    const size_t text = strlen((const char *)buf);
    if (text + 1 < n) (void)sscanf((const char *)buf + text + 1, "%d.%d", &c->cap_major, &c->cap_minor);
    return NC_OK;
}

int nc_connect(nc_client *c, const char *host, int port, int timeout_ms) {
    pthread_mutex_lock(&c->lock);
    if (c->fd >= 0) { close(c->fd); c->fd = -1; }
    c->authed = 0;
    c->turbo_probed = 0;
    c->turbo_engines = 0;
    snprintf(c->host, sizeof(c->host), "%s", host);
    c->port = port;
    int rc = open_socket(c, host, port, timeout_ms);
    if (rc == NC_OK) {
        /* A port that accepts but never answers must not hang the menu. */
        set_timeout(c, 3000);
        rc = read_identity(c);
        set_timeout(c, DEFAULT_TIMEOUT_MS);
    }
    pthread_mutex_unlock(&c->lock);
    return rc;
}

void nc_close(nc_client *c) {
    pthread_mutex_lock(&c->lock);
    if (c->fd >= 0) { close(c->fd); c->fd = -1; }
    c->authed = 0;
    pthread_mutex_unlock(&c->lock);
}

int nc_is_open(const nc_client *c) { return c->fd >= 0; }

void nc_abort(nc_client *c) {
    /* No lock: this is meant to interrupt the thread that holds it. */
    const int fd = c->fd;
    if (fd >= 0) (void)shutdown(fd, SHUT_RDWR);
}

/* ---- simple commands ---- */

int nc_ping(nc_client *c, int timeout_ms) {
    pthread_mutex_lock(&c->lock);
    set_timeout(c, timeout_ms);
    int rc = send_cmd(c, OP_NOP, NULL, 0);
    if (rc == NC_OK) rc = expect_success(c, "NOP");
    set_timeout(c, DEFAULT_TIMEOUT_MS);
    pthread_mutex_unlock(&c->lock);
    return rc;
}

int nc_notify(nc_client *c, const char *text) {
    uint8_t body[8];
    const uint32_t size = (uint32_t)strlen(text) + 1;
    put32(put32(body, 0), size);
    pthread_mutex_lock(&c->lock);
    /* datalen covers only the 8-byte struct; the text follows as trailing data. */
    int rc = send_cmd(c, OP_CONSOLE_NOTIFY, body, 8);
    if (rc == NC_OK) rc = send_all(c, text, size);
    if (rc == NC_OK) rc = expect_success(c, "NOTIFY");
    pthread_mutex_unlock(&c->lock);
    return rc;
}

static void copy_field(char *out, size_t out_size, const uint8_t *in, size_t in_size) {
    size_t n = 0;
    while (n < in_size && n + 1 < out_size && in[n]) { out[n] = (char)in[n]; ++n; }
    out[n] = '\0';
}

int nc_foreground(nc_client *c, nc_fgapp *out) {
    uint8_t r[140];
    memset(out, 0, sizeof(*out));
    pthread_mutex_lock(&c->lock);
    int rc = send_cmd(c, OP_FOREGROUND_APP, NULL, 0);
    if (rc == NC_OK) rc = expect_success(c, "FOREGROUND_APP");
    if (rc == NC_OK) rc = recv_all(c, r, sizeof(r));
    pthread_mutex_unlock(&c->lock);
    if (rc != NC_OK) return rc;
    /* pid, title id[16], content id[64], name[40], version[16] */
    out->pid = (int)get32(r);
    copy_field(out->title_id, sizeof(out->title_id), r + 4, 16);
    copy_field(out->name, sizeof(out->name), r + 84, 40);
    copy_field(out->version, sizeof(out->version), r + 124, 16);
    return NC_OK;
}

int nc_maps(nc_client *c, int pid, nc_map **out, int *count) {
    uint8_t body[4];
    uint32_t n = 0;
    uint8_t *raw = NULL;
    *out = NULL;
    *count = 0;
    put32(body, (uint32_t)pid);

    pthread_mutex_lock(&c->lock);
    int rc = send_cmd(c, OP_PROC_MAPS, body, 4);
    if (rc == NC_OK) rc = expect_success(c, "PROC_MAPS");
    if (rc == NC_OK) rc = recv_u32(c, &n);
    if (rc == NC_OK && n > 500000) rc = fail(c, NC_E_PROTO, "bad map count");
    if (rc == NC_OK && n > 0) {
        raw = malloc((size_t)n * 58);
        rc = raw ? recv_all(c, raw, (size_t)n * 58) : fail(c, NC_E_PROTO, "out of memory");
    }
    pthread_mutex_unlock(&c->lock);
    if (rc != NC_OK) { free(raw); return rc; }

    nc_map *maps = calloc(n ? n : 1, sizeof(nc_map));
    if (!maps) { free(raw); return NC_E_ARG; }
    for (uint32_t i = 0; i < n; ++i) {
        const uint8_t *e = raw + (size_t)i * 58;
        copy_field(maps[i].name, sizeof(maps[i].name), e, 32);
        maps[i].start = get64(e + 32);
        maps[i].end = get64(e + 40);
        maps[i].prot = get16(e + 56);
    }
    free(raw);
    *out = maps;
    *count = (int)n;
    return NC_OK;
}

int nc_read(nc_client *c, int pid, uint64_t address, void *buf, uint32_t size) {
    uint8_t body[16];
    put32(put64(put32(body, (uint32_t)pid), address), size);
    pthread_mutex_lock(&c->lock);
    int rc = send_cmd(c, OP_PROC_READ, body, 16);
    if (rc == NC_OK) rc = expect_success(c, "PROC_READ");
    if (rc == NC_OK) rc = recv_all(c, buf, size);
    pthread_mutex_unlock(&c->lock);
    return rc;
}

int nc_write(nc_client *c, int pid, uint64_t address, const void *buf, uint32_t size) {
    uint8_t body[16];
    if (size == 0) return NC_OK;
    put32(put64(put32(body, (uint32_t)pid), address), size);
    pthread_mutex_lock(&c->lock);
    int rc = send_cmd(c, OP_PROC_WRITE, body, 16);
    if (rc == NC_OK) rc = expect_success(c, "PROC_WRITE(begin)");
    if (rc == NC_OK) rc = send_all(c, buf, size);
    if (rc == NC_OK) rc = expect_success(c, "PROC_WRITE");
    pthread_mutex_unlock(&c->lock);
    return rc;
}

int nc_write_multi(nc_client *c, int pid, const nc_write_entry *entries, int count,
                   uint8_t *statuses) {
    if (count <= 0) return NC_OK;
    if (count > 2048) return NC_E_ARG;

    /* Bulk write arrived with capability 1.0; older payloads get single writes. */
    if (c->cap_major < 1) {
        int worst = NC_OK;
        for (int i = 0; i < count; ++i) {
            const int rc = nc_write(c, pid, entries[i].address, entries[i].data, entries[i].size);
            if (statuses) statuses[i] = rc == NC_OK ? 0 : 4;
            if (rc == NC_E_IO || rc == NC_E_PROTO) return rc;
            if (rc != NC_OK) worst = rc;
        }
        return statuses ? NC_OK : worst;
    }

    uint8_t body[12];
    put32(put32(put32(body, (uint32_t)pid), (uint32_t)count), 1 /* per-entry status */);
    uint8_t *stream = malloc((size_t)count * 20);
    uint8_t *local = malloc((size_t)count);
    if (!stream || !local) { free(stream); free(local); return NC_E_ARG; }
    uint8_t *p = stream;
    for (int i = 0; i < count; ++i) {
        p = put32(put64(p, entries[i].address), entries[i].size);
        memcpy(p, entries[i].data, entries[i].size);
        p += entries[i].size;
    }

    pthread_mutex_lock(&c->lock);
    int rc = send_cmd(c, OP_PROC_WRITE_MULTI, body, 12);
    if (rc == NC_OK) rc = expect_success(c, "WRITE_MULTI(begin)");
    if (rc == NC_OK) rc = send_all(c, stream, (size_t)(p - stream));
    if (rc == NC_OK) rc = recv_all(c, local, (size_t)count);
    if (rc == NC_OK) rc = expect_success(c, "WRITE_MULTI");
    pthread_mutex_unlock(&c->lock);
    if (rc == NC_OK && statuses) memcpy(statuses, local, (size_t)count);
    free(stream);
    free(local);
    return rc;
}

int nc_process_stop(nc_client *c, int pid, int state) {
    uint8_t body[5];
    put8(put32(body, (uint32_t)pid), (uint8_t)state);
    pthread_mutex_lock(&c->lock);
    int rc = send_cmd(c, OP_DEBUG_PROCESS_STOP, body, 5);
    if (rc == NC_OK) rc = expect_success(c, "PROCESS_STOP");
    pthread_mutex_unlock(&c->lock);
    return rc;
}

/* ---- scan authentication ---- */

/* Keystream of CMD_PROC_AUTH (auth.c): four LFSRs seeded 200, 300, 400, 500. */
static void keystream(uint8_t out[256]) {
    uint32_t s1 = 200, s2 = 300, s3 = 400, s4 = 500;
    for (int i = 0; i < 256; ++i) {
        s1 = ((s1 << 18) & 0xFFF80000u) ^ ((s1 ^ (s1 << 6)) >> 13);
        s2 = ((s2 << 2) & 0xFFFFFFE0u) ^ ((s2 ^ (s2 << 2)) >> 27);
        s3 = ((s3 << 7) & 0xFFFFF800u) ^ ((s3 ^ (s3 << 13)) >> 21);
        s4 = ((s4 << 13) & 0xFFF00000u) ^ ((s4 ^ (s4 << 3)) >> 12);
        out[i] = (uint8_t)(s1 ^ s2 ^ s3 ^ s4);
    }
}

/* The staged scanners only answer after this challenge/response. */
static int ensure_auth(nc_client *c) {
    if (c->authed) return NC_OK;
    uint8_t body[8], length_bytes[2], challenge[256], keys[256];
    put32(put32(body, AUTH_MAGIC), 2);
    int rc = send_cmd(c, OP_PROC_AUTH, body, 8);
    if (rc == NC_OK) rc = expect_success(c, "AUTH");
    if (rc == NC_OK) rc = recv_all(c, length_bytes, 2);
    if (rc != NC_OK) return rc;
    const unsigned length = get16(length_bytes);
    if (length < 1 || length > 256) return fail(c, NC_E_PROTO, "bad challenge length");
    if ((rc = recv_all(c, challenge, length)) != NC_OK) return rc;
    keystream(keys);
    for (unsigned i = 0; i < length; ++i) challenge[i] ^= keys[i];
    if ((rc = send_all(c, challenge, length)) != NC_OK) return rc;
    if ((rc = expect_success(c, "AUTH(verify)")) != NC_OK) return rc;
    c->authed = 1;
    return NC_OK;
}

int nc_read_many(nc_client *c, int pid, const uint64_t *addresses, int count, int size,
                 uint8_t *out) {
    if (count <= 0) return NC_OK;
    if (count > 2048 || size < 1 || size > 8) return NC_E_ARG;

    uint8_t body[8];
    put32(put32(body, (uint32_t)pid), (uint32_t)count);
    uint8_t *list = malloc((size_t)count * 12);
    if (!list) return NC_E_ARG;
    for (int i = 0; i < count; ++i) put32(put64(list + (size_t)i * 12, addresses[i]), (uint32_t)size);

    pthread_mutex_lock(&c->lock);
    int rc = ensure_auth(c);
    if (rc == NC_OK) rc = send_cmd(c, OP_SCAN_GET, body, 8);
    if (rc == NC_OK) rc = expect_success(c, "SCAN_GET");
    if (rc == NC_OK) rc = send_all(c, list, (size_t)count * 12);
    if (rc == NC_OK) rc = recv_all(c, out, (size_t)count * (size_t)size);
    uint64_t terminator = 0;
    if (rc == NC_OK) rc = recv_u64(c, &terminator);
    if (rc == NC_OK && terminator != SENTINEL64) rc = fail(c, NC_E_PROTO, "SCAN_GET: no terminator");
    pthread_mutex_unlock(&c->lock);
    free(list);

    /* Scans not authorised on this build: fall back to one read per value. */
    if (rc == NC_E_STATUS) {
        for (int i = 0; i < count; ++i) {
            rc = nc_read(c, pid, addresses[i], out + (size_t)i * (size_t)size, (uint32_t)size);
            if (rc != NC_OK) return rc;
        }
    }
    return rc;
}

/* ---- staged scanner (CC01 / CC02) ---- */

static int send_spec_value(nc_client *c, const nc_spec *spec) {
    uint8_t payload[16];
    const int n = nc_spec_payload(spec, payload);
    return n > 0 ? send_all(c, payload, (size_t)n) : NC_OK;
}

int nc_scan_start(nc_client *c, int pid, uint64_t address, uint32_t length, const nc_spec *spec,
                  nc_block_fn sink, void *ctx) {
    if (length == 0 || nc_cmp_needs_previous(spec->compare) || spec->compare == NC_CMP_UNKNOWN) {
        return NC_E_ARG;
    }
    uint8_t body[23];
    uint8_t *p = put32(put64(put32(body, (uint32_t)pid), address), length);
    p = put8(p, (uint8_t)spec->type);
    p = put8(p, (uint8_t)spec->compare);
    p = put8(p, (uint8_t)nc_type_size(spec->type)); /* alignment */
    put32(p, nc_spec_len_data(spec));

    pthread_mutex_lock(&c->lock);
    int rc = ensure_auth(c);
    if (rc == NC_OK) {
        set_timeout(c, SCAN_TIMEOUT_MS);
        rc = send_cmd(c, OP_SCAN_START, body, sizeof(body));
        if (rc == NC_OK) rc = expect_success(c, "SCAN_START");
        if (rc == NC_OK) rc = send_spec_value(c, spec);
        if (rc == NC_OK) rc = expect_success(c, "SCAN_START(begin)");
        if (rc == NC_OK) rc = read_blocks(c, sink, ctx);
        if (rc == NC_OK) rc = expect_success(c, "SCAN_START(end)");
        set_timeout(c, DEFAULT_TIMEOUT_MS);
    }
    pthread_mutex_unlock(&c->lock);
    return rc;
}

/* The exchange spans several calls, so begin takes the lock and end releases it. */
int nc_scan_count_begin(nc_client *c, int pid, uint64_t base, const nc_spec *spec) {
    uint8_t body[18];
    uint8_t *p = put64(put32(body, (uint32_t)pid), base);
    p = put8(p, (uint8_t)spec->type);
    p = put8(p, (uint8_t)spec->compare);
    put32(p, nc_spec_len_data(spec));

    pthread_mutex_lock(&c->lock);
    int rc = ensure_auth(c);
    if (rc == NC_OK) {
        set_timeout(c, SCAN_TIMEOUT_MS);
        rc = send_cmd(c, OP_SCAN_COUNT, body, sizeof(body));
    }
    if (rc == NC_OK) rc = expect_success(c, "SCAN_COUNT");
    if (rc == NC_OK) rc = send_spec_value(c, spec);
    if (rc != NC_OK) {
        set_timeout(c, DEFAULT_TIMEOUT_MS);
        pthread_mutex_unlock(&c->lock);
    }
    return rc;
}

int nc_scan_count_chunk(nc_client *c, const uint8_t *chunk, uint32_t size, nc_block_fn sink,
                        void *ctx) {
    uint8_t header[4];
    if (size == 0 || size > 0x40000) return NC_E_ARG;
    put32(header, size);
    int rc = send_all(c, header, 4);
    if (rc == NC_OK) rc = send_all(c, chunk, size);
    if (rc == NC_OK) rc = read_blocks(c, sink, ctx);
    return rc;
}

int nc_scan_count_end(nc_client *c) {
    uint8_t terminator[4];
    put32(terminator, 0xFFFFFFFFu);
    int rc = NC_OK;
    if (c->fd >= 0) {
        rc = send_all(c, terminator, 4);
        if (rc == NC_OK) rc = expect_success(c, "SCAN_COUNT(end)");
    }
    set_timeout(c, DEFAULT_TIMEOUT_MS);
    pthread_mutex_unlock(&c->lock);
    return rc;
}

/* ---- turbo scan (CC10 .. CC17) ---- */

static int turbo_probe_locked(nc_client *c) {
    if (c->turbo_probed) return NC_OK;
    uint8_t caps[16];
    uint32_t status = 0;
    set_timeout(c, 4000);
    int rc = send_cmd(c, OP_TURBO_CAPS, NULL, 0);
    if (rc == NC_OK) rc = recv_u32(c, &status);
    if (rc == NC_OK && status == ST_SUCCESS) {
        rc = recv_all(c, caps, sizeof(caps));
        if (rc == NC_OK) c->turbo_engines = get32(caps + 4);
    }
    set_timeout(c, DEFAULT_TIMEOUT_MS);
    if (rc == NC_E_IO) {
        /* An old payload never answers this opcode. The stream is out of step
         * after the timeout, so start a fresh connection without turbo. */
        rc = open_socket(c, c->host, c->port, 1500);
        c->turbo_engines = 0;
    }
    if (rc == NC_OK) c->turbo_probed = 1;
    return rc;
}

int nc_turbo_probe(nc_client *c) {
    pthread_mutex_lock(&c->lock);
    const int rc = turbo_probe_locked(c);
    pthread_mutex_unlock(&c->lock);
    return rc;
}

static void turbo_start_body(uint8_t body[27], int pid, int type, int compare, uint32_t len_data,
                             uint32_t flags) {
    uint8_t *p = put32(put64(put32(body, (uint32_t)pid), 0), 0); /* range comes as segments */
    p = put8(p, (uint8_t)type);
    p = put8(p, (uint8_t)compare);
    p = put8(p, (uint8_t)nc_type_size(type));
    p = put32(p, len_data);
    put32(p, flags);
}

static int send_segments(nc_client *c, const nc_region *regions, int count) {
    uint8_t *list = malloc(4 + (size_t)count * 12);
    if (!list) return fail(c, NC_E_PROTO, "out of memory");
    uint8_t *p = put32(list, (uint32_t)count);
    for (int i = 0; i < count; ++i) p = put32(put64(p, regions[i].start), (uint32_t)regions[i].length);
    const int rc = send_all(c, list, (size_t)(p - list));
    free(list);
    return rc;
}

static int turbo_ready(nc_client *c, uint32_t need) {
    int rc = turbo_probe_locked(c);
    if (rc != NC_OK) return rc;
    if ((c->turbo_engines & need) != need) {
        return fail(c, NC_E_UNSUPPORTED, "this ps5debug build has no turbo scan");
    }
    return ensure_auth(c);
}

int nc_turbo_resident_start(nc_client *c, int pid, const nc_region *regions, int region_count,
                            const nc_spec *spec, uint64_t *out_count) {
    if (region_count < 1) return NC_E_ARG;
    uint8_t body[27], summary[12];
    turbo_start_body(body, pid, spec->type, spec->compare, nc_spec_len_data(spec),
                     TS_SERVER_RESIDENT | TS_SNAPSHOT_SEGMENTS);

    pthread_mutex_lock(&c->lock);
    int rc = turbo_ready(c, NC_TSE_SERVER_RESIDENT | NC_TSE_SNAPSHOT_SEGMENTS);
    if (rc == NC_OK) {
        set_timeout(c, SCAN_TIMEOUT_MS);
        rc = send_cmd(c, OP_TURBO_START, body, sizeof(body));
        if (rc == NC_OK) rc = expect_success(c, "TURBO_START");
        if (rc == NC_OK) rc = send_spec_value(c, spec);
        if (rc == NC_OK) rc = expect_success(c, "TURBO_START(begin)");
        if (rc == NC_OK) rc = send_segments(c, regions, region_count);
        if (rc == NC_OK) rc = recv_all(c, summary, sizeof(summary));
        if (rc == NC_OK && get32(summary) != 1) {
            /* Declined (too many hits): an empty stream and the final status follow. */
            uint64_t terminator = 0;
            rc = recv_u64(c, &terminator);
            if (rc == NC_OK && terminator != SENTINEL64) rc = fail(c, NC_E_PROTO, "bad decline framing");
            if (rc == NC_OK) rc = expect_success(c, "TURBO_START(end)");
            if (rc == NC_OK) rc = fail(c, NC_E_TOO_MANY, "too many results - narrow the scan");
        } else if (rc == NC_OK) {
            *out_count = get64(summary + 4);
            rc = expect_success(c, "TURBO_START(end)");
        }
        set_timeout(c, DEFAULT_TIMEOUT_MS);
    }
    pthread_mutex_unlock(&c->lock);
    return rc;
}

/* Progress stream: u64 records ended by the sentinel. */
static int read_progress(nc_client *c, nc_progress_fn progress, void *ctx, uint64_t total) {
    for (;;) {
        uint64_t done;
        const int rc = recv_u64(c, &done);
        if (rc != NC_OK) return rc;
        if (done == SENTINEL64) return NC_OK;
        if (progress) progress(ctx, done, total);
    }
}

int nc_turbo_snapshot_start(nc_client *c, int pid, const nc_region *regions, int region_count,
                            int type, nc_progress_fn progress, void *ctx, uint64_t *out_count) {
    if (region_count < 1) return NC_E_ARG;
    uint8_t body[27], plan[16], summary[12];
    turbo_start_body(body, pid, type, NC_CMP_UNKNOWN, 0, TS_SNAPSHOT | TS_SNAPSHOT_SEGMENTS);

    pthread_mutex_lock(&c->lock);
    int rc = turbo_ready(c, NC_TSE_SNAPSHOT | NC_TSE_SNAPSHOT_SEGMENTS);
    if (rc == NC_OK) {
        set_timeout(c, SCAN_TIMEOUT_MS);
        rc = send_cmd(c, OP_TURBO_START, body, sizeof(body));
        if (rc == NC_OK) rc = expect_success(c, "TURBO_START(snapshot)");
        if (rc == NC_OK) rc = expect_success(c, "TURBO_START(snapshot begin)");
        if (rc == NC_OK) rc = send_segments(c, regions, region_count);
        if (rc == NC_OK) rc = recv_all(c, plan, sizeof(plan));
        if (rc == NC_OK) rc = read_progress(c, progress, ctx, get64(plan + 8));
        if (rc == NC_OK) rc = recv_all(c, summary, sizeof(summary));
        if (rc == NC_OK) rc = expect_success(c, "TURBO_START(snapshot end)");
        if (rc == NC_OK && get32(summary) == 0) {
            rc = fail(c, NC_E_STATUS, "the console could not create the snapshot");
        } else if (rc == NC_OK) {
            *out_count = get64(summary + 4);
        }
        set_timeout(c, DEFAULT_TIMEOUT_MS);
    }
    pthread_mutex_unlock(&c->lock);
    return rc;
}

int nc_turbo_count(nc_client *c, const nc_spec *spec, nc_progress_fn progress, void *ctx,
                   uint64_t *out_count) {
    uint8_t body[22];
    uint8_t *p = put64(put32(body, 0), 0);
    p = put8(p, (uint8_t)spec->type);
    p = put8(p, (uint8_t)spec->compare);
    p = put32(p, nc_spec_len_data(spec));
    put32(p, TS_SERVER_RESIDENT);

    pthread_mutex_lock(&c->lock);
    int rc = ensure_auth(c);
    if (rc == NC_OK) {
        set_timeout(c, SCAN_TIMEOUT_MS);
        rc = send_cmd(c, OP_TURBO_COUNT, body, sizeof(body));
        if (rc == NC_OK) rc = expect_success(c, "TURBO_COUNT");
        if (rc == NC_OK) rc = send_spec_value(c, spec);
        if (rc == NC_OK) rc = read_progress(c, progress, ctx, 0);
        if (rc == NC_OK) rc = recv_u64(c, out_count);
        if (rc == NC_OK) rc = expect_success(c, "TURBO_COUNT(end)");
        set_timeout(c, DEFAULT_TIMEOUT_MS);
    }
    pthread_mutex_unlock(&c->lock);
    return rc;
}

int nc_turbo_get(nc_client *c, uint64_t start, int max, int value_size, nc_turbo_record *out) {
    if (max < 1 || max > 256 || value_size < 1 || value_size > 8) return NC_E_ARG;
    uint8_t body[12], raw[256 * 32];
    uint32_t header = 0;
    put32(put32(put32(body, (uint32_t)start), (uint32_t)max), 0);

    pthread_mutex_lock(&c->lock);
    int rc = ensure_auth(c);
    if (rc == NC_OK) rc = send_cmd(c, OP_TURBO_GET, body, sizeof(body));
    if (rc == NC_OK) rc = expect_success(c, "TURBO_GET");
    if (rc == NC_OK) rc = recv_u32(c, &header);
    const uint32_t n = header & 0x7FFFFFFFu;
    /* Bit 31: each record also carries the first-scan value. */
    const size_t stride = 8 + (size_t)value_size * ((header & 0x80000000u) ? 3 : 2);
    if (rc == NC_OK && n > (uint32_t)max) rc = fail(c, NC_E_PROTO, "TURBO_GET returned too much");
    if (rc == NC_OK && n > 0) rc = recv_all(c, raw, n * stride);
    if (rc == NC_OK) rc = expect_success(c, "TURBO_GET(end)");
    pthread_mutex_unlock(&c->lock);
    if (rc != NC_OK) return rc;

    for (uint32_t i = 0; i < n; ++i) {
        const uint8_t *r = raw + i * stride;
        memset(&out[i], 0, sizeof(out[i]));
        out[i].address = get64(r);
        memcpy(out[i].current, r + 8, (size_t)value_size);
        memcpy(out[i].previous, r + 8 + value_size, (size_t)value_size);
    }
    return (int)n;
}

int nc_turbo_end(nc_client *c) {
    pthread_mutex_lock(&c->lock);
    int rc = NC_OK;
    if (c->fd >= 0 && c->turbo_engines) {
        rc = ensure_auth(c);
        if (rc == NC_OK) rc = send_cmd(c, OP_TURBO_END, NULL, 0);
        if (rc == NC_OK) rc = expect_success(c, "TURBO_END");
    }
    pthread_mutex_unlock(&c->lock);
    return rc;
}

int nc_turbo_slow_regions(nc_client *c, int pid, int min_mbps, nc_region **out, int *count) {
    uint8_t body[16];
    uint32_t n = 0;
    uint8_t *raw = NULL;
    *out = NULL;
    *count = 0;
    put32(put32(put32(put32(body, (uint32_t)pid), 4096), 0x10000), 0);

    pthread_mutex_lock(&c->lock);
    int rc = turbo_ready(c, 0);
    if (rc == NC_OK && !c->turbo_engines) rc = fail(c, NC_E_UNSUPPORTED, "no turbo scan");
    if (rc == NC_OK) {
        set_timeout(c, SCAN_TIMEOUT_MS);
        rc = send_cmd(c, OP_TURBO_REGIONS, body, sizeof(body));
        if (rc == NC_OK) rc = expect_success(c, "TURBO_REGIONS");
        if (rc == NC_OK) rc = recv_u32(c, &n);
        if (rc == NC_OK && n > 16384) rc = fail(c, NC_E_PROTO, "bad region count");
        if (rc == NC_OK && n > 0) {
            raw = malloc((size_t)n * 32);
            rc = raw ? recv_all(c, raw, (size_t)n * 32) : fail(c, NC_E_PROTO, "out of memory");
        }
        if (rc == NC_OK) rc = expect_success(c, "TURBO_REGIONS(end)");
        set_timeout(c, DEFAULT_TIMEOUT_MS);
    }
    pthread_mutex_unlock(&c->lock);
    if (rc != NC_OK) { free(raw); return rc; }

    nc_region *slow = calloc(n ? n : 1, sizeof(nc_region));
    int kept = 0;
    for (uint32_t i = 0; slow && i < n; ++i) {
        /* start, end, prot, flags (bit 0: uncached), measured MB/s, reserved */
        const uint8_t *r = raw + (size_t)i * 32;
        if ((get32(r + 20) & 1) && (int)get32(r + 24) < min_mbps) {
            slow[kept].start = get64(r);
            slow[kept].length = get64(r + 8) - get64(r);
            ++kept;
        }
    }
    free(raw);
    *out = slow;
    *count = kept;
    return slow ? NC_OK : NC_E_ARG;
}

int nc_turbo_cancel(const char *host, int port, int pid) {
    nc_client second;
    uint8_t body[4];
    nc_client_init(&second);
    int rc = nc_connect(&second, host, port, 1500);
    if (rc == NC_OK) {
        put32(body, (uint32_t)pid);
        pthread_mutex_lock(&second.lock);
        rc = ensure_auth(&second);
        if (rc == NC_OK) rc = send_cmd(&second, OP_TURBO_CANCEL, body, 4);
        if (rc == NC_OK) rc = expect_success(&second, "TURBO_CANCEL");
        pthread_mutex_unlock(&second.lock);
    }
    nc_close(&second);
    pthread_mutex_destroy(&second.lock);
    return rc;
}

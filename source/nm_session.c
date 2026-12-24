#include "nm_session.h"

#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>

#include "nc_app.h"

#define OLD_MAGIC 0x4F504943u
#define OLD_HEADER 16u
#define OLD_PAYLOAD 4096u
#define OLD_ANSWER_HEADER 8u /* status, data size */
enum { OLD_UI_BEGIN = 10, OLD_UI_CHUNK = 11, OLD_UI_COMMIT = 12, OLD_UI_ABORT = 13 };

#define ANSWER_TIMEOUT_SECONDS 4

static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { for (int i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> (8 * i)); }
static uint16_t get16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
static uint32_t get32(const uint8_t *p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

/* ---- old format: one fixed block out, one fixed block back ---- */

static onion_status old_send(nm_session *s, uint16_t command, uint32_t id, const void *head, size_t head_size,
                             const void *data, size_t size) {
    if (head_size + size > OLD_PAYLOAD) return ONION_E_INVALID_ARGUMENT;
    memset(s->block, 0, sizeof(s->block));
    put32(s->block, OLD_MAGIC);
    put16(s->block + 4, 1);
    put16(s->block + 6, command);
    put32(s->block + 8, id);
    put32(s->block + 12, (uint32_t)(head_size + size));
    if (head_size) memcpy(s->block + OLD_HEADER, head, head_size);
    if (size) memcpy(s->block + OLD_HEADER + head_size, data, size);
    return s->raw.send(s->raw.context, s->block, sizeof(s->block));
}

/* Reads one block and turns its header into the new kind, in s->answer. */
static onion_status old_receive(nm_session *s) {
    const onion_status status = s->raw.recv(s->raw.context, s->block, sizeof(s->block));
    if (status != ONION_OK) return status;
    const uint32_t size = get32(s->block + 12);
    if (get32(s->block) != OLD_MAGIC || get16(s->block + 4) != 1 || size < OLD_ANSWER_HEADER || size > OLD_PAYLOAD) {
        return ONION_E_PROTOCOL;
    }
    const uint32_t data_size = get32(s->block + OLD_HEADER + 4);
    if (data_size > size - OLD_ANSWER_HEADER) return ONION_E_PROTOCOL;
    put32(s->answer, ONION_PLUGIN_IPC_MAGIC);
    put16(s->answer + 4, ONION_PLUGIN_IPC_VERSION);
    put16(s->answer + 6, ONION_PLUGIN_IPC_CHANNEL);
    put32(s->answer + 8, get16(s->block + 6));
    put32(s->answer + 12, get32(s->block + 8));
    memcpy(s->answer + 16, s->block + OLD_HEADER, 4);
    put32(s->answer + 20, data_size);
    s->answer_data = s->block + OLD_HEADER + OLD_ANSWER_HEADER;
    return ONION_OK;
}

static int answer_failed(const nm_session *s) { return get32(s->answer + 16) != 0; }

/* The new format sends the settings page in one message; the old one wants begin, pieces, commit.
 * The last answer (or the first refusal) becomes the answer to the whole thing. */
static onion_status old_register_page(nm_session *s, uint32_t id, const uint8_t *page, size_t size) {
    uint8_t head[8];
    uint32_t sum = 2166136261u;
    for (size_t i = 0; i < size; ++i) sum = (sum ^ page[i]) * 16777619u;
    put32(head, (uint32_t)size);
    put32(head + 4, sum);
    onion_status status = old_send(s, OLD_UI_BEGIN, id, head, 8, NULL, 0);
    if (status == ONION_OK) status = old_receive(s);
    if (status != ONION_OK || answer_failed(s)) return status;
    if (get32(s->answer + 20) != 4) return ONION_E_PROTOCOL;
    const uint32_t transfer = get32(s->answer_data);
    put32(head, transfer);
    for (size_t at = 0; at < size && status == ONION_OK && !answer_failed(s);) {
        const size_t piece = size - at < OLD_PAYLOAD - 8 ? size - at : OLD_PAYLOAD - 8;
        put32(head + 4, (uint32_t)at);
        status = old_send(s, OLD_UI_CHUNK, id, head, 8, page + at, piece);
        if (status == ONION_OK) status = old_receive(s);
        at += piece;
    }
    if (status == ONION_OK && !answer_failed(s)) {
        status = old_send(s, OLD_UI_COMMIT, id, head, 4, NULL, 0);
        if (status == ONION_OK) status = old_receive(s);
    }
    if (status == ONION_OK && answer_failed(s)) {
        uint8_t refusal[ONION_PLUGIN_IPC_HEADER_SIZE];
        memcpy(refusal, s->answer, sizeof(refusal));
        status = old_send(s, OLD_UI_ABORT, id, head, 4, NULL, 0);
        if (status == ONION_OK) status = old_receive(s);
        memcpy(s->answer, refusal, sizeof(refusal));
        put32(s->answer + 20, 0);
    }
    return status;
}

static onion_status old_request(nm_session *s, const uint8_t *data, size_t size) {
    const uint32_t command = get32(s->request + 8), id = get32(s->request + 12);
    s->have_request = 0;
    s->answer_ready = 0;
    if (command == ONION_PLUGIN_IPC_UI_REGISTER) {
        const onion_status status = old_register_page(s, id, data, size);
        s->answer_ready = status == ONION_OK;
        return status;
    }
    return old_send(s, (uint16_t)command, id, NULL, 0, data, size);
}

/* The SDK sends a 24 byte header, then the data (if any) in one piece. */
static onion_status translate_send(void *context, const void *data, size_t size) {
    nm_session *s = context;
    if (!s->have_request) {
        if (size != ONION_PLUGIN_IPC_HEADER_SIZE) return ONION_E_PROTOCOL;
        memcpy(s->request, data, size);
        s->have_request = 1;
        return get32(s->request + 20) == 0 ? old_request(s, NULL, 0) : ONION_OK;
    }
    return size == get32(s->request + 20) ? old_request(s, data, size) : ONION_E_PROTOCOL;
}

static onion_status translate_recv(void *context, void *data, size_t size) {
    nm_session *s = context;
    if (s->answer_data && !s->answer_ready) { /* header is out, now its data */
        const uint32_t left = get32(s->answer + 20);
        if (size > left) return ONION_E_PROTOCOL;
        memcpy(data, s->answer_data, size);
        s->answer_data += size;
        put32(s->answer + 20, left - (uint32_t)size);
        if (left == size) s->answer_data = NULL;
        return ONION_OK;
    }
    if (size != ONION_PLUGIN_IPC_HEADER_SIZE) return ONION_E_PROTOCOL;
    if (!s->answer_ready) {
        const onion_status status = old_receive(s);
        if (status != ONION_OK) return status;
    }
    s->answer_ready = 0;
    memcpy(data, s->answer, size);
    if (get32(s->answer + 20) == 0) s->answer_data = NULL;
    return ONION_OK;
}

static void translate_close(void *context) {
    nm_session *s = context;
    if (s->raw.close) s->raw.close(s->raw.context);
}

/* ---- both ---- */

static void answer_timeout(nm_session *s, int seconds) {
    const struct timeval limit = {.tv_sec = seconds};
    (void)setsockopt(s->socket.fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof(limit));
    (void)setsockopt(s->socket.fd, SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof(limit));
}

static onion_status try_format(nm_session *s, onion_client *client, const char *path,
                               const onion_plugin_descriptor_v1 *descriptor, int old_format) {
    memset(s, 0, sizeof(*s));
    s->old_format = old_format;
    onion_status status = onion_socket_transport_connect(&s->raw, &s->socket, path);
    if (status != ONION_OK) return status;
    s->transport = s->raw;
    if (old_format) {
        s->transport.context = s;
        s->transport.send = translate_send;
        s->transport.recv = translate_recv;
        s->transport.close = translate_close;
    }
    answer_timeout(s, ANSWER_TIMEOUT_SECONDS);
    status = onion_client_init(client, &s->transport);
    if (status == ONION_OK) {
        status = onion_client_open_session(client, descriptor);
        if (status == ONION_OK) { answer_timeout(s, 0); return ONION_OK; }
        onion_client_deinit(client);
    }
    onion_socket_transport_deinit(&s->transport);
    return status;
}

onion_status nm_session_open(nm_session *s, onion_client *client, const char *path,
                             const onion_plugin_descriptor_v1 *descriptor) {
    /* Old first: a new OnionHEN hangs up on it at once, while an old one leaves us waiting. */
    const onion_status old_status = try_format(s, client, path, descriptor, 1);
    if (old_status == ONION_OK) return ONION_OK;
    const onion_status new_status = try_format(s, client, path, descriptor, 0);
    static onion_status told_old = ONION_OK, told_new = ONION_OK;
    if (new_status != ONION_OK && (old_status != told_old || new_status != told_new)) { /* tried four times a second */
        told_old = old_status;
        told_new = new_status;
        nc_platform_log("sign-in: old format: %s, new format: %s\n", onion_status_string(old_status),
                        onion_status_string(new_status));
    }
    return new_status;
}

void nm_session_close(nm_session *s, onion_client *client) {
    onion_client_deinit(client);
    onion_socket_transport_deinit(&s->transport);
}

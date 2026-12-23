/* Signing in to OnionHEN, whichever plugin protocol it speaks.
 *
 * OnionHEN changed the format of its plugin messages in v1.0.0-beta2. Up to then every
 * message is a fixed 4112 byte block, since then it is a 24 byte header plus the data.
 * Neither side can tell from the outside: a daemon with the old format just keeps
 * waiting for the rest of a short message. So we try one after the other. */
#pragma once

#include <onion/client.h>
#include <onion/plugin.h>
#include <onion/transport.h>

typedef struct nm_session {
    onion_transport transport; /* what the SDK client talks to */
    onion_transport raw;       /* the socket itself */
    onion_socket_transport socket;
    int old_format;
    /* translation of one request and its answer */
    uint8_t request[ONION_PLUGIN_IPC_HEADER_SIZE];
    int have_request;
    uint8_t answer[ONION_PLUGIN_IPC_HEADER_SIZE];
    uint8_t *answer_data; /* points into block */
    int answer_ready;     /* the next header to hand out is in `answer` */
    uint8_t block[4112];
} nm_session;

/* Connects and opens the session. On failure nothing stays open. */
onion_status nm_session_open(nm_session *s, onion_client *client, const char *path,
                             const onion_plugin_descriptor_v1 *descriptor);
void nm_session_close(nm_session *s, onion_client *client);

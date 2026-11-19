/*
 * "Freeze" = write the same bytes again and again; ps5debug has no such
 * feature (Cheat Engine does the same). A dedicated thread with its own
 * connection does it, so a running scan never stalls the frozen values.
 */
#include <string.h>

#include "nc_app.h"

static void *freeze_main(void *arg) {
    nc_freeze *f = arg;
    nc_client client;
    nc_write_entry entries[NC_MAX_SAVED];
    uint8_t statuses[NC_MAX_SAVED];
    int failures = 0;
    nc_client_init(&client);

    while (!f->quit) {
        pthread_mutex_lock(&f->lock);
        const int count = f->count, pid = f->pid, interval = f->interval_ms;
        memcpy(entries, f->entries, sizeof(entries[0]) * (size_t)count);
        pthread_mutex_unlock(&f->lock);

        if (count == 0) {
            if (nc_is_open(&client)) nc_close(&client);
            f->rejected = 0;
            f->offline = 0;
            nc_platform_sleep_ms(150);
            continue;
        }
        if (!nc_is_open(&client) && nc_connect(&client, NC_DEBUG_HOST, nc_debug_port, 800) != NC_OK) {
            f->offline = 1;
            if (++failures > 10) failures = 10;
            nc_platform_sleep_ms(300 * failures);
            continue;
        }
        if (nc_write_multi(&client, pid, entries, count, statuses) == NC_OK) {
            int rejected = 0;
            for (int i = 0; i < count; ++i) rejected += statuses[i] != 0;
            f->rejected = rejected;
            f->offline = 0;
            failures = 0;
        } else if (!nc_is_open(&client)) {
            f->offline = 1;
        } else {
            f->rejected = count;
        }
        nc_platform_sleep_ms(interval);
    }
    nc_close(&client);
    return NULL;
}

void nc_freeze_init(nc_freeze *f) {
    memset(f, 0, sizeof(*f));
    pthread_mutex_init(&f->lock, NULL);
    f->interval_ms = 100;
}

void nc_freeze_set(nc_freeze *f, int pid, const nc_write_entry *entries, int count, int interval_ms) {
    if (count > NC_MAX_SAVED) count = NC_MAX_SAVED;
    pthread_mutex_lock(&f->lock);
    f->pid = pid;
    f->interval_ms = interval_ms;
    f->count = count;
    if (count > 0) memcpy(f->entries, entries, sizeof(entries[0]) * (size_t)count);
    pthread_mutex_unlock(&f->lock);

    if (count > 0 && !f->started) {
        f->quit = 0;
        if (pthread_create(&f->thread, NULL, freeze_main, f) == 0) f->started = 1;
    }
}

void nc_freeze_shutdown(nc_freeze *f) {
    if (!f->started) return;
    f->quit = 1;
    pthread_join(f->thread, NULL);
    f->started = 0;
    f->count = 0;
}

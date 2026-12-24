/* Finds ps5debug-NG on the console's storage and hands it to the ELF loader. */
#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "nc_app.h"

#define ONION_ELFLDR_PORT 9020 /* OnionHEN's private loader */
#define ELFLDR_PORT 9021       /* the classic elfldr */
#define MAX_ELF_SIZE (32u * 1024 * 1024)

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

/* Checked in this order. /data/OnionHEN/payloads is OnionHEN's autostart
 * folder: an ELF there is already loaded at boot. */
int nc_loader_ports[2] = {ONION_ELFLDR_PORT, ELFLDR_PORT};
const char *nc_loader_dirs[] = {
    "/data/GalaxyMenu/nitro",  "/data/GalaxyMenu",        "/data/OnionHEN/nitro", "/data/OnionHEN/plugins",
    "/data/OnionHEN/payloads", "/data/etaHEN/payloads",   "/data/nexHEN/payloads", "/data/OnionHEN",
    "/data",                   "/data/payloads",          "/mnt/usb0",            "/mnt/usb0/payloads",
    "/mnt/usb1",               NULL};

static int looks_like_ps5debug(const char *name) {
    static const char prefix[] = "ps5debug";
    const size_t length = strlen(name);
    if (length < sizeof(prefix) - 1 + 4) return 0;
    for (size_t i = 0; i < sizeof(prefix) - 1; ++i) {
        if (tolower((unsigned char)name[i]) != prefix[i]) return 0;
    }
    const char *ext = name + length - 4;
    return ext[0] == '.' && tolower((unsigned char)ext[1]) == 'e' &&
           tolower((unsigned char)ext[2]) == 'l' && tolower((unsigned char)ext[3]) == 'f';
}

int nc_loader_find(char *out, size_t out_size) {
    for (int i = 0; nc_loader_dirs[i]; ++i) {
        DIR *dir = opendir(nc_loader_dirs[i]);
        if (!dir) continue;
        struct dirent *entry;
        int found = 0;
        while (!found && (entry = readdir(dir)) != NULL) {
            if (looks_like_ps5debug(entry->d_name)) {
                snprintf(out, out_size, "%s/%s", nc_loader_dirs[i], entry->d_name);
                found = 1;
            }
        }
        closedir(dir);
        if (found) return 0;
    }
    return -1;
}

static int send_to_port(int port, const uint8_t *data, size_t size) {
    struct sockaddr_in address;
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_port = htons((uint16_t)port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    struct timeval tv = {10, 0};
    (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    if (connect(fd, (struct sockaddr *)&address, sizeof(address)) != 0) {
        close(fd);
        return -1;
    }
    size_t done = 0;
    while (done < size) {
        const ssize_t n = send(fd, data + done, size - done, MSG_NOSIGNAL);
        if (n <= 0) break;
        done += (size_t)n;
    }
    close(fd);
    return done == size ? 0 : -2;
}

int nc_loader_send(const char *path, char *err, size_t err_size) {
    FILE *f = fopen(path, "rb");
    if (!f) { snprintf(err, err_size, "Cannot open %s", path); return -1; }
    fseek(f, 0, SEEK_END);
    const long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size < 64 || (unsigned long)size > MAX_ELF_SIZE) {
        fclose(f);
        snprintf(err, err_size, "%s does not look like a payload", path);
        return -1;
    }
    uint8_t *data = malloc((size_t)size);
    const size_t got = data ? fread(data, 1, (size_t)size, f) : 0;
    fclose(f);
    if (got != (size_t)size || memcmp(data, "\x7f" "ELF", 4) != 0) {
        free(data);
        snprintf(err, err_size, "%s is not an ELF file", path);
        return -1;
    }

    int rc = send_to_port(nc_loader_ports[0], data, (size_t)size);
    if (rc == -1) rc = send_to_port(nc_loader_ports[1], data, (size_t)size);
    free(data);
    if (rc == -1) snprintf(err, err_size, "No ELF loader is running (port 9021). Start one from your HEN first");
    else if (rc != 0) snprintf(err, err_size, "The ELF loader closed the connection");
    return rc;
}

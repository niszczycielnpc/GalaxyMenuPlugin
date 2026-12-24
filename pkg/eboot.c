/* GalaxyMenu home-screen app.
 *
 * A small launcher/installer that shows up on the PS5 home screen as "GalaxyMenu".
 * When opened it raises its own privileges, makes sure /data/GalaxyMenu exists,
 * and starts a tiny web server. Open http://<PS5_IP>:9099/ from any browser to:
 *   - install the GalaxyMenu payload into a HEN's folder (OnionHEN/etaHEN/nexHEN),
 *     or into /data for a console with no HEN,
 *   - load GalaxyMenu right now (runs the payload directly, so it works with no HEN),
 *   - see where the payload file is and how to use it with plgmgr.
 *
 * The payload (GLXY00001.elf) is embedded in this app (payload_blob.S), so the app
 * is self-contained. Running it uses elfldr_spawn() from OnionHEN's libonion_elfldr
 * (John Törnblom / OnionHEN), which does not need a HEN.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <onion/elfldr.h>

/* The embedded GalaxyMenu payload (see payload_blob.S). */
extern const unsigned char galaxymenu_payload[];
extern const unsigned char galaxymenu_payload_end[];
#define PAYLOAD_PTR ((uint8_t *)galaxymenu_payload)
#define PAYLOAD_LEN ((size_t)(galaxymenu_payload_end - galaxymenu_payload))

#define HTTP_PORT 9099
#define PAYLOAD_NAME "GLXY00001.elf"

/* Where the payload can be installed. The HEN folders match the paths the plugin
 * itself looks in; "/data" is for a console running no HEN at all. */
static const struct {
    const char *key;   /* query string value */
    const char *label; /* shown on the page */
    const char *dir;   /* destination folder */
} k_targets[] = {
    {"onion", "OnionHEN (autostart plugin)", "/data/OnionHEN/plugins"},
    {"eta", "etaHEN (payloads)", "/data/etaHEN/payloads"},
    {"nex", "nexHEN (payloads)", "/data/nexHEN/payloads"},
    {"data", "No HEN (/data)", "/data"},
};
#define TARGET_COUNT ((int)(sizeof(k_targets) / sizeof(k_targets[0])))

static void ensure_dir(const char *path) { (void)mkdir(path, 0777); (void)chmod(path, 0777); }

/* Writes buf to path atomically-ish (temp then rename). Returns 0 on success. */
static int write_file(const char *path, const uint8_t *buf, size_t len) {
    char tmp[256];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    const int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0777);
    if (fd < 0) return -1;
    size_t off = 0;
    while (off < len) {
        const ssize_t n = write(fd, buf + off, len - off);
        if (n <= 0) { close(fd); unlink(tmp); return -1; }
        off += (size_t)n;
    }
    close(fd);
    (void)chmod(tmp, 0777);
    if (rename(tmp, path) != 0) { unlink(tmp); return -1; }
    return 0;
}

/* Installs the embedded payload into target index t. Returns the full path or NULL. */
static const char *install_to(int t, char *out, size_t out_size) {
    if (t < 0 || t >= TARGET_COUNT) return NULL;
    ensure_dir(k_targets[t].dir);
    snprintf(out, out_size, "%s/%s", k_targets[t].dir, PAYLOAD_NAME);
    return write_file(out, PAYLOAD_PTR, PAYLOAD_LEN) == 0 ? out : NULL;
}

/* Runs the embedded payload now, with no HEN needed. Returns the pid or -1. */
static pid_t load_now(void) {
    char *const argv[] = {(char *)"galaxymenu.elf", NULL};
    return elfldr_spawn(-1, argv, PAYLOAD_PTR, PAYLOAD_LEN);
}

static void send_all(int fd, const char *s) {
    size_t len = strlen(s), off = 0;
    while (off < len) {
        const ssize_t n = write(fd, s + off, len - off);
        if (n <= 0) break;
        off += (size_t)n;
    }
}

/* Sends an HTTP response with a short HTML body. */
static void send_page(int fd, const char *status, const char *body) {
    char head[256];
    snprintf(head, sizeof(head),
             "HTTP/1.1 %s\r\nContent-Type: text/html; charset=utf-8\r\n"
             "Connection: close\r\nContent-Length: %zu\r\n\r\n",
             status, strlen(body));
    send_all(fd, head);
    send_all(fd, body);
}

static void page_home(int fd) {
    char body[4096];
    int n = snprintf(body, sizeof(body),
        "<!doctype html><html><head><meta charset=utf-8>"
        "<meta name=viewport content='width=device-width,initial-scale=1'>"
        "<title>GalaxyMenu</title><style>"
        "body{background:#0a0f18;color:#e6ecf5;font-family:sans-serif;margin:0;padding:24px}"
        "h1{color:#40dce6}a.btn{display:block;margin:10px 0;padding:16px;border:1px solid #2a4a66;"
        "border-radius:10px;background:#111c2b;color:#e6ecf5;text-decoration:none;font-size:18px}"
        "a.btn:hover{border-color:#40dce6}.load{border-color:#ff8a3c}small{color:#8aa0b8}"
        "code{color:#9fd0ff}</style></head><body>"
        "<h1>Holendersky's GalaxyMenu</h1>"
        "<p>Install the payload, or load the menu now.</p>"
        "<a class='btn load' href='/load'>&#9654; Load GalaxyMenu now (no HEN needed)</a>"
        "<h3>Install the payload</h3>");
    for (int i = 0; i < TARGET_COUNT && n < (int)sizeof(body) - 256; ++i) {
        n += snprintf(body + n, sizeof(body) - n,
            "<a class='btn' href='/install?t=%s'>Install to %s</a>", k_targets[i].key, k_targets[i].label);
    }
    snprintf(body + n, sizeof(body) - n,
        "<h3>Where is the payload?</h3>"
        "<p><small>The payload is <code>%s</code>. After installing it to a HEN folder it loads "
        "when that HEN starts. If you use <code>plgmgr</code> (payload auto-loader), copy "
        "<code>%s</code> into the folder plgmgr watches and it will start too.<br><br>"
        "Project &amp; downloads: <code>github.com/niszczycielnpc/GalaxyMenuPlugin</code></small></p>"
        "</body></html>", PAYLOAD_NAME, PAYLOAD_NAME);
    send_page(fd, "200 OK", body);
}

static void page_result(int fd, const char *title, const char *detail) {
    char body[1024];
    snprintf(body, sizeof(body),
        "<!doctype html><html><head><meta charset=utf-8>"
        "<meta name=viewport content='width=device-width,initial-scale=1'>"
        "<title>GalaxyMenu</title><style>body{background:#0a0f18;color:#e6ecf5;"
        "font-family:sans-serif;padding:24px}a{color:#40dce6}code{color:#9fd0ff}</style></head><body>"
        "<h1>%s</h1><p>%s</p><p><a href='/'>&#8592; Back</a></p></body></html>", title, detail);
    send_page(fd, "200 OK", body);
}

/* Pulls the path out of "GET <path> HTTP/1.1". Returns 1 on success. */
static int parse_path(const char *req, char *out, size_t out_size) {
    if (strncmp(req, "GET ", 4) != 0) return 0;
    const char *start = req + 4;
    const char *end = strchr(start, ' ');
    if (!end || (size_t)(end - start) >= out_size) return 0;
    memcpy(out, start, end - start);
    out[end - start] = '\0';
    return 1;
}

static void handle(int fd) {
    char req[1024];
    const ssize_t n = read(fd, req, sizeof(req) - 1);
    if (n <= 0) return;
    req[n] = '\0';
    char path[256];
    if (!parse_path(req, path, sizeof(path))) { send_page(fd, "400 Bad Request", "bad request"); return; }

    if (strcmp(path, "/") == 0) {
        page_home(fd);
    } else if (strncmp(path, "/install", 8) == 0) {
        const char *t = strstr(path, "t=");
        int idx = -1;
        if (t) for (int i = 0; i < TARGET_COUNT; ++i) if (strncmp(t + 2, k_targets[i].key, strlen(k_targets[i].key)) == 0) idx = i;
        char full[256], msg[512];
        if (idx >= 0 && install_to(idx, full, sizeof(full))) {
            snprintf(msg, sizeof(msg), "Installed to <code>%s</code>.", full);
            page_result(fd, "Installed", msg);
        } else {
            page_result(fd, "Install failed", "Could not write the payload to that folder.");
        }
    } else if (strcmp(path, "/load") == 0) {
        const pid_t pid = load_now();
        char msg[256];
        if (pid > 0) snprintf(msg, sizeof(msg), "GalaxyMenu is loading (pid %d). Hold the button combo to open it.", (int)pid);
        else snprintf(msg, sizeof(msg), "Could not start the payload.");
        page_result(fd, pid > 0 ? "Loading GalaxyMenu" : "Load failed", msg);
    } else {
        send_page(fd, "404 Not Found", "not found");
    }
}

int main(void) {
    /* Escape the jail so we can write to /data and spawn the payload. Safe for self. */
    (void)elfldr_raise_privileges(getpid());
    ensure_dir("/data/GalaxyMenu");

    const int srv = socket(AF_INET, SOCK_STREAM, 0);
    if (srv < 0) return 1;
    int yes = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(HTTP_PORT);
    if (bind(srv, (struct sockaddr *)&addr, sizeof(addr)) != 0) { close(srv); return 1; }
    if (listen(srv, 8) != 0) { close(srv); return 1; }

    for (;;) {
        const int cl = accept(srv, NULL, NULL);
        if (cl < 0) continue;
        handle(cl);
        close(cl);
    }
    return 0;
}

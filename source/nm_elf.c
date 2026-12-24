#include "nm_elf.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#include "nc_app.h"
#include "plugin_config.h"

#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

const char *nm_elf_root = "";
int nm_elf_port = 9020;

#define PID_DIR "/system_tmp/onionhen/pid" /* OnionHEN's own payload records live here too */

/* `usb`: %d is the drive number. */
static const struct { const char *dir, *source; int usb; } k_folders[] = {
    {NM_ELF_DIR, "Console", 0},
    {"/data/OnionHEN/payloads", "Autostart", 0},
    {"/data/etaHEN/payloads", "etaHEN", 0},
    {"/data/nexHEN/payloads", "nexHEN", 0},
    {"/mnt/usb%d", NULL, 1},
    {"/mnt/usb%d/elf", NULL, 1},
    {"/mnt/usb%d/payloads", NULL, 1},
    {"/mnt/usb%d/OnionHEN/payloads", NULL, 1},
    {"/mnt/usb%d/etaHEN/payloads", NULL, 1},
};
#define FOLDERS (int)(sizeof(k_folders) / sizeof(k_folders[0]))
#define USB_DRIVES 4
static const char *const k_usb_names[USB_DRIVES] = {"USB 0", "USB 1", "USB 2", "USB 3"};

/* ---- which files are running ---- */

#ifdef NM_HOST
static int is_alive(int pid) { return pid > 1 && (kill(pid, 0) == 0 || errno == EPERM); }
#else
#include <onion/proc_query.h>
static int is_alive(int pid) { return pid > 1 && (kill(pid, 0) == 0 || errno != ESRCH) && onion_proc_is_alive(pid); }
#endif

/* OnionHEN names a record after the path ("p" + FNV-1a), older versions after the file. */
static void record_path(const char *path, int by_name, char *out, size_t size) {
    if (by_name) {
        const char *base = strrchr(path, '/');
        base = base ? base + 1 : path;
        snprintf(out, size, "%s" PID_DIR "/%.*s.PID", nm_elf_root, (int)strlen(base) - 4, base);
        return;
    }
    uint64_t hash = 14695981039346656037ull;
    for (const unsigned char *p = (const unsigned char *)path + strlen(nm_elf_root); *p; ++p) hash = (hash ^ *p) * 1099511628211ull;
    snprintf(out, size, "%s" PID_DIR "/p%016llx.PID", nm_elf_root, (unsigned long long)hash);
}

static int recorded_pid(const char *path) {
    for (int by_name = 0; by_name < 2; ++by_name) {
        char record[400], text[32] = "";
        record_path(path, by_name, record, sizeof(record));
        FILE *f = fopen(record, "r");
        if (!f) continue;
        const int pid = fgets(text, sizeof(text), f) ? atoi(text) : 0;
        fclose(f);
        if (is_alive(pid)) return pid;
    }
    return 0;
}

static void write_record(const char *path, int pid) {
    char record[400];
    record_path(path, 0, record, sizeof(record));
    if (pid <= 1) {
        (void)unlink(record);
        record_path(path, 1, record, sizeof(record));
        (void)unlink(record);
        return;
    }
    FILE *f = fopen(record, "w");
    if (!f) return;
    fprintf(f, "%d", pid);
    fclose(f);
}

/* ---- the list ---- */

static int compare(const void *a, const void *b) {
    const nm_elf_file *x = a, *y = b;
    if (x->order != y->order) return x->order - y->order;
    const int n = strcasecmp(x->name, y->name);
    return n ? n : strcmp(x->name, y->name);
}

static void scan_folder(nm_elf_file *files, int *count, const char *folder, const char *source, int order) {
    char dir_path[160];
    snprintf(dir_path, sizeof(dir_path), "%s%s", nm_elf_root, folder);
    DIR *dir = opendir(dir_path);
    if (!dir) return;
    struct dirent *entry;
    while (*count < NM_ELF_MAX && (entry = readdir(dir)) != NULL) {
        const size_t n = strlen(entry->d_name);
        if (entry->d_name[0] == '.' || n < 5 || strcasecmp(entry->d_name + n - 4, ".elf") != 0) continue;
        nm_elf_file *f = &files[*count];
        memset(f, 0, sizeof(*f));
        if (snprintf(f->path, sizeof(f->path), "%s/%s", dir_path, entry->d_name) >= (int)sizeof(f->path)) continue;
        struct stat st;
        if (stat(f->path, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        snprintf(f->name, sizeof(f->name), "%.63s", entry->d_name);
        f->source = source;
        f->order = order;
        f->size = (long)st.st_size;
        ++*count;
    }
    closedir(dir);
}

int nm_elf_scan(nm_elf *e) {
    static nm_elf_file found[NM_ELF_MAX];
    int count = 0;
    for (int i = 0; i < FOLDERS && !k_folders[i].usb; ++i) scan_folder(found, &count, k_folders[i].dir, k_folders[i].source, i);
    for (int drive = 0; drive < USB_DRIVES; ++drive) {
        for (int i = 0; i < FOLDERS; ++i) {
            if (!k_folders[i].usb) continue;
            char folder[64];
            snprintf(folder, sizeof(folder), k_folders[i].dir, drive);
            scan_folder(found, &count, folder, k_usb_names[drive], 10 + drive * 10 + i);
        }
    }
    qsort(found, (size_t)count, sizeof(found[0]), compare);

    int changed = count != e->count;
    for (int i = 0; i < count; ++i) {
        nm_elf_file *f = &found[i];
        const nm_elf_file *was = NULL;
        for (int k = 0; k < e->count && !was; ++k) if (strcmp(e->files[k].path, f->path) == 0) was = &e->files[k];
        f->state = was ? was->state : NM_ELF_IDLE;
        if (f->state != NM_ELF_STARTING) {
            f->pid = was && is_alive(was->pid) ? was->pid : recorded_pid(f->path);
            if (f->pid) f->state = NM_ELF_RUNNING;
            else if (f->state == NM_ELF_RUNNING) f->state = NM_ELF_FINISHED;
        }
        if (!was || was->state != f->state || was->size != f->size) changed = 1;
    }
    memcpy(e->files, found, sizeof(found[0]) * (size_t)count);
    e->count = count;
    return changed;
}

/* ---- talking to the loader ---- */

/* Is it an ELF at all, and not an OnionHEN plugin (those must be started by OnionHEN itself)? */
static int check_file(const char *path, char *error, size_t size) {
    static const char plugin[] = ".onion_plugin";
    enum { KEEP = sizeof(plugin) - 1 };
    FILE *f = fopen(path, "rb");
    if (!f) { snprintf(error, size, "Cannot open the file"); return -1; }
    const size_t block = 64 * 1024;
    char *data = malloc(KEEP + block);
    int result = data ? 0 : -1;
    if (!data) snprintf(error, size, "Out of memory");
    size_t kept = 0, n;
    int first = 1;
    while (result == 0 && (n = fread(data + kept, 1, block, f)) > 0) {
        if (first && (n < 64 || memcmp(data, "\x7f" "ELF", 4) != 0)) { snprintf(error, size, "This is not an ELF file"); result = -1; break; }
        first = 0;
        n += kept;
        for (const char *p = data; result == 0 && (p = memchr(p, '.', n - (size_t)(p - data))) != NULL; ++p) {
            if (n - (size_t)(p - data) >= KEEP && memcmp(p, plugin, KEEP) == 0) {
                snprintf(error, size, "This is an OnionHEN plugin: copy it to /data/OnionHEN/plugins instead");
                result = -1;
            }
        }
        kept = n < KEEP ? n : KEEP;
        memmove(data, data + n - kept, kept);
    }
    if (result == 0 && first) { snprintf(error, size, "The file is empty"); result = -1; }
    free(data);
    fclose(f);
    return result;
}

static int send_all(int fd, const char *data, size_t size) {
    for (size_t done = 0; done < size;) {
        const ssize_t n = send(fd, data + done, size - done, MSG_NOSIGNAL);
        if (n <= 0) return -1;
        done += (size_t)n;
    }
    return 0;
}

/* OnionHEN's loader takes "file:/path" and answers "OK <pid>" once the program runs.
 * Returns the pid, -1 with a reason, or -2 when nobody is listening. */
static int start_by_path(const char *path, char *error, size_t size) {
    if (nm_elf_port <= 0) return -2;
    struct sockaddr_in address;
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_port = htons((uint16_t)nm_elf_port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -2;
    if (connect(fd, (struct sockaddr *)&address, sizeof(address)) != 0) { close(fd); return -2; }
    const struct timeval limit = {.tv_sec = 60};
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof(limit));

    char line[900] = "file:";
    size_t n = 5;
    for (const unsigned char *p = (const unsigned char *)path; *p && n < sizeof(line) - 5; ++p) {
        const int plain = (*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || strchr("/._-~", *p);
        if (plain) line[n++] = (char)*p;
        else n += (size_t)snprintf(line + n, sizeof(line) - n, "%%%02X", *p);
    }
    line[n++] = '\n';
    char answer[80];
    size_t got = 0;
    if (send_all(fd, line, n) == 0) {
        while (got < sizeof(answer) - 1) {
            const ssize_t r = recv(fd, answer + got, sizeof(answer) - 1 - got, 0);
            if (r < 0 && errno == EINTR) continue;
            if (r <= 0) break;
            got += (size_t)r;
            if (memchr(answer, '\n', got)) break;
        }
    }
    close(fd);
    answer[got] = '\0';
    answer[strcspn(answer, "\r\n")] = '\0';
    const int pid = strncmp(answer, "OK ", 3) == 0 ? atoi(answer + 3) : 0;
    if (pid > 1) return pid;
    snprintf(error, size, "%s", answer[0] ? "The ELF loader could not start it" : "The ELF loader did not answer");
    nc_platform_log("[elf] %s: loader said \"%s\"\n", path, answer);
    return -1;
}

static void *worker(void *context) {
    nm_elf *e = context;
    char error[128] = "";
    int pid = -1;
    if (check_file(e->job_path, error, sizeof(error)) == 0) {
        pid = start_by_path(e->job_path, error, sizeof(error));
        if (pid == -2) { /* another ELF loader may be there; it takes the file itself and tells no pid */
            pid = nc_loader_send(e->job_path, error, sizeof(error)) == 0 ? 0 : -1;
        }
    }
    pthread_mutex_lock(&e->lock);
    e->job_pid = pid;
    snprintf(e->job_error, sizeof(e->job_error), "%s", error);
    e->job_done = 1;
    pthread_mutex_unlock(&e->lock);
    return NULL;
}

/* ---- what the tab calls ---- */

void nm_elf_init(nm_elf *e) {
    memset(e, 0, sizeof(*e));
    pthread_mutex_init(&e->lock, NULL);
    char dir[256];
    snprintf(dir, sizeof(dir), "%s" NM_ELF_DIR, nm_elf_root);
    (void)mkdir(dir, 0777);
    (void)chmod(dir, 0777);
}

int nm_elf_start(nm_elf *e, int index) {
    if (e->busy || index < 0 || index >= e->count) return -1;
    nm_elf_file *f = &e->files[index];
    snprintf(e->job_path, sizeof(e->job_path), "%s", f->path);
    snprintf(e->job_name, sizeof(e->job_name), "%s", f->name);
    e->job_done = 0;
    if (pthread_create(&e->thread, NULL, worker, e) != 0) return -1;
    e->busy = 1;
    f->state = NM_ELF_STARTING;
    return 0;
}

int nm_elf_poll(nm_elf *e, int *ok, char *text, int text_size) {
    if (!e->busy) return 0;
    pthread_mutex_lock(&e->lock);
    const int done = e->job_done;
    pthread_mutex_unlock(&e->lock);
    if (!done) return 0;
    pthread_join(e->thread, NULL);
    e->busy = 0;
    const int pid = e->job_pid;
    if (pid > 1) write_record(e->job_path, pid);
    for (int i = 0; i < e->count; ++i) {
        nm_elf_file *f = &e->files[i];
        if (strcmp(f->path, e->job_path) != 0) continue;
        f->pid = pid > 1 ? pid : 0;
        f->state = pid > 1 ? NM_ELF_RUNNING : pid == 0 ? NM_ELF_SENT : NM_ELF_IDLE;
    }
    *ok = pid >= 0;
    if (pid >= 0) snprintf(text, (size_t)text_size, "Started %s", e->job_name);
    else snprintf(text, (size_t)text_size, "%s", e->job_error);
    if (pid > 1) nc_platform_log("[elf] started %s, pid %d\n", e->job_path, pid);
    else nc_platform_log("[elf] %s: %s\n", e->job_path, pid == 0 ? "sent to the ELF loader" : e->job_error);
    return 1;
}

int nm_elf_stop(nm_elf *e, int index) {
    if (index < 0 || index >= e->count) return -1;
    nm_elf_file *f = &e->files[index];
    if (f->state != NM_ELF_RUNNING || f->pid <= 1 || f->pid == getpid()) return -1;
    if (kill(f->pid, SIGKILL) != 0 && errno != ESRCH) return -1;
    nc_platform_log("[elf] stopped %s, pid %d\n", f->path, f->pid);
    write_record(f->path, 0);
    f->pid = 0;
    f->state = NM_ELF_IDLE;
    return 0;
}

void nm_elf_shutdown(nm_elf *e) {
    if (e->busy) pthread_join(e->thread, NULL);
    e->busy = 0;
}

#include "nm_hen.h"

#include <dirent.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/sysctl.h>
#include <sys/user.h>
#include <time.h>
#include <unistd.h>

#include <onion/proc_query.h>

#include "nc_app.h"

/* Names differ between versions: "etaHEN Critical services", "etaHEN Utility Daemon" in 2.5B;
 * "hen_daemon.elf", "hen_util.elf" in the newer builds made from OnionHEN's source. */
static pid_t etahen_pid(void) {
    static const char *const names[] = {"etaHEN", "etahen", "EtaHEN", "hen_daemon", "hen_util"};
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
        const pid_t pid = onion_find_pid_substr(names[i]);
        if (pid > 0) return pid;
    }
    return 0;
}

int nm_hen_etahen_running(void) {
    return access("/system_tmp/etaHEN_crit_service", F_OK) == 0 || etahen_pid() > 0;
}

int nm_hen_onion_running(void) { return onion_find_pid_substr("nionHEN") > 0 || onion_find_pid_substr("nionhen") > 0; }

/* nexHEN is built on etaHEN and keeps etaHEN's markers too, so nm_hen_etahen_running() also sees it;
 * this tells the two apart for the log and so the right Toolbox markers are checked. */
int nm_hen_nexhen_running(void) {
    return access("/system_tmp/nexHEN", F_OK) == 0 || access("/system_tmp/nexhen", F_OK) == 0 ||
           onion_find_pid_substr("nexHEN") > 0 || onion_find_pid_substr("nexhen") > 0 || onion_find_pid_substr("nexHen") > 0;
}

long nm_hen_etahen_age(int shellui_pid) {
    const pid_t pids[2] = {etahen_pid(), shellui_pid};
    long age = -1;
    for (int i = 0; i < 2; ++i) {
        const long started = pids[i] > 0 ? (long)(onion_proc_generation(pids[i]) >> 32) : 0;
        const long now = (long)time(NULL);
        if (started <= 0 || started > now) return -1;
        if (age < 0 || now - started < age) age = now - started;
    }
    return age;
}

void nm_hen_log_processes(void) {
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0};
    size_t size = 0;
    if (sysctl(mib, 4, NULL, &size, NULL, 0) != 0 || size == 0) return;
    size += size / 4;
    char *data = malloc(size), line[240] = "";
    if (!data) return;
    if (sysctl(mib, 4, data, &size, NULL, 0) == 0) {
        for (size_t at = 0; at + sizeof(int) <= size;) {
            const struct kinfo_proc *ki = (const struct kinfo_proc *)(data + at);
            if (ki->ki_structsize < (int)(offsetof(struct kinfo_proc, ki_comm) + sizeof(ki->ki_comm)) ||
                at + (size_t)ki->ki_structsize > size) break;
            at += (size_t)ki->ki_structsize;
            /* Only homebrew: the console's own programs say nothing about the HEN. */
            if (!strstr(ki->ki_comm, ".elf") && !strstr(ki->ki_comm, "HEN")) continue;
            const size_t used = strlen(line);
            if (used > 180) { nc_platform_log("processes: %s\n", line); line[0] = '\0'; }
            const size_t n = strlen(line);
            snprintf(line + n, sizeof(line) - n, "%.19s/%.16s  ", ki->ki_comm, ki->ki_tdname);
        }
        if (line[0]) nc_platform_log("processes: %s\n", line);
    }
    free(data);
    line[0] = '\0'; /* and where the HEN keeps its sockets and markers */
    DIR *dir = opendir("/system_tmp");
    struct dirent *entry;
    while (dir && (entry = readdir(dir)) != NULL) {
        if (entry->d_name[0] == '.') continue;
        if (strlen(line) > 180) { nc_platform_log("system_tmp: %s\n", line); line[0] = '\0'; }
        const size_t n = strlen(line);
        snprintf(line + n, sizeof(line) - n, "%.40s  ", entry->d_name);
    }
    if (dir) closedir(dir);
    if (line[0]) nc_platform_log("system_tmp: %s\n", line);
}

/* Starting this thread is the last thing etaHEN's Toolbox does after placing its hooks. The file
 * it also writes (/system_tmp/toolbox_online) is deleted again within a second, so it is no use. */
int nm_hen_etahen_toolbox_up(int shellui_pid) {
    /* Builds made from OnionHEN's source leave a file with the pid, as OnionHEN does. */
    static const char *const markers[] = {"/system_tmp/etahen/ready/toolbox", "/system_tmp/etaHEN/ready/toolbox",
                                          "/system_tmp/hen/ready/toolbox",    "/system_tmp/onionhen/ready/toolbox",
                                          "/system_tmp/nexhen/ready/toolbox", "/system_tmp/nexHEN/ready/toolbox"};
    for (size_t i = 0; i < sizeof(markers) / sizeof(markers[0]); ++i) {
        FILE *f = fopen(markers[i], "r");
        if (!f) continue;
        char text[24] = "";
        const int pid = fgets(text, sizeof(text), f) ? atoi(text) : 0;
        fclose(f);
        if (pid == shellui_pid) return 1;
    }
    static const char last_thread[] = "dialogue_thread";
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PID | KERN_PROC_INC_THREAD, shellui_pid};
    size_t size = 0;
    if (sysctl(mib, 4, NULL, &size, NULL, 0) != 0 || size == 0) return 0;
    size += size / 4; /* threads may start in between */
    char *data = malloc(size);
    if (!data) return 0;
    int found = 0;
    if (sysctl(mib, 4, data, &size, NULL, 0) == 0) {
        for (size_t at = 0; !found && at + sizeof(int) <= size;) {
            const struct kinfo_proc *ki = (const struct kinfo_proc *)(data + at);
            if (ki->ki_structsize < (int)(offsetof(struct kinfo_proc, ki_comm) + sizeof(ki->ki_comm)) || at + (size_t)ki->ki_structsize > size) break;
            found = strncmp(ki->ki_tdname, last_thread, sizeof(last_thread) - 1) == 0 ||
                    strncmp(ki->ki_comm, last_thread, sizeof(last_thread) - 1) == 0;
            at += (size_t)ki->ki_structsize;
        }
    }
    free(data);
    return found;
}

void nm_hen_end_older_menus(const char *process_name) {
    for (int round = 0; round < 4; ++round) {
        const pid_t pid = onion_find_pid(process_name);
        if (pid <= 1 || pid == getpid()) return;
        /* Politely first: it resumes a frozen game and takes its window off the screen. */
        nc_platform_log("ending an older menu, pid %d\n", (int)pid);
        (void)kill(pid, SIGTERM);
        for (int wait = 0; wait < 40 && onion_proc_is_alive(pid); ++wait) usleep(100 * 1000);
        if (onion_proc_is_alive(pid)) { (void)kill(pid, SIGKILL); usleep(300 * 1000); }
    }
}

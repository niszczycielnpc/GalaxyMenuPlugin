#include "nm_proc.h"

#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "plugin_config.h"

/* The console's own critical programs, matched as substrings of the process
 * name. Killing any of these would take down the system UI or the menu itself. */
static int proc_protected(const char *name) {
    static const char *const deny[] = {
        "SceShellUI", "SceShellCore", "SceSysCore", "SceRemote", "kernel", "swapper",
        PLUGIN_ID, "onionHEN", "OnionHEN", "onionhen", "etaHEN", "etahen", "nexHEN", "nexhen",
        "kstuff", "elfldr", "galaxymenu",
    };
    for (size_t i = 0; i < sizeof(deny) / sizeof(deny[0]); ++i)
        if (strstr(name, deny[i])) return 1;
    return 0;
}

/* Worth showing: homebrew payloads (.elf) and anything that is not a Sony system
 * process (so games and other apps), but never kernel-class pids. */
static int proc_interesting(const char *name) {
    if (strstr(name, ".elf")) return 1;
    return strncmp(name, "Sce", 3) != 0;
}

#ifdef NM_HOST

/* The host test has no real process table: a small fixed list exercises the UI. */
int nm_proc_list(nm_proc_entry *out, int max) {
    static const struct { int pid; const char *name; } fake[] = {
        {1200, "ps5debug.elf"}, {1355, "my_payload.elf"}, {1480, "eboot.bin"}, {80, "SceShellUI"},
    };
    int n = 0;
    for (size_t i = 0; i < sizeof(fake) / sizeof(fake[0]) && n < max; ++i) {
        if (!proc_interesting(fake[i].name)) continue;
        out[n].pid = fake[i].pid;
        snprintf(out[n].name, sizeof(out[n].name), "%s", fake[i].name);
        out[n].protected_ = proc_protected(fake[i].name);
        ++n;
    }
    return n;
}

int nm_proc_kill(int pid) { return pid > 1 ? 0 : -1; }

#else

#include <stddef.h>
#include <stdlib.h>
#include <sys/sysctl.h>
#include <sys/user.h>

#include <onion/ucred.h>

extern int sceKernelTerminateProcess(int pid, int *ret);

int nm_proc_list(nm_proc_entry *out, int max) {
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0};
    size_t size = 0;
    if (sysctl(mib, 4, NULL, &size, NULL, 0) != 0 || size == 0) return 0;
    size += size / 4;
    char *data = malloc(size);
    if (!data) return 0;
    int n = 0;
    const int self = (int)getpid();
    if (sysctl(mib, 4, data, &size, NULL, 0) == 0) {
        for (size_t at = 0; at + sizeof(int) <= size && n < max;) {
            const struct kinfo_proc *ki = (const struct kinfo_proc *)(data + at);
            if (ki->ki_structsize < (int)(offsetof(struct kinfo_proc, ki_comm) + sizeof(ki->ki_comm)) ||
                at + (size_t)ki->ki_structsize > size)
                break;
            at += (size_t)ki->ki_structsize;
            const int pid = (int)ki->ki_pid;
            if (pid <= 1 || pid == self) continue;
            if (!proc_interesting(ki->ki_comm)) continue;
            out[n].pid = pid;
            snprintf(out[n].name, sizeof(out[n].name), "%.*s", NM_PROC_NAME - 1, ki->ki_comm);
            out[n].protected_ = proc_protected(ki->ki_comm);
            ++n;
        }
    }
    free(data);
    return n;
}

int nm_proc_kill(int pid) {
    if (pid <= 1 || pid == (int)getpid()) return -1;
    /* DECID authid: the value the kernel accepts for sceKernelTerminateProcess. */
    const uintptr_t decid = 0x4800000000000022ULL;
    const uintptr_t prev = set_proc_authid(getpid(), decid);
    int ret = 0, ok = 0;
    if (sceKernelTerminateProcess(pid, &ret) == 0) ok = 1;
    else if (kill(pid, SIGKILL) == 0) ok = 1;
    if (prev) set_proc_authid(getpid(), prev);
    return ok ? 0 : -1;
}

#endif

#include "nm_inject.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/types.h>

#include <onion/proc_query.h>
#include <onion/ready.h>

#include "nc_app.h"
#include "nm_hen.h"
#include "nm_proto.h"
#include "plugin_config.h"

#define CRASH_WINDOW_SECONDS 90

/* OnionHEN's remote ELF loader (libNineS): ptrace-attaches, maps the ELF and
 * starts its main on a new thread inside the target. */
bool inject_toolbox(int pid, uint8_t *elf);

extern uint8_t nm_renderer_elf_start[];
extern uint8_t nm_renderer_elf_end[];

__asm__(
    ".section .rodata\n"
    ".global nm_renderer_elf_start\n"
    ".align 16\n"
    "nm_renderer_elf_start:\n"
    ".incbin \"" NM_RENDERER_ELF "\"\n"
    ".global nm_renderer_elf_end\n"
    "nm_renderer_elf_end:\n"
    ".text\n");

#define LOAD_ATTEMPTS 5
#define RETRY_SECONDS 10
/* The renderer keeps retrying its own setup for two minutes (console start). */
#define READY_TIMEOUT_SECONDS 150
/* etaHEN ends the system UI when loading its Toolbox fails or takes over 15 s, so stay out of
 * its way. If its Toolbox does not show up in this time it is switched off; then it is safe to
 * load, and the renderer waits inside until somebody switches it on. */
#define ETAHEN_GRACE_SECONDS 60

static pid_t g_done_pid;      /* ShellUI instance we are finished with */
static pid_t g_target_pid;    /* ShellUI instance we are working on */
static pid_t g_waiting_pid;   /* instance already reported as waiting */
static int g_attempts;        /* loads tried into g_target_pid */
static time_t g_next_attempt; /* earliest time for the next load */
static time_t g_ready_since;  /* loaded; waiting for the renderer's marker */
static time_t g_seen_at;      /* when g_target_pid was first seen */
static bool g_told_no_toolbox;
static time_t g_loaded_at;    /* last successful load, for the crash guard */

nm_inject_result nm_inject_poll(int hen, char *detail, size_t detail_size) {
    const pid_t shellui = onion_find_pid("SceShellUI");
    if (shellui <= 0 || shellui == g_done_pid) return NM_INJECT_NOTHING;
    const time_t now = time(NULL);

    /* Up and hooked: either ours just now, or left by an earlier plugin run. */
    if (onion_ready_matches_pid(NM_READY_NAME, shellui)) {
        const bool ours = g_ready_since != 0 && g_target_pid == shellui;
        g_done_pid = shellui;
        g_ready_since = 0;
        if (!ours) return NM_INJECT_NOTHING;
        snprintf(detail, detail_size, "renderer is up and hooked");
        return NM_INJECT_LOADED;
    }

    if (shellui != g_target_pid) {
        /* New ShellUI process. If the previous one died soon after we loaded
         * into it, assume we caused that and stop. */
        if (g_loaded_at != 0 && now - g_loaded_at < CRASH_WINDOW_SECONDS) {
            g_done_pid = shellui;
            g_loaded_at = 0;
            snprintf(detail, detail_size, "ShellUI restarted within %d s of loading; giving up",
                     CRASH_WINDOW_SECONDS);
            return NM_INJECT_GUARD_TRIPPED;
        }
        g_target_pid = shellui;
        g_attempts = 0;
        g_next_attempt = 0;
        g_ready_since = 0;
        g_seen_at = now;
        g_told_no_toolbox = false;
        if (nm_hen_chains_like_etahen(hen) && onion_ready_matches_pid(NM_WAIT_NAME, shellui)) {
            g_ready_since = now; /* loaded by an earlier start of the plugin and still waiting */
            snprintf(detail, detail_size, "already in ShellUI pid %d, waiting for etaHEN", (int)shellui);
            return NM_INJECT_LOADED;
        }
    }

    if (g_ready_since != 0) {
        const bool nodir = onion_ready_matches_pid(NM_READY_NAME "_nodir", shellui);
        if (!nodir && now - g_ready_since < READY_TIMEOUT_SECONDS) return NM_INJECT_NOTHING;
        if (!nodir && hen == NM_HEN_ETAHEN) { /* only etaHEN's Toolbox can be switched on late; nexHEN is up already */
            if (g_told_no_toolbox) return NM_INJECT_NOTHING;
            g_told_no_toolbox = true;
            snprintf(detail, detail_size, "still waiting for the etaHEN Toolbox; check renderer.log");
            return NM_INJECT_NO_TOOLBOX;
        }
        g_done_pid = shellui;
        g_ready_since = 0;
        snprintf(detail, detail_size, "%s",
                 nodir ? "renderer cannot see the menu folder from inside ShellUI"
                       : "renderer did not come up; check renderer.log");
        return NM_INJECT_FAILED;
    }

    /* The renderer chains onto the HEN's frame hook, so that must exist first. */
    const bool toolbox = hen == NM_HEN_NONE || hen == NM_HEN_NEXHEN
                             ? 1 /* no HEN: we hook it ourselves. nexHEN: its ShellUI is already up when it launches us. */
                       : hen == NM_HEN_ETAHEN
                             ? now - g_seen_at >= ETAHEN_GRACE_SECONDS || nm_hen_etahen_age(shellui) >= ETAHEN_GRACE_SECONDS || nm_hen_etahen_toolbox_up(shellui)
                             : onion_ready_matches_pid(ONION_READY_TOOLBOX, shellui);
    if (!toolbox) {
        if (g_waiting_pid == shellui) return NM_INJECT_NOTHING;
        g_waiting_pid = shellui;
        snprintf(detail, detail_size, "waiting for the %s Toolbox in ShellUI pid %d",
                 nm_hen_name(hen), (int)shellui);
        return NM_INJECT_WAITING;
    }
    if (now < g_next_attempt) return NM_INJECT_NOTHING;

    const size_t size = (size_t)(nm_renderer_elf_end - nm_renderer_elf_start);
    uint8_t *copy = malloc(size);
    if (!copy) {
        g_done_pid = shellui;
        snprintf(detail, detail_size, "out of memory (%zu bytes)", size);
        return NM_INJECT_FAILED;
    }
    memcpy(copy, nm_renderer_elf_start, size);
    ++g_attempts;
    nc_platform_log("renderer: loading into ShellUI pid %d...\n", (int)shellui); /* should this never return, the log says so */
    const bool ok = inject_toolbox((int)shellui, copy);
    free(copy);

    if (!ok) {
        /* ShellUI can be busy (another debugger attached) right after start. */
        if (g_attempts >= LOAD_ATTEMPTS) {
            g_done_pid = shellui;
            snprintf(detail, detail_size, "load into ShellUI pid %d failed %d times; giving up",
                     (int)shellui, g_attempts);
            return NM_INJECT_FAILED;
        }
        g_next_attempt = now + RETRY_SECONDS;
        snprintf(detail, detail_size, "load into ShellUI pid %d failed (try %d of %d); retrying",
                 (int)shellui, g_attempts, LOAD_ATTEMPTS);
        return NM_INJECT_WAITING;
    }
    g_loaded_at = now;
    g_ready_since = now;
    snprintf(detail, detail_size, "loaded into ShellUI pid %d (try %d, %zu bytes); see %s",
             (int)shellui, g_attempts, size, NM_RENDERER_LOG_PATH);
    return NM_INJECT_LOADED;
}

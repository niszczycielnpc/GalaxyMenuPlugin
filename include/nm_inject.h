#pragma once

#include <stddef.h>

typedef enum nm_inject_result {
    NM_INJECT_NOTHING = 0,   /* nothing to report */
    NM_INJECT_WAITING,       /* not loaded yet: Toolbox not ready, or a load will be retried */
    NM_INJECT_LOADED,        /* progress: loaded, then again when the renderer reports ready */
    NM_INJECT_FAILED,        /* gave up on this ShellUI instance */
    NM_INJECT_GUARD_TRIPPED, /* ShellUI restarted right after a load */
    NM_INJECT_NO_TOOLBOX     /* etaHEN only: loaded, but its Toolbox is still not there; keeps waiting */
} nm_inject_result;

/* Call every couple of seconds while the in-game menu is enabled. Loads the renderer
 * into SceShellUI once per ShellUI instance, after the Toolbox of the HEN (NM_HEN_*) is up. */
nm_inject_result nm_inject_poll(int hen, char *detail, size_t detail_size);

/* The running processes the menu can show and close.
 *
 * The list is the homebrew payloads (.elf) and non-system apps, with the
 * console's own critical programs marked protected so they are never killed.
 */
#pragma once

#define NM_PROC_MAX 48
#define NM_PROC_NAME 28

typedef struct nm_proc_entry {
    int pid;
    char name[NM_PROC_NAME];
    int protected_; /* 1 = a system process the menu refuses to kill */
} nm_proc_entry;

/* Fills out[0..max-1] with the processes worth showing, newest listing first.
 * Returns the count. */
int nm_proc_list(nm_proc_entry *out, int max);

/* Kills a process: DECID authid + sceKernelTerminateProcess, SIGKILL fallback.
 * Returns 0 on success, -1 on failure or a refused (protected) pid. */
int nm_proc_kill(int pid);

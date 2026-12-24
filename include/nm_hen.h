/* Which homebrew enabler the menu runs under, and what differs between them.
 *
 * Both put the same kind of detour on Application.Update and GamePad.GetData in the system UI,
 * so the renderer chains onto either,
 * and installs its own when no HEN is there (NM_HEN_NONE). The rest is different: etaHEN has no plugin service to
 * sign in to and no settings pages for plugins, and it ends the system UI when something gets
 * in the way while it loads its Toolbox - so the menu has to wait until that is done. */
#pragma once

enum {
    NM_HEN_ONION = 0,
    NM_HEN_ETAHEN = 1,
    NM_HEN_NONE = 2,   /* no HEN: the plugin installs its own hooks */
    NM_HEN_NEXHEN = 3 /* nexHEN: built on etaHEN, so it hooks and gates the same way */
};

static inline const char *nm_hen_name(int hen) {
    return hen == NM_HEN_ETAHEN ? "etaHEN" : hen == NM_HEN_NEXHEN ? "nexHEN"
         : hen == NM_HEN_NONE   ? "no HEN"
                                : "OnionHEN";
}

/* etaHEN and nexHEN place the same detour and need the same Toolbox wait, so they share one path. */
static inline int nm_hen_chains_like_etahen(int hen) { return hen == NM_HEN_ETAHEN || hen == NM_HEN_NEXHEN; }

/* 1 while something with OnionHEN's name is running (its plugin service may still be starting). */
int nm_hen_onion_running(void);
/* Seconds since both etaHEN and this system UI process started, -1 when unknown. */
long nm_hen_etahen_age(int shellui_pid);
/* Writes the names of all running processes to the log, for bug reports. */
void nm_hen_log_processes(void);
/* 1 while etaHEN's own programs are running. */
int nm_hen_etahen_running(void);
/* 1 while nexHEN is running (its daemon or its /system_tmp/nexHEN marker). */
int nm_hen_nexhen_running(void);
/* 1 when etaHEN has finished with this system UI process: all its hooks are in place. */
int nm_hen_etahen_toolbox_up(int shellui_pid);
/* Ends menus left from an earlier start; etaHEN and plain ELF loaders do not do that. */
void nm_hen_end_older_menus(const char *process_name);

/* Console functions behind the Main and System tabs: power, game control, system info. */
#pragma once

#include <stddef.h>
#include <stdint.h>

typedef enum nm_power {
    NM_POWER_REST = 0,   /* rest mode */
    NM_POWER_RESTART,    /* normal restart */
    NM_POWER_SAFE_MODE,  /* restart into Safe Mode (experimental) */
    NM_POWER_SHUTDOWN,   /* turn the console off (experimental) */
    NM_POWER_COUNT
} nm_power;

typedef struct nm_sysinfo {
    char firmware[24];    /* "" when unknown */
    int cpu_temp;         /* degrees C, -1 unknown */
    int soc_temp;         /* degrees C, -1 unknown */
    char ip[24];          /* "" when not connected */
    char mac[24];         /* "aa:bb:cc:dd:ee:ff", "" when unknown */
    int data_free_mb;     /* free space on /data, -1 unknown */
    char title_id[16];    /* running game, "" on the home screen */
    int game_pid;         /* 0 when no game runs */
} nm_sysinfo;

/* Fills *info; every field degrades to "unknown" instead of failing. */
void nm_sys_read(nm_sysinfo *info);
/* "aa:bb:cc:dd:ee:ff" -> "aa:bb:cc:**:**:**" (the vendor prefix stays, the device part goes). */
void nm_mask_mac(const char *mac, char *out, size_t out_size);

/* pid of the running game (0 on the home screen). */
int nm_sys_game_pid(void);
/* Asks the system to close the running game. Returns 0 on success, else fills err. */
int nm_sys_quit_game(char *err, size_t err_size);
/* Returns 0 when the request was handed to the system, else fills err. */
int nm_sys_power(int action, char *err, size_t err_size);
const char *nm_power_name(int action);

#ifdef NM_HOST
extern int nm_host_game_pid;     /* tests set this */
extern int nm_host_last_power;   /* last nm_sys_power() action, -1 none */
extern int nm_host_quit_calls;
#endif

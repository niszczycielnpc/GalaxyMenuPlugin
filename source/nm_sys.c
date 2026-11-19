#include "nm_sys.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

const char *nm_power_name(int action) {
    switch (action) {
    case NM_POWER_REST: return "Rest mode";
    case NM_POWER_RESTART: return "Restart console";
    case NM_POWER_SAFE_MODE: return "Restart into Safe Mode";
    case NM_POWER_SHUTDOWN: return "Shut down console";
    default: return "?";
    }
}

void nm_mask_mac(const char *mac, char *out, size_t out_size) {
    if (!out_size) return;
    out[0] = '\0';
    if (!mac || strlen(mac) != 17) {
        snprintf(out, out_size, "%s", mac && mac[0] ? "**:**:**:**:**:**" : "");
        return;
    }
    snprintf(out, out_size, "%.8s:**:**:**", mac);
}

#ifdef NM_HOST
/* ---- host build: the tests drive these ---- */
int nm_host_game_pid;
int nm_host_last_power = -1;
int nm_host_quit_calls;

int nm_sys_game_pid(void) { return nm_host_game_pid; }
int nm_sys_quit_game(char *err, size_t err_size) {
    (void)err; (void)err_size;
    ++nm_host_quit_calls;
    return 0;
}
int nm_sys_power(int action, char *err, size_t err_size) {
    (void)err; (void)err_size;
    nm_host_last_power = action;
    return 0;
}
void nm_sys_read(nm_sysinfo *info) {
    memset(info, 0, sizeof(*info));
    info->cpu_temp = info->soc_temp = info->data_free_mb = -1;
    snprintf(info->firmware, sizeof(info->firmware), "9.60");
    snprintf(info->mac, sizeof(info->mac), "a1:b2:c3:d4:e5:f6");
    snprintf(info->ip, sizeof(info->ip), "192.168.1.50");
    info->game_pid = nm_host_game_pid;
    if (info->game_pid) snprintf(info->title_id, sizeof(info->title_id), "CUSA00000");
}
#else
#include <net/if.h>
#include <net/if_dl.h>
#include <net/route.h>
#include <sys/mount.h>
#include <sys/sysctl.h>

#include <onion/proc_query.h>

extern int sceSystemServiceGetAppIdOfRunningBigApp(void);
extern int sceKernelGetProcessName(int pid, char *name);
extern int sceKernelGetAppInfo(int pid, void *info);
extern uint32_t sceLncUtilKillApp(uint32_t app_id);

/* Linked directly (the SDK stubs list them); a runtime symbol search found none of them. */
int sceKernelReboot(void);
int sceKernelSetSafemode(int mode);
int sceKernelGetCpuTemperature(int *temp);
int sceKernelGetSocSensorTemperature(int sensor, int *temp);
typedef struct { uint64_t pad0; char version_str[0x1C]; uint32_t version; uint64_t pad1; } nm_sw_version;
int sceKernelGetProsperoSystemSwVersion(nm_sw_version *version);
int sceSystemStateMgrEnterStandby(void);
int sceSystemStateMgrTurnOff(void);
int sceSystemStateMgrReboot(void);
int sceNetGetMacAddress(unsigned char *addr, int flags);
int sceSystemServiceGetAppTitleId(int app_id, char *title_id);

int nm_sys_game_pid(void) {
    static int hooked;
    if (!hooked) {
        onion_proc_set_sce_hooks((onion_get_process_name_fn)sceKernelGetProcessName,
                                 (onion_get_app_info_fn)sceKernelGetAppInfo,
                                 (onion_get_bigapp_id_fn)sceSystemServiceGetAppIdOfRunningBigApp);
        hooked = 1;
    }
    onion_bigapp_process_t app;
    if (onion_resolve_running_bigapp(&app) != 0 || app.pid <= 1) return 0;
    return (int)app.pid;
}

int nm_sys_quit_game(char *err, size_t err_size) {
    const int app_id = sceSystemServiceGetAppIdOfRunningBigApp();
    if (app_id <= 0) {
        snprintf(err, err_size, "No game is running");
        return -1;
    }
    (void)sceLncUtilKillApp((uint32_t)app_id);
    return 0;
}

int nm_sys_power(int action, char *err, size_t err_size) {
    switch (action) {
    case NM_POWER_REST:
        (void)sceSystemStateMgrEnterStandby();
        return 0;
    case NM_POWER_RESTART:
        if (sceSystemStateMgrReboot() != 0) (void)sceKernelReboot(); /* second call only when the first refused */
        return 0;
    case NM_POWER_SAFE_MODE:
        if (sceKernelSetSafemode(1) != 0) {
            snprintf(err, err_size, "Safe Mode request was refused");
            return -1;
        }
        if (sceSystemStateMgrReboot() != 0) (void)sceKernelReboot();
        return 0;
    case NM_POWER_SHUTDOWN:
        if (sceSystemStateMgrTurnOff() != 0) {
            snprintf(err, err_size, "Shut down was refused; use Rest mode");
            return -1;
        }
        return 0;
    default:
        snprintf(err, err_size, "Unknown action");
        return -1;
    }
}

static int read_mac(char *out, size_t out_size) {
    unsigned char addr[8];
    memset(addr, 0, sizeof(addr));
    if (sceNetGetMacAddress(addr, 0) == 0 && (addr[0] | addr[1] | addr[2] | addr[3] | addr[4] | addr[5])) {
        snprintf(out, out_size, "%02x:%02x:%02x:%02x:%02x:%02x", addr[0], addr[1], addr[2], addr[3], addr[4], addr[5]);
        return 0;
    }
    int mib[6] = {CTL_NET, PF_ROUTE, 0, 0, NET_RT_IFLIST, 0};
    size_t len = 0;
    if (sysctl(mib, 6, NULL, &len, NULL, 0) != 0 || len == 0) return -1;
    char *buf = malloc(len);
    if (!buf) return -1;
    int rc = -1;
    if (sysctl(mib, 6, buf, &len, NULL, 0) == 0) {
        for (char *p = buf; p < buf + len;) {
            struct if_msghdr *ifm = (struct if_msghdr *)p;
            if (ifm->ifm_msglen == 0) break;
            if (ifm->ifm_type == RTM_IFINFO) {
                struct sockaddr_dl *sdl = (struct sockaddr_dl *)(ifm + 1);
                const unsigned char *a = (const unsigned char *)LLADDR(sdl);
                int any = 0;
                for (int i = 0; i < 6; ++i) any |= a[i];
                if (sdl->sdl_alen == 6 && any && !(ifm->ifm_flags & IFF_LOOPBACK)) {
                    snprintf(out, out_size, "%02x:%02x:%02x:%02x:%02x:%02x", a[0], a[1], a[2], a[3], a[4], a[5]);
                    rc = 0;
                    break;
                }
            }
            p += ifm->ifm_msglen;
        }
    }
    free(buf);
    return rc;
}

static int read_ip(char *out, size_t out_size) {
    const int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return -1;
    struct sockaddr_in remote;
    memset(&remote, 0, sizeof(remote));
    remote.sin_family = AF_INET;
    remote.sin_port = htons(53);
    remote.sin_addr.s_addr = htonl(0x08080808u); /* nothing is sent: connect() on UDP only picks a route */
    int rc = -1;
    if (connect(fd, (struct sockaddr *)&remote, sizeof(remote)) == 0) {
        struct sockaddr_in local;
        socklen_t length = sizeof(local);
        if (getsockname(fd, (struct sockaddr *)&local, &length) == 0 && local.sin_addr.s_addr != 0) {
            const unsigned char *b = (const unsigned char *)&local.sin_addr.s_addr;
            snprintf(out, out_size, "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
            rc = 0;
        }
    }
    close(fd);
    return rc;
}

void nm_sys_read(nm_sysinfo *info) {
    memset(info, 0, sizeof(*info));
    info->cpu_temp = info->soc_temp = info->data_free_mb = -1;

    nm_sw_version sw;
    memset(&sw, 0, sizeof(sw));
    if (sceKernelGetProsperoSystemSwVersion(&sw) == 0) {
        if (sw.version_str[0] >= '0' && sw.version_str[0] <= '9') {
            snprintf(info->firmware, sizeof(info->firmware), "%.20s", sw.version_str);
        } else if (sw.version >> 24) { /* 0xAABBCCCC: 9.60 is 0x09600000 */
            snprintf(info->firmware, sizeof(info->firmware), "%x.%02x", sw.version >> 24, (sw.version >> 16) & 0xff);
        }
    }
    int t = 0;
    if (sceKernelGetCpuTemperature(&t) == 0 && t > 0 && t < 150) info->cpu_temp = t;
    t = 0;
    if (sceKernelGetSocSensorTemperature(0, &t) == 0 && t > 0 && t < 150) info->soc_temp = t;

    (void)read_ip(info->ip, sizeof(info->ip));
    (void)read_mac(info->mac, sizeof(info->mac));

    struct statfs fs;
    if (statfs("/data", &fs) == 0) info->data_free_mb = (int)(((uint64_t)fs.f_bavail * fs.f_bsize) >> 20);

    info->game_pid = nm_sys_game_pid();
    if (info->game_pid) {
        const int app_id = sceSystemServiceGetAppIdOfRunningBigApp();
        char buf[32];
        memset(buf, 0, sizeof(buf));
        if (app_id > 0 && sceSystemServiceGetAppTitleId(app_id, buf) == 0) snprintf(info->title_id, sizeof(info->title_id), "%.12s", buf);
    }
}
#endif

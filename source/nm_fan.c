#include "nm_fan.h"

#include <fcntl.h>
#include <sys/ioctl.h>
#include <unistd.h>

/* The PS5 fan-control ioctl, from OnionHEN's daemon_fan: a 10-byte buffer with
 * the threshold in byte 5. On a desktop host /dev/icc_fan does not exist, so the
 * open fails and this is a safe no-op. */
#define NM_FAN_IOCTL 0xC01C8F07u

int nm_fan_write(int threshold_c) {
    if (threshold_c < 0) threshold_c = 0;
    if (threshold_c > 100) threshold_c = 100;
    const int fd = open("/dev/icc_fan", O_RDONLY, 0);
    if (fd < 0) return -1;
    char data[10] = {0};
    data[5] = (char)threshold_c;
    const int rc = ioctl(fd, NM_FAN_IOCTL, data);
    close(fd);
    return rc < 0 ? -1 : 0;
}

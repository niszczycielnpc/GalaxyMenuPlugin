/* Fan control: sets the console's fan threshold through /dev/icc_fan.
 *
 * The temperature (Celsius) is the point at which the fan ramps up. A lower
 * threshold makes the fan spin up sooner - cooler and louder; a higher one
 * keeps it slow - quieter and hotter. 0 means "automatic": leave the system's
 * own curve alone. The system reasserts its own value every few seconds, so a
 * manual threshold has to be written again on a timer (the main loop does this).
 */
#pragma once

#define NM_FAN_AUTO 0       /* let the system manage the fan */
#define NM_FAN_MIN 40       /* coldest/loudest we offer */
#define NM_FAN_MAX 90       /* hottest/quietest we offer */
#define NM_FAN_SYSTEM_AUTO 77 /* the value the system uses on its own */

/* Writes one fan threshold (Celsius, clamped 0..100) to /dev/icc_fan.
 * Returns 0 on success, -1 if the device cannot be opened or the ioctl fails. */
int nm_fan_write(int threshold_c);

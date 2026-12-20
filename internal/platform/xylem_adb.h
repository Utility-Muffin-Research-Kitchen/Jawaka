/* ADB over the USB cable on xylem, through the OS's script.
 *
 * The OS owns /usr/sbin/xylem-usb, which switches ADB beside the cable
 * network and answers:
 *
 *   xylem-usb adb status   "on" or "off" (the choice), exit 0
 *   xylem-usb adb on|off   switch now and at every start; exit 0, or exit 1
 *                          with a reason on stderr
 *
 * Without the script the image has no ADB switch. $LEAF_XYLEM_USB names
 * another script (tests). */
#ifndef JW_PLATFORM_XYLEM_ADB_H
#define JW_PLATFORM_XYLEM_ADB_H

#include <stdbool.h>

/* The OS has the script. Without it the image has no ADB switch, and Settings
 * shows no row. */
bool jw_xylem_adb_available(void);
/* `xylem-usb adb status`: 1 on, 0 off, -1 no script, a failure, a timeout (2 s)
 * or another answer. */
int jw_xylem_adb_status(void);
/* `xylem-usb adb on|off`. 0 when the script exits 0; -1 otherwise, with its
 * stderr in the log. Blocks: about a second, 15 s at most. */
int jw_xylem_adb_set(bool on);

#endif /* JW_PLATFORM_XYLEM_ADB_H */

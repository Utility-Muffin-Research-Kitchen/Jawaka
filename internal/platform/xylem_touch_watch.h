/* A touch counts as someone using the device (OS=xylem, -DJW_OS_XYLEM).
 *
 * jawakad's idle clock runs on the pad's buttons (input_proxy.h). A player who
 * only touches the screen, in a game played with a stylus, is idle to it: the
 * screen would blank and the unit sleep under their finger. This watches the
 * board's touchscreen (xylem_board.h, touch_name) as the external pads are
 * watched: read-only and never grabbed, so the compositor and the game get
 * every event, and nothing here acts on one. The caller counts a touch as
 * activity, or doesn't.
 *
 * A finger that rests without moving sends nothing after it lands, so the
 * watch keeps the contact itself: there is a touch from the press to the
 * release, however still.
 *
 * $JAWAKA_XYLEM_TOUCH_NAME names another device, and $JAWAKA_XYLEM_TOUCH_NODE
 * a file to read events from in place of a device found by name (tests: a
 * FIFO stands in for the touchscreen). */
#ifndef JW_PLATFORM_XYLEM_TOUCH_WATCH_H
#define JW_PLATFORM_XYLEM_TOUCH_WATCH_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    int      fd;             /* -1 while the device isn't open */
    bool     touching;       /* a contact is down */
    uint64_t next_scan_ms;   /* when to look for the device again */
} jw_xylem_touch_watch;

/* Nothing is opened until the first tick. */
void jw_xylem_touch_watch_init(jw_xylem_touch_watch *watch);

/* The device's descriptor for the daemon's poll set, so a touch wakes its
   loop; -1 when the board has no touchscreen or it isn't there. */
int  jw_xylem_touch_watch_fd(const jw_xylem_touch_watch *watch);

/* Read what has arrived. True when the screen was touched since the last
   tick, or is being touched now. On a board without a touchscreen this does
   nothing; a device that is missing or has gone is looked for again every
   few seconds. */
bool jw_xylem_touch_watch_tick(jw_xylem_touch_watch *watch, uint64_t now_ms);

void jw_xylem_touch_watch_shutdown(jw_xylem_touch_watch *watch);

#endif /* JW_PLATFORM_XYLEM_TOUCH_WATCH_H */

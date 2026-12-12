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
 * It also tells a tap from the rest: one finger, down and up within 0.4 s
 * where it landed. Where on the panel, as a share of its width and height,
 * is the caller's to use (the launcher: a tap on the second screen's art,
 * cmd/jawakad/second_screen.h). And a swipe: one finger that has left where
 * it landed, along the panel's width or its height, whichever it set out
 * along. The game's touches are still the game's: nothing is taken from the
 * device.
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
    /* The panel's axes as the device declares them, and the last position. */
    int      min_x, max_x, min_y, max_y;
    int      x, y;
    bool     have_x, have_y;
    /* The contact that is down: where and when it landed, and what has
       ruled it out as a tap (moved, many) or as anything (dead: its start
       was never seen). */
    bool     contact_placed, contact_moved, contact_many, contact_dead;
    int      start_x, start_y;
    long long down_ms;
    /* The swipe it has become: 'x' or 'y' once it has set out, and where
       along that axis it was last counted from. */
    char     swipe_axis;
    int      swipe_from;
    /* Kept until asked for. */
    bool     began;
    bool     tapped;
    int      tap_x, tap_y;   /* in thousandths of the panel, from its left and top */
    char     swiped_axis;    /* 'x' or 'y': the axis `swiped` is along */
    long     swiped;         /* how far, in thousandths of the device's own units */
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

/* True once for each contact that has begun since the last call: the moment
   to note what the screen showed when the finger landed. */
bool jw_xylem_touch_watch_began(jw_xylem_touch_watch *watch);

/* A tap seen since the last call, and where: in thousandths of the panel's
   width from its left edge and of its height from its top. The newest one
   when there were several. */
bool jw_xylem_touch_watch_take_tap(jw_xylem_touch_watch *watch, int *x_permille,
                                   int *y_permille);

/* How far a swipe has gone since the last call: in thousandths of the
   panel's width, to the right, or of its height, downward. A swipe keeps to
   the axis it set out along, so one of the two is always 0. False when none
   has moved a thousandth. What a finger did before it was lifted still
   counts. */
bool jw_xylem_touch_watch_take_swipe(jw_xylem_touch_watch *watch, int *right_permille,
                                     int *down_permille);

void jw_xylem_touch_watch_shutdown(jw_xylem_touch_watch *watch);

#endif /* JW_PLATFORM_XYLEM_TOUCH_WATCH_H */

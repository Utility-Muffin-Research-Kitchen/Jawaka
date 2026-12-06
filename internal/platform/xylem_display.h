/* The panel's refresh rate on xylem (OS=xylem, -DJW_OS_XYLEM).
 *
 * The OS owns the compositor, so the rate is Weston's output mode and the OS
 * sets it. Its one script, /usr/sbin/xylem-display, keeps the board's rates
 * and the rate chosen, and restarts Weston at a new one:
 *
 *   xylem-display rates      the rates offered, low to high, on one line
 *                            ("60 100 120"); nothing on a board with one
 *   xylem-display rate HZ    choose HZ (kept by the OS) and restart Weston at
 *                            it; Weston's clients lose their compositor
 *
 * and writes the rate the running Weston was started at, one line, to
 * /run/xylem/display-rate. No script means an image without the choice.
 * Contract: umrk-workspace/plans/xylem/refresh-rate.md.
 *
 * $LEAF_XYLEM_DISPLAY names another script and $LEAF_XYLEM_DISPLAY_RATE
 * another rate file (tests, the lab). */
#ifndef JW_PLATFORM_XYLEM_DISPLAY_H
#define JW_PLATFORM_XYLEM_DISPLAY_H

#include <stdbool.h>

/* The OS offers a choice of rates: two or more. Asks the script the first
 * time (at most 2 s) and keeps the answer for the process's life. */
bool jw_xylem_display_offered(void);

/* `hz` is one of the rates offered. */
bool jw_xylem_display_offers(int hz);

/* The rate the running compositor was started at, in Hz; -1 when unknown.
 * One read of a small file: cheap enough for every status. */
int  jw_xylem_display_rate(void);

/* Choose `hz` and return at once: a detached child runs the script, which
 * restarts Weston, then kills jawaka-launcher, which has lost its compositor,
 * so jawakad starts a fresh one on the new one (the OSD starts again by
 * itself), as stock's set-refresh-rate does. 0 when started; -1 when `hz`
 * isn't offered or the child couldn't start. */
int  jw_xylem_display_set(int hz);

#endif /* JW_PLATFORM_XYLEM_DISPLAY_H */

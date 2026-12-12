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
 * A board with two panels to use (the RG DS Plus) can run the display on one
 * of them or on both, and the same script keeps that choice too:
 *
 *   xylem-display info       key=value lines; "screens=" is among them only
 *                            where there are two panels to use
 *   xylem-display screens N  choose 1 or 2 (kept by the OS); the display
 *                            takes it at its next start
 *   xylem-display restart    start the display again now, where Leaf's
 *                            start runs it; Weston's clients lose it
 *
 * and the number the running Weston was started with is one line in
 * /run/xylem/display-screens. Contract:
 * umrk-workspace/plans/xylem/two-screens/switch.md.
 *
 * $LEAF_XYLEM_DISPLAY names another script, $LEAF_XYLEM_DISPLAY_RATE another
 * rate file and $LEAF_XYLEM_DISPLAY_SCREENS another screens file (tests, the
 * lab). */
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

/* The OS has two panels to use here and offers the choice. Asks the script
 * the first time (at most 2 s) and keeps the answer for the process's life,
 * so ask only on a board with a second panel. */
bool jw_xylem_display_screens_offered(void);

/* How many panels the running compositor was started with: 2, or 1 for
 * anything else (one panel, no file, no compositor yet). One read of a small
 * file. */
int  jw_xylem_display_screens(void);

/* Choose 1 or 2 screens and start the display again with them. The choice is
 * made before this returns (at most 2 s); the restart is a detached child,
 * which then kills jawaka-launcher as jw_xylem_display_set does. 0 when the
 * choice was kept and the restart started; -1 when the OS offers no choice,
 * refused this one (what it said is logged) or the child couldn't start.
 * Nothing is restarted after a -1. */
int  jw_xylem_display_set_screens(int count);

#endif /* JW_PLATFORM_XYLEM_DISPLAY_H */

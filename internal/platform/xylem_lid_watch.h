/* A lid that closes puts the unit to sleep (OS=xylem, -DJW_OS_XYLEM).
 *
 * A board that folds shut has a switch that says so (xylem_board.h,
 * lid_name: SW_LID on the RG DS Plus's hall sensor). This watches it as the
 * touchscreen is watched: read-only and never grabbed, found by name and
 * looked for again when it is missing. What a closing and an opening mean is
 * the caller's: jawakad sleeps as for a tap of the power key, and counts an
 * opening as someone using the device. The kernel wakes the unit when the
 * lid opens, the switch being a wakeup source.
 *
 * Only a change counts. A lid that is already shut when the watching begins
 * closes nothing, and one shut and opened again before anyone asked has
 * done neither.
 *
 * $JAWAKA_XYLEM_LID_NAME names another device, and $JAWAKA_XYLEM_LID_NODE a
 * file to read events from in place of a device found by name (tests: a
 * FIFO stands in for the switch). */
#ifndef JW_PLATFORM_XYLEM_LID_WATCH_H
#define JW_PLATFORM_XYLEM_LID_WATCH_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    int      fd;             /* -1 while the device isn't open */
    uint64_t next_scan_ms;   /* when to look for the device again */
    bool     shut;           /* the lid as last heard */
    /* Kept until asked for. */
    bool     closed, opened;
} jw_xylem_lid_watch;

/* Nothing is opened until the first tick. */
void jw_xylem_lid_watch_init(jw_xylem_lid_watch *watch);

/* The device's descriptor for the daemon's poll set, so the lid wakes its
   loop; -1 when the board has no lid switch or it isn't there. */
int  jw_xylem_lid_watch_fd(const jw_xylem_lid_watch *watch);

/* Read what has arrived. On a board without a lid switch this does nothing;
   a device that is missing or has gone is looked for again every few
   seconds. */
void jw_xylem_lid_watch_tick(jw_xylem_lid_watch *watch, uint64_t now_ms);

/* True once when the lid has closed since the last call and is still shut;
   and the same for one that has opened and is still open. */
bool jw_xylem_lid_watch_take_closed(jw_xylem_lid_watch *watch);
bool jw_xylem_lid_watch_take_opened(jw_xylem_lid_watch *watch);
bool jw_xylem_lid_watch_opened(const jw_xylem_lid_watch *watch);

void jw_xylem_lid_watch_shutdown(jw_xylem_lid_watch *watch);

#endif /* JW_PLATFORM_XYLEM_LID_WATCH_H */

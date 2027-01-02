#ifndef JW_LAUNCHER_START_H
#define JW_LAUNCHER_START_H

/* When jawakad may start the launcher. A launcher started while no compositor
   runs (Weston crashed, or is on its way back) fails at once, and starting
   the next one right away made a loop of several forks a second for as long
   as Weston stayed away. So each start is asked for here first:
     - it waits for a compositor that accepts connections, looked for every
       JW_LAUNCHER_START_POLL_MS at first, so the launcher is back as soon as
       Weston is, and every JW_LAUNCHER_START_SLOW_POLL_MS once it has been
       away for JW_LAUNCHER_START_SLOW_AFTER_MS;
     - a launcher that failed soon after its start is followed by a pause, as
       the OSD is: from JW_OSD_RESPAWN_FIRST_DELAY_MS, doubling up to
       JW_OSD_RESPAWN_MAX_DELAY_MS. One that ended as it should, or had run
       for a while, is followed at once and clears the count.
   With a compositor there and no failure before it, a start waits for
   nothing. Header-only so the policy is tested on the host. */

#include <stdbool.h>

#include "cmd/jawakad/osd_respawn.h"

#define JW_LAUNCHER_START_POLL_MS          50LL
#define JW_LAUNCHER_START_SLOW_POLL_MS    500LL
#define JW_LAUNCHER_START_SLOW_AFTER_MS 10000LL

typedef struct {
    /* pace.pending: asked for and not started yet. Its count and its time
       outlive a game, so they say nothing about a launcher being wanted. */
    jw_osd_respawn pace;
    bool display_down;           /* the last look found no compositor */
    long long display_down_ms;   /* since when */
} jw_launcher_start;

static inline bool jw_launcher_start_waiting(const jw_launcher_start *s) {
    return s->pace.pending;
}

/* When to ask again for a launcher that waits, or -1 for none. */
static inline long long jw_launcher_start_deadline_ms(const jw_launcher_start *s) {
    return jw_osd_respawn_deadline_ms(&s->pace);
}

/* Something else is in front: whoever comes after it asks anew. */
static inline void jw_launcher_start_forget(jw_launcher_start *s) {
    s->pace.pending = false;
}

/* The launcher ended; clean is an exit with status 0. What follows may be a
   game it asked for, so this only sets the pace and asks for nothing. */
static inline void jw_launcher_start_after_exit(jw_launcher_start *s, bool clean,
                                                long long ran_ms, long long now_ms) {
    jw_osd_respawn_after_exit(&s->pace, true, clean ? JW_OSD_RESPAWN_STEADY_MS : ran_ms,
                              now_ms);
    s->pace.pending = false;
}

/* A launcher is wanted. True: start it now. False: it waits, and is to be
   asked for again at the deadline. */
static inline bool jw_launcher_start_ask(jw_launcher_start *s, long long now_ms,
                                         bool (*display_up)(void)) {
    if (now_ms < s->pace.not_before_ms) {
        s->pace.pending = true;
        return false;
    }
    if (display_up()) {
        jw_osd_respawn_clear(&s->pace);
        s->display_down = false;
        return true;
    }
    if (!s->display_down) {
        s->display_down = true;
        s->display_down_ms = now_ms;
    }
    s->pace.pending = true;
    s->pace.not_before_ms =
        now_ms + (now_ms - s->display_down_ms < JW_LAUNCHER_START_SLOW_AFTER_MS
                      ? JW_LAUNCHER_START_POLL_MS
                      : JW_LAUNCHER_START_SLOW_POLL_MS);
    return false;
}

#endif /* JW_LAUNCHER_START_H */

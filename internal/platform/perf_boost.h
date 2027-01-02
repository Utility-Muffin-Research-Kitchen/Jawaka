/* The launcher's input boost: the CPU's floor goes up when a button or a
 * direction goes down while the launcher is in front, stays up while anything
 * is held, and comes down JW_PLATFORM_PERF_INPUT_BOOST_MS after the last
 * release. A held d-pad is one press and, seconds later, one release: the
 * key repeat that scrolls the list happens inside the launcher, so a floor
 * that only followed events would drop mid-scroll. A release the proxy never
 * saw must not pin the floor, so while something is held the floor comes down
 * JW_PLATFORM_PERF_INPUT_BOOST_HELD_MAX_MS after the latest input anyway.
 *
 * The forwarding thread reports input (jw_perf_boost_note_input) and goes on,
 * as does the daemon's loop for a touch on a second screen:
 * that call takes no lock, and writes to a pipe only when the held state
 * changes or the floor is down. A thread of the boost's own does the sysfs
 * writes. A late restore costs a little power; a late raise would cost the
 * frame it is there for, so the raise waits on nothing but that thread
 * waking.
 *
 * jawakad arms the boost when it sets the clocks up for the launcher and
 * disarms it before it sets them up for anything else. Disarming restores the
 * floor before it returns, so a game, battery saver's userspace clock and
 * sleep's powersave never start on the boost's floor. */
#ifndef JW_PLATFORM_PERF_BOOST_H
#define JW_PLATFORM_PERF_BOOST_H

#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

/* ---- Timer: when to raise and when to restore. No I/O, no clock. -------- */

typedef enum {
    JW_PERF_BOOST_KEEP = 0,   /* nothing to write */
    JW_PERF_BOOST_RAISE,      /* write the boost's floor */
    JW_PERF_BOOST_RESTORE,    /* write the resting floor */
} jw_perf_boost_step;

typedef struct {
    uint32_t release_ms;   /* hold after the last release */
    uint32_t held_max_ms;  /* while held: hold after the latest input */
} jw_perf_boost_times;

typedef struct {
    bool     armed;           /* the launcher is in front */
    bool     raised;          /* the floor is up */
    bool     held;            /* a button or direction was down at the latest input */
    uint64_t start_until_ms;  /* the launcher's start keeps it up until then */
    uint64_t until_ms;        /* restore at or after this, while raised */
} jw_perf_boost_timer;

/* Input at `at_ms`, after which `held` says whether anything is still down.
   Raises when the floor is down; nothing while disarmed. */
jw_perf_boost_step jw_perf_boost_timer_input(jw_perf_boost_timer *t,
                                             const jw_perf_boost_times *times,
                                             uint64_t at_ms, bool held);
/* Restores once `now_ms` reaches the deadline. */
jw_perf_boost_step jw_perf_boost_timer_expire(jw_perf_boost_timer *t,
                                              uint64_t now_ms);
/* Arms; with start_hold_ms > 0 it also raises at once and stays up at least
   that long (the launcher's start), whatever input does meanwhile. */
jw_perf_boost_step jw_perf_boost_timer_arm(jw_perf_boost_timer *t,
                                           uint64_t now_ms, uint32_t start_hold_ms);
/* Disarms, restoring if the floor is up. */
jw_perf_boost_step jw_perf_boost_timer_disarm(jw_perf_boost_timer *t);
/* Milliseconds until the deadline (0 when due), or -1 when nothing is
   pending. */
int jw_perf_boost_timer_wait_ms(const jw_perf_boost_timer *t, uint64_t now_ms);

/* ---- The boost ---------------------------------------------------------- */

/* Writes the CPU's floor: up when `raised`, back to rest otherwise. Called on
   the boost's thread, and on the arming or disarming thread when that raises
   or restores. Returns false when the write failed. */
typedef bool (*jw_perf_boost_write_fn)(void *userdata, bool raised);

typedef struct {
    /* What the forwarding thread touches; atomics only. */
    atomic_bool          armed;
    atomic_bool          kicked;    /* the thread has been told of input */
    /* The latest input: monotonic ms << 1, with bit 0 set while held. One
       word, so the thread never pairs one input's time with another's
       held state. */
    _Atomic uint64_t     input;
    int                  kick_pipe[2];

    /* The rest is the boost thread's, under `lock`. */
    pthread_mutex_t      lock;
    pthread_t            thread;
    bool                 running;
    bool                 quit;
    jw_perf_boost_timer  timer;
    jw_perf_boost_times  times;
    uint64_t             seen_input;   /* `input` as last acted on */
    jw_perf_boost_write_fn write;
    void                *userdata;
    bool                 write_failed; /* logged once until a write works */
} jw_perf_boost;

/* Starts the thread, disarmed, after one restoring write (a previous run may
   have died with the floor up). Returns -1 when the thread cannot start;
   every other call is then a no-op. */
int  jw_perf_boost_start(jw_perf_boost *b, jw_perf_boost_times times,
                         jw_perf_boost_write_fn write_fn, void *userdata);
/* Disarms (restoring the floor) and joins the thread. Stop whatever calls
   jw_perf_boost_note_input first. */
void jw_perf_boost_stop(jw_perf_boost *b);
/* The launcher is in front. start_hold_ms > 0 raises now and holds at least
   that long, for the launcher's own start. */
void jw_perf_boost_arm(jw_perf_boost *b, uint32_t start_hold_ms);
/* Something else is about to be in front. Returns with the floor at rest. */
void jw_perf_boost_disarm(jw_perf_boost *b);
/* Input reached the launcher; `held` is whether any button or direction is
   still down after it. Any thread; takes no lock and never blocks. */
void jw_perf_boost_note_input(jw_perf_boost *b, bool held);

#endif /* JW_PLATFORM_PERF_BOOST_H */

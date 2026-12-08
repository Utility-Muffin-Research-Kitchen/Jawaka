#include "internal/platform/perf_boost.h"

#include "internal/core/log.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* ---- Timer -------------------------------------------------------------- */

static void jw__timer_deadline(jw_perf_boost_timer *t,
                               const jw_perf_boost_times *times,
                               uint64_t at_ms) {
    /* Not "only ever later": a release brings the deadline in from the held
       cap to the release hold. The launcher's start is the one floor under
       it. */
    uint64_t until = at_ms + (t->held ? times->held_max_ms : times->release_ms);
    if (t->start_until_ms > until) {
        until = t->start_until_ms;
    }
    t->until_ms = until;
}

jw_perf_boost_step jw_perf_boost_timer_input(jw_perf_boost_timer *t,
                                             const jw_perf_boost_times *times,
                                             uint64_t at_ms, bool held) {
    if (!t || !times || !t->armed) {
        return JW_PERF_BOOST_KEEP;
    }
    t->held = held;
    jw__timer_deadline(t, times, at_ms);
    if (t->raised) {
        return JW_PERF_BOOST_KEEP;
    }
    t->raised = true;
    return JW_PERF_BOOST_RAISE;
}

jw_perf_boost_step jw_perf_boost_timer_expire(jw_perf_boost_timer *t,
                                              uint64_t now_ms) {
    if (!t || !t->raised || now_ms < t->until_ms) {
        return JW_PERF_BOOST_KEEP;
    }
    t->raised = false;
    t->until_ms = 0;
    t->start_until_ms = 0;
    return JW_PERF_BOOST_RESTORE;
}

jw_perf_boost_step jw_perf_boost_timer_arm(jw_perf_boost_timer *t,
                                           uint64_t now_ms, uint32_t start_hold_ms) {
    if (!t) {
        return JW_PERF_BOOST_KEEP;
    }
    t->armed = true;
    if (start_hold_ms == 0) {
        return JW_PERF_BOOST_KEEP;
    }
    t->start_until_ms = now_ms + start_hold_ms;
    if (t->raised) {
        if (t->start_until_ms > t->until_ms) {
            t->until_ms = t->start_until_ms;
        }
        return JW_PERF_BOOST_KEEP;
    }
    t->raised = true;
    t->until_ms = t->start_until_ms;
    return JW_PERF_BOOST_RAISE;
}

jw_perf_boost_step jw_perf_boost_timer_disarm(jw_perf_boost_timer *t) {
    if (!t) {
        return JW_PERF_BOOST_KEEP;
    }
    t->armed = false;
    t->held = false;
    t->start_until_ms = 0;
    if (!t->raised) {
        return JW_PERF_BOOST_KEEP;
    }
    t->raised = false;
    t->until_ms = 0;
    return JW_PERF_BOOST_RESTORE;
}

int jw_perf_boost_timer_wait_ms(const jw_perf_boost_timer *t, uint64_t now_ms) {
    if (!t || !t->raised) {
        return -1;
    }
    if (now_ms >= t->until_ms) {
        return 0;
    }
    uint64_t wait = t->until_ms - now_ms;
    return wait > 60000u ? 60000 : (int)wait;
}

/* ---- The boost ---------------------------------------------------------- */

static uint64_t jw__boost_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static void jw__boost_kick(jw_perf_boost *b) {
    ssize_t ignored = write(b->kick_pipe[1], "k", 1);
    (void)ignored;   /* full pipe: a wake-up is already pending */
}

static void jw__boost_drain(jw_perf_boost *b) {
    char buf[64];
    while (read(b->kick_pipe[0], buf, sizeof(buf)) > 0) {
    }
}

/* Under b->lock. */
static void jw__boost_write(jw_perf_boost *b, jw_perf_boost_step step) {
    if (step == JW_PERF_BOOST_KEEP || !b->write) {
        return;
    }
    bool raised = step == JW_PERF_BOOST_RAISE;
    if (b->write(b->userdata, raised)) {
        b->write_failed = false;
        return;
    }
    /* Logged once: a floor the kernel refuses would refuse every press. */
    if (!b->write_failed) {
        jw_log_warn("performance: input boost could not %s the CPU floor",
                    raised ? "raise" : "restore");
        b->write_failed = true;
    }
}

/* Under b->lock: act on any input the thread has not seen, then on the
   deadline. */
static void jw__boost_service(jw_perf_boost *b) {
    for (;;) {
        uint64_t input = atomic_load(&b->input);
        if (input != b->seen_input) {
            b->seen_input = input;
            jw__boost_write(b, jw_perf_boost_timer_input(&b->timer, &b->times,
                                                         input >> 1,
                                                         (input & 1u) != 0));
        }
        jw__boost_write(b, jw_perf_boost_timer_expire(&b->timer, jw__boost_now_ms()));
        if (b->timer.raised) {
            /* Input that only pushes the deadline out just updates `input`;
               the deadline brings the thread back to read it. A release,
               which brings it in, kicks. */
            return;
        }
        /* At rest: the next input has to wake the thread. Clear the flag
           before the last look, so input either shows up in that look or
           finds the flag clear and kicks. */
        atomic_store(&b->kicked, false);
        if (atomic_load(&b->input) == b->seen_input) {
            return;
        }
    }
}

static void *jw__boost_main(void *arg) {
    jw_perf_boost *b = (jw_perf_boost *)arg;
    pthread_mutex_lock(&b->lock);
    while (!b->quit) {
        int wait = jw_perf_boost_timer_wait_ms(&b->timer, jw__boost_now_ms());
        pthread_mutex_unlock(&b->lock);
        struct pollfd pfd = { b->kick_pipe[0], POLLIN, 0 };
        (void)poll(&pfd, 1, wait);
        jw__boost_drain(b);
        pthread_mutex_lock(&b->lock);
        if (b->quit) {
            break;
        }
        jw__boost_service(b);
    }
    pthread_mutex_unlock(&b->lock);
    return NULL;
}

static int jw__boost_pipe(int fds[2]) {
    if (pipe(fds) != 0) {
        return -1;
    }
    for (int i = 0; i < 2; i++) {
        int fl = fcntl(fds[i], F_GETFL);
        if (fl < 0 || fcntl(fds[i], F_SETFL, fl | O_NONBLOCK) != 0 ||
            fcntl(fds[i], F_SETFD, FD_CLOEXEC) != 0) {
            close(fds[0]);
            close(fds[1]);
            fds[0] = fds[1] = -1;
            return -1;
        }
    }
    return 0;
}

int jw_perf_boost_start(jw_perf_boost *b, jw_perf_boost_times times,
                        jw_perf_boost_write_fn write_fn, void *userdata) {
    if (!b) {
        return -1;
    }
    memset(b, 0, sizeof(*b));
    atomic_init(&b->armed, false);
    atomic_init(&b->kicked, false);
    atomic_init(&b->input, 0);
    b->kick_pipe[0] = b->kick_pipe[1] = -1;
    b->times = times;
    b->write = write_fn;
    b->userdata = userdata;

    /* Before the thread exists, so the floor is known to be at rest. Not
       logged on failure: the first real write will be. */
    if (write_fn) {
        (void)write_fn(userdata, false);
    }

    /* Created before jawakad forks anything, so CLOEXEC set after pipe() does
       not race a child. */
    if (jw__boost_pipe(b->kick_pipe) != 0) {
        jw_log_warn("performance: input boost unavailable: pipe: %s", strerror(errno));
        return -1;
    }
    if (pthread_mutex_init(&b->lock, NULL) != 0) {
        close(b->kick_pipe[0]);
        close(b->kick_pipe[1]);
        b->kick_pipe[0] = b->kick_pipe[1] = -1;
        return -1;
    }
    int rc = pthread_create(&b->thread, NULL, jw__boost_main, b);
    if (rc != 0) {
        jw_log_warn("performance: input boost unavailable: thread: %s", strerror(rc));
        pthread_mutex_destroy(&b->lock);
        close(b->kick_pipe[0]);
        close(b->kick_pipe[1]);
        b->kick_pipe[0] = b->kick_pipe[1] = -1;
        return -1;
    }
    b->running = true;
    return 0;
}

void jw_perf_boost_stop(jw_perf_boost *b) {
    if (!b || !b->running) {
        return;
    }
    jw_perf_boost_disarm(b);
    pthread_mutex_lock(&b->lock);
    b->quit = true;
    pthread_mutex_unlock(&b->lock);
    jw__boost_kick(b);
    pthread_join(b->thread, NULL);
    pthread_mutex_destroy(&b->lock);
    close(b->kick_pipe[0]);
    close(b->kick_pipe[1]);
    b->kick_pipe[0] = b->kick_pipe[1] = -1;
    b->running = false;
}

void jw_perf_boost_arm(jw_perf_boost *b, uint32_t start_hold_ms) {
    if (!b || !b->running) {
        return;
    }
    pthread_mutex_lock(&b->lock);
    /* Input from before this arming is not a press in the launcher. */
    b->seen_input = atomic_load(&b->input);
    atomic_store(&b->armed, true);
    jw__boost_write(b, jw_perf_boost_timer_arm(&b->timer, jw__boost_now_ms(),
                                               start_hold_ms));
    pthread_mutex_unlock(&b->lock);
    /* The thread recomputes its deadline, and clears a stale `kicked`. */
    jw__boost_kick(b);
}

void jw_perf_boost_disarm(jw_perf_boost *b) {
    if (!b || !b->running) {
        return;
    }
    pthread_mutex_lock(&b->lock);
    atomic_store(&b->armed, false);
    /* The thread writes under this lock too, so once this holds it no raise
       is in flight, and with `armed` clear none can follow. */
    jw__boost_write(b, jw_perf_boost_timer_disarm(&b->timer));
    b->seen_input = atomic_load(&b->input);
    pthread_mutex_unlock(&b->lock);
    jw__boost_kick(b);
}

void jw_perf_boost_note_input(jw_perf_boost *b, bool held) {
    if (!b || !atomic_load(&b->armed)) {
        return;
    }
    uint64_t input = (jw__boost_now_ms() << 1) | (held ? 1u : 0u);
    uint64_t previous = atomic_exchange(&b->input, input);
    bool was_kicked = atomic_exchange(&b->kicked, true);
    /* A press while the floor is down raises it; a change in what is held
       moves the deadline, in for a release, so the thread recomputes it. */
    if (!was_kicked || ((previous ^ input) & 1u) != 0) {
        jw__boost_kick(b);
    }
}

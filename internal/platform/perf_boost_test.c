/* The launcher's input boost (perf_boost.h): when the CPU's floor goes up and
 * when it comes back down. The timer is checked step by step with made-up
 * times; the thread around it is checked against a recording writer, with
 * generous margins, since it runs on the real clock. */
#define _POSIX_C_SOURCE 200809L

#include "internal/platform/perf_boost.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

static int g_failures;

#define CHECK(cond, ...)                                              \
    do {                                                              \
        if (!(cond)) {                                                \
            fprintf(stderr, "perf-boost-test:%d: ", __LINE__);        \
            fprintf(stderr, __VA_ARGS__);                             \
            fprintf(stderr, "\n");                                    \
            g_failures++;                                             \
        }                                                             \
    } while (0)

static const char *step_name(jw_perf_boost_step step) {
    switch (step) {
        case JW_PERF_BOOST_RAISE:   return "raise";
        case JW_PERF_BOOST_RESTORE: return "restore";
        case JW_PERF_BOOST_KEEP:
        default:                    return "keep";
    }
}

#define STEP(expr, want)                                                     \
    do {                                                                     \
        jw_perf_boost_step got_ = (expr);                                    \
        CHECK(got_ == (want), "%s: got %s, expected %s", #expr,             \
              step_name(got_), step_name(want));                             \
    } while (0)

static const jw_perf_boost_times k_times = { .release_ms = 250, .held_max_ms = 10000 };

static void test_timer(void) {
    jw_perf_boost_timer t;
    memset(&t, 0, sizeof(t));

    /* Disarmed (a game or an app in front): input does nothing. */
    STEP(jw_perf_boost_timer_input(&t, &k_times, 100, true), JW_PERF_BOOST_KEEP);
    STEP(jw_perf_boost_timer_input(&t, &k_times, 110, false), JW_PERF_BOOST_KEEP);
    CHECK(jw_perf_boost_timer_wait_ms(&t, 120) == -1, "disarmed timer waits");
    STEP(jw_perf_boost_timer_arm(&t, 1000, 0), JW_PERF_BOOST_KEEP);

    /* A tap: press and release in one batch. Up at once, down 250 ms after. */
    STEP(jw_perf_boost_timer_input(&t, &k_times, 2000, false), JW_PERF_BOOST_RAISE);
    CHECK(jw_perf_boost_timer_wait_ms(&t, 2000) == 250, "tap deadline");
    STEP(jw_perf_boost_timer_expire(&t, 2249), JW_PERF_BOOST_KEEP);
    STEP(jw_perf_boost_timer_expire(&t, 2250), JW_PERF_BOOST_RESTORE);
    STEP(jw_perf_boost_timer_expire(&t, 2260), JW_PERF_BOOST_KEEP);
    CHECK(jw_perf_boost_timer_wait_ms(&t, 2260) == -1, "rest timer waits");

    /* A held d-pad: one press, then nothing for seconds while the launcher
       repeats the step itself. The floor stays up the whole time... */
    STEP(jw_perf_boost_timer_input(&t, &k_times, 3000, true), JW_PERF_BOOST_RAISE);
    STEP(jw_perf_boost_timer_expire(&t, 3250), JW_PERF_BOOST_KEEP);
    STEP(jw_perf_boost_timer_expire(&t, 6000), JW_PERF_BOOST_KEEP);
    /* ...other buttons meanwhile change nothing... */
    STEP(jw_perf_boost_timer_input(&t, &k_times, 6100, true), JW_PERF_BOOST_KEEP);
    STEP(jw_perf_boost_timer_expire(&t, 9000), JW_PERF_BOOST_KEEP);
    /* ...and it comes down 250 ms after the release, not 10 s. */
    STEP(jw_perf_boost_timer_input(&t, &k_times, 9500, false), JW_PERF_BOOST_KEEP);
    CHECK(jw_perf_boost_timer_wait_ms(&t, 9500) == 250, "release deadline: %d",
          jw_perf_boost_timer_wait_ms(&t, 9500));
    STEP(jw_perf_boost_timer_expire(&t, 9749), JW_PERF_BOOST_KEEP);
    STEP(jw_perf_boost_timer_expire(&t, 9750), JW_PERF_BOOST_RESTORE);

    /* Taps in a row keep it up, each pushing the deadline out. */
    STEP(jw_perf_boost_timer_input(&t, &k_times, 20000, false), JW_PERF_BOOST_RAISE);
    STEP(jw_perf_boost_timer_input(&t, &k_times, 20200, false), JW_PERF_BOOST_KEEP);
    STEP(jw_perf_boost_timer_expire(&t, 20300), JW_PERF_BOOST_KEEP);
    STEP(jw_perf_boost_timer_input(&t, &k_times, 20400, false), JW_PERF_BOOST_KEEP);
    STEP(jw_perf_boost_timer_expire(&t, 20649), JW_PERF_BOOST_KEEP);
    STEP(jw_perf_boost_timer_expire(&t, 20650), JW_PERF_BOOST_RESTORE);

    /* A release that never arrives: the floor comes down 10 s after the last
       input anyway, and the next input brings it back. */
    STEP(jw_perf_boost_timer_input(&t, &k_times, 30000, true), JW_PERF_BOOST_RAISE);
    STEP(jw_perf_boost_timer_input(&t, &k_times, 32000, true), JW_PERF_BOOST_KEEP);
    STEP(jw_perf_boost_timer_expire(&t, 41999), JW_PERF_BOOST_KEEP);
    STEP(jw_perf_boost_timer_expire(&t, 42000), JW_PERF_BOOST_RESTORE);
    STEP(jw_perf_boost_timer_input(&t, &k_times, 50000, false), JW_PERF_BOOST_RAISE);
    STEP(jw_perf_boost_timer_expire(&t, 50250), JW_PERF_BOOST_RESTORE);

    /* The launcher's start: up for a second, and a tap meanwhile does not cut
       it short; a hold past it keeps it up. */
    STEP(jw_perf_boost_timer_disarm(&t), JW_PERF_BOOST_KEEP);
    STEP(jw_perf_boost_timer_arm(&t, 60000, 1000), JW_PERF_BOOST_RAISE);
    STEP(jw_perf_boost_timer_input(&t, &k_times, 60100, false), JW_PERF_BOOST_KEEP);
    STEP(jw_perf_boost_timer_expire(&t, 60500), JW_PERF_BOOST_KEEP);
    STEP(jw_perf_boost_timer_expire(&t, 61000), JW_PERF_BOOST_RESTORE);
    STEP(jw_perf_boost_timer_arm(&t, 70000, 1000), JW_PERF_BOOST_RAISE);
    STEP(jw_perf_boost_timer_input(&t, &k_times, 70900, true), JW_PERF_BOOST_KEEP);
    STEP(jw_perf_boost_timer_expire(&t, 71500), JW_PERF_BOOST_KEEP);
    STEP(jw_perf_boost_timer_input(&t, &k_times, 72000, false), JW_PERF_BOOST_KEEP);
    STEP(jw_perf_boost_timer_expire(&t, 72250), JW_PERF_BOOST_RESTORE);

    /* Arming again while up (a profile re-applied for the launcher) keeps the
       longer deadline. */
    STEP(jw_perf_boost_timer_input(&t, &k_times, 80000, true), JW_PERF_BOOST_RAISE);
    STEP(jw_perf_boost_timer_arm(&t, 80100, 1000), JW_PERF_BOOST_KEEP);
    STEP(jw_perf_boost_timer_expire(&t, 81200), JW_PERF_BOOST_KEEP);

    /* A game launch disarms: down at once, held or not, and nothing raises it
       until the launcher is back. */
    STEP(jw_perf_boost_timer_disarm(&t), JW_PERF_BOOST_RESTORE);
    STEP(jw_perf_boost_timer_input(&t, &k_times, 82000, true), JW_PERF_BOOST_KEEP);
    STEP(jw_perf_boost_timer_expire(&t, 99000), JW_PERF_BOOST_KEEP);
    STEP(jw_perf_boost_timer_disarm(&t), JW_PERF_BOOST_KEEP);
    /* Coming back without a start hold: still down until input. */
    STEP(jw_perf_boost_timer_arm(&t, 100000, 0), JW_PERF_BOOST_KEEP);
    CHECK(!t.raised, "armed without a start hold is up");
}

/* ---- The thread ---------------------------------------------------------- */

#define MAX_WRITES 64

typedef struct {
    pthread_mutex_t lock;
    int count;
    bool raised[MAX_WRITES];
    uint64_t at_ms[MAX_WRITES];
} recorder;

static uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static void sleep_ms(int ms) {
    struct timespec ts = { ms / 1000, (long)(ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}

static bool record_write(void *userdata, bool raised) {
    recorder *r = (recorder *)userdata;
    pthread_mutex_lock(&r->lock);
    if (r->count < MAX_WRITES) {
        r->raised[r->count] = raised;
        r->at_ms[r->count] = now_ms();
        r->count++;
    }
    pthread_mutex_unlock(&r->lock);
    return true;
}

static int writes(recorder *r) {
    pthread_mutex_lock(&r->lock);
    int n = r->count;
    pthread_mutex_unlock(&r->lock);
    return n;
}

static bool last_raised(recorder *r) {
    pthread_mutex_lock(&r->lock);
    bool raised = r->count > 0 && r->raised[r->count - 1];
    pthread_mutex_unlock(&r->lock);
    return raised;
}

/* Waits up to `limit_ms` for the writer to reach `count` writes. */
static int wait_writes(recorder *r, int count, int limit_ms) {
    uint64_t until = now_ms() + (uint64_t)limit_ms;
    while (writes(r) < count && now_ms() < until) {
        sleep_ms(1);
    }
    return writes(r);
}

static void test_thread(void) {
    recorder r;
    memset(&r, 0, sizeof(r));
    pthread_mutex_init(&r.lock, NULL);
    /* Short times, so the test runs in about a second. */
    const jw_perf_boost_times times = { .release_ms = 80, .held_max_ms = 400 };
    jw_perf_boost b;
    CHECK(jw_perf_boost_start(&b, times, record_write, &r) == 0, "start failed");
    /* The restoring write at start. */
    CHECK(writes(&r) == 1 && !last_raised(&r), "no restoring write at start");

    /* Disarmed: input is ignored. */
    jw_perf_boost_note_input(&b, true);
    jw_perf_boost_note_input(&b, false);
    sleep_ms(40);
    CHECK(writes(&r) == 1, "disarmed boost wrote");

    /* A tap raises at once and restores ~80 ms later. */
    jw_perf_boost_arm(&b, 0);
    uint64_t pressed = now_ms();
    jw_perf_boost_note_input(&b, false);
    CHECK(wait_writes(&r, 2, 50) == 2 && last_raised(&r), "tap did not raise");
    CHECK(r.at_ms[1] - pressed < 50, "raise took %llu ms",
          (unsigned long long)(r.at_ms[1] - pressed));
    CHECK(wait_writes(&r, 3, 400) == 3 && !last_raised(&r), "tap did not restore");
    CHECK(r.at_ms[2] - pressed >= 75, "restored after %llu ms, before the hold",
          (unsigned long long)(r.at_ms[2] - pressed));

    /* A hold stays up well past the release time, then the release brings it
       down promptly even though the held cap is further out. */
    pressed = now_ms();
    jw_perf_boost_note_input(&b, true);
    CHECK(wait_writes(&r, 4, 50) == 4 && last_raised(&r), "hold did not raise");
    sleep_ms(250);
    CHECK(writes(&r) == 4, "hold dropped while held");
    uint64_t released = now_ms();
    jw_perf_boost_note_input(&b, false);
    CHECK(wait_writes(&r, 5, 300) == 5 && !last_raised(&r), "release did not restore");
    CHECK(r.at_ms[4] - released >= 75 && r.at_ms[4] - released < 200,
          "restored %llu ms after the release",
          (unsigned long long)(r.at_ms[4] - released));

    /* A lost release: down at the held cap anyway. */
    pressed = now_ms();
    jw_perf_boost_note_input(&b, true);
    CHECK(wait_writes(&r, 6, 50) == 6 && last_raised(&r), "second hold did not raise");
    CHECK(wait_writes(&r, 7, 800) == 7 && !last_raised(&r), "held cap did not restore");
    CHECK(r.at_ms[6] - pressed >= 395, "held cap restored after %llu ms",
          (unsigned long long)(r.at_ms[6] - pressed));

    /* Disarm while up restores before it returns, and nothing raises after. */
    jw_perf_boost_note_input(&b, true);
    CHECK(wait_writes(&r, 8, 50) == 8 && last_raised(&r), "third hold did not raise");
    jw_perf_boost_disarm(&b);
    CHECK(writes(&r) == 9 && !last_raised(&r), "disarm did not restore at once");
    jw_perf_boost_note_input(&b, false);
    sleep_ms(40);
    CHECK(writes(&r) == 9, "input after disarm wrote");

    /* The launcher's start: up from arm() itself, down after the hold. */
    uint64_t armed = now_ms();
    jw_perf_boost_arm(&b, 150);
    CHECK(writes(&r) == 10 && last_raised(&r), "start hold did not raise at once");
    CHECK(wait_writes(&r, 11, 500) == 11 && !last_raised(&r), "start hold did not restore");
    CHECK(r.at_ms[10] - armed >= 145, "start hold restored after %llu ms",
          (unsigned long long)(r.at_ms[10] - armed));

    /* Stop restores if up and leaves nothing running. */
    jw_perf_boost_note_input(&b, true);
    CHECK(wait_writes(&r, 12, 50) == 12 && last_raised(&r), "last hold did not raise");
    jw_perf_boost_stop(&b);
    CHECK(writes(&r) == 13 && !last_raised(&r), "stop did not restore");
    jw_perf_boost_note_input(&b, true);
    jw_perf_boost_arm(&b, 100);
    jw_perf_boost_disarm(&b);
    CHECK(writes(&r) == 13, "stopped boost wrote");
    pthread_mutex_destroy(&r.lock);
}

int main(void) {
    test_timer();
    test_thread();
    if (g_failures) {
        fprintf(stderr, "perf-boost-test: %d failure(s)\n", g_failures);
        return 1;
    }
    printf("perf-boost-test: ok\n");
    return 0;
}

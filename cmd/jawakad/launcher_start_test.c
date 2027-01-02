#include "cmd/jawakad/launcher_start.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdio.h>

static bool s_up;
static int s_looks;

static bool display_up(void) {
    s_looks++;
    return s_up;
}

/* A normal start, and the one after a game, an app or a launcher that ended
   as it should: one look at the display and no wait. */
static void test_normal_start_waits_for_nothing(void) {
    jw_launcher_start s = {0};
    s_up = true;
    s_looks = 0;
    assert(jw_launcher_start_ask(&s, 5, display_up));
    assert(s_looks == 1);
    assert(!jw_launcher_start_waiting(&s));
    assert(jw_launcher_start_deadline_ms(&s) == -1);

    /* Ended for a new language a moment after its start. */
    jw_launcher_start_after_exit(&s, true, 300, 305);
    assert(!jw_launcher_start_waiting(&s));
    assert(jw_launcher_start_ask(&s, 305, display_up));

    /* Killed for a new refresh rate after a while. */
    jw_launcher_start_after_exit(&s, false, JW_OSD_RESPAWN_STEADY_MS, 9000);
    assert(jw_launcher_start_ask(&s, 9000, display_up));
}

/* No compositor: nothing is started however long it stays away, and the
   launcher comes as soon as the display accepts. */
static void test_waits_for_the_display(void) {
    jw_launcher_start s = {0};
    long long now = 1000;
    s_up = false;
    s_looks = 0;
    assert(!jw_launcher_start_ask(&s, now, display_up));
    assert(jw_launcher_start_waiting(&s));
    assert(s.display_down && s.display_down_ms == 1000);
    assert(jw_launcher_start_deadline_ms(&s) == now + JW_LAUNCHER_START_POLL_MS);

    /* Asked again before its time, it isn't looked for again. */
    assert(!jw_launcher_start_ask(&s, now + 1, display_up));
    assert(s_looks == 1);

    while (now - 1000 < JW_LAUNCHER_START_SLOW_AFTER_MS) {
        now = jw_launcher_start_deadline_ms(&s);
        assert(!jw_launcher_start_ask(&s, now, display_up));
    }
    /* Away for long: looked for less often, and still waited for. */
    for (int i = 0; i < 100; i++) {
        assert(jw_launcher_start_deadline_ms(&s) == now + JW_LAUNCHER_START_SLOW_POLL_MS);
        now = jw_launcher_start_deadline_ms(&s);
        assert(!jw_launcher_start_ask(&s, now, display_up));
        assert(jw_launcher_start_waiting(&s));
    }
    assert(s.display_down_ms == 1000);

    s_up = true;
    now = jw_launcher_start_deadline_ms(&s);
    assert(jw_launcher_start_ask(&s, now, display_up));
    assert(!jw_launcher_start_waiting(&s));
    assert(!s.display_down);

    /* Away again: quick looks from the start. */
    s_up = false;
    jw_launcher_start_after_exit(&s, true, 60000, now);
    assert(!jw_launcher_start_ask(&s, now, display_up));
    assert(s.display_down_ms == now);
    assert(jw_launcher_start_deadline_ms(&s) == now + JW_LAUNCHER_START_POLL_MS);
}

/* A launcher that fails at once with the display there: a growing pause. */
static void test_failures_are_spaced_out(void) {
    jw_launcher_start s = {0};
    long long now = 0;
    long long pause = JW_OSD_RESPAWN_FIRST_DELAY_MS;
    s_up = true;
    assert(jw_launcher_start_ask(&s, now, display_up));
    for (int i = 0; i < 12; i++) {
        now += 200;
        jw_launcher_start_after_exit(&s, false, 200, now);
        assert(!jw_launcher_start_ask(&s, now, display_up));
        assert(jw_launcher_start_waiting(&s));
        assert(jw_launcher_start_deadline_ms(&s) == now + pause);
        assert(!jw_launcher_start_ask(&s, now + pause - 1, display_up));
        now += pause;
        assert(jw_launcher_start_ask(&s, now, display_up));
        pause *= 2;
        if (pause > JW_OSD_RESPAWN_MAX_DELAY_MS) pause = JW_OSD_RESPAWN_MAX_DELAY_MS;
    }
    /* One that ran clears the count. */
    now += JW_OSD_RESPAWN_STEADY_MS;
    jw_launcher_start_after_exit(&s, false, JW_OSD_RESPAWN_STEADY_MS, now);
    assert(jw_launcher_start_ask(&s, now, display_up));
    jw_launcher_start_after_exit(&s, false, 200, now);
    assert(!jw_launcher_start_ask(&s, now, display_up));
    assert(jw_launcher_start_deadline_ms(&s) == now + JW_OSD_RESPAWN_FIRST_DELAY_MS);
}

/* The launcher's exit may be for a game: nothing waits until it is asked for,
   and one that waited is forgotten once a game runs. */
static void test_an_exit_asks_for_nothing(void) {
    jw_launcher_start s = {0};
    jw_launcher_start_after_exit(&s, true, 8000, 8000);
    assert(!jw_launcher_start_waiting(&s));
    assert(jw_launcher_start_deadline_ms(&s) == -1);
    jw_launcher_start_after_exit(&s, false, 10, 8000);
    assert(!jw_launcher_start_waiting(&s));

    s_up = false;
    assert(!jw_launcher_start_ask(&s, 9000, display_up));
    assert(jw_launcher_start_waiting(&s));
    jw_launcher_start_forget(&s);
    assert(!jw_launcher_start_waiting(&s));
    assert(jw_launcher_start_deadline_ms(&s) == -1);
}

int main(void) {
    test_normal_start_waits_for_nothing();
    test_waits_for_the_display();
    test_failures_are_spaced_out();
    test_an_exit_asks_for_nothing();
    printf("launcher_start_test: ok\n");
    return 0;
}

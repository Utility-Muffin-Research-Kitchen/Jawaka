#include "internal/power/playtime.h"

#include <stdio.h>
#include <string.h>

static int failures = 0;

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "playtime-test: FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        failures++; \
    } \
} while (0)

#define S(x) ((long long)(x) * 1000LL)  /* seconds -> ms */

int main(void) {
    jw_playtime_dark dark;
    jw_playtime_session session;

    /* Plain play: two minutes on screen are two minutes. */
    memset(&dark, 0, sizeof(dark));
    memset(&session, 0, sizeof(session));
    jw_playtime_session_start(&session, &dark, S(100));
    CHECK(jw_playtime_session_seconds(&session, &dark, S(220)) == 120);
    CHECK(jw_playtime_session_dark_ms(&session, &dark, S(220)) == 0);
    /* Seconds are whole: 59.9 s is 59. */
    CHECK(jw_playtime_session_seconds(&session, &dark, S(100) + 59900) == 59);

    /* Sleep: the caller's monotonic clock doesn't move while suspended, so a
       minute, five minutes asleep, and a minute read as two minutes. The
       screen is off around the freeze for a moment of awake time. */
    memset(&dark, 0, sizeof(dark));
    jw_playtime_session_start(&session, &dark, S(1000));
    jw_playtime_screen(&dark, false, S(1060));          /* power tap */
    jw_playtime_screen(&dark, true, S(1062));           /* woke; 2 s dark awake */
    CHECK(jw_playtime_session_seconds(&session, &dark, S(1122)) == 120);
    CHECK(jw_playtime_session_dark_ms(&session, &dark, S(1122)) == S(2));

    /* Charging standby: the game runs on with the screen off for eight hours,
       which isn't play. */
    memset(&dark, 0, sizeof(dark));
    jw_playtime_session_start(&session, &dark, S(0));
    jw_playtime_screen(&dark, false, S(60));
    jw_playtime_screen(&dark, true, S(60 + 8 * 3600));
    CHECK(jw_playtime_session_seconds(&session, &dark, S(120 + 8 * 3600)) == 120);

    /* Ended while still dark (quit from standby, a shutdown): the open spell
       counts as dark up to now. */
    memset(&dark, 0, sizeof(dark));
    jw_playtime_session_start(&session, &dark, S(0));
    jw_playtime_screen(&dark, false, S(90));
    CHECK(jw_playtime_session_seconds(&session, &dark, S(4000)) == 90);
    CHECK(jw_playtime_dark_ms(&dark, S(4000)) == S(3910));

    /* Off twice keeps the first start (standby, then sleep from standby); on
       twice adds nothing. */
    memset(&dark, 0, sizeof(dark));
    jw_playtime_screen(&dark, false, S(10));
    jw_playtime_screen(&dark, false, S(40));
    jw_playtime_screen(&dark, true, S(70));
    jw_playtime_screen(&dark, true, S(90));
    CHECK(jw_playtime_dark_ms(&dark, S(200)) == S(60));

    /* Started while the screen was dark: only dark time after the start comes
       off, so the game gets the 30 s it was on screen. */
    memset(&dark, 0, sizeof(dark));
    jw_playtime_screen(&dark, false, S(0));
    jw_playtime_session_start(&session, &dark, S(50));
    jw_playtime_screen(&dark, true, S(80));
    CHECK(jw_playtime_session_seconds(&session, &dark, S(110)) == 30);

    /* A game switch inside RetroArch while dark time is on the books: the
       second game starts from the running total and gets only its own. */
    memset(&dark, 0, sizeof(dark));
    jw_playtime_session_start(&session, &dark, S(0));
    jw_playtime_screen(&dark, false, S(100));
    jw_playtime_screen(&dark, true, S(700));
    CHECK(jw_playtime_session_seconds(&session, &dark, S(800)) == 200);
    jw_playtime_session_start(&session, &dark, S(800));
    jw_playtime_screen(&dark, false, S(850));
    jw_playtime_screen(&dark, true, S(950));
    CHECK(jw_playtime_session_seconds(&session, &dark, S(1000)) == 100);

    /* Never started, no dark record, or a clock behind the start: 0. */
    memset(&session, 0, sizeof(session));
    CHECK(jw_playtime_session_seconds(&session, &dark, S(5000)) == 0);
    CHECK(jw_playtime_session_seconds(NULL, &dark, S(5000)) == 0);
    jw_playtime_session_start(&session, NULL, S(10));
    CHECK(jw_playtime_session_seconds(&session, NULL, S(70)) == 60);
    CHECK(jw_playtime_session_seconds(&session, NULL, S(5)) == 0);
    jw_playtime_screen(NULL, false, S(1));
    CHECK(jw_playtime_dark_ms(NULL, S(1)) == 0);

    if (failures) {
        fprintf(stderr, "playtime-test: %d failure(s)\n", failures);
        return 1;
    }
    printf("playtime-test: ok\n");
    return 0;
}

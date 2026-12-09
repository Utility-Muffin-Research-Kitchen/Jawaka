/* What jawakad decides for a second screen (second_screen.h). */
#include "cmd/jawakad/second_screen.h"

#include <stdio.h>

#define CHECK(x) do { \
    if (!(x)) { \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); \
        return 1; \
    } \
} while (0)

int main(void) {
    const uint64_t fresh = 0, idle = JW_SECOND_SCREEN_IDLE_MS;

    /* The display on one screen: no program, and the panel never lit,
       whatever is in front and whatever was last asked for. */
    for (int fg = JW_SECOND_FG_OTHER; fg <= JW_SECOND_FG_TWO_SCREENS; fg++) {
        CHECK(!jw_second_screen_wants_program(false, (jw_second_foreground)fg, false));
        CHECK(!jw_second_screen_wants_light(false, (jw_second_foreground)fg, true, fresh));
    }

    /* The program runs with the launcher and with nothing else. */
    CHECK(jw_second_screen_wants_program(true, JW_SECOND_FG_LAUNCHER, false));
    CHECK(!jw_second_screen_wants_program(true, JW_SECOND_FG_LAUNCHER, true));
    CHECK(!jw_second_screen_wants_program(true, JW_SECOND_FG_TWO_SCREENS, false));
    CHECK(!jw_second_screen_wants_program(true, JW_SECOND_FG_OTHER, false));

    /* In the launcher the panel is lit while there is something on it and
       someone to see it. */
    CHECK(jw_second_screen_wants_light(true, JW_SECOND_FG_LAUNCHER, true, fresh));
    CHECK(jw_second_screen_wants_light(true, JW_SECOND_FG_LAUNCHER, true, idle - 1));
    CHECK(!jw_second_screen_wants_light(true, JW_SECOND_FG_LAUNCHER, true, idle));
    CHECK(!jw_second_screen_wants_light(true, JW_SECOND_FG_LAUNCHER, false, fresh));

    /* A program made for two screens has it whatever Leaf last showed, and
       however long since a button (it may be played by touch alone, and the
       sleep timer is what ends an idle game). */
    CHECK(jw_second_screen_wants_light(true, JW_SECOND_FG_TWO_SCREENS, false, fresh));
    CHECK(jw_second_screen_wants_light(true, JW_SECOND_FG_TWO_SCREENS, false, idle * 10));

    /* A game with one window: dark. */
    CHECK(!jw_second_screen_wants_light(true, JW_SECOND_FG_OTHER, true, fresh));

    printf("second-screen-test: ok\n");
    return 0;
}

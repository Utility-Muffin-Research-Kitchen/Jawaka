/* What jawakad decides for a second screen (second_screen.h). */
#include "cmd/jawakad/second_screen.h"

#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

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
        CHECK(!jw_second_screen_wants_program(false, (jw_second_foreground)fg, false, false));
        CHECK(!jw_second_screen_wants_light(false, (jw_second_foreground)fg, false, true, fresh));
        CHECK(!jw_second_screen_wants_program(false, (jw_second_foreground)fg, true, false));
        CHECK(!jw_second_screen_wants_light(false, (jw_second_foreground)fg, true, true, fresh));
    }

    /* The program runs with the launcher and with nothing else. */
    CHECK(jw_second_screen_wants_program(true, JW_SECOND_FG_LAUNCHER, false, false));
    CHECK(!jw_second_screen_wants_program(true, JW_SECOND_FG_LAUNCHER, false, true));
    CHECK(!jw_second_screen_wants_program(true, JW_SECOND_FG_TWO_SCREENS, false, false));
    CHECK(!jw_second_screen_wants_program(true, JW_SECOND_FG_OTHER, false, false));

    /* In the launcher the panel is lit while there is something on it and
       someone to see it. */
    CHECK(jw_second_screen_wants_light(true, JW_SECOND_FG_LAUNCHER, false, true, fresh));
    CHECK(jw_second_screen_wants_light(true, JW_SECOND_FG_LAUNCHER, false, true, idle - 1));
    CHECK(!jw_second_screen_wants_light(true, JW_SECOND_FG_LAUNCHER, false, true, idle));
    CHECK(!jw_second_screen_wants_light(true, JW_SECOND_FG_LAUNCHER, false, false, fresh));

    /* A program made for two screens has it whatever Leaf last showed, and
       however long since a button (it may be played by touch alone, and the
       sleep timer is what ends an idle game). */
    CHECK(jw_second_screen_wants_light(true, JW_SECOND_FG_TWO_SCREENS, false, false, fresh));
    CHECK(jw_second_screen_wants_light(true, JW_SECOND_FG_TWO_SCREENS, false, false, idle * 10));

    /* A game with one window: dark. */
    CHECK(!jw_second_screen_wants_light(true, JW_SECOND_FG_OTHER, false, true, fresh));

    /* Another program has the panel: Leaf's own doesn't run, and the panel
       is lit whatever is in front and however long since a button. */
    for (int fg = JW_SECOND_FG_OTHER; fg <= JW_SECOND_FG_TWO_SCREENS; fg++) {
        CHECK(!jw_second_screen_wants_program(true, (jw_second_foreground)fg, true, false));
        CHECK(jw_second_screen_wants_light(true, (jw_second_foreground)fg, true, false, fresh));
        CHECK(jw_second_screen_wants_light(true, (jw_second_foreground)fg, true, false, idle * 10));
    }

    /* The claim: a file with the number of a process that lives. This one
       does; one that has ended, no number and no file don't. */
    char path[] = "/tmp/jw-second-claim-XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    close(fd);
    CHECK(!jw_second_screen_claim_holds(path));              /* empty */
    FILE *file = fopen(path, "w");
    CHECK(file && fprintf(file, "%ld\n", (long)getpid()) > 0 && fclose(file) == 0);
    CHECK(jw_second_screen_claim_holds(path));
    pid_t child = fork();
    CHECK(child >= 0);
    if (child == 0) {
        _exit(0);
    }
    int status = 0;
    CHECK(waitpid(child, &status, 0) == child);
    file = fopen(path, "w");
    CHECK(file && fprintf(file, "%ld\n", (long)child) > 0 && fclose(file) == 0);
    CHECK(!jw_second_screen_claim_holds(path));              /* ended */
    file = fopen(path, "w");
    CHECK(file && fprintf(file, "browser\n") > 0 && fclose(file) == 0);
    CHECK(!jw_second_screen_claim_holds(path));              /* no number */
    file = fopen(path, "w");
    CHECK(file && fprintf(file, "1\n") > 0 && fclose(file) == 0);
    CHECK(!jw_second_screen_claim_holds(path));              /* never init */
    CHECK(unlink(path) == 0);
    CHECK(!jw_second_screen_claim_holds(path));              /* no file */
    CHECK(!jw_second_screen_claim_holds(NULL));

    printf("second-screen-test: ok\n");
    return 0;
}

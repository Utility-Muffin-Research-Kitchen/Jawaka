/* The OS's display script as Leaf uses it (xylem_display.c), against a fake one. */
#include "internal/platform/xylem_display.h"
#include "internal/platform/xylem_test_util.h"

#include <sys/wait.h>

static const char fake[] =
    "#!/bin/sh\n"
    "echo \"$*\" >> $T/log\n"
    "case \"$1\" in\n"
    "rates) cat $T/rates ;;\n"
    "rate) echo $2 > $T/display-rate ;;\n"
    "*) exit 2 ;;\n"
    "esac\n";

/* In a child: the answer is kept for the process's life. */
static void expect_no_choice(const char *rates) {
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        if (rates) {
            t_write("rates", rates);
        }
        CHECK(!jw_xylem_display_offered());
        CHECK(!jw_xylem_display_offers(60));
        CHECK(jw_xylem_display_set(60) == -1);
        _exit(0);
    }
    int status = 0;
    CHECK(waitpid(pid, &status, 0) == pid);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

int main(void) {
    t_init();
    CHECK(chdir(t_dir) == 0);
    setenv("LEAF_XYLEM_DISPLAY", t_path("xylem-display"), 1);
    setenv("LEAF_XYLEM_DISPLAY_RATE", t_path("display-rate"), 1);

    /* An image without the script, and no rate file. */
    expect_no_choice(NULL);
    CHECK(jw_xylem_display_rate() == -1);

    t_script("xylem-display", fake);

    /* A board whose panel has one mode: nothing, or one rate. */
    expect_no_choice("");
    expect_no_choice("60\n");

    /* The MLP1. */
    t_write("rates", "60 100 120\n");
    CHECK(jw_xylem_display_offered());
    CHECK(jw_xylem_display_offers(60));
    CHECK(jw_xylem_display_offers(100));
    CHECK(jw_xylem_display_offers(120));
    CHECK(!jw_xylem_display_offers(90));
    CHECK(t_has("log", "rates"));

    /* The running rate, from the OS's file. */
    t_write("display-rate", "120\n");
    CHECK(jw_xylem_display_rate() == 120);
    t_write("display-rate", "\n");
    CHECK(jw_xylem_display_rate() == -1);
    t_write("display-rate", "junk\n");
    CHECK(jw_xylem_display_rate() == -1);

    /* A rate not offered never reaches the script. */
    CHECK(jw_xylem_display_set(90) == -1);
    t_nap(300);
    CHECK(!t_has("log", "rate 90"));

    /* Choosing one returns at once; the script runs detached. */
    long long t0 = t_ms();
    CHECK(jw_xylem_display_set(100) == 0);
    CHECK(t_ms() - t0 < 1000);
    WAIT_FOR(t_has("log", "rate 100"));
    WAIT_FOR(jw_xylem_display_rate() == 100);

    /* The answer is kept: a changed table is not asked again. */
    t_write("rates", "60\n");
    CHECK(jw_xylem_display_offers(120));

    printf("xylem-display-test: ok\n");
    return 0;
}

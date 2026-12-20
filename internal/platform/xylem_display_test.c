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
    "info)\n"
    "  echo \"rates=$(cat $T/rates 2> /dev/null)\"\n"
    "  echo rate=\n"
    "  echo running=\n"
    "  echo future-key=ignored\n"
    "  [ ! -e $T/two-panels ] || { echo screens=1; echo screens-running=1; }\n"
    "  [ ! -e $T/temp-offered ] || {\n"
    "    echo \"temperature-applied=$(cat $T/temp-applied 2> /dev/null)\"\n"
    "    echo \"temperature=$(cat $T/temp-chosen 2> /dev/null)\"\n"
    "  }\n"
    "  ;;\n"
    "screens)\n"
    "  [ ! -e $T/refuse ] || { echo 'xylem-display: no data partition' >&2; exit 1; }\n"
    "  echo $2 > $T/screens-chosen\n"
    "  ;;\n"
    "temperature)\n"
    "  [ $# -eq 1 ] && { cat $T/temp-chosen; exit 0; }\n"
    "  [ ! -e $T/temp-refuse ] || { echo 'xylem-display: out of range' >&2; exit 1; }\n"
    "  echo $2 > $T/temp-chosen\n"
    "  ;;\n"
    "restart) cat $T/screens-chosen > $T/display-screens ;;\n"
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

/* In a child, as above: a device with one panel to use, or no script. */
static void expect_one_screen(void) {
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        CHECK(!jw_xylem_display_screens_offered());
        CHECK(jw_xylem_display_set_screens(2) == -1);
        CHECK(jw_xylem_display_screens() == 1);
        _exit(0);
    }
    int status = 0;
    CHECK(waitpid(pid, &status, 0) == pid);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

/* In a child, as above: an image without colour temperature, or no script. */
static void expect_no_temperature(void) {
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        CHECK(!jw_xylem_display_temperature_offered());
        CHECK(jw_xylem_display_temperature() == -1);
        CHECK(jw_xylem_display_set_temperature(5500) == -1);
        CHECK(jw_xylem_display_temperature() == -1);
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
    setenv("LEAF_XYLEM_DISPLAY_SCREENS", t_path("display-screens"), 1);

    /* One screen or two, and colour temperature: no script means no choice. */
    expect_one_screen();
    expect_no_temperature();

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

    /* One screen or two. A device with one panel to use: info has no
       "screens=" line, and nothing is ever asked of the script. */
    expect_one_screen();
    CHECK(!t_has("log", "screens"));
    CHECK(!t_has("log", "restart"));

    /* A device with two: what the running display started with comes from
       the OS's file, and anything but 2 is one. */
    t_write("two-panels", "");
    CHECK(jw_xylem_display_screens_offered());
    CHECK(jw_xylem_display_screens() == 1);
    t_write("display-screens", "2\n");
    CHECK(jw_xylem_display_screens() == 2);
    t_write("display-screens", "junk\n");
    CHECK(jw_xylem_display_screens() == 1);
    t_write("display-screens", "1\n");

    /* Only 1 or 2 reach the script. */
    CHECK(jw_xylem_display_set_screens(0) == -1);
    CHECK(jw_xylem_display_set_screens(3) == -1);
    CHECK(!t_has("log", "screens"));

    /* A refusal is one the caller hears about, and nothing restarts. */
    t_write("refuse", "");
    CHECK(jw_xylem_display_set_screens(2) == -1);
    CHECK(t_has("log", "screens 2"));
    t_nap(300);
    CHECK(!t_has("log", "restart"));
    CHECK(unlink(t_path("refuse")) == 0);

    /* The choice is made before the call returns; the restart runs detached. */
    t0 = t_ms();
    CHECK(jw_xylem_display_set_screens(2) == 0);
    CHECK(t_ms() - t0 < 1000);
    CHECK(t_has("screens-chosen", "2"));
    WAIT_FOR(t_has("log", "restart"));
    WAIT_FOR(jw_xylem_display_screens() == 2);
    CHECK(jw_xylem_display_set_screens(1) == 0);
    WAIT_FOR(jw_xylem_display_screens() == 1);

    /* Colour temperature. An image whose info has no "temperature=" line:
       not offered, and sets never reach the script. */
    expect_no_temperature();
    CHECK(!t_has("log", "temperature"));

    /* Offered: info carries temperature= (after temperature-applied= and an
       unknown key), kept without re-running the script on every read. */
    t_write("temp-offered", "");
    t_write("temp-applied", "5500\n");
    t_write("temp-chosen", "5500\n");
    CHECK(jw_xylem_display_temperature_offered());
    CHECK(jw_xylem_display_temperature() == 5500);
    t_write("log", "");
    t_write("temp-chosen", "7000\n");
    CHECK(jw_xylem_display_temperature() == 5500);
    CHECK(t_read("log")[0] == '\0');

    /* Set succeeds synchronously and updates the cached value. */
    CHECK(jw_xylem_display_set_temperature(5000) == 0);
    CHECK(t_has("log", "temperature 5000"));
    CHECK(t_has("temp-chosen", "5000"));
    CHECK(jw_xylem_display_temperature() == 5000);
    CHECK(jw_xylem_display_set_temperature(6500) == 0);
    CHECK(jw_xylem_display_temperature() == 6500);

    /* Set failing leaves the cached value unchanged. */
    t_write("temp-refuse", "");
    CHECK(jw_xylem_display_set_temperature(4500) == -1);
    CHECK(t_has("log", "temperature 4500"));
    CHECK(jw_xylem_display_temperature() == 6500);
    CHECK(unlink(t_path("temp-refuse")) == 0);

    printf("xylem-display-test: ok\n");
    return 0;
}

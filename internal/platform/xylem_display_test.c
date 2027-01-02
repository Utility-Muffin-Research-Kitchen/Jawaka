/* The OS's display script as Leaf uses it (xylem_display.c), against a fake one. */
#include "internal/platform/xylem_display.h"
#include "internal/platform/xylem_test_util.h"

#include <limits.h>
#include <signal.h>
#include <sys/wait.h>

static const char fake[] =
    "#!/bin/sh\n"
    "echo \"$*\" >> $T/log\n"
    /* jawakad starts another launcher as soon as Weston is back. */
    "new_launcher() { [ ! -e $T/launcher-after ] || cat $T/launcher-after > $T/launcher; }\n"
    "case \"$1\" in\n"
    "rates) cat $T/rates ;;\n"
    "rate) echo $2 > $T/display-rate; new_launcher ;;\n"
    "info)\n"
    "  [ ! -e $T/info ] || { cat $T/info; exit 0; }\n"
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
    "restart) cat $T/screens-chosen > $T/display-screens; new_launcher ;;\n"
    "hdmi)\n"
    "  [ $# -eq 1 ] && { cat $T/hdmi-chosen; exit 0; }\n"
    "  [ ! -e $T/hdmi-refuse ] || { echo 'xylem-display: hdmi: off, tv or both' >&2; exit 1; }\n"
    "  echo $2 > $T/hdmi-chosen\n"
    "  [ ! -e $T/hdmi-not-taken ] || { echo 'xylem-display: not taken' >&2; exit 1; }\n"
    "  ;;\n"
    /* Slow enough for the next word to come while one is being taken. */
    "hdmi-picture)\n"
    "  echo \"start $2\" >> $T/picture-log\n"
    "  sleep 0.2\n"
    "  [ ! -e $T/picture-refuse ] || {\n"
    "    n=$(cat $T/picture-refuse); n=${n:-1}\n"
    "    if [ $n -gt 1 ]; then echo $((n - 1)) > $T/picture-refuse; else rm $T/picture-refuse; fi\n"
    "    echo 'refused' >> $T/picture-log\n"
    "    echo \"xylem-display: Weston didn't take it\" >&2; exit 1\n"
    "  }\n"
    "  echo \"end $2\" >> $T/picture-log\n"
    "  ;;\n"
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

/* The HDMI keys of leaf-contracts' `display-info` fixtures
   (contracts/xylem-os/fixtures.json), by their names there. */
static const struct {
    const char *name;
    const char *info;
    int choice;               /* -1 = not offered */
    const char *active_line;  /* /run/xylem/display/hdmi-active then; NULL = no file */
    jw_xylem_hdmi_now now;
    int panel_hz, client_rate;   /* `running`, and the rate its programs get */
} hdmi_fixtures[] = {
    { "three-rates", "rates=60 100 120\nrate=120\nrunning=120\n", -1, NULL, { 0 }, 120, 120 },
    { "no-choice", "rates=\nrate=\nrunning=\n", -1, NULL, { 0 }, -1, -1 },
    { "hdmi-no-tv",
      "rates=60 100 120\nrate=60\nrunning=60\ntemperature=6500\ntemperature-applied=\n"
      "hdmi=tv\nhdmi-connected=0\nhdmi-active=off\nhdmi-mode=\nhdmi-picture=on\n",
      JW_XYLEM_HDMI_TV, "off\n", { 0 }, 60, 60 },
    { "hdmi-tv-alone",
      "rates=60 100 120\nrate=120\nrunning=120\ntemperature=6500\ntemperature-applied=\n"
      "hdmi=tv\nhdmi-connected=1\nhdmi-active=tv\nhdmi-mode=1280x720@60\nhdmi-picture=on\n",
      JW_XYLEM_HDMI_TV, "tv 1280x720@60\n", { JW_XYLEM_HDMI_TV, 1280, 720, 60 }, 120, 60 },
    { "hdmi-both",
      "rates=60 100 120\nrate=120\nrunning=120\ntemperature=6500\ntemperature-applied=\n"
      "hdmi=both\nhdmi-connected=1\nhdmi-active=both\nhdmi-mode=1280x720@60\nhdmi-picture=on\n",
      JW_XYLEM_HDMI_BOTH, "both 1280x720@60\n", { JW_XYLEM_HDMI_BOTH, 1280, 720, 60 }, 120, 120 },
    { "hdmi-off",
      "rates=60 100 120\nrate=60\nrunning=60\ntemperature=6500\ntemperature-applied=\n"
      "hdmi=off\nhdmi-connected=0\nhdmi-active=off\nhdmi-mode=\nhdmi-picture=on\n",
      JW_XYLEM_HDMI_OFF, "off\n", { 0 }, 60, 60 },
    { "hdmi-tv-not-usable",
      "rates=60 100 120\nrate=60\nrunning=60\ntemperature=6500\ntemperature-applied=\n"
      "hdmi=tv\nhdmi-connected=1\nhdmi-active=off\nhdmi-mode=\nhdmi-picture=on\n",
      JW_XYLEM_HDMI_TV, "off\n", { 0 }, 60, 60 },
    { "hdmi-choice-ahead",
      "rates=60 100 120\nrate=60\nrunning=60\ntemperature=6500\ntemperature-applied=\n"
      "hdmi=both\nhdmi-connected=1\nhdmi-active=tv\nhdmi-mode=1280x720@60\nhdmi-picture=on\n",
      JW_XYLEM_HDMI_BOTH, "tv 1280x720@60\n", { JW_XYLEM_HDMI_TV, 1280, 720, 60 }, 60, 60 },
    { "hdmi-other-mode",
      "rates=60 100 120\nrate=60\nrunning=60\ntemperature=6500\ntemperature-applied=\n"
      "hdmi=tv\nhdmi-connected=1\nhdmi-active=tv\nhdmi-mode=1920x1080@50\nhdmi-picture=on\n",
      JW_XYLEM_HDMI_TV, "tv 1920x1080@50\n", { JW_XYLEM_HDMI_TV, 1920, 1080, 50 }, 60, 50 },
    { "hdmi-picture-off",
      "rates=60 100 120\nrate=60\nrunning=60\ntemperature=6500\ntemperature-applied=\n"
      "hdmi=tv\nhdmi-connected=1\nhdmi-active=tv\nhdmi-mode=1280x720@60\nhdmi-picture=off\n",
      JW_XYLEM_HDMI_TV, "tv 1280x720@60\n", { JW_XYLEM_HDMI_TV, 1280, 720, 60 }, 60, 60 },
    { "hdmi-picture-off-tv-gone",
      "rates=60 100 120\nrate=60\nrunning=60\ntemperature=6500\ntemperature-applied=\n"
      "hdmi=tv\nhdmi-connected=0\nhdmi-active=off\nhdmi-mode=\nhdmi-picture=off\n",
      JW_XYLEM_HDMI_TV, "off\n", { 0 }, 60, 60 },
    /* The OS's bug: no choice Leaf knows how to show. */
    { "hdmi-unknown-choice",
      "rates=60 100 120\nrate=60\nrunning=60\ntemperature=6500\ntemperature-applied=\n"
      "hdmi=mirror\nhdmi-connected=1\nhdmi-active=both\nhdmi-mode=1280x720@60\nhdmi-picture=on\n",
      -1, "both 1280x720@60\n", { JW_XYLEM_HDMI_BOTH, 1280, 720, 60 }, 60, 60 },
};

static bool same_now(const jw_xylem_hdmi_now *a, const jw_xylem_hdmi_now *b) {
    return a->active == b->active && a->width == b->width && a->height == b->height &&
           a->hz == b->hz;
}

/* Each in a child, as above. */
static void check_hdmi_fixtures(void) {
    for (size_t i = 0; i < sizeof(hdmi_fixtures) / sizeof(hdmi_fixtures[0]); i++) {
        t_write("info", hdmi_fixtures[i].info);
        (void)unlink(t_path("hdmi-active"));
        if (hdmi_fixtures[i].active_line) {
            t_write("hdmi-active", hdmi_fixtures[i].active_line);
        }
        t_write("picture-log", "");
        pid_t pid = fork();
        CHECK(pid >= 0);
        if (pid == 0) {
            jw_xylem_hdmi_now now;
            CHECK(jw_xylem_display_hdmi_offered() == (hdmi_fixtures[i].choice >= 0));
            CHECK(jw_xylem_display_hdmi() == hdmi_fixtures[i].choice);
            jw_xylem_display_hdmi_now(&now);
            CHECK(same_now(&now, &hdmi_fixtures[i].now));
            CHECK(jw_xylem_hdmi_frame_rate(&now, hdmi_fixtures[i].panel_hz) ==
                  hdmi_fixtures[i].client_rate);
            CHECK(jw_xylem_display_tv_alone() ==
                  (hdmi_fixtures[i].now.active == JW_XYLEM_HDMI_TV));
            /* A picture left off is turned on at a start, once. */
            bool was_off = strstr(hdmi_fixtures[i].info, "hdmi-picture=off") != NULL;
            for (int start = 0; start < 2; start++) {
                jw_xylem_display_recover_picture();
                CHECK(jw_xylem_display_settle_picture(5000));
                CHECK(strcmp(t_read("picture-log"),
                             was_off ? "start on\nend on\n" : "") == 0);
            }
            _exit(0);
        }
        int status = 0;
        CHECK(waitpid(pid, &status, 0) == pid);
        if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
            fprintf(stderr, "fixture %s\n", hdmi_fixtures[i].name);
            exit(1);
        }
    }
    CHECK(unlink(t_path("info")) == 0);
}

static void check_no_picture(void) {
    /* Not offered: the script isn't asked. */
    t_write("picture-log", "");
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        CHECK(!jw_xylem_display_hdmi_offered());
        jw_xylem_display_set_picture(false);
        jw_xylem_display_set_picture(true);
        CHECK(jw_xylem_display_settle_picture(0));
        t_nap(300);
        CHECK(t_read("picture-log")[0] == '\0');
        _exit(0);
    }
    int status = 0;
    CHECK(waitpid(pid, &status, 0) == pid);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

/* On an image with HDMI. The caller never waits, and the script never runs
   twice at once. */
static void check_picture_order(void) {
    t_write("picture-log", "");
    CHECK(jw_xylem_display_settle_picture(0));   /* nothing asked yet */
    long long t0 = t_ms();
    jw_xylem_display_set_picture(false);
    CHECK(!jw_xylem_display_settle_picture(20));
    CHECK(t_ms() - t0 < 150);
    WAIT_FOR(t_has("picture-log", "start off"));

    /* Three more while the first is being taken: only the last is asked. */
    t0 = t_ms();
    jw_xylem_display_set_picture(true);
    jw_xylem_display_set_picture(false);
    jw_xylem_display_set_picture(true);
    CHECK(t_ms() - t0 < 100);
    CHECK(jw_xylem_display_settle_picture(5000));
    CHECK(strcmp(t_read("picture-log"), "start off\nend off\nstart on\nend on\n") == 0);

    /* A last word like the one being taken still comes last. */
    t_write("picture-log", "");
    jw_xylem_display_set_picture(false);
    WAIT_FOR(t_has("picture-log", "start off"));
    jw_xylem_display_set_picture(true);
    jw_xylem_display_set_picture(false);
    CHECK(jw_xylem_display_settle_picture(5000));
    CHECK(strcmp(t_read("picture-log"), "start off\nend off\nstart off\nend off\n") == 0);

    /* Every word goes to the OS, also one it had: a compositor that started
       again in between has the picture on. */
    t_write("picture-log", "");
    jw_xylem_display_set_picture(false);
    CHECK(jw_xylem_display_settle_picture(5000));
    CHECK(strcmp(t_read("picture-log"), "start off\nend off\n") == 0);

    /* Not taken: tried again. */
    t_write("picture-log", "");
    t_write("picture-refuse", "");
    jw_xylem_display_set_picture(true);
    CHECK(jw_xylem_display_settle_picture(5000));
    CHECK(strcmp(t_read("picture-log"), "start on\nrefused\nstart on\nend on\n") == 0);

    /* Not taken, and another word meanwhile: that one, with no wait. */
    t_write("picture-log", "");
    t_write("picture-refuse", "");
    jw_xylem_display_set_picture(false);
    WAIT_FOR(t_has("picture-log", "refused"));
    t0 = t_ms();
    jw_xylem_display_set_picture(true);
    CHECK(jw_xylem_display_settle_picture(5000));
    CHECK(t_ms() - t0 < 900);
    CHECK(strcmp(t_read("picture-log"), "start off\nrefused\nstart on\nend on\n") == 0);

    /* On, not taken five times: asked until it is, the TV being perhaps the
       only screen. */
    t_write("picture-log", "");
    t_write("picture-refuse", "5");
    jw_xylem_display_set_picture(true);
    CHECK(jw_xylem_display_settle_picture(10000));
    CHECK(strcmp(t_read("picture-log"),
                 "start on\nrefused\nstart on\nrefused\nstart on\nrefused\n"
                 "start on\nrefused\nstart on\nrefused\nstart on\nend on\n") == 0);

    /* Off, not taken: given up after three, as before. */
    t_write("picture-log", "");
    t_write("picture-refuse", "5");
    jw_xylem_display_set_picture(false);
    CHECK(jw_xylem_display_settle_picture(10000));
    CHECK(strcmp(t_read("picture-log"),
                 "start off\nrefused\nstart off\nrefused\nstart off\nrefused\n") == 0);
    (void)unlink(t_path("picture-refuse"));
}

static void check_hdmi(void) {
    jw_xylem_hdmi_now now;

    /* Not offered (the fake's own info has no hdmi= line): never a set. */
    t_write("log", "");
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        CHECK(!jw_xylem_display_hdmi_offered());
        CHECK(jw_xylem_display_set_hdmi(JW_XYLEM_HDMI_TV) == -1);
        _exit(0);
    }
    int status = 0;
    CHECK(waitpid(pid, &status, 0) == pid);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    CHECK(!t_has("log", "hdmi"));

    check_hdmi_fixtures();
    check_no_picture();
    t_write("log", "");

    /* The file, where no fixture goes: junk is off, a TV with no mode is
       still a TV. */
    t_write("hdmi-active", "");
    jw_xylem_display_hdmi_now(&now);
    CHECK(now.active == JW_XYLEM_HDMI_OFF && now.hz == 0);
    t_write("hdmi-active", "tvs 1280x720@60\n");
    CHECK(!jw_xylem_display_tv_alone());
    t_write("hdmi-active", "tv\n");
    jw_xylem_display_hdmi_now(&now);
    CHECK(now.active == JW_XYLEM_HDMI_TV && now.width == 0 && now.hz == 0);
    CHECK(jw_xylem_display_tv_alone());
    CHECK(jw_xylem_hdmi_frame_rate(&now, 120) == 120);   /* no rate to give instead */

    /* Choosing: the script's words, and the choice kept from then on. */
    t_write("info", hdmi_fixtures[2].info);
    CHECK(jw_xylem_display_hdmi() == JW_XYLEM_HDMI_TV);
    CHECK(jw_xylem_display_set_hdmi(3) == -1);
    CHECK(jw_xylem_display_set_hdmi(-1) == -1);
    CHECK(!t_has("log", "hdmi"));
    CHECK(jw_xylem_display_set_hdmi(JW_XYLEM_HDMI_BOTH) == 0);
    CHECK(t_has("log", "hdmi both"));
    CHECK(jw_xylem_display_hdmi() == JW_XYLEM_HDMI_BOTH);
    CHECK(jw_xylem_display_set_hdmi(JW_XYLEM_HDMI_OFF) == 0);
    CHECK(t_has("log", "hdmi off"));
    CHECK(jw_xylem_display_hdmi() == JW_XYLEM_HDMI_OFF);

    /* Refused: nothing changed. Kept, but the compositor didn't take it: a
       failure too, and the choice is what the OS now has. */
    t_write("hdmi-refuse", "");
    CHECK(jw_xylem_display_set_hdmi(JW_XYLEM_HDMI_TV) == -1);
    CHECK(jw_xylem_display_hdmi() == JW_XYLEM_HDMI_OFF);
    CHECK(unlink(t_path("hdmi-refuse")) == 0);
    t_write("hdmi-not-taken", "");
    CHECK(jw_xylem_display_set_hdmi(JW_XYLEM_HDMI_TV) == -1);
    CHECK(jw_xylem_display_hdmi() == JW_XYLEM_HDMI_TV);
}

/* A process to stand in for a launcher. */
static pid_t start_launcher(void) {
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        for (;;) pause();
    }
    return pid;
}

/* Only the launcher that ran when the restart began is ended: one that jawakad
   started on the new Weston in the meantime stays. */
static void check_launcher_ended(int (*restart)(int), int value) {
    pid_t old = start_launcher();
    pid_t new = start_launcher();
    char text[32];
    snprintf(text, sizeof(text), "%d\n", (int)new);
    t_write("launcher-after", text);
    snprintf(text, sizeof(text), "%d\n", (int)old);
    t_write("launcher", text);
    CHECK(restart(value) == 0);
    int status = 0;
    CHECK(waitpid(old, &status, 0) == old);
    CHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);
    t_nap(200);
    CHECK(waitpid(new, &status, WNOHANG) == 0);
    CHECK(kill(new, SIGKILL) == 0);
    CHECK(waitpid(new, &status, 0) == new);
    CHECK(unlink(t_path("launcher-after")) == 0);
    CHECK(unlink(t_path("launcher")) == 0);
}

/* In a child: what the OS answered is kept for the process's life. */
static void in_child(void (*part)(void)) {
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        part();
        _exit(0);
    }
    int status = 0;
    CHECK(waitpid(pid, &status, 0) == pid);
    CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

static void check_screens(void) {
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
    long long t0 = t_ms();
    CHECK(jw_xylem_display_set_screens(2) == 0);
    CHECK(t_ms() - t0 < 1000);
    CHECK(t_has("screens-chosen", "2"));
    WAIT_FOR(t_has("log", "restart"));
    WAIT_FOR(jw_xylem_display_screens() == 2);
    CHECK(jw_xylem_display_set_screens(1) == 0);
    WAIT_FOR(jw_xylem_display_screens() == 1);
    check_launcher_ended(jw_xylem_display_set_screens, 2);
    WAIT_FOR(jw_xylem_display_screens() == 2);
}

static void check_temperature(void) {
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
}

/* A start's three questions are one run of the script. */
static void check_info_once(void) {
    t_write("info", "screens=1\ntemperature=5000\nhdmi=both\nhdmi-picture=on\n");
    t_write("log", "");
    CHECK(jw_xylem_display_temperature() == 5000);
    CHECK(jw_xylem_display_screens_offered());
    CHECK(jw_xylem_display_hdmi() == JW_XYLEM_HDMI_BOTH);
    CHECK(strcmp(t_read("log"), "info\n") == 0);
    CHECK(unlink(t_path("info")) == 0);
}

/* No answer to one question: the next one asks again. */
static void check_info_again(void) {
    CHECK(rename(t_path("xylem-display"), t_path("away")) == 0);
    CHECK(!jw_xylem_display_temperature_offered());
    CHECK(rename(t_path("away"), t_path("xylem-display")) == 0);
    t_write("info", "hdmi=tv\n");
    CHECK(jw_xylem_display_hdmi() == JW_XYLEM_HDMI_TV);
    CHECK(unlink(t_path("info")) == 0);
}

int main(void) {
    t_init();
    CHECK(chdir(t_dir) == 0);
    setenv("LEAF_XYLEM_DISPLAY", t_path("xylem-display"), 1);
    setenv("LEAF_XYLEM_DISPLAY_RATE", t_path("display-rate"), 1);
    setenv("LEAF_XYLEM_DISPLAY_SCREENS", t_path("display-screens"), 1);
    setenv("LEAF_XYLEM_DISPLAY_HDMI_ACTIVE", t_path("hdmi-active"), 1);

    /* One screen or two, and colour temperature: no script means no choice. */
    expect_one_screen();
    expect_no_temperature();

    /* An image without the script, and no rate file. */
    expect_no_choice(NULL);
    CHECK(jw_xylem_display_rate() == -1);

    t_script("xylem-display", fake);
    t_script("pidof", "#!/bin/sh\n[ \"$1\" = jawaka-launcher ] && cat $T/launcher 2> /dev/null\n");
    {
        char path[PATH_MAX];
        const char *was = getenv("PATH");
        snprintf(path, sizeof(path), "%s:%s", t_dir, was ? was : "/usr/bin:/bin");
        setenv("PATH", path, 1);
    }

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
    check_launcher_ended(jw_xylem_display_set, 120);
    CHECK(jw_xylem_display_rate() == 120);

    /* The answer is kept: a changed table is not asked again. */
    t_write("rates", "60\n");
    CHECK(jw_xylem_display_offers(120));

    /* One screen or two. A device with one panel to use: info has no
       "screens=" line, and nothing is ever asked of the script. */
    expect_one_screen();
    CHECK(!t_has("log", "screens"));
    CHECK(!t_has("log", "restart"));

    in_child(check_screens);

    /* Colour temperature. An image whose info has no "temperature=" line:
       not offered, and sets never reach the script. */
    expect_no_temperature();
    CHECK(!t_has("log", "temperature"));

    in_child(check_temperature);
    in_child(check_info_once);
    in_child(check_info_again);
    check_hdmi();
    check_picture_order();

    printf("xylem-display-test: ok\n");
    return 0;
}

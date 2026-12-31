/* The OS's USB/ADB script as Settings calls it (xylem_adb.c), against a fake one. */
#include "internal/platform/xylem_adb.h"
#include "internal/platform/xylem_test_util.h"

#include <errno.h>
#include <fcntl.h>
#include <sys/wait.h>

static const char fake[] =
    "#!/bin/sh\n"
    "T=${0%/*}\n"   /* not from the environment, which it gets a clean one of */
    "printf '%s\\n' \"$*\" >> \"$T/log\"\n"
    "case \"$#:$1:$2\" in\n"
    "2:adb:status)\n"
    "    if [ -f \"$T/hang\" ]; then\n"
    "        exec sleep 30\n"
    "    fi\n"
    "    cat \"$T/status\"\n"
    "    exit $(cat \"$T/rc\" 2>/dev/null || echo 0)\n"
    "    ;;\n"
    "2:adb:on|2:adb:off)\n"
    "    echo \"${LEAF_XYLEM_USB:-clean} $PATH\" > \"$T/env\"\n"
    "    ls -l /proc/$$/fd > \"$T/fds\"\n"
    "    if [ -f \"$T/err\" ]; then\n"
    "        cat \"$T/err\" >&2\n"
    "    fi\n"
    "    exit $(cat \"$T/rc\" 2>/dev/null || echo 0)\n"
    "    ;;\n"
    "*)\n"
    "    exit 2\n"
    "    ;;\n"
    "esac\n";

int main(void) {
    t_init();
    CHECK(chdir(t_dir) == 0);
    setenv("LEAF_XYLEM_USB", t_path("xylem-usb"), 1);

    /* An image without the script. */
    CHECK(!jw_xylem_adb_available());
    CHECK(jw_xylem_adb_status() == -1);
    CHECK(jw_xylem_adb_set(true) == -1);
    CHECK(jw_xylem_adb_set(false) == -1);

    t_script("xylem-usb", fake);
    CHECK(jw_xylem_adb_available());

    /* Plain on and off answers. */
    t_write("status", "on\n");
    CHECK(jw_xylem_adb_status() == 1);

    t_write("status", "off\n");
    CHECK(jw_xylem_adb_status() == 0);

    /* Trailing CR, spaces and tabs on the first line are trimmed. */
    t_write("status", "on\r\n");
    CHECK(jw_xylem_adb_status() == 1);

    t_write("status", "off   \t\r\n");
    CHECK(jw_xylem_adb_status() == 0);

    t_write("status", "on  ");
    CHECK(jw_xylem_adb_status() == 1);

    /* Any other word or empty output is unknown. */
    t_write("status", "maybe\n");
    CHECK(jw_xylem_adb_status() == -1);

    t_write("status", "on extra\n");
    CHECK(jw_xylem_adb_status() == -1);

    t_write("status", "");
    CHECK(jw_xylem_adb_status() == -1);

    /* A nonzero exit is not believed even when stdout said on. */
    t_write("status", "on\n");
    t_write("rc", "1\n");
    CHECK(jw_xylem_adb_status() == -1);
    CHECK(unlink(t_path("rc")) == 0);

    /* set passes exactly "adb on" and "adb off". */
    CHECK(unlink(t_path("log")) == 0);
    int held = open(t_path("held-by-leaf"), O_WRONLY | O_CREAT, 0600);
    CHECK(held >= 0);
    CHECK(jw_xylem_adb_set(true) == 0);
    CHECK(strcmp(t_read("log"), "adb on\n") == 0);

    /* The daemon `on` starts gets none of Leaf's variables. */
    CHECK(strcmp(t_read("env"), "clean /usr/sbin:/usr/bin:/sbin:/bin\n") == 0);

    /* Nor any file Leaf has open: it would keep the SD card busy. */
    CHECK(strstr(t_read("fds"), "xylem-usb") != NULL);
    CHECK(strstr(t_read("fds"), "held-by-leaf") == NULL);
    CHECK(close(held) == 0);

    CHECK(unlink(t_path("log")) == 0);
    CHECK(jw_xylem_adb_set(false) == 0);
    CHECK(strcmp(t_read("log"), "adb off\n") == 0);

    /* set fails when the script exits 1 with a message on stderr. */
    t_write("err", "USB storage mode is active\nsecond line\n");
    t_write("rc", "1\n");
    CHECK(jw_xylem_adb_set(true) == -1);
    CHECK(unlink(t_path("err")) == 0);
    CHECK(unlink(t_path("rc")) == 0);

    /* A status that runs past its 2 s limit is killed and reaped. */
    t_write("hang", "1\n");
    CHECK(jw_xylem_adb_status() == -1);
    errno = 0;
    CHECK(waitpid(-1, NULL, WNOHANG) == -1 && errno == ECHILD);
    CHECK(unlink(t_path("hang")) == 0);

    printf("xylem-adb-test: ok\n");
    return 0;
}

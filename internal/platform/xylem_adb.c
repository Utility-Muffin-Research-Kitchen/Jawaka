/* The OS's USB/ADB script; see xylem_adb.h. */
#define _GNU_SOURCE   /* pipe2, posix_spawn_file_actions_addclosefrom_np */

#include "internal/platform/xylem_adb.h"

#include "internal/core/log.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define JW_XYLEM_USB_BIN        "/usr/sbin/xylem-usb"
#define JW_XYLEM_ADB_STATUS_MS  2000
#define JW_XYLEM_ADB_SET_MS     15000

static const char *jw__adb_bin(void) {
    const char *path = getenv("LEAF_XYLEM_USB");
    return path && path[0] == '/' ? path : JW_XYLEM_USB_BIN;
}

static long long jw__adb_now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (long long)ts.tv_sec * 1000LL + (long long)(ts.tv_nsec / 1000000L);
}

/* Keep the first line of `text` and drop trailing CR, spaces and tabs. */
static void jw__adb_first_line(char *text) {
    size_t len = strcspn(text, "\n");
    text[len] = '\0';
    while (len > 0 && (text[len - 1] == '\r' || text[len - 1] == ' ' ||
                       text[len - 1] == '\t')) {
        text[--len] = '\0';
    }
}

/* Run `xylem-usb adb <verb>`, reading its stderr when `want_stderr` is set or
   stdout otherwise into `buf`. False when the script is missing, fails or
   takes longer than `timeout_ms`. Kills and reaps the child on timeout. */
static bool jw__adb_run(const char *verb, bool want_stderr, int timeout_ms,
                        char *buf, size_t size, bool *out_timed_out) {
    buf[0] = '\0';
    if (out_timed_out) {
        *out_timed_out = false;
    }
    const char *bin = jw__adb_bin();
    if (access(bin, X_OK) != 0) {
        return false;
    }
    int fds[2];
    if (pipe2(fds, O_CLOEXEC) != 0) {
        return false;
    }
    char *argv[] = { (char *)"xylem-usb", (char *)"adb", (char *)verb, NULL };
    posix_spawn_file_actions_t fa;
    if (posix_spawn_file_actions_init(&fa) != 0) {
        close(fds[0]);
        close(fds[1]);
        return false;
    }
    posix_spawn_file_actions_adddup2(&fa, fds[1],
                                     want_stderr ? STDERR_FILENO : STDOUT_FILENO);
    posix_spawn_file_actions_addopen(&fa, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&fa, want_stderr ? STDOUT_FILENO : STDERR_FILENO,
                                     "/dev/null", O_WRONLY, 0);
    /* `on` starts a daemon that outlives Leaf, so no file of ours stays open in
       it: one open for writing, or deleted since, would keep the SD card busy
       at the next shutdown. */
#if defined(__GLIBC__) && (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 34))
    posix_spawn_file_actions_addclosefrom_np(&fa, STDERR_FILENO + 1);
#endif
    pid_t pid = -1;
    /* The daemon hands its environment to every adb shell, so Leaf's own
       variables stay out of it. */
    char *env[] = { (char *)"PATH=/usr/sbin:/usr/bin:/sbin:/bin", NULL };
    int rc = posix_spawn(&pid, bin, &fa, NULL, argv, env);
    posix_spawn_file_actions_destroy(&fa);
    close(fds[1]);
    if (rc != 0) {
        close(fds[0]);
        return false;
    }

    size_t used = 0;
    long long deadline = jw__adb_now_ms() + timeout_ms;
    bool timed_out = false;
    for (;;) {
        long long left = deadline - jw__adb_now_ms();
        if (left <= 0) {
            timed_out = true;
            break;
        }
        struct pollfd p = { .fd = fds[0], .events = POLLIN };
        int ready = poll(&p, 1, (int)left);
        if (ready < 0 && errno == EINTR) {
            continue;
        }
        if (ready <= 0) {
            timed_out = ready == 0;
            break;
        }
        char chunk[256];
        ssize_t got = read(fds[0], chunk, sizeof(chunk));
        if (got < 0 && errno == EINTR) {
            continue;
        }
        if (got <= 0) {
            break;
        }
        size_t take = (size_t)got < size - 1 - used ? (size_t)got : size - 1 - used;
        memcpy(buf + used, chunk, take);
        used += take;
    }
    buf[used] = '\0';
    close(fds[0]);
    if (timed_out) {
        (void)kill(pid, SIGKILL);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    if (out_timed_out) {
        *out_timed_out = timed_out;
    }
    return !timed_out && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

bool jw_xylem_adb_available(void) {
    return access(jw__adb_bin(), X_OK) == 0;
}

int jw_xylem_adb_status(void) {
    char text[256];
    bool timed_out = false;
    if (!jw__adb_run("status", false, JW_XYLEM_ADB_STATUS_MS,
                     text, sizeof(text), &timed_out)) {
        if (jw_xylem_adb_available()) {
            jw_log_warn("adb: %s adb status %s", jw__adb_bin(),
                        timed_out ? "timed out" : "failed");
        }
        return -1;
    }
    jw__adb_first_line(text);
    if (strcmp(text, "on") == 0) {
        return 1;
    }
    if (strcmp(text, "off") == 0) {
        return 0;
    }
    jw_log_warn("adb: %s adb status answered \"%s\"", jw__adb_bin(), text);
    return -1;
}

int jw_xylem_adb_set(bool on) {
    const char *verb = on ? "on" : "off";
    if (!jw_xylem_adb_available()) {
        return -1;
    }
    char err[256];
    bool timed_out = false;
    if (!jw__adb_run(verb, true, JW_XYLEM_ADB_SET_MS,
                     err, sizeof(err), &timed_out)) {
        jw__adb_first_line(err);
        if (err[0]) {
            jw_log_warn("adb: %s adb %s failed: %s", jw__adb_bin(), verb, err);
        } else {
            jw_log_warn("adb: %s adb %s %s", jw__adb_bin(), verb,
                        timed_out ? "timed out" : "failed");
        }
        return -1;
    }
    jw_log_info("adb: turned %s", verb);
    return 0;
}

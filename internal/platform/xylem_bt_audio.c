/* Bluetooth audio on xylem; see xylem_bt_audio.h. */
#define _GNU_SOURCE   /* pipe2, close_range */

#include "internal/platform/xylem_bt_audio.h"

#include "internal/core/log.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

#ifndef JW_XYLEM_BT_ADAPTER
#define JW_XYLEM_BT_ADAPTER "/sys/class/bluetooth/hci0"
#endif
#define JW_XYLEM_BT_SINK_PREFIX "bluez_sink."
#define JW_XYLEM_BT_SINK_MAX 160
/* Sinks for an output that comes and goes, and PulseAudio's own stand-in for
   none: never the board's. */
static bool jw__bta_guest_sink(const char *name) {
    return strcmp(name, "leaf_usb") == 0 || strcmp(name, "leaf_hdmi") == 0 ||
           strcmp(name, "auto_null") == 0;
}
#define JW_XYLEM_PACTL_TIMEOUT_MS 1500
#ifndef JW_XYLEM_BT_ADAPTER_CHECK_MS
#define JW_XYLEM_BT_ADAPTER_CHECK_MS 1000
#endif
/* pactl needs a moment to subscribe; a sink that comes in that window is only
   found by looking again. */
#ifndef JW_XYLEM_BT_SETTLE_MS
#define JW_XYLEM_BT_SETTLE_MS 2000
#endif
/* PulseAudio down, or gone for a moment. */
#ifndef JW_XYLEM_BT_RETRY_MS
#define JW_XYLEM_BT_RETRY_MS 5000
#endif

static pid_t s_sub_pid = -1;
static int s_sub_fd = -1;
static long long s_sub_retry_ms = 0;
static bool s_sub_warned = false;
static char s_line[128];             /* the event line being read */
static size_t s_line_len = 0;
static bool s_dirty = false;         /* the sinks have to be listed again */
static long long s_settle_ms = 0;    /* ... at this time; 0 none */
static bool s_adapter = false;
static long long s_adapter_next_ms = 0;
static char s_sink[JW_XYLEM_BT_SINK_MAX];   /* the headset's, "" none */

static long long jw__bta_now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (long long)ts.tv_sec * 1000LL + (long long)(ts.tv_nsec / 1000000L);
}

/* Run pactl and read what it prints, with a deadline: a PulseAudio that does
   not answer must not stop the daemon's loop. The length, or -1. */
static int jw__bta_pactl(char *out, size_t out_size, const char *a, const char *b,
                         const char *c) {
    const char *argv[] = { "pactl", a, b, c, NULL };
    int fds[2];
    out[0] = '\0';
    if (pipe2(fds, O_CLOEXEC) != 0) {
        return -1;
    }
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, fds[1], STDOUT_FILENO);
    posix_spawn_file_actions_addopen(&fa, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
    pid_t pid = -1;
    int rc = posix_spawnp(&pid, "pactl", &fa, NULL, (char *const *)argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    close(fds[1]);
    if (rc != 0) {
        close(fds[0]);
        return -1;
    }
    size_t len = 0;
    bool late = false;
    long long deadline = jw__bta_now_ms() + JW_XYLEM_PACTL_TIMEOUT_MS;
    for (;;) {
        long long left = deadline - jw__bta_now_ms();
        struct pollfd pfd = { .fd = fds[0], .events = POLLIN };
        int ready = left > 0 ? poll(&pfd, 1, (int)left) : 0;
        if (ready < 0 && errno == EINTR) {
            continue;
        }
        if (ready <= 0) {
            late = true;
            break;
        }
        char spill[256];
        bool full = len + 1 >= out_size;
        ssize_t got = full ? read(fds[0], spill, sizeof(spill))
                           : read(fds[0], out + len, out_size - 1 - len);
        if (got < 0 && errno == EINTR) {
            continue;
        }
        if (got <= 0) {
            break;
        }
        len += full ? 0 : (size_t)got;
    }
    out[len] = '\0';
    close(fds[0]);
    if (late) {
        (void)kill(pid, SIGKILL);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    return !late && WIFEXITED(status) && WEXITSTATUS(status) == 0 ? (int)len : -1;
}

/* Column `n` (from 0) of a tab-separated `pactl list short` line, as a word of
   its own: a sink's name, a stream's number. */
static bool jw__bta_column(const char *line, int n, char *out, size_t out_size) {
    while (n-- > 0) {
        line = strchr(line, '\t');
        if (!line) {
            return false;
        }
        line++;
    }
    size_t len = strcspn(line, "\t\r\n");
    if (len == 0 || len >= out_size) {
        return false;
    }
    memcpy(out, line, len);
    out[len] = '\0';
    return out[0] != '-';   /* never an option */
}

/* The headset's sink ("" none) and the board's first one, either may be NULL.
   -1 when PulseAudio does not answer. */
static int jw__bta_sinks(char *headset, char *board, size_t size) {
    char list[4096];
    if (headset) headset[0] = '\0';
    if (board) board[0] = '\0';
    if (jw__bta_pactl(list, sizeof(list), "list", "short", "sinks") < 0) {
        return -1;
    }
    char *save = NULL;
    for (char *line = strtok_r(list, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        char name[JW_XYLEM_BT_SINK_MAX];
        if (!jw__bta_column(line, 1, name, sizeof(name))) {
            continue;
        }
        bool bluez = strncmp(name, JW_XYLEM_BT_SINK_PREFIX,
                             strlen(JW_XYLEM_BT_SINK_PREFIX)) == 0;
        /* The newest headset is listed last. */
        if (bluez && headset) {
            snprintf(headset, size, "%s", name);
        } else if (!bluez && board && !board[0] && !jw__bta_guest_sink(name)) {
            snprintf(board, size, "%s", name);
        }
    }
    return 0;
}

/* Default first: moved to the default sink, a stream follows the default from
   then on, instead of being remembered as pinned to this one. */
static int jw__bta_select(const char *sink) {
    char out[2048];
    if (jw__bta_pactl(out, sizeof(out), "set-default-sink", sink, NULL) < 0) {
        return -1;
    }
    char streams[4096];
    if (jw__bta_pactl(streams, sizeof(streams), "list", "short", "sink-inputs") < 0) {
        return 0;
    }
    char *save = NULL;
    for (char *line = strtok_r(streams, "\n", &save); line;
         line = strtok_r(NULL, "\n", &save)) {
        char id[16];
        if (jw__bta_column(line, 0, id, sizeof(id))) {
            (void)jw__bta_pactl(out, sizeof(out), "move-sink-input", id, sink);
        }
    }
    return 0;
}

void jw_xylem_bt_audio_stop(void) {
    if (s_sub_fd >= 0) {
        close(s_sub_fd);
        s_sub_fd = -1;
    }
    if (s_sub_pid > 0) {
        kill(s_sub_pid, SIGKILL);
        while (waitpid(s_sub_pid, NULL, 0) < 0 && errno == EINTR) {
        }
        s_sub_pid = -1;
    }
    s_line_len = 0;
}

static void jw__bta_start(long long now) {
    s_sub_retry_ms = now + JW_XYLEM_BT_RETRY_MS;
    int fds[2];
    if (pipe2(fds, O_CLOEXEC | O_NONBLOCK) != 0) {
        return;
    }
    pid_t pid = fork();
    if (pid < 0) {
        close(fds[0]);
        close(fds[1]);
        return;
    }
    if (pid == 0) {
        (void)prctl(PR_SET_PDEATHSIG, SIGTERM);
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDERR_FILENO);
        }
        dup2(fds[1], STDOUT_FILENO);
        (void)fcntl(STDOUT_FILENO, F_SETFL, 0);
        /* It lives on: another thread's pipe must not stay open in it. */
        (void)close_range(STDERR_FILENO + 1, ~0U, 0);
        setenv("LC_ALL", "C", 1);
        execlp("pactl", "pactl", "subscribe", (char *)NULL);
        _exit(127);
    }
    close(fds[1]);
    s_sub_pid = pid;
    s_sub_fd = fds[0];
    s_line_len = 0;
    s_dirty = true;
    s_settle_ms = now + JW_XYLEM_BT_SETTLE_MS;
}

/* "Event 'new' on sink #4". Streams (sink-input) come and go with every sound,
   and a sink changes whenever its volume does: neither is a headset. */
static void jw__bta_event(const char *line) {
    if (strstr(line, " on sink #") && !strstr(line, "'change'")) {
        s_dirty = true;
    }
}

static void jw__bta_drain(void) {
    while (s_sub_fd >= 0) {
        char buf[512];
        ssize_t got = read(s_sub_fd, buf, sizeof(buf));
        if (got < 0 && errno == EINTR) {
            continue;
        }
        if (got < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            return;
        }
        if (got <= 0) {
            /* PulseAudio went, or was never there. Its sinks went with it. */
            if (!s_sub_warned) {
                jw_log_warn("audio: pactl subscribe ended; looking for headsets every %d s",
                            JW_XYLEM_BT_RETRY_MS / 1000);
                s_sub_warned = true;
            }
            jw_xylem_bt_audio_stop();
            s_dirty = true;
            return;
        }
        s_sub_warned = false;
        for (ssize_t i = 0; i < got; i++) {
            if (buf[i] != '\n') {
                if (s_line_len + 1 < sizeof(s_line)) {
                    s_line[s_line_len++] = buf[i];
                }
                continue;
            }
            s_line[s_line_len] = '\0';
            s_line_len = 0;
            jw__bta_event(s_line);
        }
    }
}

void jw_xylem_bt_audio_tick(void) {
    long long now = jw__bta_now_ms();
    if (now >= s_adapter_next_ms) {
        s_adapter_next_ms = now + JW_XYLEM_BT_ADAPTER_CHECK_MS;
        s_adapter = access(JW_XYLEM_BT_ADAPTER, F_OK) == 0;
    }
    if (!s_adapter) {
        jw_xylem_bt_audio_stop();
        s_sink[0] = '\0';
        s_sub_retry_ms = 0;
        return;
    }
    if (s_sub_pid <= 0 && now >= s_sub_retry_ms) {
        jw__bta_start(now);
    }
    jw__bta_drain();
    if (s_settle_ms > 0 && now >= s_settle_ms) {
        s_settle_ms = 0;
        s_dirty = true;
    }
    if (s_dirty) {
        s_dirty = false;
        (void)jw__bta_sinks(s_sink, NULL, sizeof(s_sink));
    }
}

void jw_xylem_bt_audio_resync(void) {
    s_dirty = true;
    s_adapter_next_ms = 0;
}

bool jw_xylem_bt_audio_present(void) {
    return s_sink[0] != '\0';
}

int jw_xylem_bt_audio_fd(void) {
    return s_sub_fd;
}

int jw_xylem_bt_audio_route(void) {
    return s_sink[0] ? jw__bta_select(s_sink) : -1;
}

void jw_xylem_bt_audio_leave(const char *sink) {
    char board[JW_XYLEM_BT_SINK_MAX];
    if (!sink && jw__bta_sinks(NULL, board, sizeof(board)) == 0 && board[0]) {
        sink = board;
    }
    if (sink) {
        (void)jw__bta_select(sink);
    }
}

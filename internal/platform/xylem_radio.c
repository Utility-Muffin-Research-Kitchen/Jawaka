/* The OS's radio script; see xylem_radio.h. */
#define _GNU_SOURCE   /* pipe2, POSIX_SPAWN_SETSID */

#include "internal/platform/xylem_radio.h"

#include "internal/core/log.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

#define JW_XYLEM_RADIO_BIN          "/usr/sbin/xylem-radio"
#define JW_XYLEM_RADIO_STATUS_MS    2000
#define JW_XYLEM_RADIO_SWITCH_MS   30000
#define JW_XYLEM_RADIO_SUSPEND_MS   8000
#define JW_XYLEM_RADIO_RESUME_MS   60000
#define JW_XYLEM_RADIO_FRESH_MS     2000
#define JW_XYLEM_RADIO_ABSENT_MS   30000
#define JW_XYLEM_RADIO_RETRY_MS     5000

static const char *const jw__radio_names[JW_XYLEM_RADIO_COUNT] = { "wifi", "bluetooth" };

typedef struct {
    bool known;                   /* the script has been asked */
    bool seen;                    /* it once said on or off */
    jw_xylem_radio_state state;
    long long asked_ms;
    bool refreshing;
    bool switching;
    bool target;
    void (*done)(bool on);
    int result;                   /* unreported: 1 done, -1 failed */
    bool result_on;
} jw__radio_slot;

static pthread_mutex_t s_radio_mu = PTHREAD_MUTEX_INITIALIZER;
static jw__radio_slot s_radio[JW_XYLEM_RADIO_COUNT];

static long long jw__radio_now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (long long)ts.tv_sec * 1000LL + (long long)(ts.tv_nsec / 1000000L);
}

static const char *jw__radio_bin(void) {
    const char *path = getenv("LEAF_XYLEM_RADIO");
    return path && path[0] == '/' ? path : JW_XYLEM_RADIO_BIN;
}

bool jw_xylem_radio_present(void) {
    return access(jw__radio_bin(), X_OK) == 0;
}

/* In its own session, so a signal to this process's group (a game being
   stopped, the launcher leaving) never cuts a switch short. Nothing of ours
   stays open in it: it starts the OS's daemons, which would keep another
   thread's pipe open for good. posix_spawn, not fork, for the launcher's
   render thread. `out` (or -1) becomes its stdout. */
static pid_t jw__radio_spawn(const char *a, const char *b, int out) {
    const char *bin = jw__radio_bin();
    char *argv[] = { (char *)"xylem-radio", (char *)a, (char *)b, NULL };

    posix_spawn_file_actions_t fa;
    posix_spawnattr_t attr;
    if (posix_spawn_file_actions_init(&fa) != 0) {
        return -1;
    }
    if (posix_spawnattr_init(&attr) != 0) {
        posix_spawn_file_actions_destroy(&fa);
        return -1;
    }
    if (out >= 0) {
        posix_spawn_file_actions_adddup2(&fa, out, STDOUT_FILENO);
    } else {
        posix_spawn_file_actions_addopen(&fa, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
    }
    posix_spawn_file_actions_addopen(&fa, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&fa, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
#if defined(__GLIBC__) && (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 34))
    posix_spawn_file_actions_addclosefrom_np(&fa, STDERR_FILENO + 1);
#endif
    sigset_t none, defaults;
    sigemptyset(&none);
    sigemptyset(&defaults);
    sigaddset(&defaults, SIGPIPE);
    sigaddset(&defaults, SIGCHLD);
    posix_spawnattr_setsigmask(&attr, &none);
    posix_spawnattr_setsigdefault(&attr, &defaults);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSID | POSIX_SPAWN_SETSIGMASK |
                                        POSIX_SPAWN_SETSIGDEF);

    pid_t pid = -1;
    int rc = posix_spawn(&pid, bin, &fa, &attr, argv, environ);
    posix_spawnattr_destroy(&attr);
    posix_spawn_file_actions_destroy(&fa);
    if (rc != 0) {
        errno = rc;
        return -1;
    }
    return pid;
}

/* The script's exit status, or -1: killed after timeout_ms, or by a signal. */
static int jw__radio_wait(pid_t pid, int timeout_ms) {
    long long deadline = jw__radio_now_ms() + timeout_ms;
    bool killed = false;
    for (;;) {
        int status = 0;
        pid_t got = waitpid(pid, &status, WNOHANG);
        if (got == pid) {
            return !killed && WIFEXITED(status) ? WEXITSTATUS(status) : -1;
        }
        if (got < 0 && errno != EINTR) {
            return -1;
        }
        if (jw__radio_now_ms() >= deadline) {
            if (killed) {
                return -1;   /* stuck in the kernel; nothing more to do */
            }
            killed = true;
            (void)kill(-pid, SIGKILL);
            deadline = jw__radio_now_ms() + 1000;
        }
        struct timespec nap = { 0, 20 * 1000000L };
        (void)nanosleep(&nap, NULL);
    }
}

static int jw__radio_command(const char *a, const char *b, int timeout_ms) {
    pid_t pid = jw__radio_spawn(a, b, -1);
    if (pid < 0) {
        jw_log_warn("radio: could not run %s: %s", jw__radio_bin(), strerror(errno));
        return -1;
    }
    long long started = jw__radio_now_ms();
    int rc = jw__radio_wait(pid, timeout_ms);
    if (rc != 0) {
        jw_log_warn("radio: %s%s%s failed after %lld ms (%d)", a, b ? " " : "", b ? b : "",
                    jw__radio_now_ms() - started, rc);
        return -1;
    }
    jw_log_info("radio: %s%s%s in %lld ms", a, b ? " " : "", b ? b : "",
                jw__radio_now_ms() - started);
    return 0;
}

/* Ask the script. Blocks, normally for as long as a small shell script takes. */
static jw_xylem_radio_state jw__radio_ask(jw_xylem_radio radio) {
    int fds[2];
    if (!jw_xylem_radio_present() || pipe2(fds, O_CLOEXEC) != 0) {
        return JW_XYLEM_RADIO_UNKNOWN;
    }
    pid_t pid = jw__radio_spawn(jw__radio_names[radio], "status", fds[1]);
    close(fds[1]);
    if (pid < 0) {
        close(fds[0]);
        return JW_XYLEM_RADIO_UNKNOWN;
    }
    char line[32];
    size_t len = 0;
    long long deadline = jw__radio_now_ms() + JW_XYLEM_RADIO_STATUS_MS;
    while (len + 1 < sizeof(line)) {
        long long left = deadline - jw__radio_now_ms();
        struct pollfd pfd = { .fd = fds[0], .events = POLLIN };
        int ready = left > 0 ? poll(&pfd, 1, (int)left) : 0;
        if (ready < 0 && errno == EINTR) {
            continue;
        }
        if (ready <= 0) {
            break;
        }
        ssize_t got = read(fds[0], line + len, sizeof(line) - 1 - len);
        if (got < 0 && errno == EINTR) {
            continue;
        }
        if (got <= 0) {
            break;
        }
        len += (size_t)got;
    }
    close(fds[0]);
    line[len] = '\0';
    line[strcspn(line, " \t\r\n")] = '\0';
    long long left = deadline - jw__radio_now_ms();
    if (jw__radio_wait(pid, left > 0 ? (int)left : 0) != 0) {
        return JW_XYLEM_RADIO_UNKNOWN;
    }
    if (strcmp(line, "on") == 0)   return JW_XYLEM_RADIO_ON;
    if (strcmp(line, "off") == 0)  return JW_XYLEM_RADIO_OFF;
    if (strcmp(line, "none") == 0) return JW_XYLEM_RADIO_NONE;
    return JW_XYLEM_RADIO_UNKNOWN;
}

/* Keep an answer; the caller holds the lock. No answer keeps the last one. */
static void jw__radio_keep(jw__radio_slot *slot, jw_xylem_radio_state state) {
    slot->asked_ms = jw__radio_now_ms();
    slot->known = true;
    if (state != JW_XYLEM_RADIO_UNKNOWN) {
        slot->state = state;
        slot->seen = slot->seen || state != JW_XYLEM_RADIO_NONE;
    } else if (!slot->seen) {
        slot->state = JW_XYLEM_RADIO_UNKNOWN;
    }
}

static int jw__radio_thread(void *(*fn)(void *), void *arg) {
    pthread_attr_t attr;
    pthread_t thread;
    if (pthread_attr_init(&attr) != 0) {
        return -1;
    }
    int rc = pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (rc == 0) {
        rc = pthread_create(&thread, &attr, fn, arg);
    }
    pthread_attr_destroy(&attr);
    return rc == 0 ? 0 : -1;
}

static void *jw__radio_refresh_main(void *arg) {
    jw__radio_slot *slot = arg;
    jw_xylem_radio_state state = jw__radio_ask((jw_xylem_radio)(slot - s_radio));
    pthread_mutex_lock(&s_radio_mu);
    jw__radio_keep(slot, state);
    slot->refreshing = false;
    pthread_mutex_unlock(&s_radio_mu);
    return NULL;
}

/* The caller holds the lock. */
static void jw__radio_refresh(jw__radio_slot *slot, long long max_age_ms) {
    if (slot->refreshing || slot->switching ||
        jw__radio_now_ms() - slot->asked_ms < max_age_ms) {
        return;
    }
    slot->refreshing = true;
    if (jw__radio_thread(jw__radio_refresh_main, slot) != 0) {
        slot->refreshing = false;
    }
}

/* The first answer, asked for here and now. */
static void jw__radio_first(jw_xylem_radio radio) {
    jw__radio_slot *slot = &s_radio[radio];
    pthread_mutex_lock(&s_radio_mu);
    bool known = slot->known || slot->switching;
    pthread_mutex_unlock(&s_radio_mu);
    if (known) {
        return;
    }
    jw_xylem_radio_state state = jw__radio_ask(radio);
    pthread_mutex_lock(&s_radio_mu);
    if (!slot->known) {
        jw__radio_keep(slot, state);
    }
    pthread_mutex_unlock(&s_radio_mu);
}

bool jw_xylem_radio_available(jw_xylem_radio radio) {
    if (!jw_xylem_radio_present()) {
        return false;
    }
    jw__radio_first(radio);
    jw__radio_slot *slot = &s_radio[radio];
    pthread_mutex_lock(&s_radio_mu);
    bool available = slot->seen || slot->switching;
    if (!available) {
        jw__radio_refresh(slot, slot->state == JW_XYLEM_RADIO_NONE
                                    ? JW_XYLEM_RADIO_ABSENT_MS : JW_XYLEM_RADIO_RETRY_MS);
    }
    pthread_mutex_unlock(&s_radio_mu);
    return available;
}

bool jw_xylem_radio_is_on(jw_xylem_radio radio) {
    if (!jw_xylem_radio_present()) {
        return false;
    }
    jw__radio_first(radio);
    jw__radio_slot *slot = &s_radio[radio];
    pthread_mutex_lock(&s_radio_mu);
    bool on = slot->switching ? slot->target : slot->state == JW_XYLEM_RADIO_ON;
    jw__radio_refresh(slot, JW_XYLEM_RADIO_FRESH_MS);
    pthread_mutex_unlock(&s_radio_mu);
    return on;
}

int jw_xylem_radio_run(jw_xylem_radio radio, bool on) {
    if (!jw_xylem_radio_present()) {
        return -1;
    }
    return jw__radio_command(jw__radio_names[radio], on ? "on" : "off",
                             JW_XYLEM_RADIO_SWITCH_MS);
}

static void *jw__radio_switch_main(void *arg) {
    jw__radio_slot *slot = arg;
    jw_xylem_radio radio = (jw_xylem_radio)(slot - s_radio);
    pthread_mutex_lock(&s_radio_mu);
    for (;;) {
        bool on = slot->target;
        void (*done)(bool) = slot->done;
        pthread_mutex_unlock(&s_radio_mu);
        int rc = jw_xylem_radio_run(radio, on);
        if (rc == 0 && done) {
            done(on);
        }
        jw_xylem_radio_state state = jw__radio_ask(radio);
        pthread_mutex_lock(&s_radio_mu);
        jw__radio_keep(slot, state);
        if (slot->target == on) {
            slot->switching = false;
            slot->result = rc == 0 ? 1 : -1;
            slot->result_on = on;
            pthread_mutex_unlock(&s_radio_mu);
            return NULL;
        }
    }
}

int jw_xylem_radio_set(jw_xylem_radio radio, bool on, void (*done)(bool on)) {
    if (!jw_xylem_radio_present()) {
        return -1;
    }
    jw__radio_slot *slot = &s_radio[radio];
    int rc = 0;
    pthread_mutex_lock(&s_radio_mu);
    slot->target = on;
    slot->done = done;
    slot->result = 0;
    if (!slot->switching) {
        slot->switching = true;
        rc = jw__radio_thread(jw__radio_switch_main, slot);
        if (rc != 0) {
            slot->switching = false;
        }
    }
    pthread_mutex_unlock(&s_radio_mu);
    return rc;
}

bool jw_xylem_radio_pending(jw_xylem_radio radio, bool *on) {
    jw__radio_slot *slot = &s_radio[radio];
    pthread_mutex_lock(&s_radio_mu);
    bool pending = slot->switching;
    if (on) {
        *on = slot->target;
    }
    pthread_mutex_unlock(&s_radio_mu);
    return pending;
}

int jw_xylem_radio_take_result(jw_xylem_radio radio, bool *on) {
    jw__radio_slot *slot = &s_radio[radio];
    pthread_mutex_lock(&s_radio_mu);
    int result = slot->result;
    if (on) {
        *on = slot->result_on;
    }
    slot->result = 0;
    pthread_mutex_unlock(&s_radio_mu);
    return result;
}

void jw_xylem_radio_suspend(void) {
    if (jw_xylem_radio_present()) {
        (void)jw__radio_command("suspend", NULL, JW_XYLEM_RADIO_SUSPEND_MS);
    }
}

static void *jw__radio_resume_main(void *arg) {
    (void)arg;
    (void)jw__radio_command("resume", NULL, JW_XYLEM_RADIO_RESUME_MS);
    return NULL;
}

void jw_xylem_radio_resume(void) {
    if (jw_xylem_radio_present()) {
        (void)jw__radio_thread(jw__radio_resume_main, NULL);
    }
}

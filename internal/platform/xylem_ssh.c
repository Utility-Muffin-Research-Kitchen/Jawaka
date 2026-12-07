/* The OS's SSH script; see xylem_ssh.h. */
#define _GNU_SOURCE   /* pipe2 */

#include "internal/platform/xylem_ssh.h"

#include "internal/core/log.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

#define JW_XYLEM_SSH_BIN     "/usr/sbin/xylem-ssh"
#define JW_XYLEM_SSH_ASK_MS  2000

static const char *jw__ssh_bin(void) {
    const char *path = getenv("LEAF_XYLEM_SSH");
    return path && path[0] == '/' ? path : JW_XYLEM_SSH_BIN;
}

static long long jw__ssh_now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (long long)ts.tv_sec * 1000LL + (long long)(ts.tv_nsec / 1000000L);
}

static int jw__ssh_number(const char *value) {
    char *end = NULL;
    long n = strtol(value, &end, 10);
    return end != value && *end == '\0' && n >= 0 && n <= 1000000 ? (int)n : -1;
}

bool jw_xylem_ssh_parse(const char *text, jw_xylem_ssh_info *out) {
    memset(out, 0, sizeof(*out));
    out->port = -1;
    out->keys = -1;
    const char *line = text ? text : "";
    while (*line) {
        const char *eol = strchr(line, '\n');
        size_t len = eol ? (size_t)(eol - line) : strlen(line);
        char buf[160];
        if (len < sizeof(buf)) {
            size_t used = len;
            memcpy(buf, line, used);
            buf[used] = '\0';
            while (used > 0 && (buf[used - 1] == '\r' || buf[used - 1] == ' ' ||
                                buf[used - 1] == '\t')) {
                buf[--used] = '\0';
            }
            char *value = strchr(buf, '=');
            if (value) {
                *value++ = '\0';
                if (strcmp(buf, "state") == 0) {
                    bool on = strcmp(value, "on") == 0;
                    if (on || strcmp(value, "off") == 0) {
                        out->known = true;
                        out->on = on;
                    }
                } else if (strcmp(buf, "running") == 0) {
                    out->running = strcmp(value, "yes") == 0;
                } else if (strcmp(buf, "port") == 0) {
                    out->port = jw__ssh_number(value);
                } else if (strcmp(buf, "keys") == 0) {
                    out->keys = jw__ssh_number(value);
                } else if (strcmp(buf, "fingerprint") == 0) {
                    snprintf(out->fingerprint, sizeof(out->fingerprint), "%s", value);
                }
            }
        }
        line += len;
        if (*line == '\n') {
            line++;
        }
    }
    return out->known;
}

/* `xylem-ssh info`'s output into buf; false when the script is missing,
   fails or takes longer than JW_XYLEM_SSH_ASK_MS. */
static bool jw__ssh_ask(char *buf, size_t size) {
    buf[0] = '\0';
    const char *bin = jw__ssh_bin();
    if (access(bin, X_OK) != 0) {
        return false;
    }
    int fds[2];
    if (pipe2(fds, O_CLOEXEC) != 0) {
        return false;
    }
    char *argv[] = { (char *)"xylem-ssh", (char *)"info", NULL };
    posix_spawn_file_actions_t fa;
    if (posix_spawn_file_actions_init(&fa) != 0) {
        close(fds[0]);
        close(fds[1]);
        return false;
    }
    posix_spawn_file_actions_adddup2(&fa, fds[1], STDOUT_FILENO);
    posix_spawn_file_actions_addopen(&fa, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&fa, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
    pid_t pid = -1;
    int rc = posix_spawn(&pid, bin, &fa, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    close(fds[1]);
    if (rc != 0) {
        close(fds[0]);
        return false;
    }

    size_t used = 0;
    long long deadline = jw__ssh_now_ms() + JW_XYLEM_SSH_ASK_MS;
    bool timed_out = false;
    for (;;) {
        long long left = deadline - jw__ssh_now_ms();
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
    return !timed_out && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

bool jw_xylem_ssh_read(jw_xylem_ssh_info *out) {
    char text[1024];
    if (!jw__ssh_ask(text, sizeof(text))) {
        jw_xylem_ssh_parse("", out);
        if (access(jw__ssh_bin(), X_OK) == 0) {
            jw_log_warn("ssh: %s info didn't answer", jw__ssh_bin());
        }
        return false;
    }
    return jw_xylem_ssh_parse(text, out);
}

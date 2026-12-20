/* The OS's updater; see xylem_update.h. */
#include "internal/platform/xylem_update.h"

#include "internal/core/log.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

#define JW_XYLEM_UPDATE_BIN          "/usr/sbin/xylem-update"
#define JW_XYLEM_UPDATE_HISTORY      "/data/xylem/update/history"
#define JW_XYLEM_UPDATE_VERSION_FILE "/etc/xylem/version"
#define JW_XYLEM_UPDATE_ASK_MS       2000
#define JW_XYLEM_UPDATE_LINE_MAX     512

static const char *jw__update_bin(void) {
    const char *path = getenv("LEAF_XYLEM_UPDATE");
    return path && path[0] == '/' ? path : JW_XYLEM_UPDATE_BIN;
}

static const char *jw__update_history_path(void) {
    const char *path = getenv("LEAF_XYLEM_UPDATE_HISTORY");
    return path && path[0] == '/' ? path : JW_XYLEM_UPDATE_HISTORY;
}

static const char *jw__update_version_file(void) {
    const char *path = getenv("LEAF_XYLEM_VERSION_FILE");
    return path && path[0] == '/' ? path : JW_XYLEM_UPDATE_VERSION_FILE;
}

static long long jw__update_now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (long long)ts.tv_sec * 1000LL + (long long)(ts.tv_nsec / 1000000L);
}

/* Copy src into dst only when it fits whole; leave dst empty otherwise. */
static bool jw__update_copy_fit(char *dst, size_t size, const char *src) {
    size_t len = strlen(src);
    if (len >= size) {
        dst[0] = '\0';
        return false;
    }
    memcpy(dst, src, len + 1);
    return true;
}

static bool jw__update_eq_ci(const char *a, size_t alen, const char *b, size_t blen) {
    if (alen != blen) {
        return false;
    }
    for (size_t i = 0; i < alen; i++) {
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) {
            return false;
        }
    }
    return true;
}

/* Read one line of at most cap - 1 bytes into buf, stripping CR/LF.
   Returns 1 for a usable line, 0 at EOF, -1 for an overlong or NUL line. */
static int jw__update_read_line(FILE *fp, char *buf, size_t cap) {
    size_t n = 0;
    bool over = false;
    int c;
    while ((c = fgetc(fp)) != EOF) {
        if (c == '\n') {
            break;
        }
        if (c == '\0') {
            over = true;
        } else if (n < cap - 1) {
            buf[n++] = (char)c;
        } else {
            over = true;
        }
    }
    if (c == EOF && n == 0 && !over) {
        return 0;
    }
    if (over) {
        return -1;
    }
    if (n > 0 && buf[n - 1] == '\r') {
        n--;
    }
    buf[n] = '\0';
    return 1;
}

bool jw_xylem_update_parse(const char *text, jw_xylem_update_info *out) {
    if (!out) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    bool state_overflow = false;
    const char *line = text ? text : "";
    while (*line) {
        const char *eol = strchr(line, '\n');
        size_t len = eol ? (size_t)(eol - line) : strlen(line);
        char buf[256];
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
                if (strcmp(buf, "slot") == 0) {
                    (void)jw__update_copy_fit(out->slot, sizeof(out->slot), value);
                } else if (strcmp(buf, "chain") == 0) {
                    (void)jw__update_copy_fit(out->chain, sizeof(out->chain), value);
                } else if (strcmp(buf, "version") == 0) {
                    (void)jw__update_copy_fit(out->version, sizeof(out->version), value);
                } else if (strcmp(buf, "build") == 0) {
                    (void)jw__update_copy_fit(out->build, sizeof(out->build), value);
                } else if (strcmp(buf, "state") == 0) {
                    state_overflow = !jw__update_copy_fit(out->state, sizeof(out->state), value);
                }
            }
        }
        line += len;
        if (*line == '\n') {
            line++;
        }
    }
    out->known = out->slot[0] != '\0' && out->version[0] != '\0';
    out->takes_files = out->known &&
        (strcmp(out->slot, "a") == 0 || strcmp(out->slot, "b") == 0);
    if (out->known && out->state[0] == '\0' && !state_overflow) {
        memcpy(out->state, "none", 5);
    }
    return out->known;
}

/* Fallback when xylem-update is absent or fails: read version and build from
   /etc/xylem/version so a Leaf zip can still be checked against this OS. */
static void jw__update_read_version_file(jw_xylem_update_info *out) {
    FILE *fp = fopen(jw__update_version_file(), "r");
    if (!fp) {
        return;
    }
    char line[JW_XYLEM_UPDATE_LINE_MAX + 1];
    int r;
    while ((r = jw__update_read_line(fp, line, sizeof(line))) != 0) {
        if (r < 0) {
            continue;
        }
        size_t used = strlen(line);
        while (used > 0 && (line[used - 1] == ' ' || line[used - 1] == '\t')) {
            line[--used] = '\0';
        }
        char *p = line;
        while (*p == ' ' || *p == '\t') {
            p++;
        }
        char *sep = p;
        while (*sep && *sep != ' ' && *sep != '\t') {
            sep++;
        }
        if (!*sep) {
            continue;
        }
        *sep++ = '\0';
        while (*sep == ' ' || *sep == '\t') {
            sep++;
        }
        if (!*sep) {
            continue;
        }
        if (strcmp(p, "version") == 0) {
            (void)jw__update_copy_fit(out->version, sizeof(out->version), sep);
        } else if (strcmp(p, "build") == 0) {
            (void)jw__update_copy_fit(out->build, sizeof(out->build), sep);
        }
    }
    fclose(fp);
}

/* `xylem-update info`'s output into buf; false when the script is missing,
   fails or takes longer than JW_XYLEM_UPDATE_ASK_MS. */
static bool jw__update_ask(char *buf, size_t size) {
    buf[0] = '\0';
    const char *bin = jw__update_bin();
    if (access(bin, X_OK) != 0) {
        return false;
    }
    int fds[2];
    if (pipe(fds) != 0) {
        return false;
    }
    if (fcntl(fds[0], F_SETFD, FD_CLOEXEC) != 0 ||
        fcntl(fds[1], F_SETFD, FD_CLOEXEC) != 0) {
        close(fds[0]);
        close(fds[1]);
        return false;
    }
    char *argv[] = { (char *)"xylem-update", (char *)"info", NULL };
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
    long long deadline = jw__update_now_ms() + JW_XYLEM_UPDATE_ASK_MS;
    bool timed_out = false;
    for (;;) {
        long long left = deadline - jw__update_now_ms();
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

bool jw_xylem_update_read(jw_xylem_update_info *out) {
    if (!out) {
        return false;
    }
    char text[1024];
    if (!jw__update_ask(text, sizeof(text))) {
        jw_xylem_update_parse("", out);
        if (access(jw__update_bin(), X_OK) == 0) {
            jw_log_warn("update: %s info didn't answer", jw__update_bin());
        }
        jw__update_read_version_file(out);
        return false;
    }
    return jw_xylem_update_parse(text, out);
}

bool jw_xylem_update_history(const char *manifest_sha256, char *out, size_t size) {
    if (out && size > 0) {
        out[0] = '\0';
    }
    if (!manifest_sha256 || !manifest_sha256[0] || !out || size == 0) {
        return false;
    }
    FILE *fp = fopen(jw__update_history_path(), "r");
    if (!fp) {
        return false;
    }
    size_t want_len = strlen(manifest_sha256);
    char line[JW_XYLEM_UPDATE_LINE_MAX + 1];
    char matched[JW_XYLEM_UPDATE_LINE_MAX + 1];
    bool found = false;
    int r;
    while ((r = jw__update_read_line(fp, line, sizeof(line))) != 0) {
        if (r < 0) {
            continue;
        }
        char *sp = strchr(line, ' ');
        if (!sp || sp == line) {
            continue;
        }
        size_t id_len = (size_t)(sp - line);
        if (!jw__update_eq_ci(line, id_len, manifest_sha256, want_len)) {
            continue;
        }
        char *res = sp + 1;
        char *end = res;
        while (*end && *end != ' ' && *end != '\t') {
            end++;
        }
        size_t res_len = (size_t)(end - res);
        if (res_len == 0) {
            continue;
        }
        memcpy(matched, res, res_len);
        matched[res_len] = '\0';
        found = true;
    }
    fclose(fp);
    if (!found) {
        return false;
    }
    return jw__update_copy_fit(out, size, matched);
}

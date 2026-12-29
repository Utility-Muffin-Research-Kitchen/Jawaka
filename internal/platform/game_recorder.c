#include "internal/platform/game_recorder.h"

#include "internal/core/log.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#if defined(__linux__)
#include <sys/prctl.h>
#endif

/* The signals leaf-recorder listens to. */
static const int kRecorderSignals[] = { SIGTERM, SIGINT, SIGHUP, SIGUSR1, SIGUSR2 };
#define JW__RECORDER_SIGNALS (sizeof(kRecorderSignals) / sizeof(kRecorderSignals[0]))

static void jw__recorder_signal_set(sigset_t *set) {
    sigemptyset(set);
    for (size_t i = 0; i < JW__RECORDER_SIGNALS; i++) {
        sigaddset(set, kRecorderSignals[i]);
    }
}

/* Child side, between fork() and exec: only async-signal-safe calls, since the
   daemon is multithreaded.

   A process group of its own, so that a signal for the game's group never
   reaches it. SIGTERM when jawakad dies: then the recording is ended properly
   instead of running on without anyone to stop it.

   `mask` is what stays blocked over the exec. */
static bool jw__child_setup(pid_t parent, const sigset_t *mask) {
    struct sigaction dfl;
    memset(&dfl, 0, sizeof(dfl));
    dfl.sa_handler = SIG_DFL;
    sigemptyset(&dfl.sa_mask);
    for (size_t i = 0; i < JW__RECORDER_SIGNALS; i++) {
        if (sigaction(kRecorderSignals[i], &dfl, NULL) != 0) {
            return false;
        }
    }
    if (sigaction(SIGPIPE, &dfl, NULL) != 0 || sigaction(SIGCHLD, &dfl, NULL) != 0 ||
        sigprocmask(SIG_SETMASK, mask, NULL) != 0) {
        return false;
    }
    (void)setpgid(0, 0);
#if defined(__linux__)
    if (prctl(PR_SET_PDEATHSIG, (unsigned long)SIGTERM, 0L, 0L, 0L) != 0 ||
        getppid() != parent) {
        return false;
    }
#else
    (void)parent;
#endif
    return true;
}

static long long jw__now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000LL + (long long)(ts.tv_nsec / 1000000L);
}

/* ── A recording ───────────────────────────────────────────── */

bool jw_game_recorder_name(char *out, size_t size, const char *dir,
                           const char *game, const char *when) {
    if (!out || !dir || !dir[0] || !game || !game[0] || !when) {
        return false;
    }
    for (int i = 1; i < 100; i++) {
        char tail[8] = "";
        if (i > 1) {
            snprintf(tail, sizeof(tail), "-%d", i);
        }
        int n = snprintf(out, size, "%s/%s-%s%s.mkv", dir, game, when, tail);
        if (n < 0 || (size_t)n >= size) {
            return false;
        }
        struct stat st;
        if (lstat(out, &st) != 0) {
            return errno == ENOENT;
        }
    }
    return false;
}

int jw_game_recorder_start(jw_game_recorder *r, const char *program,
                           pid_t game, const char *path) {
    if (!r || !program || !path || game <= 0) {
        errno = EINVAL;
        return -1;
    }
    if (r->pid > 0) {
        errno = EBUSY;
        return -1;
    }
    if (strlen(path) >= sizeof(r->path)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    int says[2];
    if (pipe(says) != 0) {
        return -1;
    }
    (void)fcntl(says[0], F_SETFD, FD_CLOEXEC);
    (void)fcntl(says[1], F_SETFD, FD_CLOEXEC);
    (void)fcntl(says[0], F_SETFL, O_NONBLOCK);

    char game_text[16];
    snprintf(game_text, sizeof(game_text), "%d", (int)game);
    char *const argv[] = { (char *)program, (char *)"--pid", game_text,
                           (char *)path, NULL };
    /* The recorder reads its signals from a signalfd, once it is up. Blocked
       from before the fork, one that comes earlier waits for it; otherwise a
       pause or a stop right after the start would kill it or get lost. */
    sigset_t listened, before;
    jw__recorder_signal_set(&listened);
    pthread_sigmask(SIG_BLOCK, &listened, &before);
    pid_t parent = getpid();
    pid_t pid = fork();
    if (pid < 0) {
        int saved = errno;
        pthread_sigmask(SIG_SETMASK, &before, NULL);
        close(says[0]);
        close(says[1]);
        errno = saved;
        return -1;
    }
    if (pid == 0) {
        if (!jw__child_setup(parent, &listened) || dup2(says[1], STDOUT_FILENO) < 0) {
            _exit(127);
        }
        execv(program, argv);
        _exit(127);
    }
    pthread_sigmask(SIG_SETMASK, &before, NULL);
    close(says[1]);

    memset(r, 0, sizeof(*r));
    r->pid = pid;
    r->fd = says[0];
    snprintf(r->path, sizeof(r->path), "%s", path);
    return 0;
}

bool jw_game_recorder_active(const jw_game_recorder *r) {
    return r && r->pid > 0;
}

void jw_game_recorder_pause(jw_game_recorder *r, bool pause) {
    if (!jw_game_recorder_active(r) || r->stopping || r->paused == pause) {
        return;
    }
    if (kill(r->pid, pause ? SIGUSR1 : SIGUSR2) == 0) {
        r->paused = pause;
    }
}

void jw_game_recorder_stop(jw_game_recorder *r, long long now_ms, int grace_ms) {
    if (!jw_game_recorder_active(r)) {
        return;
    }
    if (!r->stopping) {
        r->stopping = true;
        (void)kill(r->pid, SIGTERM);
    }
    if (grace_ms > 0) {
        long long at = now_ms + grace_ms;
        if (r->kill_at_ms == 0 || at < r->kill_at_ms) {
            r->kill_at_ms = at;
        }
    }
}

long long jw_game_recorder_deadline_ms(const jw_game_recorder *r) {
    return jw_game_recorder_active(r) && r->kill_at_ms > 0 ? r->kill_at_ms : -1;
}

/* One line of it. Unknown ones are for a newer jawakad. */
static jw_recorder_event jw__recorder_line(jw_game_recorder *r, const char *line) {
    static const char kFinished[] = "finished ";
    if (strncmp(line, "recording ", 10) == 0 && !r->started) {
        r->started = true;
        jw_log_info("recorder: recording %s", line + 10);
        return JW_RECORDER_STARTED;
    }
    if (strncmp(line, kFinished, sizeof(kFinished) - 1) == 0) {
        snprintf(r->said, sizeof(r->said), "%.*s", (int)sizeof(r->said) - 1,
                 line + sizeof(kFinished) - 1);
    } else if (strncmp(line, "file ", 5) == 0) {
        jw_log_info("recorder: goes on in %s", line + 5);
    }
    return JW_RECORDER_NOTHING;
}

/* Reads what it said up to the first line that is an event. */
static jw_recorder_event jw__recorder_read(jw_game_recorder *r) {
    for (;;) {
        char *end = memchr(r->line, '\n', r->line_len);
        if (end) {
            char line[sizeof(r->line)];
            size_t len = (size_t)(end - r->line);
            memcpy(line, r->line, len);
            line[len] = '\0';
            r->line_len -= len + 1;
            memmove(r->line, end + 1, r->line_len);
            jw_recorder_event event = jw__recorder_line(r, line);
            if (event != JW_RECORDER_NOTHING) {
                return event;
            }
            continue;
        }
        if (r->line_len == sizeof(r->line)) {
            r->line_len = 0;    /* nothing it says is this long */
        }
        ssize_t n = read(r->fd, r->line + r->line_len, sizeof(r->line) - r->line_len);
        if (n > 0) {
            r->line_len += (size_t)n;
        } else if (n == 0 || errno != EINTR) {
            return JW_RECORDER_NOTHING;
        }
    }
}

/* leaf-recorder's exit codes. */
enum { JW__EXIT_GOOD = 0, JW__EXIT_NO_ENCODER = 3, JW__EXIT_NO_ROOM = 4 };

static jw_recording_result jw__recorder_result(const jw_game_recorder *r, int status) {
    int code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    if (code == JW__EXIT_NO_ENCODER) {
        return JW_RECORDING_NO_ENCODER;
    }
    if (code == JW__EXIT_NO_ROOM) {
        return JW_RECORDING_NO_ROOM;
    }
    if (code != JW__EXIT_GOOD) {
        return r->started ? JW_RECORDING_FAILED : JW_RECORDING_NOT_STARTED;
    }
    if (!r->started) {
        return JW_RECORDING_CANCELLED;
    }
    return strcmp(r->said, "card-full") == 0 ? JW_RECORDING_CARD_FULL
                                             : JW_RECORDING_SAVED;
}

jw_recorder_event jw_game_recorder_poll(jw_game_recorder *r, long long now_ms) {
    if (!jw_game_recorder_active(r)) {
        return JW_RECORDER_NOTHING;
    }
    /* Reaped first: everything it said is in the pipe then. */
    int status = 0;
    pid_t pid = r->pid;
    pid_t waited = waitpid(pid, &status, WNOHANG);
    bool gone = waited == pid || (waited < 0 && errno == ECHILD);
    if (!gone && r->kill_at_ms > 0 && now_ms >= r->kill_at_ms) {
        jw_log_warn("recorder: pid=%d did not end in time; killing it", (int)pid);
        (void)kill(pid, SIGKILL);
        r->kill_at_ms = now_ms + 1000;
    }
    jw_recorder_event event = jw__recorder_read(r);
    if (!gone) {
        return event;
    }
    /* Whatever it was going to say has been read in this one call, so a start
       and an end that came together are told as the end alone. */
    while (event != JW_RECORDER_NOTHING) {
        event = jw__recorder_read(r);
    }
    if (waited < 0) {
        status = 0;
        r->started = r->started && r->said[0];
    }
    r->result = jw__recorder_result(r, status);
    if (WIFSIGNALED(status)) {
        jw_log_warn("recorder: pid=%d ended by signal %d; %s keeps what was written",
                    (int)pid, WTERMSIG(status), r->path);
    } else {
        jw_log_info("recorder: pid=%d ended status=%d (%s) file=%s", (int)pid,
                    WEXITSTATUS(status), r->said[0] ? r->said : "said nothing", r->path);
    }
    close(r->fd);
    r->fd = -1;
    r->pid = 0;
    r->kill_at_ms = 0;
    return JW_RECORDER_ENDED;
}

bool jw_game_recorder_wait(const jw_game_recorder *r, int wait_ms) {
    if (!jw_game_recorder_active(r)) {
        return true;
    }
    long long until = jw__now_ms() + wait_ms;
    for (;;) {
        siginfo_t info;
        memset(&info, 0, sizeof(info));
        /* Left to be reaped by the poll, which has to see how it ended. */
        if (waitid(P_PID, (id_t)r->pid, &info, WEXITED | WNOHANG | WNOWAIT) != 0) {
            if (errno == EINTR) {
                continue;
            }
            return errno == ECHILD;
        }
        if (info.si_pid == r->pid) {
            return true;
        }
        if (jw__now_ms() >= until) {
            return false;
        }
        struct timespec nap = { 0, 5 * 1000000L };
        nanosleep(&nap, NULL);
    }
}

/* ── The .mp4 files ────────────────────────────────────────── */

static bool jw__recording_has_mp4(const char *dir, const char *name) {
    /* leaf-recorder names the parts from the last to the first, so when the
       first is there, all of them are. */
    static const char *const kTails[] = { ".mp4", "-part1.mp4" };
    size_t base = strlen(name) - strlen(".mkv");
    for (size_t i = 0; i < sizeof(kTails) / sizeof(kTails[0]); i++) {
        char path[PATH_MAX];
        struct stat st;
        int n = snprintf(path, sizeof(path), "%s/%.*s%s", dir, (int)base, name, kTails[i]);
        if (n > 0 && (size_t)n < sizeof(path) && stat(path, &st) == 0 && st.st_size > 0) {
            return true;
        }
    }
    return false;
}

bool jw_recording_next(const char *dir, const char *last, char *out, size_t size) {
    DIR *d = dir ? opendir(dir) : NULL;
    if (!d) {
        return false;
    }
    char best[NAME_MAX + 1] = "";
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        size_t len = strlen(e->d_name);
        /* Hidden ones are macOS's ._ files on a card that was in a Mac. */
        if (len <= 4 || len > NAME_MAX || e->d_name[0] == '.' ||
            strcasecmp(e->d_name + len - 4, ".mkv") != 0 ||
            (last && last[0] && strcmp(e->d_name, last) <= 0) ||
            (best[0] && strcmp(e->d_name, best) >= 0) ||
            jw__recording_has_mp4(dir, e->d_name)) {
            continue;
        }
        snprintf(best, sizeof(best), "%s", e->d_name);
    }
    closedir(d);
    if (!best[0] || strlen(best) >= size) {
        return false;
    }
    snprintf(out, size, "%s", best);
    return true;
}

void jw_recording_finisher_begin(jw_recording_finisher *f, const char *program,
                                 const char *dir, bool split, bool delete_source) {
    if (!f || !program || !dir || strlen(program) >= sizeof(f->program) ||
        strlen(dir) >= sizeof(f->dir)) {
        return;
    }
    memmove(f->program, program, strlen(program) + 1);
    memmove(f->dir, dir, strlen(dir) + 1);
    f->split = split;
    f->delete_source = delete_source;
    f->last[0] = '\0';
    f->wanted = true;
}

void jw_recording_finisher_hold(jw_recording_finisher *f, bool hold) {
    if (!f || f->held == hold) {
        return;
    }
    f->held = hold;
    if (f->pid > 0) {
        (void)kill(f->pid, hold ? SIGSTOP : SIGCONT);
    }
}

/* How long the end of a killed pass is waited for. */
#define JW__ABANDON_WAIT_MS 2000

void jw_recording_finisher_abandon(jw_recording_finisher *f) {
    if (!f) {
        return;
    }
    f->wanted = false;
    if (f->pid > 0) {
        /* SIGKILL: it also ends one that stands still. Not one that waits for
           a card that doesn't answer, and the shutdown can't wait for that. */
        (void)kill(f->pid, SIGKILL);
        long long until = jw__now_ms() + JW__ABANDON_WAIT_MS;
        pid_t waited;
        while ((waited = waitpid(f->pid, NULL, WNOHANG)) == 0 ||
               (waited < 0 && errno == EINTR)) {
            if (jw__now_ms() >= until) {
                jw_log_warn("recordings: pid=%d is stuck; not waiting for it", (int)f->pid);
                break;
            }
            struct timespec nap = { 0, 5 * 1000000L };
            nanosleep(&nap, NULL);
        }
        jw_log_info("recordings: the .mp4 of %s is left for the next time", f->current);
        f->pid = 0;
    }
}

/* What stays free on the card for saves and states: as much as leaf-recorder
   leaves when it records. --finish itself looks at no such thing. */
#define JW__FINISH_RESERVE (64LL * 1000 * 1000)

/* The room the .mp4 of `path` takes at most: the recording's own size, since the
   picture is copied and the sound gets smaller. Less what a pass that was
   broken off left behind, which leaf-recorder removes first. 0: can't tell. */
static long long jw__finisher_needs(const char *path) {
    struct stat st;
    if (stat(path, &st) != 0) {
        return 0;
    }
    long long needs = (long long)st.st_size + JW__FINISH_RESERVE;
    for (int part = 0; ; part++) {
        char scratch[PATH_MAX], tail[24] = "";
        if (part > 0) {
            snprintf(tail, sizeof(tail), "-part%d", part);
        }
        int n = snprintf(scratch, sizeof(scratch), "%.*s%s.mp4.part",
                         (int)(strlen(path) - strlen(".mkv")), path, tail);
        if (n < 0 || (size_t)n >= sizeof(scratch)) {
            break;
        }
        if (stat(scratch, &st) == 0) {
            needs -= (long long)st.st_size;
        } else if (part > 0) {
            break;      /* part 0 is the one of a file that isn't split */
        }
    }
    return needs;
}

/* In the child: the first look at a big FAT32 card's free space after it was
   mounted takes some 0.4 s. */
static bool jw__has_room(const char *dir, long long needs) {
    struct statvfs vfs;
    return needs <= 0 || statvfs(dir, &vfs) != 0 ||
           (unsigned long long)vfs.f_bavail * vfs.f_frsize >= (unsigned long long)needs;
}

static pid_t jw__finisher_spawn(const jw_recording_finisher *f, const char *path) {
    char *argv[6];
    int argc = 0;
    argv[argc++] = (char *)f->program;
    argv[argc++] = (char *)"--finish";
    if (f->split) {
        argv[argc++] = (char *)"--split";
    }
    if (f->delete_source) {
        argv[argc++] = (char *)"--delete-source";
    }
    argv[argc++] = (char *)path;
    argv[argc] = NULL;

    long long needs = jw__finisher_needs(path);
    pid_t parent = getpid();
    pid_t pid = fork();
    if (pid == 0) {
        /* Its "made ..." lines go to the log with everything else. */
        sigset_t none;
        sigemptyset(&none);
        if (!jw__child_setup(parent, &none)) {
            _exit(127);
        }
        if (!jw__has_room(f->dir, needs)) {
            _exit(JW__EXIT_NO_ROOM);
        }
        execv(f->program, argv);
        _exit(127);
    }
    return pid;
}

void jw_recording_finisher_tick(jw_recording_finisher *f) {
    if (!f) {
        return;
    }
    if (f->pid > 0) {
        int status = 0;
        pid_t waited = waitpid(f->pid, &status, WNOHANG);
        if (waited == 0 || (waited < 0 && errno == EINTR)) {
            return;
        }
        if (waited > 0 && WIFEXITED(status) && WEXITSTATUS(status) == JW__EXIT_NO_ROOM) {
            /* As below, and a shorter one may still fit. */
            jw_log_warn("recordings: no room on the card for the .mp4 of %s", f->current);
        } else if (waited > 0 && !(WIFEXITED(status) && WEXITSTATUS(status) == 0)) {
            /* The recording is still there, and is tried again next time. */
            jw_log_warn("recordings: no .mp4 of %s (%s %d)", f->current,
                        WIFSIGNALED(status) ? "signal" : "status",
                        WIFSIGNALED(status) ? WTERMSIG(status) : WEXITSTATUS(status));
        }
        f->pid = 0;
    }
    if (!f->wanted || f->held) {
        return;
    }
    char name[NAME_MAX + 1];
    char path[PATH_MAX];
    if (!jw_recording_next(f->dir, f->last, name, sizeof(name)) ||
        snprintf(path, sizeof(path), "%s/%s", f->dir, name) >= (int)sizeof(path)) {
        f->wanted = false;
        return;
    }
    snprintf(f->last, sizeof(f->last), "%s", name);
    snprintf(f->current, sizeof(f->current), "%s", name);
    pid_t pid = jw__finisher_spawn(f, path);
    if (pid < 0) {
        jw_log_warn("recordings: fork failed: %s", strerror(errno));
        f->wanted = false;
        return;
    }
    f->pid = pid;
    jw_log_info("recordings: making the .mp4 of %s split=%s keep=%s pid=%d", name,
                f->split ? "true" : "false", f->delete_source ? "false" : "true",
                (int)pid);
}

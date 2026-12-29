/* jawakad's side of leaf-recorder: starting, pausing and stopping it, what its
   lines and exit codes mean, and the pass that makes the .mp4 files.

   Started with --pid or --finish this program plays leaf-recorder itself, as
   FAKE_RECORDER says, so every host runs it and no screen is needed. */
#include "internal/platform/game_recorder.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int g_failures;

#define CHECK(cond, ...)                                              \
    do {                                                              \
        if (!(cond)) {                                                \
            fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);      \
            fprintf(stderr, __VA_ARGS__);                             \
            fputc('\n', stderr);                                      \
            g_failures++;                                             \
        }                                                             \
    } while (0)

static void sleep_ms(long ms) {
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}

static long long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static bool exists(const char *path) {
    struct stat st;
    return stat(path, &st) == 0;
}

static void put(const char *path, const char *text) {
    FILE *f = fopen(path, "w");
    if (f) {
        fputs(text, f);
        fclose(f);
    }
}

/* ── The stand-in for leaf-recorder ────────────────────────── */

static void say(const char *line) {
    printf("%s\n", line);
    fflush(stdout);
}

static int fake_record(const char *path) {
    const char *how = getenv("FAKE_RECORDER");
    sigset_t set, blocked;
    sigemptyset(&set);
    sigaddset(&set, SIGTERM);
    sigaddset(&set, SIGUSR1);
    sigaddset(&set, SIGUSR2);
    /* What comes before it listens has to wait for it, not kill it. */
    sigprocmask(SIG_BLOCK, NULL, &blocked);
    if (sigismember(&blocked, SIGTERM) != 1 || sigismember(&blocked, SIGUSR1) != 1) {
        return 9;
    }
    sleep_ms(80);
    if (strcmp(how, "no-encoder") == 0) {
        say("finished no-encoder");
        return 3;
    }
    if (strcmp(how, "no-room") == 0) {
        say("finished card-full");
        return 4;
    }
    if (strcmp(how, "broken") == 0) {
        say("finished failed");
        return 1;
    }
    sigset_t pending;
    sigpending(&pending);
    if (sigismember(&pending, SIGTERM) == 1) {
        say("finished stopped");
        return 0;
    }
    if (sigismember(&pending, SIGUSR1) == 1) {
        int sig;
        sigwait(&set, &sig);
        say("paused");
        sigwait(&set, &sig);
        if (sig == SIGTERM) {
            say("finished stopped");
            return 0;
        }
        say("resumed");
    }
    put(path, "picture");
    /* A line nobody knows yet, and one that comes in two pieces */
    printf("something new\nrecor");
    fflush(stdout);
    sleep_ms(30);
    printf("ding %s\n", path);
    fflush(stdout);
    if (strcmp(how, "breaks-off") == 0) {
        say("finished failed");
        return 1;
    }
    if (strcmp(how, "fills-the-card") == 0) {
        say("finished card-full");
        return 0;
    }
    for (;;) {
        int sig;
        sigwait(&set, &sig);
        if (sig == SIGTERM && strcmp(how, "hangs") != 0) {
            say("finished stopped");
            return 0;
        }
        FILE *f = fopen(path, "a");
        if (f) {
            fprintf(f, " %s", sig == SIGUSR1 ? "pause" : sig == SIGUSR2 ? "resume" : "stop");
            fclose(f);
        }
    }
}

static int fake_finish(int argc, char **argv) {
    const char *path = argv[argc - 1];
    char out[PATH_MAX], log[PATH_MAX];
    bool split = false, delete_source = false;
    for (int i = 2; i < argc - 1; i++) {
        split |= strcmp(argv[i], "--split") == 0;
        delete_source |= strcmp(argv[i], "--delete-source") == 0;
    }
    sigset_t blocked;
    sigprocmask(SIG_BLOCK, NULL, &blocked);
    if (sigismember(&blocked, SIGTERM) == 1) {
        return 9;
    }
    snprintf(log, sizeof(log), "%s", path);
    *strrchr(log, '/') = '\0';
    strcat(log, "/log");
    FILE *f = fopen(log, "a");
    if (f) {
        fprintf(f, "%s%s%s;", strrchr(path, '/') + 1, split ? " split" : "",
                delete_source ? " delete" : "");
        fclose(f);
    }
    sleep_ms(60);
    if (strstr(path, "bad")) {
        return 1;
    }
    snprintf(out, sizeof(out), "%.*s%s", (int)strlen(path) - 4, path,
             split ? "-part1.mp4" : ".mp4");
    put(out, "film");
    if (delete_source) {
        unlink(path);
    }
    return 0;
}

/* ── A recording ───────────────────────────────────────────── */

static const char *g_self;
static char g_dir[PATH_MAX];

static jw_recorder_event wait_event(jw_game_recorder *r, long timeout_ms) {
    for (long waited = 0; waited <= timeout_ms; waited += 5) {
        jw_recorder_event event = jw_game_recorder_poll(r, now_ms());
        if (event != JW_RECORDER_NOTHING) {
            return event;
        }
        sleep_ms(5);
    }
    return JW_RECORDER_NOTHING;
}

static void begin(jw_game_recorder *r, const char *how, char *path, size_t size) {
    static int n;
    setenv("FAKE_RECORDER", how, 1);
    snprintf(path, size, "%s/%d.mkv", g_dir, ++n);
    memset(r, 0, sizeof(*r));
    CHECK(jw_game_recorder_start(r, g_self, getpid(), path) == 0, "%s starts", how);
    CHECK(jw_game_recorder_active(r), "%s is running", how);
}

static void test_name(void) {
    char out[PATH_MAX], want[PATH_MAX];
    CHECK(jw_game_recorder_name(out, sizeof(out), g_dir, "Game", "20261224-101112"), "a name");
    snprintf(want, sizeof(want), "%s/Game-20261224-101112.mkv", g_dir);
    CHECK(strcmp(out, want) == 0, "name is %s", out);
    put(out, "x");
    CHECK(jw_game_recorder_name(out, sizeof(out), g_dir, "Game", "20261224-101112"), "a second");
    snprintf(want, sizeof(want), "%s/Game-20261224-101112-2.mkv", g_dir);
    CHECK(strcmp(out, want) == 0, "a taken name gets a number: %s", out);
    CHECK(!jw_game_recorder_name(out, 20, g_dir, "Game", "20261224-101112"), "too long");
    CHECK(!jw_game_recorder_name(out, sizeof(out), g_dir, "", "20261224-101112"), "no game");
}

static void test_record_and_stop(void) {
    jw_game_recorder r;
    char path[PATH_MAX], text[128] = "";
    begin(&r, "good", path, sizeof(path));
    CHECK(jw_game_recorder_start(&r, g_self, getpid(), path) != 0 && errno == EBUSY,
          "one at a time");
    CHECK(wait_event(&r, 3000) == JW_RECORDER_STARTED, "says it records");
    CHECK(jw_game_recorder_deadline_ms(&r) == -1, "no deadline while it records");

    jw_game_recorder_pause(&r, false);   /* nothing to resume */
    jw_game_recorder_pause(&r, true);
    jw_game_recorder_pause(&r, true);
    sleep_ms(60);
    jw_game_recorder_pause(&r, false);
    sleep_ms(60);

    jw_game_recorder_stop(&r, now_ms(), 5000);
    CHECK(jw_game_recorder_deadline_ms(&r) > 0, "a stop has a deadline");
    jw_game_recorder_pause(&r, true);    /* too late to matter */
    CHECK(jw_game_recorder_wait(&r, 3000), "it ends");
    CHECK(jw_game_recorder_active(&r), "until it is polled it counts as running");
    CHECK(jw_game_recorder_poll(&r, now_ms()) == JW_RECORDER_ENDED, "ended");
    CHECK(r.result == JW_RECORDING_SAVED, "result %d", (int)r.result);
    CHECK(!jw_game_recorder_active(&r), "gone");
    CHECK(jw_game_recorder_poll(&r, now_ms()) == JW_RECORDER_NOTHING, "and quiet");
    CHECK(jw_game_recorder_wait(&r, 0), "nothing to wait for");
    FILE *f = fopen(path, "r");
    if (f) {
        if (!fgets(text, sizeof(text), f)) text[0] = '\0';
        fclose(f);
    }
    CHECK(strcmp(text, "picture pause resume") == 0, "it got \"%s\"", text);
}

/* Both come before it listens. */
static void test_early_signals(void) {
    jw_game_recorder r;
    char path[PATH_MAX];
    begin(&r, "good", path, sizeof(path));
    jw_game_recorder_stop(&r, now_ms(), 5000);
    CHECK(wait_event(&r, 3000) == JW_RECORDER_ENDED, "stopped at once");
    CHECK(r.result == JW_RECORDING_CANCELLED, "nothing recorded, result %d", (int)r.result);
    CHECK(!exists(path), "no file");

    begin(&r, "good", path, sizeof(path));
    jw_game_recorder_pause(&r, true);
    CHECK(wait_event(&r, 250) == JW_RECORDER_NOTHING, "paused before its first picture");
    CHECK(!exists(path), "no picture yet");
    jw_game_recorder_pause(&r, false);
    CHECK(wait_event(&r, 3000) == JW_RECORDER_STARTED, "goes on");
    jw_game_recorder_stop(&r, now_ms(), 5000);
    CHECK(wait_event(&r, 3000) == JW_RECORDER_ENDED, "ends");
    CHECK(r.result == JW_RECORDING_SAVED, "result %d", (int)r.result);
}

static void expect_end(const char *how, jw_recording_result want, bool started) {
    jw_game_recorder r;
    char path[PATH_MAX];
    begin(&r, how, path, sizeof(path));
    jw_recorder_event event = wait_event(&r, 3000);
    if (event == JW_RECORDER_STARTED) {
        event = wait_event(&r, 3000);
    }
    CHECK(event == JW_RECORDER_ENDED, "%s ends", how);
    CHECK(r.result == want, "%s: result %d, not %d", how, (int)r.result, (int)want);
    CHECK(r.started == started, "%s: started is %d", how, r.started);
}

static void test_hang(void) {
    jw_game_recorder r;
    char path[PATH_MAX];
    begin(&r, "hangs", path, sizeof(path));
    CHECK(wait_event(&r, 3000) == JW_RECORDER_STARTED, "records");
    long long now = now_ms();
    jw_game_recorder_stop(&r, now, 0);
    CHECK(jw_game_recorder_deadline_ms(&r) == -1, "waits for ever");
    CHECK(!jw_game_recorder_wait(&r, 60), "still there");
    jw_game_recorder_stop(&r, now, 5000);
    jw_game_recorder_stop(&r, now, 100);
    jw_game_recorder_stop(&r, now, 9000);
    CHECK(jw_game_recorder_deadline_ms(&r) == now + 100, "the nearest deadline counts");
    CHECK(jw_game_recorder_poll(&r, now + 99) == JW_RECORDER_NOTHING, "not yet");
    (void)jw_game_recorder_poll(&r, now + 100);
    CHECK(jw_game_recorder_wait(&r, 3000), "killed");
    CHECK(wait_event(&r, 3000) == JW_RECORDER_ENDED, "ended");
    CHECK(r.result == JW_RECORDING_FAILED, "result %d", (int)r.result);
    CHECK(exists(path), "what it had is still there");
}

static void test_missing_program(void) {
    jw_game_recorder r;
    memset(&r, 0, sizeof(r));
    CHECK(jw_game_recorder_start(&r, "/nonexistent/leaf-recorder", getpid(), "/tmp/x.mkv") == 0,
          "the fork works");
    CHECK(wait_event(&r, 3000) == JW_RECORDER_ENDED, "and ends");
    CHECK(r.result == JW_RECORDING_NOT_STARTED, "result %d", (int)r.result);
    CHECK(jw_game_recorder_start(&r, g_self, 0, "/tmp/x.mkv") != 0, "no game, no recording");
}

/* It must not record on when jawakad is gone (Linux only). */
static void test_parent_death(void) {
#if defined(__linux__)
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/orphan.mkv", g_dir);
    setenv("FAKE_RECORDER", "good", 1);
    int says[2];
    CHECK(pipe(says) == 0, "pipe");
    pid_t daemon = fork();
    if (daemon == 0) {
        jw_game_recorder r;
        memset(&r, 0, sizeof(r));
        if (jw_game_recorder_start(&r, g_self, getpid(), path) != 0 ||
            wait_event(&r, 3000) != JW_RECORDER_STARTED ||
            write(says[1], &r.pid, sizeof(r.pid)) != (ssize_t)sizeof(r.pid)) {
            _exit(1);
        }
        pause();
        _exit(0);
    }
    pid_t recorder = 0;
    CHECK(read(says[0], &recorder, sizeof(recorder)) == (ssize_t)sizeof(recorder), "its pid");
    kill(daemon, SIGKILL);
    waitpid(daemon, NULL, 0);
    bool gone = false;
    for (int i = 0; i < 300 && !gone; i++) {
        char stat_path[64], line[256] = "";
        snprintf(stat_path, sizeof(stat_path), "/proc/%d/stat", (int)recorder);
        FILE *f = fopen(stat_path, "r");
        if (f) {
            if (!fgets(line, sizeof(line), f)) line[0] = '\0';
            fclose(f);
        }
        gone = !line[0] || strstr(line, ") Z ") != NULL;
        sleep_ms(10);
    }
    CHECK(gone, "it ends when its daemon is killed");
    close(says[0]);
    close(says[1]);
#endif
}

/* ── The .mp4 files ────────────────────────────────────────── */

static void in_dir(char *out, size_t size, const char *dir, const char *name) {
    snprintf(out, size, "%s/%s", dir, name);
}

static void make_folder(char *dir, size_t size, const char *name, const char *const *files) {
    char path[PATH_MAX];
    snprintf(dir, size, "%s/%s", g_dir, name);
    mkdir(dir, 0755);
    for (int i = 0; files[i]; i++) {
        in_dir(path, sizeof(path), dir, files[i]);
        put(path, "x");
    }
}

static void expect_log(const char *dir, const char *want) {
    char path[PATH_MAX], text[512] = "";
    in_dir(path, sizeof(path), dir, "log");
    FILE *f = fopen(path, "r");
    if (f) {
        if (!fgets(text, sizeof(text), f)) text[0] = '\0';
        fclose(f);
    }
    CHECK(strcmp(text, want) == 0, "it did \"%s\", not \"%s\"", text, want);
}

static void run_finisher(jw_recording_finisher *f, long timeout_ms) {
    for (long waited = 0; waited <= timeout_ms; waited += 5) {
        jw_recording_finisher_tick(f);
        if (!f->wanted && f->pid == 0) {
            return;
        }
        sleep_ms(5);
    }
}

static void test_next(void) {
    static const char *const files[] = {
        "b.mkv", "a.mkv", "C.MKV", "done.mkv", "done.mp4", "parts.mkv", "parts-part1.mp4",
        "half.mkv", "half-part2.mp4", "._a.mkv", ".mkv", "notes.txt", NULL };
    char dir[PATH_MAX], name[NAME_MAX + 1], all[256] = "", last[NAME_MAX + 1] = "";
    make_folder(dir, sizeof(dir), "next", files);
    while (jw_recording_next(dir, last, name, sizeof(name))) {
        strcat(all, name);
        strcat(all, " ");
        snprintf(last, sizeof(last), "%s", name);
    }
    CHECK(strcmp(all, "C.MKV a.mkv b.mkv half.mkv ") == 0, "still to do: %s", all);
    CHECK(!jw_recording_next("/nonexistent", "", name, sizeof(name)), "no folder");
}

static void test_finisher(void) {
    static const char *const files[] = { "1.mkv", "2bad.mkv", "3.mkv", "4.mkv", "4.mp4", NULL };
    char dir[PATH_MAX], path[PATH_MAX];
    jw_recording_finisher f;
    memset(&f, 0, sizeof(f));
    jw_recording_finisher_tick(&f);
    CHECK(!f.wanted && f.pid == 0, "nothing to do before a begin");

    make_folder(dir, sizeof(dir), "finish", files);
    jw_recording_finisher_begin(&f, g_self, dir, true, false);
    run_finisher(&f, 5000);
    CHECK(!f.wanted && f.pid == 0, "the pass ends");
    expect_log(dir, "1.mkv split;2bad.mkv split;3.mkv split;");
    in_dir(path, sizeof(path), dir, "1.mkv");
    CHECK(exists(path), "the original is kept");

    /* The next pass tries only the one that failed. */
    in_dir(path, sizeof(path), dir, "log");
    unlink(path);
    jw_recording_finisher_begin(&f, g_self, dir, false, true);
    run_finisher(&f, 5000);
    expect_log(dir, "2bad.mkv delete;");
    in_dir(path, sizeof(path), dir, "4.mkv");
    CHECK(exists(path), "an original that has its .mp4 is never removed later");
}

/* A file of that size that takes no room itself. */
static void make_long(const char *dir, const char *name, long long size) {
    char path[PATH_MAX];
    in_dir(path, sizeof(path), dir, name);
    int fd = open(path, O_WRONLY | O_CREAT, 0644);
    CHECK(fd >= 0 && ftruncate(fd, (off_t)size) == 0, "%s of %lld bytes: %s", name, size,
          strerror(errno));
    if (fd >= 0) {
        close(fd);
    }
}

static void test_finisher_room(void) {
    static const char *const files[] = { "1.mkv", "2.mkv", "3.mkv", NULL };
    const long long gb = 1000LL * 1000 * 1000;
    char dir[PATH_MAX], path[PATH_MAX];
    struct statvfs vfs;
    jw_recording_finisher f;
    memset(&f, 0, sizeof(f));
    make_folder(dir, sizeof(dir), "room", files);
    CHECK(statvfs(dir, &vfs) == 0, "statvfs");
    long long room = (long long)vfs.f_bavail * (long long)vfs.f_frsize;
    make_long(dir, "1.mkv", room + gb);
    /* It would fit, with less than the reserve left for saves. */
    make_long(dir, "2.mkv", room - 32 * 1000 * 1000);

    jw_recording_finisher_begin(&f, g_self, dir, false, true);
    run_finisher(&f, 5000);
    CHECK(!f.wanted && f.pid == 0, "the pass ends");
    expect_log(dir, "3.mkv delete;");
    in_dir(path, sizeof(path), dir, "1.mkv");
    CHECK(exists(path), "a recording without room for its .mp4 stays");

    /* What a pass that was broken off left behind goes first, whole or split. */
    in_dir(path, sizeof(path), dir, "log");
    unlink(path);
    make_long(dir, "1.mp4.part", 2 * gb);
    make_long(dir, "2-part1.mp4.part", gb);
    make_long(dir, "2-part2.mp4.part", gb);
    jw_recording_finisher_begin(&f, g_self, dir, false, false);
    run_finisher(&f, 5000);
    expect_log(dir, "1.mkv;2.mkv;");
}

static void test_finisher_holds(void) {
    static const char *const files[] = { "1.mkv", "2.mkv", NULL };
    char dir[PATH_MAX], path[PATH_MAX];
    jw_recording_finisher f;
    memset(&f, 0, sizeof(f));
    make_folder(dir, sizeof(dir), "hold", files);

    /* Not even a start while a game runs. */
    jw_recording_finisher_hold(&f, true);
    jw_recording_finisher_begin(&f, g_self, dir, false, true);
    jw_recording_finisher_tick(&f);
    CHECK(f.wanted && f.pid == 0, "waits for the game to end");

    jw_recording_finisher_hold(&f, false);
    jw_recording_finisher_tick(&f);
    CHECK(f.pid > 0, "starts");
    jw_recording_finisher_hold(&f, true);
    sleep_ms(200);
    jw_recording_finisher_tick(&f);
    in_dir(path, sizeof(path), dir, "1.mp4");
    CHECK(f.pid > 0 && !exists(path), "stands still");
    jw_recording_finisher_hold(&f, false);
    run_finisher(&f, 5000);
    CHECK(exists(path), "goes on");
    in_dir(path, sizeof(path), dir, "2.mp4");
    CHECK(exists(path), "to the end");
    in_dir(path, sizeof(path), dir, "2.mkv");
    CHECK(!exists(path), "and removes the original when asked to");

    /* Dropped while it stands still, as at a power-off during a game. */
    static const char *const more[] = { "3.mkv", NULL };
    make_folder(dir, sizeof(dir), "hold", more);
    jw_recording_finisher_begin(&f, g_self, dir, false, false);
    jw_recording_finisher_tick(&f);
    jw_recording_finisher_hold(&f, true);
    jw_recording_finisher_abandon(&f);
    CHECK(!f.wanted && f.pid == 0, "dropped");
    in_dir(path, sizeof(path), dir, "3.mkv");
    CHECK(exists(path), "the recording is still there");
}

int main(int argc, char **argv) {
    if (argc == 4 && strcmp(argv[1], "--pid") == 0) {
        return fake_record(argv[3]);
    }
    if (argc >= 3 && strcmp(argv[1], "--finish") == 0) {
        return fake_finish(argc, argv);
    }
    static char self[PATH_MAX];
    if (!realpath(argv[0], self)) {
        perror("realpath");
        return 1;
    }
    g_self = self;
    const char *tmp = getenv("TMPDIR");
    snprintf(g_dir, sizeof(g_dir), "%s/jw-recorder-XXXXXX", tmp && tmp[0] ? tmp : "/tmp");
    if (!mkdtemp(g_dir)) {
        perror("mkdtemp");
        return 1;
    }
    test_name();
    test_record_and_stop();
    test_early_signals();
    expect_end("no-encoder", JW_RECORDING_NO_ENCODER, false);
    expect_end("no-room", JW_RECORDING_NO_ROOM, false);
    expect_end("broken", JW_RECORDING_NOT_STARTED, false);
    expect_end("fills-the-card", JW_RECORDING_CARD_FULL, true);
    expect_end("breaks-off", JW_RECORDING_FAILED, true);
    test_hang();
    test_missing_program();
    test_parent_death();
    test_next();
    test_finisher();
    test_finisher_room();
    test_finisher_holds();
    if (g_failures) {
        fprintf(stderr, "game-recorder-test: %d failure(s) in %s\n", g_failures, g_dir);
        return 1;
    }
    puts("game-recorder-test: ok");
    return 0;
}

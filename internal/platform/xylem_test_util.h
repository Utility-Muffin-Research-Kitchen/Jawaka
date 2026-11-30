/* Helpers for the xylem radio tests (Linux, host or container): a scratch
 * directory with fake commands in front of PATH. */
#ifndef JW_XYLEM_TEST_UTIL_H
#define JW_XYLEM_TEST_UTIL_H

#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define CHECK(x) do { \
    if (!(x)) { \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); \
        exit(1); \
    } \
} while (0)

static char t_dir[64];

static inline const char *t_path(const char *name) {
    static __thread char paths[8][192];
    static __thread int next;
    char *out = paths[next++ % 8];
    snprintf(out, sizeof(paths[0]), "%s/%s", t_dir, name);
    return out;
}

static inline void t_init(void) {
    snprintf(t_dir, sizeof(t_dir), "/tmp/xylem-test-XXXXXX");
    CHECK(mkdtemp(t_dir) != NULL);
    char path[512];
    const char *old = getenv("PATH");
    snprintf(path, sizeof(path), "%s/bin:%s", t_dir, old ? old : "/usr/bin:/bin");
    setenv("PATH", path, 1);
    setenv("T", t_dir, 1);   /* for the scripts */
    CHECK(mkdir(t_path("bin"), 0755) == 0);
}

static inline void t_write(const char *name, const char *text) {
    FILE *fp = fopen(t_path(name), "w");
    CHECK(fp != NULL);
    CHECK(fputs(text, fp) >= 0);
    CHECK(fclose(fp) == 0);
}

static inline void t_script(const char *name, const char *text) {
    t_write(name, text);
    CHECK(chmod(t_path(name), 0755) == 0);
}

/* A file's text, "" when there is none. */
static inline const char *t_read(const char *name) {
    static __thread char text[8192];
    text[0] = '\0';
    FILE *fp = fopen(t_path(name), "r");
    if (fp) {
        text[fread(text, 1, sizeof(text) - 1, fp)] = '\0';
        fclose(fp);
    }
    return text;
}

static inline bool t_has(const char *name, const char *needle) {
    return strstr(t_read(name), needle) != NULL;
}

static inline long long t_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static inline void t_nap(int ms) {
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}

/* Poll until cond or five seconds. */
#define WAIT_FOR(cond) do { \
    long long until_ = t_ms() + 5000; \
    while (!(cond) && t_ms() < until_) t_nap(10); \
    CHECK(cond); \
} while (0)

#endif /* JW_XYLEM_TEST_UTIL_H */

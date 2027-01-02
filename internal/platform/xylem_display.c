/* The OS's display script; see xylem_display.h. */
#define _GNU_SOURCE   /* pipe2 */

#include "internal/platform/xylem_display.h"

#include "internal/core/log.h"
#include "internal/platform/weston_initd.h"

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

#define JW_XYLEM_DISPLAY_BIN        "/usr/sbin/xylem-display"
#define JW_XYLEM_DISPLAY_RATE_FILE  "/run/xylem/display-rate"
#define JW_XYLEM_DISPLAY_SCREENS_FILE "/run/xylem/display-screens"
#define JW_XYLEM_DISPLAY_HDMI_FILE  "/run/xylem/display/hdmi-active"
#define JW_XYLEM_DISPLAY_ASK_MS     2000
#define JW_XYLEM_DISPLAY_MAX_RATES  8
/* A picture the OS didn't turn off is asked for this often in all, this far
   apart. One it didn't turn on is asked again until it's taken, twice as far
   apart each time up to the most: with a TV as the only screen, a picture left
   off is a device that looks dead. Failures past the first few aren't logged. */
#ifndef JW_XYLEM_PICTURE_TRIES
#define JW_XYLEM_PICTURE_TRIES      3
#endif
#ifndef JW_XYLEM_PICTURE_RETRY_MS
#define JW_XYLEM_PICTURE_RETRY_MS   1000
#endif
#ifndef JW_XYLEM_PICTURE_ON_RETRY_MAX_MS
#define JW_XYLEM_PICTURE_ON_RETRY_MAX_MS 10000
#endif

static bool s_display_asked;
static int s_display_rates[JW_XYLEM_DISPLAY_MAX_RATES];
static int s_display_rate_count;
static bool s_screens_asked;
static bool s_screens_offered;
static bool s_temp_asked;
static bool s_temp_offered;
static int s_temp_kelvin = -1;
static bool s_hdmi_asked;
static int s_hdmi_choice = -1;   /* a jw_xylem_hdmi; -1 = not offered */
static bool s_hdmi_found_dark;   /* that answer had the picture off */

static const char *jw__display_bin(void) {
    const char *path = getenv("LEAF_XYLEM_DISPLAY");
    return path && path[0] == '/' ? path : JW_XYLEM_DISPLAY_BIN;
}

static const char *jw__display_rate_file(void) {
    const char *path = getenv("LEAF_XYLEM_DISPLAY_RATE");
    return path && path[0] == '/' ? path : JW_XYLEM_DISPLAY_RATE_FILE;
}

static const char *jw__display_screens_file(void) {
    const char *path = getenv("LEAF_XYLEM_DISPLAY_SCREENS");
    return path && path[0] == '/' ? path : JW_XYLEM_DISPLAY_SCREENS_FILE;
}

static const char *jw__display_hdmi_file(void) {
    const char *path = getenv("LEAF_XYLEM_DISPLAY_HDMI_ACTIVE");
    return path && path[0] == '/' ? path : JW_XYLEM_DISPLAY_HDMI_FILE;
}

static long long jw__display_now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (long long)ts.tv_sec * 1000LL + (long long)(ts.tv_nsec / 1000000L);
}

/* What `xylem-display VERB [ARG]` prints into buf (its stderr with
   `want_stderr`, its stdout otherwise); false when the script is missing,
   fails or takes longer than JW_XYLEM_DISPLAY_ASK_MS. */
static bool jw__display_ask(const char *verb, const char *arg, bool want_stderr,
                            char *buf, size_t size) {
    const char *bin = jw__display_bin();
    buf[0] = '\0';
    if (access(bin, X_OK) != 0) {
        return false;
    }
    int fds[2];
    if (pipe2(fds, O_CLOEXEC) != 0) {
        return false;
    }
    char *argv[] = { (char *)"xylem-display", (char *)verb, (char *)arg, NULL };
    posix_spawn_file_actions_t fa;
    if (posix_spawn_file_actions_init(&fa) != 0) {
        close(fds[0]);
        close(fds[1]);
        return false;
    }
    posix_spawn_file_actions_adddup2(&fa, fds[1], want_stderr ? STDERR_FILENO : STDOUT_FILENO);
    posix_spawn_file_actions_addopen(&fa, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&fa, want_stderr ? STDOUT_FILENO : STDERR_FILENO,
                                     "/dev/null", O_WRONLY, 0);
    pid_t pid = -1;
    int rc = posix_spawn(&pid, bin, &fa, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    close(fds[1]);
    if (rc != 0) {
        close(fds[0]);
        return false;
    }

    size_t used = 0;
    long long deadline = jw__display_now_ms() + JW_XYLEM_DISPLAY_ASK_MS;
    bool timed_out = false;
    for (;;) {
        long long left = deadline - jw__display_now_ms();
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
        char chunk[128];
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

/* What `xylem-display info` said, asked once: it takes 70 ms on the MLP1, and
   every start wants several of its lines. No answer isn't kept. */
static const char *jw__display_info(void) {
    static char info[1024];
    static bool answered;
    if (!answered) {
        answered = jw__display_ask("info", NULL, false, info, sizeof(info));
    }
    return answered ? info : NULL;
}

static void jw__display_load(void) {
    if (s_display_asked) {
        return;
    }
    s_display_asked = true;
    char line[256];
    if (!jw__display_ask("rates", NULL, false, line, sizeof(line))) {
        return;
    }
    char *p = line;
    while (*p && s_display_rate_count < JW_XYLEM_DISPLAY_MAX_RATES) {
        char *end = NULL;
        long hz = strtol(p, &end, 10);
        if (end == p) {
            break;
        }
        if (hz > 0 && hz <= 1000) {
            s_display_rates[s_display_rate_count++] = (int)hz;
        }
        p = end;
    }
    if (s_display_rate_count >= 2) {
        jw_log_info("display: the OS offers refresh rates %s", line);
    }
}

bool jw_xylem_display_offered(void) {
    jw__display_load();
    return s_display_rate_count >= 2;
}

bool jw_xylem_display_offers(int hz) {
    if (!jw_xylem_display_offered()) {
        return false;
    }
    for (int i = 0; i < s_display_rate_count; i++) {
        if (s_display_rates[i] == hz) {
            return true;
        }
    }
    return false;
}

int jw_xylem_display_rate(void) {
    FILE *fp = fopen(jw__display_rate_file(), "re");
    if (!fp) {
        return -1;
    }
    int hz = -1;
    if (fscanf(fp, "%d", &hz) != 1 || hz <= 0) {
        hz = -1;
    }
    fclose(fp);
    return hz;
}

int jw_xylem_display_set(int hz) {
    if (!jw_xylem_display_offers(hz)) {
        return -1;
    }
    /* The launcher goes whatever the script answered: once it has started,
       Weston may have been restarted even if it then failed. Only the one that
       runs now: it may have ended with its display, and another started on the
       new Weston already. */
    char command[512];
    int n = snprintf(command, sizeof(command),
                     "p=$(pidof jawaka-launcher); '%s' rate %d; kill -9 $p 2>/dev/null; exit 0",
                     jw__display_bin(), hz);
    if (n < 0 || (size_t)n >= sizeof(command) || strchr(jw__display_bin(), '\'')) {
        return -1;
    }
    return jw_weston_initd_spawn_detached(command);
}

/* ── Colour temperature ─────────────────────────────────────────────────── */

bool jw_xylem_display_temperature_offered(void) {
    if (s_temp_asked) {
        return s_temp_offered;
    }
    s_temp_asked = true;
    const char *info = jw__display_info();
    if (!info) {
        return false;
    }
    /* A line that starts "temperature=": the chosen kelvin. Ignore
       "temperature-applied=" and every other key. */
    for (const char *line = info; line && *line; ) {
        if (strncmp(line, "temperature=", 12) == 0) {
            const char *val = line + 12;
            char *end = NULL;
            long kelvin = strtol(val, &end, 10);
            if (end != val && (*end == '\0' || *end == '\n' || *end == '\r') &&
                kelvin > 0 && kelvin <= 100000) {
                s_temp_kelvin = (int)kelvin;
                s_temp_offered = true;
            }
            break;
        }
        line = strchr(line, '\n');
        if (line) {
            line++;
        }
    }
    if (s_temp_offered) {
        jw_log_info("display: the OS offers colour temperature (%d K)", s_temp_kelvin);
    }
    return s_temp_offered;
}

int jw_xylem_display_temperature(void) {
    if (!jw_xylem_display_temperature_offered()) {
        return -1;
    }
    return s_temp_kelvin;
}

int jw_xylem_display_set_temperature(int kelvin) {
    if (!jw_xylem_display_temperature_offered()) {
        return -1;
    }
    char arg[16];
    snprintf(arg, sizeof(arg), "%d", kelvin);
    char said[256];
    if (!jw__display_ask("temperature", arg, true, said, sizeof(said))) {
        size_t len = strcspn(said, "\r\n");
        said[len] = '\0';
        jw_log_warn("display: temperature %d K failed: %s",
                    kelvin, said[0] ? said : "no answer");
        return -1;
    }
    s_temp_kelvin = kelvin;
    return 0;
}

/* ── One screen or two ──────────────────────────────────────────────────── */

bool jw_xylem_display_screens_offered(void) {
    if (s_screens_asked) {
        return s_screens_offered;
    }
    s_screens_asked = true;
    const char *info = jw__display_info();
    if (!info) {
        return false;
    }
    /* A line that starts "screens=": the choice, 1 or 2. */
    for (const char *line = info; line && *line; ) {
        if (strncmp(line, "screens=", 8) == 0) {
            s_screens_offered = true;
            break;
        }
        line = strchr(line, '\n');
        if (line) {
            line++;
        }
    }
    if (s_screens_offered) {
        jw_log_info("display: the OS offers one screen or two");
    }
    return s_screens_offered;
}

int jw_xylem_display_screens(void) {
    FILE *fp = fopen(jw__display_screens_file(), "re");
    if (!fp) {
        return 1;
    }
    int count = 1;
    if (fscanf(fp, "%d", &count) != 1 || count != 2) {
        count = 1;
    }
    fclose(fp);
    return count;
}

int jw_xylem_display_set_screens(int count) {
    if ((count != 1 && count != 2) || !jw_xylem_display_screens_offered() ||
        strchr(jw__display_bin(), '\'')) {
        return -1;
    }
    /* The choice first, and here, so a refusal is one the settings row can
       show and nothing restarts after it. */
    char said[256];
    if (!jw__display_ask("screens", count == 2 ? "2" : "1", true, said, sizeof(said))) {
        size_t len = strcspn(said, "\n");
        said[len] = '\0';
        jw_log_warn("display: %d screen(s) refused: %s", count, said[0] ? said : "no answer");
        return -1;
    }
    /* The launcher goes whatever the restart answered, as for a rate. */
    char command[512];
    int n = snprintf(command, sizeof(command),
                     "p=$(pidof jawaka-launcher); '%s' restart; kill -9 $p 2>/dev/null; exit 0",
                     jw__display_bin());
    if (n < 0 || (size_t)n >= sizeof(command)) {
        return -1;
    }
    return jw_weston_initd_spawn_detached(command);
}

/* ── A TV on the HDMI port ──────────────────────────────────────────────── */

static const char *const kHdmiWords[] = {
    [JW_XYLEM_HDMI_OFF] = "off", [JW_XYLEM_HDMI_TV] = "tv", [JW_XYLEM_HDMI_BOTH] = "both",
};

/* The choice a word names, which ends at a space or the end of its line; -1
   for any other. */
static int jw__display_hdmi_word(const char *text) {
    size_t len = strcspn(text, " \r\n");
    for (int i = 0; i < (int)(sizeof(kHdmiWords) / sizeof(kHdmiWords[0])); i++) {
        if (strlen(kHdmiWords[i]) == len && strncmp(text, kHdmiWords[i], len) == 0) {
            return i;
        }
    }
    return -1;
}

bool jw_xylem_display_hdmi_offered(void) {
    if (s_hdmi_asked) {
        return s_hdmi_choice >= 0;
    }
    s_hdmi_asked = true;
    const char *info = jw__display_info();
    if (!info) {
        return false;
    }
    /* A line that starts "hdmi=": the choice. "hdmi-picture=": on or off. */
    for (const char *line = info; line && *line; ) {
        if (strncmp(line, "hdmi=", 5) == 0) {
            s_hdmi_choice = jw__display_hdmi_word(line + 5);
        } else if (strncmp(line, "hdmi-picture=", 13) == 0) {
            s_hdmi_found_dark = jw__display_hdmi_word(line + 13) == JW_XYLEM_HDMI_OFF;
        }
        line = strchr(line, '\n');
        if (line) {
            line++;
        }
    }
    if (s_hdmi_choice >= 0) {
        jw_log_info("display: the OS offers HDMI output (%s)", kHdmiWords[s_hdmi_choice]);
    }
    return s_hdmi_choice >= 0;
}

int jw_xylem_display_hdmi(void) {
    return jw_xylem_display_hdmi_offered() ? s_hdmi_choice : -1;
}

int jw_xylem_display_set_hdmi(int choice) {
    if (choice < JW_XYLEM_HDMI_OFF || choice > JW_XYLEM_HDMI_BOTH ||
        !jw_xylem_display_hdmi_offered()) {
        return -1;
    }
    char said[256];
    if (jw__display_ask("hdmi", kHdmiWords[choice], true, said, sizeof(said))) {
        s_hdmi_choice = choice;
        return 0;
    }
    said[strcspn(said, "\r\n")] = '\0';
    jw_log_warn("display: hdmi %s failed: %s", kHdmiWords[choice], said[0] ? said : "no answer");
    /* The compositor didn't take it, but the OS may have kept it. */
    int kept = -1;
    if (jw__display_ask("hdmi", NULL, false, said, sizeof(said))) {
        kept = jw__display_hdmi_word(said);
    }
    if (kept >= 0) {
        s_hdmi_choice = kept;
    }
    return -1;
}

void jw_xylem_display_hdmi_now(jw_xylem_hdmi_now *out) {
    memset(out, 0, sizeof(*out));
    FILE *fp = fopen(jw__display_hdmi_file(), "re");
    if (!fp) {
        return;
    }
    char line[64] = "";
    if (!fgets(line, sizeof(line), fp)) {
        line[0] = '\0';
    }
    fclose(fp);
    int active = jw__display_hdmi_word(line);
    if (active <= JW_XYLEM_HDMI_OFF) {
        return;
    }
    out->active = (jw_xylem_hdmi)active;
    int width = 0, height = 0, hz = 0;
    if (sscanf(line + strlen(kHdmiWords[active]), " %dx%d@%d", &width, &height, &hz) == 3 &&
        width > 0 && height > 0 && hz > 0) {
        out->width = width;
        out->height = height;
        out->hz = hz;
    }
}

int jw_xylem_hdmi_frame_rate(const jw_xylem_hdmi_now *now, int panel_hz) {
    if (now->active == JW_XYLEM_HDMI_OFF || now->hz <= 0) {
        return panel_hz;
    }
    if (now->active == JW_XYLEM_HDMI_BOTH && panel_hz > now->hz) {
        return panel_hz;
    }
    return now->hz;
}

bool jw_xylem_display_tv_alone(void) {
    jw_xylem_hdmi_now now;
    jw_xylem_display_hdmi_now(&now);
    return now.active == JW_XYLEM_HDMI_TV;
}

/* ── The TV's picture, off with the screen ──────────────────────────────── */

/* One thread runs the script for this, so an off and an on can't overtake each
   other and nobody who turns the screen off or on waits for them. It asks for
   the last wish each time: one replaced before its turn never reaches the OS. */
static pthread_mutex_t s_picture_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_picture_changed;   /* a new wish, or one done */
static bool s_picture_running;             /* the thread, and s_picture_changed */
static bool s_picture_on = true;           /* the last wish */
static unsigned s_picture_wished;          /* counts the wishes ... */
static unsigned s_picture_done;            /* ... and is the last one seen to */

/* Wait, with the lock held, for a change until `until_ms`; false once that
   has passed. */
static bool jw__picture_wait(long long until_ms) {
    struct timespec ts = {
        .tv_sec = (time_t)(until_ms / 1000LL),
        .tv_nsec = (long)(until_ms % 1000LL) * 1000000L,
    };
    return pthread_cond_timedwait(&s_picture_changed, &s_picture_lock, &ts) != ETIMEDOUT;
}

static bool jw__picture_ask(bool on, bool loud) {
    char said[256];
    if (jw__display_ask("hdmi-picture", on ? "on" : "off", true, said, sizeof(said))) {
        return true;
    }
    said[strcspn(said, "\r\n")] = '\0';
    if (loud) {
        jw_log_warn("display: hdmi-picture %s failed: %s", on ? "on" : "off",
                    said[0] ? said : "no answer");
    }
    return false;
}

static void *jw__picture_main(void *arg) {
    (void)arg;
    int tries = 0;
    pthread_mutex_lock(&s_picture_lock);
    for (;;) {
        while (s_picture_done == s_picture_wished) {
            pthread_cond_wait(&s_picture_changed, &s_picture_lock);
        }
        unsigned wish = s_picture_wished;
        bool on = s_picture_on;
        pthread_mutex_unlock(&s_picture_lock);
        bool taken = jw__picture_ask(on, tries < JW_XYLEM_PICTURE_TRIES);
        pthread_mutex_lock(&s_picture_lock);

        if (wish != s_picture_wished) {
            tries = 0;   /* another wish since: that one now */
        } else if (taken || (!on && tries + 1 >= JW_XYLEM_PICTURE_TRIES)) {
            if (taken && tries >= JW_XYLEM_PICTURE_TRIES) {
                jw_log_info("display: hdmi-picture on taken after %d tries", tries + 1);
            }
            tries = 0;
            s_picture_done = wish;
            pthread_cond_broadcast(&s_picture_changed);
        } else {
            tries++;
            long long gap = JW_XYLEM_PICTURE_RETRY_MS;
            for (int i = 1; on && i < tries && gap < JW_XYLEM_PICTURE_ON_RETRY_MAX_MS; i++) {
                gap *= 2;
            }
            if (gap > JW_XYLEM_PICTURE_ON_RETRY_MAX_MS) {
                gap = JW_XYLEM_PICTURE_ON_RETRY_MAX_MS;
            }
            long long until = jw__display_now_ms() + gap;
            while (wish == s_picture_wished && jw__picture_wait(until)) {
            }
        }
    }
    return NULL;
}

/* With the lock held. */
static bool jw__picture_start_thread(void) {
    if (s_picture_running) {
        return true;
    }
    pthread_condattr_t attr;
    if (pthread_condattr_init(&attr) != 0) {
        return false;
    }
    /* The clock jw__display_now_ms reads: it doesn't jump, and stands still
       while the device sleeps. */
    int rc = pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    if (rc == 0) {
        rc = pthread_cond_init(&s_picture_changed, &attr);
    }
    pthread_condattr_destroy(&attr);
    if (rc != 0) {
        return false;
    }
    pthread_t thread;
    rc = pthread_create(&thread, NULL, jw__picture_main, NULL);
    if (rc != 0) {
        pthread_cond_destroy(&s_picture_changed);
        jw_log_warn("display: no thread for the TV's picture: %s", strerror(rc));
        return false;
    }
    pthread_detach(thread);
    s_picture_running = true;
    return true;
}

void jw_xylem_display_set_picture(bool on) {
    if (!jw_xylem_display_hdmi_offered()) {
        return;
    }
    pthread_mutex_lock(&s_picture_lock);
    if (jw__picture_start_thread()) {
        s_picture_on = on;
        s_picture_wished++;
        pthread_cond_broadcast(&s_picture_changed);
    }
    pthread_mutex_unlock(&s_picture_lock);
}

bool jw_xylem_display_settle_picture(int wait_ms) {
    long long until = jw__display_now_ms() + wait_ms;
    bool in_time = true;
    pthread_mutex_lock(&s_picture_lock);
    while (s_picture_running && s_picture_done != s_picture_wished && in_time) {
        in_time = jw__picture_wait(until);
    }
    bool settled = s_picture_done == s_picture_wished;
    pthread_mutex_unlock(&s_picture_lock);
    return settled;
}

void jw_xylem_display_recover_picture(void) {
    if (jw_xylem_display_hdmi_offered() && s_hdmi_found_dark) {
        s_hdmi_found_dark = false;
        jw_log_info("display: the TV's picture was left off, turning it on");
        jw_xylem_display_set_picture(true);
    }
}

/* `jawaka-osd --screen NAME` on xylem (OS=xylem): see osd_screen.h. */
#include "cmd/jawaka-osd/osd_backend.h"
#include "cmd/jawaka-osd/osd_screen.h"

#include "internal/core/log.h"
#include "internal/i18n/i18n.h"
#include "internal/platform/platform_id.h"
#include "internal/settings/appearance.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/fb.h>
#include <poll.h>
#include <signal.h>
#include <sqlite3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

static volatile sig_atomic_t s_stop;
static int s_wake[2] = { -1, -1 };

static void jw__on_signal(int signo) {
    (void)signo;
    s_stop = 1;
    if (s_wake[1] >= 0) {
        int saved = errno;
        ssize_t n = write(s_wake[1], "s", 1);
        (void)n;
        errno = saved;
    }
}

static int jw__env_size(const char *name, int fallback) {
    const char *value = getenv(name);
    if (!value || !value[0]) return fallback;
    char *end = NULL;
    long parsed = strtol(value, &end, 10);
    return (end && *end == '\0' && parsed > 0 && parsed <= 4096) ? (int)parsed : fallback;
}

static uint64_t jw__now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

/* The language jawakad gave its children, else the one saved in the library.
   The session starts screens after jawakad has gone, without its
   environment. Read as immutable: no lock, no journal, nothing written to a
   card that is being closed. */
static void jw__language(char *out, size_t size) {
    out[0] = '\0';
    const char *env = getenv("UMRK_LANGUAGE");
    if (!env || !env[0]) env = getenv("JAWAKA_LANGUAGE");
    if (env && env[0]) {
        snprintf(out, size, "%s", env);
        return;
    }
    const char *state = getenv("UMRK_INTERNAL_DATA_PATH");
    if (!state || !state[0] || strpbrk(state, "?#%")) return;
    char uri[PATH_MAX + 32];
    int n = snprintf(uri, sizeof(uri), "file:%s/library.db?immutable=1", state);
    if (n <= 0 || (size_t)n >= sizeof(uri)) return;
    sqlite3 *db = NULL;
    if (sqlite3_open_v2(uri, &db, SQLITE_OPEN_READONLY | SQLITE_OPEN_URI, NULL) == SQLITE_OK) {
        sqlite3_stmt *stmt = NULL;
        if (sqlite3_prepare_v2(db, "SELECT value FROM settings WHERE key = 'language';",
                               -1, &stmt, NULL) == SQLITE_OK &&
            sqlite3_step(stmt) == SQLITE_ROW) {
            const unsigned char *value = sqlite3_column_text(stmt, 0);
            if (value) snprintf(out, size, "%s", (const char *)value);
        }
        sqlite3_finalize(stmt);
    }
    sqlite3_close(db);
}

/* The launcher's face for a CJK language (jw_appearance_font_path_for_language
   in internal/settings/appearance.c): the UI fonts have no such glyphs. Set
   only when the environment names no font of its own. */
static void jw__font_for_language(const char *lang) {
    const char *set = getenv("CAT_FONT_PATH");
    if ((set && set[0]) || !lang || !jw_i18n_language_is_cjk(lang)) return;
    const char *path = strncmp(lang, "ja", 2) == 0 ? JW_APPEARANCE_JA_FONT_PATH
                     : strncmp(lang, "ko", 2) == 0 ? JW_APPEARANCE_KO_FONT_PATH
                     : JW_APPEARANCE_CJK_FONT_PATH;
    setenv("CAT_FONT_PATH", path, 1);
}

/* The framebuffer the kernel shows once Weston is gone. JAWAKA_OSD_FB names
   another device, and with JAWAKA_OSD_FB_GEOMETRY=WxH a plain file stands in
   for one (tests): 32 bits, XRGB. */
static int jw__write_fb(const char *name, const uint32_t *picture, int w, int h) {
    const char *path = getenv("JAWAKA_OSD_FB");
    if (!path || !path[0]) path = "/dev/fb0";
    int fd = open(path, O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        jw_log_warn("screen %s: no framebuffer at %s: %s", name, path, strerror(errno));
        return -1;
    }
    jw_osd_fb_info fb = { 0 };
    struct fb_var_screeninfo var;
    struct fb_fix_screeninfo fix;
    const char *geometry = getenv("JAWAKA_OSD_FB_GEOMETRY");
    if (ioctl(fd, FBIOGET_VSCREENINFO, &var) == 0 && ioctl(fd, FBIOGET_FSCREENINFO, &fix) == 0) {
        fb = (jw_osd_fb_info){
            .width = (int)var.xres, .height = (int)var.yres,
            .x_offset = (int)var.xoffset, .y_offset = (int)var.yoffset,
            .line_length = (int)fix.line_length, .bits_per_pixel = (int)var.bits_per_pixel,
            .red_shift = (int)var.red.offset, .green_shift = (int)var.green.offset,
            .blue_shift = (int)var.blue.offset,
        };
    } else if (geometry && sscanf(geometry, "%dx%d", &fb.width, &fb.height) == 2 &&
               fb.width > 0 && fb.height > 0 && fb.width <= 4096 && fb.height <= 4096) {
        fb.line_length = fb.width * 4;
        fb.bits_per_pixel = 32;
        fb.red_shift = 16;
        fb.green_shift = 8;
        fb.blue_shift = 0;
    } else {
        jw_log_warn("screen %s: %s is not a framebuffer", name, path);
        close(fd);
        return -1;
    }
    if (fb.bits_per_pixel != 32 || fb.width <= 0 || fb.height <= 0 ||
        fb.line_length < (fb.x_offset + fb.width) * 4) {
        jw_log_warn("screen %s: framebuffer %dx%d at %d bits isn't one to draw",
                    name, fb.width, fb.height, fb.bits_per_pixel);
        close(fd);
        return -1;
    }
    int turn = jw_osd_screen_fb_turn(&fb, w, h, JW_LEAF_PANEL_TURN);
    uint8_t *row = malloc((size_t)fb.width * 4u);
    int rc = row ? 0 : -1;
    for (int y = 0; rc == 0 && y < fb.height; y++) {
        jw_osd_screen_fb_row(picture, w, h, &fb, turn, y, row);
        off_t at = (off_t)(fb.y_offset + y) * fb.line_length + (off_t)fb.x_offset * 4;
        if (pwrite(fd, row, (size_t)fb.width * 4u, at) != (ssize_t)fb.width * 4) rc = -1;
    }
    free(row);
    close(fd);
    if (rc != 0) {
        jw_log_warn("screen %s: could not write %s", name, path);
    } else {
        jw_log_info("screen %s: drawn into %s (%dx%d, %d quarter turns)",
                    name, path, fb.width, fb.height, turn);
    }
    return rc;
}

int jw_osd_screen_main(int argc, char *argv[]) {
    if (argc != 3 || strcmp(argv[1], "--screen") != 0) {
        fprintf(stderr, "usage: jawaka-osd [--screen NAME]\n");
        return 2;
    }
    const jw_osd_screen *screen = jw_osd_screen_find(argv[2]);
    if (!screen) {
        fprintf(stderr, "jawaka-osd: no screen named %s\n", argv[2]);
        return 2;
    }
    if (pipe(s_wake) == 0) {
        for (int i = 0; i < 2; i++) {
            fcntl(s_wake[i], F_SETFD, FD_CLOEXEC);
            fcntl(s_wake[i], F_SETFL, fcntl(s_wake[i], F_GETFL) | O_NONBLOCK);
        }
    } else {
        s_wake[0] = s_wake[1] = -1;
    }
    signal(SIGTERM, jw__on_signal);
    signal(SIGINT, jw__on_signal);
    signal(SIGPIPE, SIG_IGN);

    char language[JW_I18N_CODE_MAX];
    jw__language(language, sizeof(language));
    (void)jw_i18n_load(language[0] ? language : NULL);
    jw__font_for_language(jw_i18n_language());

    /* The OSD's own size, so the Wayland surface takes the picture as it is. */
    int w = jw__env_size("CAT_WINDOW_WIDTH", JW_LEAF_SCREEN_WIDTH);
    int h = jw__env_size("CAT_WINDOW_HEIGHT", JW_LEAF_SCREEN_HEIGHT);
    uint32_t *picture = calloc((size_t)w * (size_t)h, sizeof(*picture));
    if (!picture) return 1;
    (void)jw_osd_screen_render(screen, picture, w, h);

    /* The framebuffer first: it is what stays when Weston goes. */
    (void)jw__write_fb(screen->name, picture, w, h);
    bool wayland = jw_osd_backend_init() == 0 &&
                   jw_osd_backend_show_picture(picture, w, h) == 0;
    jw_log_info("screen %s: %s (language %s)", screen->name,
                wayland ? "over Weston" : "no compositor; the framebuffer only",
                jw_i18n_language());

    while (!s_stop) {
        struct pollfd fds[2];
        nfds_t count = 0;
        int display_fd = wayland ? jw_osd_backend_event_fd() : -1;
        if (display_fd >= 0) fds[count++] = (struct pollfd){ .fd = display_fd, .events = POLLIN };
        if (s_wake[0] >= 0) fds[count++] = (struct pollfd){ .fd = s_wake[0], .events = POLLIN };
        if (poll(fds, count, s_wake[0] >= 0 ? -1 : 1000) < 0 && errno != EINTR) {
            usleep(100000);
        }
        if (!wayland) continue;
        jw_osd_backend_tick(jw__now_ms());
        if (jw_osd_backend_lost()) {
            /* Weston has gone (the barrier stops it): the panel shows the
               framebuffer now. Draw it again, in case anything else did. */
            wayland = false;
            (void)jw__write_fb(screen->name, picture, w, h);
        }
    }

    jw_osd_backend_shutdown();
    jw_i18n_shutdown();
    free(picture);
    for (int i = 0; i < 2; i++) {
        if (s_wake[i] >= 0) close(s_wake[i]);
    }
    return 0;
}

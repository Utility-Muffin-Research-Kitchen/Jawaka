#include "cmd/jawaka-osd/osd_screen.h"

#include "cmd/jawaka-osd/osd_utf8.h"
#include "internal/i18n/i18n.h"

#include <string.h>

/* The session's names; the text follows stock's screens
   (miniloong-launcher-switcher tools/storage-recovery/generate.swift) but for
   the power button: xylem's session doesn't read it, so no screen offers a
   press or a hold. */
static const jw_osd_screen kScreens[] = {
    /* jawakad has finished; the session closes storage and powers off. */
    { "turning-off", JW_UI("Turning off"), NULL },
    { "restarting", JW_UI("Restarting"), NULL },
    /* jawakad couldn't prove a game or an app stopped: the session waits for
       it (power_pause). */
    { "paused-app", JW_UI("An app didn't close"),
      JW_UI("It may not have saved everything. Leaf is waiting for it.") },
    /* The card or the root wouldn't go read-only: the barrier tries again. */
    { "paused-storage", JW_UI("Shutdown paused"),
      JW_UI("Something is still saving to your SD card. Leaf will keep trying.") },
};

const jw_osd_screen *jw_osd_screen_find(const char *name) {
    if (!name) return NULL;
    for (size_t i = 0; i < sizeof(kScreens) / sizeof(kScreens[0]); i++) {
        if (strcmp(kScreens[i].name, name) == 0) return &kScreens[i];
    }
    return NULL;
}

const jw_osd_screen *jw_osd_screen_at(size_t index) {
    return index < sizeof(kScreens) / sizeof(kScreens[0]) ? &kScreens[index] : NULL;
}

static size_t jw__next_char(const char *s, size_t pos) {
    if (!s[pos]) return pos;
    pos++;
    while (s[pos] && ((unsigned char)s[pos] & 0xC0) == 0x80) pos++;
    return pos;
}

static bool jw__fits(const char *s, size_t len, int max_w, jw_osd_measure_fn measure,
                     void *ctx, char *buf) {
    if (len >= JW_OSD_SCREEN_LINE_MAX) return false;
    memcpy(buf, s, len);
    buf[len] = '\0';
    return measure(ctx, buf) <= max_w;
}

int jw_osd_screen_wrap(const char *text, int max_w, jw_osd_measure_fn measure,
                       void *ctx, char lines[][JW_OSD_SCREEN_LINE_MAX], int max_lines) {
    if (!lines || max_lines < 1) return 0;
    lines[0][0] = '\0';
    if (!text || !measure || max_w < 1) return 0;

    char buf[JW_OSD_SCREEN_LINE_MAX];
    int n = 0;
    const char *p = text;
    for (;;) {
        while (*p == ' ') p++;
        if (!*p) break;

        /* Whole words while they fit. */
        size_t take = 0;
        for (size_t end = 0;;) {
            while (p[end] == ' ') end++;
            if (!p[end]) break;
            while (p[end] && p[end] != ' ') end++;
            if (!jw__fits(p, end, max_w, measure, ctx, buf)) break;
            take = end;
        }
        /* A first word wider than a line, or text without spaces: as many
           characters as fit, and at least one so the wrap always moves on. */
        if (take == 0) {
            for (size_t end = jw__next_char(p, 0);; end = jw__next_char(p, end)) {
                if (!jw__fits(p, end, max_w, measure, ctx, buf)) break;
                take = end;
                if (!p[end] || p[end] == ' ') break;
            }
            if (take == 0) take = jw__next_char(p, 0);
        }

        bool more = false;
        for (const char *q = p + take; *q; q++) {
            if (*q != ' ') {
                more = true;
                break;
            }
        }
        if (more && n == max_lines - 1) {
            /* No line left: the rest on this one, shortened. */
            (void)jw_osd_fit_text(p, max_w, measure, ctx, lines[n], JW_OSD_SCREEN_LINE_MAX);
            return n + 1;
        }
        if (take >= JW_OSD_SCREEN_LINE_MAX) {
            take = jw_osd_utf8_boundary(p, JW_OSD_SCREEN_LINE_MAX - 1);
        }
        memcpy(lines[n], p, take);
        lines[n][take] = '\0';
        n++;
        p += take;
    }
    return n;
}

int jw_osd_screen_fb_turn(const jw_osd_fb_info *fb, int w, int h, int board_turn) {
    if (!fb || (fb->width == w && fb->height == h)) return 0;
    return ((board_turn % 4) + 4) % 4;
}

void jw_osd_screen_fb_row(const uint32_t *picture, int w, int h,
                          const jw_osd_fb_info *fb, int turn, int fb_y,
                          uint8_t *out) {
    if (!fb || !out) return;
    for (int fx = 0; fx < fb->width; fx++) {
        /* The picture's pixel that lands on (fx, fb_y). Turn 1: the picture is
           the framebuffer turned a quarter clockwise, so its columns are the
           framebuffer's rows read from the bottom up. */
        int x, y;
        switch (turn) {
            case 1: x = fb->height - 1 - fb_y; y = fx; break;
            case 2: x = fb->width - 1 - fx; y = fb->height - 1 - fb_y; break;
            case 3: x = fb_y; y = fb->width - 1 - fx; break;
            default: x = fx; y = fb_y; break;
        }
        uint32_t rgb = 0;
        if (picture && x >= 0 && x < w && y >= 0 && y < h) {
            rgb = picture[(size_t)y * (size_t)w + (size_t)x];
        }
        uint32_t px = ((rgb >> 16) & 0xFFu) << fb->red_shift |
                      ((rgb >> 8) & 0xFFu) << fb->green_shift |
                      (rgb & 0xFFu) << fb->blue_shift;
        memcpy(out + (size_t)fx * 4u, &px, sizeof(px));
    }
}

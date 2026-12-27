#ifndef JW_PLATFORM_SCANOUT_CAPTURE_H
#define JW_PLATFORM_SCANOUT_CAPTURE_H

/* Reading what the display shows with the on-device `kmsgrab` tool, for the
   screenshot hotkey (jawakad) and the in-game menu's paused-frame still
   (jawaka-menu).

   kmsgrab writes the CRTC's framebuffer raw (bytes B,G,R,X) to stdout and
   describes it on stderr as "fb handle=N size=WxH(PITCH)". On the MLP1 panel
   that is the portrait 720x960 buffer, mounted sideways, so it is turned 90°
   clockwise to be upright. While a TV has the picture alone it is the TV's
   buffer: landscape, already upright, the TV's size, and the panel-sized
   picture in its middle with black around it. Reading the size line instead of
   assuming the panel's is what keeps TV captures from coming out scrambled.

   Which CRTC shows the picture changes when a TV comes or goes, so kmsgrab is
   asked at each grab (leaf-contracts docs/xylem-os.md, "Reading the screen").
   Asking costs one short process: it reads, and probes no connector. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct {
    int width;
    int height;
    int pitch;   /* bytes per row */
} jw_scanout_format;

/* Parse kmsgrab's "size=WxH(PITCH)". False when absent or implausible. */
static inline bool jw_scanout_parse_header(const char *text, jw_scanout_format *out) {
    const char *p = text ? strstr(text, "size=") : NULL;
    int w = 0, h = 0, pitch = 0;
    if (!p || sscanf(p, "size=%dx%d(%d)", &w, &h, &pitch) != 3) {
        return false;
    }
    if (w <= 0 || h <= 0 || w > 8192 || h > 8192 || pitch < w * 4 || pitch > w * 16) {
        return false;
    }
    out->width = w;
    out->height = h;
    out->pitch = pitch;
    return true;
}

/* The CRTC in a "Valid crtcs: N" line of kmsgrab's, the one to read; -1 when
   there is none, which is what it says when nothing shows a picture. */
static inline int jw_scanout_parse_crtc(const char *text) {
    const char *p = text ? strstr(text, "Valid crtcs:") : NULL;
    int crtc = -1;
    if (!p || sscanf(p + strlen("Valid crtcs:"), "%*[ \t]%d", &crtc) != 1 || crtc <= 0) {
        return -1;
    }
    return crtc;
}

/* A portrait buffer is the sideways-mounted panel's. */
static inline bool jw_scanout_is_portrait(const jw_scanout_format *f) {
    return f->height > f->width;
}

/* The picture itself in a TV's buffer: `width` x `height`, the size Leaf's
   programs draw, in the middle. Returns where it starts in `raw` and narrows
   `f` to it; the pitch stays. The panel's own buffer, a TV no bigger than the
   picture, and a size of 0 (a board without an HDMI port) are left alone. */
static inline const uint8_t *jw_scanout_middle(const uint8_t *raw, jw_scanout_format *f,
                                               int width, int height) {
    if (jw_scanout_is_portrait(f) || width <= 0 || height <= 0) {
        return raw;
    }
    int x = f->width > width ? (f->width - width) / 2 : 0;
    int y = f->height > height ? (f->height - height) / 2 : 0;
    f->width = f->width > width ? width : f->width;
    f->height = f->height > height ? height : f->height;
    return raw + (size_t)y * (size_t)f->pitch + (size_t)x * 4u;
}

/* The size of the upright image. */
static inline void jw_scanout_upright_size(const jw_scanout_format *f, int *w, int *h) {
    if (jw_scanout_is_portrait(f)) {
        *w = f->height;
        *h = f->width;
    } else {
        *w = f->width;
        *h = f->height;
    }
}

enum {
    JW_SCANOUT_RGB24 = 3,   /* R,G,B: the screenshot PNG */
    JW_SCANOUT_BGRA32 = 4,  /* B,G,R,255: SDL ARGB8888 on little-endian */
};

/* Convert a raw B,G,R,X frame to an upright image in `dst`, which holds
   upright width * height * out_bpp bytes. */
static inline void jw_scanout_to_upright(const uint8_t *raw, const jw_scanout_format *f,
                                         int out_bpp, uint8_t *dst) {
    int ow = 0, oh = 0;
    jw_scanout_upright_size(f, &ow, &oh);
    bool rotate = jw_scanout_is_portrait(f);
    for (int y = 0; y < f->height; y++) {
        const uint8_t *row = raw + (size_t)y * (size_t)f->pitch;
        for (int x = 0; x < f->width; x++) {
            const uint8_t *px = row + (size_t)x * 4u;
            int nx = rotate ? f->height - 1 - y : x;   /* 90° clockwise */
            int ny = rotate ? x : y;
            uint8_t *o = dst + ((size_t)ny * (size_t)ow + (size_t)nx) * (size_t)out_bpp;
            if (out_bpp == JW_SCANOUT_RGB24) {
                o[0] = px[2];
                o[1] = px[1];
                o[2] = px[0];
            } else {
                o[0] = px[0];
                o[1] = px[1];
                o[2] = px[2];
                o[3] = 255;
            }
        }
    }
}

/* Largest frame accepted: 4K at 4 bytes per pixel, with room for a wide pitch. */
#define JW_SCANOUT_MAX_BYTES ((size_t)64 * 1024 * 1024)

/* Run `kmsgrab --crtc <crtc>` (`tool` is its path) and return the raw frame,
   malloc'd, with its format; NULL on any failure. The size line goes through a
   temp file in /tmp, since popen gives only stdout. */
static inline uint8_t *jw_scanout_grab(const char *tool, int crtc, jw_scanout_format *fmt) {
    char err_path[] = "/tmp/jw-kmsgrab-XXXXXX";
    int fd = mkstemp(err_path);
    if (fd < 0) {
        return NULL;
    }
    close(fd);
    char cmd[160];
    int n = snprintf(cmd, sizeof(cmd), "%s --crtc %d 2>'%s'", tool, crtc, err_path);
    FILE *cap = (n > 0 && (size_t)n < sizeof(cmd)) ? popen(cmd, "r") : NULL;
    if (!cap) {
        unlink(err_path);
        return NULL;
    }
    uint8_t *buf = NULL;
    size_t cap_size = 0, got = 0;
    bool ok = true;
    for (;;) {
        if (got == cap_size) {
            size_t want = cap_size ? cap_size * 2 : (size_t)4 * 1024 * 1024;
            uint8_t *grown = want <= JW_SCANOUT_MAX_BYTES ? (uint8_t *)realloc(buf, want) : NULL;
            if (!grown) {
                ok = false;
                break;
            }
            buf = grown;
            cap_size = want;
        }
        size_t r = fread(buf + got, 1, cap_size - got, cap);
        if (r == 0) {
            break;
        }
        got += r;
    }
    pclose(cap);

    char text[512] = "";
    FILE *ef = fopen(err_path, "r");
    if (ef) {
        size_t t = fread(text, 1, sizeof(text) - 1, ef);
        text[t] = '\0';
        fclose(ef);
    }
    unlink(err_path);

    if (!ok || !jw_scanout_parse_header(text, fmt) ||
        got < (size_t)fmt->pitch * (size_t)fmt->height) {
        free(buf);
        return NULL;
    }
    return buf;
}

/* The CRTC `tool` says shows a picture now, or -1. */
static inline int jw_scanout_shown_crtc(const char *tool) {
    char cmd[128];
    int n = snprintf(cmd, sizeof(cmd), "%s 2>&1 >/dev/null", tool);
    FILE *fp = (n > 0 && (size_t)n < sizeof(cmd)) ? popen(cmd, "r") : NULL;
    if (!fp) {
        return -1;
    }
    int crtc = -1;
    char line[256];
    while (fgets(line, sizeof(line), fp)) {
        if (crtc < 0) {
            crtc = jw_scanout_parse_crtc(line);
        }
    }
    pclose(fp);
    return crtc;
}

/* The frame on `crtc`, or, when that is not above 0, on the CRTC that shows a
   picture now. A TV that comes or goes between the question and the grab
   leaves nothing on the CRTC named, so ask once more. */
static inline uint8_t *jw_scanout_grab_shown(const char *tool, int crtc,
                                             jw_scanout_format *fmt) {
    if (crtc > 0) {
        return jw_scanout_grab(tool, crtc, fmt);
    }
    uint8_t *raw = NULL;
    for (int i = 0; i < 2 && !raw; i++) {
        int shown = jw_scanout_shown_crtc(tool);
        if (shown > 0) {
            raw = jw_scanout_grab(tool, shown, fmt);
        }
    }
    return raw;
}

#endif

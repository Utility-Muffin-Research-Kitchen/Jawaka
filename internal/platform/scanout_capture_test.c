/* Screenshot and menu-still capture: the size line, turning the panel's
   portrait buffer upright, cutting a TV's to the picture in its middle, and a
   real grab through a fake kmsgrab. The kmsgrab answers are leaf-contracts'
   `kmsgrab` fixtures (contracts/xylem-os/fixtures.json). */
#include "internal/platform/scanout_capture.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "scanout-capture-test: %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

/* A B,G,R,X frame whose pixel (x, y) is B=x, G=y, R=7, X=0x5a; `pad` extra
   bytes per row. */
static uint8_t *make_frame(int w, int h, int pad, jw_scanout_format *f) {
    f->width = w;
    f->height = h;
    f->pitch = w * 4 + pad;
    uint8_t *raw = calloc((size_t)f->pitch * (size_t)h, 1);
    CHECK(raw);
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            uint8_t *px = raw + (size_t)y * f->pitch + (size_t)x * 4;
            px[0] = (uint8_t)x;
            px[1] = (uint8_t)y;
            px[2] = 7;
            px[3] = 0x5a;
        }
    }
    return raw;
}

static void check_header(void) {
    jw_scanout_format f;
    CHECK(jw_scanout_parse_header("fb handle=1 size=960x720(3840)\nfirst pixel: ff1e331e\n", &f));
    CHECK(f.width == 960 && f.height == 720 && f.pitch == 3840);
    CHECK(!jw_scanout_is_portrait(&f));
    CHECK(jw_scanout_parse_header("fb handle=2 size=720x960(2880)", &f));
    CHECK(jw_scanout_is_portrait(&f));
    int w = 0, h = 0;
    jw_scanout_upright_size(&f, &w, &h);
    CHECK(w == 960 && h == 720);
    CHECK(jw_scanout_parse_header("size=1280x720(5120)", &f) && f.pitch == 5120);

    CHECK(!jw_scanout_parse_header(NULL, &f));
    CHECK(!jw_scanout_parse_header("", &f));
    CHECK(!jw_scanout_parse_header("Valid crtcs: 85", &f));
    CHECK(!jw_scanout_parse_header("size=960x720", &f));
    CHECK(!jw_scanout_parse_header("size=960x720(100)", &f));     /* pitch below w*4 */
    CHECK(!jw_scanout_parse_header("size=0x720(3840)", &f));
    CHECK(!jw_scanout_parse_header("size=99999x720(400000)", &f));
}

static void check_convert(void) {
    /* The panel: a 2x3 portrait frame becomes 3x2, turned 90° clockwise, the
       mapping the panel captures have always used: out(h-1-y, x) = in(x, y). */
    jw_scanout_format f;
    uint8_t *raw = make_frame(2, 3, 8, &f);
    uint8_t rgb[3 * 2 * 3];
    jw_scanout_to_upright(raw, &f, JW_SCANOUT_RGB24, rgb);
    for (int y = 0; y < 3; y++) {
        for (int x = 0; x < 2; x++) {
            const uint8_t *o = rgb + ((size_t)x * 3 + (size_t)(3 - 1 - y)) * 3;
            CHECK(o[0] == 7 && o[1] == y && o[2] == x);   /* R, G, B */
        }
    }
    uint8_t bgra[3 * 2 * 4];
    jw_scanout_to_upright(raw, &f, JW_SCANOUT_BGRA32, bgra);
    const uint8_t *corner = bgra + ((size_t)0 * 3 + 2) * 4;   /* in(0, 0) */
    CHECK(corner[0] == 0 && corner[1] == 0 && corner[2] == 7 && corner[3] == 255);
    free(raw);

    /* A TV: a 3x2 landscape frame stays as it is, padding skipped. */
    raw = make_frame(3, 2, 4, &f);
    uint8_t rgb2[3 * 2 * 3];
    jw_scanout_to_upright(raw, &f, JW_SCANOUT_RGB24, rgb2);
    for (int y = 0; y < 2; y++) {
        for (int x = 0; x < 3; x++) {
            const uint8_t *o = rgb2 + ((size_t)y * 3 + (size_t)x) * 3;
            CHECK(o[0] == 7 && o[1] == y && o[2] == x);
        }
    }
    free(raw);
}

/* Which CRTC to read: the fixtures `probe`, `probe-nothing-shown` and
   `grab`, whose line is no answer to that. */
static void check_crtc(void) {
    CHECK(jw_scanout_parse_crtc("Valid crtcs: 75\n") == 75);
    CHECK(jw_scanout_parse_crtc("Valid crtcs:\n") == -1);
    CHECK(jw_scanout_parse_crtc("fb handle=1 size=720x960(2880)\n") == -1);
    CHECK(jw_scanout_parse_crtc("") == -1);
    CHECK(jw_scanout_parse_crtc(NULL) == -1);
}

/* The picture in the middle of a TV's buffer. */
static void check_middle(void) {
    /* 4x3 in the middle of 8x5: from (2, 1). */
    jw_scanout_format f;
    uint8_t *raw = make_frame(8, 5, 12, &f);
    int pitch = f.pitch;
    const uint8_t *picture = jw_scanout_middle(raw, &f, 4, 3);
    CHECK(f.width == 4 && f.height == 3 && f.pitch == pitch);
    CHECK(picture[0] == 2 && picture[1] == 1);
    uint8_t rgb[4 * 3 * 3];
    jw_scanout_to_upright(picture, &f, JW_SCANOUT_RGB24, rgb);
    for (int y = 0; y < 3; y++) {
        for (int x = 0; x < 4; x++) {
            const uint8_t *o = rgb + ((size_t)y * 4 + (size_t)x) * 3;
            CHECK(o[0] == 7 && o[1] == y + 1 && o[2] == x + 2);
        }
    }
    free(raw);

    /* The MLP1's on the contract's TV and on a bigger one. */
    f = (jw_scanout_format){ 1280, 720, 5120 };
    uint8_t *tv = calloc(7680, 1080);
    CHECK(tv);
    CHECK(jw_scanout_middle(tv, &f, 960, 720) == tv + 160 * 4);
    CHECK(f.width == 960 && f.height == 720 && f.pitch == 5120);
    f = (jw_scanout_format){ 1920, 1080, 7680 };
    CHECK(jw_scanout_middle(tv, &f, 960, 720) == tv + 180 * 7680 + 480 * 4);
    CHECK(f.width == 960 && f.height == 720);
    free(tv);

    /* Left alone: the panel's own, a smaller TV, a board without a port. */
    uint8_t one[4] = { 0 };
    f = (jw_scanout_format){ 720, 960, 2880 };
    CHECK(jw_scanout_middle(one, &f, 960, 720) == one && f.width == 720 && f.height == 960);
    f = (jw_scanout_format){ 640, 480, 2560 };
    CHECK(jw_scanout_middle(one, &f, 960, 720) == one && f.width == 640 && f.height == 480);
    f = (jw_scanout_format){ 1280, 720, 5120 };
    CHECK(jw_scanout_middle(one, &f, 0, 0) == one && f.width == 1280);
}

/* A kmsgrab as xylem's: with no argument it names the CRTC in $FAKE_SHOWN and
   exits 1; --crtc N gives a frame only for the one that shows a picture, and
   the line `grab-refused` has for any other. With $FAKE_NEXT the picture moves
   to that CRTC right after the first question. */
static void check_grab_shown(void) {
    char dir[] = "/tmp/jawaka-scanout-XXXXXX";
    CHECK(mkdtemp(dir));
    char tool[PATH_MAX], moved[PATH_MAX];
    snprintf(tool, sizeof(tool), "%s/kmsgrab", dir);
    snprintf(moved, sizeof(moved), "%s/moved", dir);
    FILE *f = fopen(tool, "w");
    CHECK(f);
    fprintf(f,
            "#!/bin/sh\n"
            "shown=$FAKE_SHOWN\n"
            "[ ! -e \"$FAKE_MOVED\" ] || shown=$FAKE_NEXT\n"
            "if [ $# -eq 0 ]; then\n"
            "  echo \"Valid crtcs:${shown:+ $shown}\" >&2\n"
            "  [ -z \"$FAKE_NEXT\" ] || : > \"$FAKE_MOVED\"\n"
            "  exit 1\n"
            "fi\n"
            "[ \"$2\" = \"$shown\" ] || { echo 'not a linear buffer' >&2; exit 1; }\n"
            "case $2 in\n"
            "75) echo 'a diagnostic line about the framebuffer' >&2; w=720; h=960 ;;\n"
            "53) w=1280; h=720 ;;\n"
            "esac\n"
            "echo \"fb handle=1 size=${w}x${h}($((w * 4)))\" >&2\n"
            "head -c $((w * h * 4)) /dev/zero\n");
    fclose(f);
    CHECK(chmod(tool, 0755) == 0);
    CHECK(setenv("FAKE_MOVED", moved, 1) == 0 && setenv("FAKE_NEXT", "", 1) == 0);

    /* The panel; then the TV alone, whose CRTC is the one that shows. */
    jw_scanout_format fmt;
    CHECK(setenv("FAKE_SHOWN", "75", 1) == 0);
    uint8_t *raw = jw_scanout_grab_shown(tool, -1, &fmt);
    CHECK(raw && fmt.width == 720 && fmt.height == 960 && fmt.pitch == 2880);
    free(raw);
    CHECK(setenv("FAKE_SHOWN", "53", 1) == 0);
    raw = jw_scanout_grab_shown(tool, -1, &fmt);
    CHECK(raw && fmt.width == 1280 && fmt.height == 720 && fmt.pitch == 5120);
    free(raw);

    /* A CRTC the caller names is read without asking. */
    CHECK(jw_scanout_grab_shown(tool, 75, &fmt) == NULL);

    /* The TV went between the question and the grab. */
    CHECK(setenv("FAKE_NEXT", "75", 1) == 0);
    raw = jw_scanout_grab_shown(tool, -1, &fmt);
    CHECK(raw && fmt.width == 720 && fmt.height == 960);
    free(raw);
    unlink(moved);
    CHECK(setenv("FAKE_NEXT", "", 1) == 0);

    /* Nothing shown. */
    CHECK(setenv("FAKE_SHOWN", "", 1) == 0);
    CHECK(jw_scanout_grab_shown(tool, -1, &fmt) == NULL);

    unlink(tool);
    rmdir(dir);
}

/* A fake kmsgrab: --crtc N, a frame of W*H*4 bytes on stdout (pitch = W*4),
   and the size line on stderr. */
static void check_grab(void) {
    char dir[] = "/tmp/jawaka-scanout-XXXXXX";
    CHECK(mkdtemp(dir));
    char tool[PATH_MAX];
    snprintf(tool, sizeof(tool), "%s/kmsgrab", dir);
    FILE *f = fopen(tool, "w");
    CHECK(f);
    fprintf(f,
            "#!/bin/sh\n"
            "[ \"$1\" = --crtc ] && [ \"$2\" = 85 ] || exit 1\n"
            "echo \"fb handle=1 size=${FAKE_W}x${FAKE_H}($((FAKE_W * 4)))\" >&2\n"
            "echo 'first pixel: ffffffff' >&2\n"
            "head -c $((FAKE_W * FAKE_H * 4)) /dev/zero | tr '\\000' '\\001'\n");
    fclose(f);
    CHECK(chmod(tool, 0755) == 0);

    jw_scanout_format fmt;
    CHECK(setenv("FAKE_W", "960", 1) == 0 && setenv("FAKE_H", "720", 1) == 0);
    uint8_t *raw = jw_scanout_grab(tool, 85, &fmt);
    CHECK(raw);
    CHECK(fmt.width == 960 && fmt.height == 720 && fmt.pitch == 3840);
    CHECK(raw[0] == 1 && raw[(size_t)3840 * 720 - 1] == 1);
    free(raw);

    /* Bigger than the first 4 MB buffer: 1920x1080 grows it. */
    CHECK(setenv("FAKE_W", "1920", 1) == 0 && setenv("FAKE_H", "1080", 1) == 0);
    raw = jw_scanout_grab(tool, 85, &fmt);
    CHECK(raw && fmt.width == 1920 && fmt.height == 1080);
    free(raw);

    /* No size line: refused rather than guessed. */
    CHECK(jw_scanout_grab(tool, 7, &fmt) == NULL);

    unlink(tool);
    rmdir(dir);
}

int main(void) {
    check_header();
    check_convert();
    check_crtc();
    check_middle();
    check_grab();
    check_grab_shown();
    printf("scanout-capture-test: ok\n");
    return 0;
}

/* xylem's full screens (osd_screen.h): the text table, wrapping, the
   framebuffer's turn, and every screen drawn with the real font under SDL's
   dummy driver. Set JAWAKA_OSD_SCREEN_DUMP=<dir> to write BMPs of the
   pictures as the user sees them. Built with -DJW_OS_XYLEM. */
#include "cmd/jawaka-osd/osd_screen.h"
#include "cmd/jawaka-osd/osd_text.h"
#include "internal/i18n/i18n.h"

#include <SDL.h>

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* 10 px a byte of ASCII, 20 a character otherwise. */
static int fake_measure(void *ctx, const char *text) {
    (void)ctx;
    int w = 0;
    for (const unsigned char *p = (const unsigned char *)text; *p; p++) {
        if (*p < 0x80) w += 10;
        else if ((*p & 0xC0) != 0x80) w += 20;
    }
    return w;
}

static void check_table(void) {
    const char *names[] = { "turning-off", "restarting", "paused-app", "paused-storage" };
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        const jw_osd_screen *s = jw_osd_screen_find(names[i]);
        assert(s && s->title && s->title[0] && strcmp(s->name, names[i]) == 0);
    }
    size_t n = 0;
    while (jw_osd_screen_at(n)) n++;
    assert(n == sizeof(names) / sizeof(names[0]));
    assert(!jw_osd_screen_find("exit-stock") && !jw_osd_screen_find(NULL));
    /* No screen offers the power button: the session doesn't read it. */
    for (size_t i = 0; i < n; i++) {
        const jw_osd_screen *s = jw_osd_screen_at(i);
        assert(!strstr(s->title, "power button"));
        assert(!s->body || !strstr(s->body, "power button"));
    }
}

static void check_wrap(void) {
    char lines[4][JW_OSD_SCREEN_LINE_MAX];
    /* Fits: one line, leading and trailing spaces dropped. */
    assert(jw_osd_screen_wrap("  Turning off ", 200, fake_measure, NULL, lines, 4) == 1);
    assert(strcmp(lines[0], "Turning off") == 0);
    /* At spaces. */
    assert(jw_osd_screen_wrap("aaa bbb ccc ddd", 70, fake_measure, NULL, lines, 4) == 2);
    assert(strcmp(lines[0], "aaa bbb") == 0 && strcmp(lines[1], "ccc ddd") == 0);
    /* A word wider than a line breaks between characters. */
    assert(jw_osd_screen_wrap("abcdefghij kl", 40, fake_measure, NULL, lines, 4) == 4);
    assert(strcmp(lines[0], "abcd") == 0 && strcmp(lines[1], "efgh") == 0);
    assert(strcmp(lines[2], "ij") == 0 && strcmp(lines[3], "kl") == 0);
    /* No spaces at all, multibyte: whole characters only. */
    assert(jw_osd_screen_wrap("关机已暂停正在保存", 60, fake_measure, NULL, lines, 4) == 3);
    assert(strcmp(lines[0], "关机已") == 0 && strcmp(lines[2], "在保存") == 0);
    /* Out of lines: the rest on the last one, shortened. */
    assert(jw_osd_screen_wrap("aaa bbb ccc ddd eee", 70, fake_measure, NULL, lines, 2) == 2);
    assert(strcmp(lines[0], "aaa bbb") == 0);
    assert(strcmp(lines[1] + strlen(lines[1]) - 3, "...") == 0);
    assert(fake_measure(NULL, lines[1]) <= 70);
    /* Nothing to wrap. */
    assert(jw_osd_screen_wrap("   ", 70, fake_measure, NULL, lines, 2) == 0);
    assert(jw_osd_screen_wrap(NULL, 70, fake_measure, NULL, lines, 2) == 0);
}

static uint32_t fb_pixel(const uint8_t *row, int x) {
    uint32_t p;
    memcpy(&p, row + x * 4, sizeof(p));
    return p;
}

static void check_fb(void) {
    /* A 4x2 picture with a different value in every pixel. */
    enum { W = 4, H = 2 };
    uint32_t picture[W * H];
    for (int i = 0; i < W * H; i++) picture[i] = 0x010203u * (uint32_t)(i + 1);
    uint8_t row[4 * 8];

    jw_osd_fb_info same = { .width = W, .height = H, .line_length = W * 4,
                            .bits_per_pixel = 32, .red_shift = 16, .green_shift = 8 };
    assert(jw_osd_screen_fb_turn(&same, W, H, 1) == 0);   /* sizes agree: as it is */
    jw_osd_screen_fb_row(picture, W, H, &same, 0, 1, row);
    for (int x = 0; x < W; x++) assert(fb_pixel(row, x) == picture[W + x]);

    /* The MLP1: a portrait framebuffer, the picture a quarter turn clockwise
       from it (as green-genes' gg-screenshot.sh turns its grabs). The
       framebuffer's left column is the picture's top row, bottom up. */
    jw_osd_fb_info portrait = { .width = H, .height = W, .line_length = H * 4,
                                .bits_per_pixel = 32, .red_shift = 16, .green_shift = 8 };
    assert(jw_osd_screen_fb_turn(&portrait, W, H, 1) == 1);
    for (int fy = 0; fy < W; fy++) {
        jw_osd_screen_fb_row(picture, W, H, &portrait, 1, fy, row);
        for (int fx = 0; fx < H; fx++) {
            /* Turning the framebuffer back: picture(x, y) = fb(y, W - 1 - x). */
            int x = W - 1 - fy, y = fx;
            assert(fb_pixel(row, fx) == picture[y * W + x]);
        }
    }
    /* The other way round, and upside down. */
    jw_osd_screen_fb_row(picture, W, H, &portrait, 3, 0, row);
    assert(fb_pixel(row, 0) == picture[1 * W + 0] && fb_pixel(row, 1) == picture[0]);
    jw_osd_screen_fb_row(picture, W, H, &same, 2, 0, row);
    assert(fb_pixel(row, 0) == picture[W * H - 1]);

    /* What the picture doesn't cover is black; the channels go where the
       framebuffer says. */
    jw_osd_fb_info wide = { .width = 8, .height = H, .line_length = 32,
                            .bits_per_pixel = 32, .red_shift = 0, .green_shift = 8,
                            .blue_shift = 16 };
    jw_osd_screen_fb_row(picture, W, H, &wide, 0, 0, row);
    assert(fb_pixel(row, 0) == 0x030201u && fb_pixel(row, 5) == 0);
}

static void dump(const char *tag, const char *name, const uint32_t *picture, int w, int h) {
    const char *dir = getenv("JAWAKA_OSD_SCREEN_DUMP");
    if (!dir || !dir[0]) return;
    SDL_Surface *out = SDL_CreateRGBSurfaceWithFormatFrom((void *)picture, w, h, 32, w * 4,
                                                          SDL_PIXELFORMAT_RGB888);
    assert(out);
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s-%s-%dx%d.bmp", dir, tag, name, w, h);
    assert(SDL_SaveBMP(out, path) == 0);
    SDL_FreeSurface(out);
}

/* Every screen draws inside the picture, centred, title above body. */
static void check_render(const char *tag, int w, int h) {
    uint32_t *picture = calloc((size_t)w * (size_t)h, sizeof(*picture));
    assert(picture);
    for (size_t i = 0; jw_osd_screen_at(i); i++) {
        const jw_osd_screen *s = jw_osd_screen_at(i);
        assert(jw_osd_screen_render(s, picture, w, h) == 0);
        int min_x = w, max_x = -1, min_y = h, max_y = -1;
        for (int y = 0; y < h; y++) {
            for (int x = 0; x < w; x++) {
                if (!picture[(size_t)y * (size_t)w + (size_t)x]) continue;
                if (x < min_x) min_x = x;
                if (x > max_x) max_x = x;
                if (y < min_y) min_y = y;
                if (y > max_y) max_y = y;
            }
        }
        assert(max_x >= 0);                               /* something drawn */
        assert(min_x >= w / 10 && max_x < w - w / 10);    /* within 80% of the width */
        /* Centred across, give or take half a wide glyph: a line ending in
           a full-width stop has the blank half of its box on the right. */
        assert(abs((min_x + max_x) - (w - 1)) <= w / 32);
        assert(abs((min_y + max_y) - (h - 1)) <= h / 8);  /* and about centred down */
        dump(tag, s->name, picture, w, h);
    }
    free(picture);
}

int main(void) {
    check_table();
    check_wrap();
    check_fb();

    setenv("SDL_VIDEODRIVER", "dummy", 1);
    const char *fonts = getenv("CAT_FONTS_DIR");
    assert(fonts && fonts[0]);
    char root[] = "/tmp/jw-osd-screen-XXXXXX";
    assert(mkdtemp(root));
    setenv("UMRK_INTERNAL_DATA_PATH", root, 1);
    setenv("UMRK_PLATFORM_PATH", root, 1);
    assert(SDL_Init(0) == 0);
    check_render("en", 960, 720);    /* the MLP1 */
    check_render("en", 1024, 768);   /* the RG DS Plus */

    /* A translation that needs several lines stays inside, every line. */
    char dir[512];
    snprintf(dir, sizeof(dir), "%s/i18n", root);
    assert(mkdir(dir, 0755) == 0);
    snprintf(dir, sizeof(dir), "%s/i18n/zz.tsv", root);
    FILE *fp = fopen(dir, "w");
    assert(fp);
    fputs("Something is still saving to your SD card. Leaf will keep trying.\t"
          "Etwas wird noch auf deine SD-Karte geschrieben, und das kann eine ganze "
          "Weile dauern. Leaf versucht es weiter, so lange wie es eben braucht.\n", fp);
    fclose(fp);
    assert(jw_i18n_load("zz"));
    check_render("long", 960, 720);
    jw_i18n_shutdown();

    /* Chinese through the CJK face when the checkout has it, as the program
       picks it for a CJK language. */
    char cjk[1024];
    snprintf(cjk, sizeof(cjk), "%s/fonts/SourceHanSansCN/SourceHanSansCN-Regular.otf", fonts);
    struct stat st;
    if (stat(cjk, &st) == 0) {
        setenv("CAT_FONT_PATH", "fonts/SourceHanSansCN/SourceHanSansCN-Regular.otf", 1);
        snprintf(dir, sizeof(dir), "%s/i18n/zh_CN.tsv", root);
        fp = fopen(dir, "w");
        assert(fp);
        fputs("Turning off\t正在关机\nShutdown paused\t关机已暂停\n"
              "Something is still saving to your SD card. Leaf will keep trying.\t"
              "仍有内容正在写入你的 SD 卡。Leaf 会继续尝试。\n", fp);
        fclose(fp);
        assert(jw_i18n_load("zh_CN"));
        check_render("zh", 960, 720);
        jw_i18n_shutdown();
    } else {
        puts("SKIP zh screens: no SourceHanSansCN under CAT_FONTS_DIR");
    }

    SDL_Quit();
    puts("PASS osd-screen-test");
    return 0;
}

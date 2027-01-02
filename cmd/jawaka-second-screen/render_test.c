/* The second screen's views (render.h), drawn with the real font and no
   display: every view at the RG DS Plus's size and at two others, art of
   every shape, logos, the backdrop and what the text keeps of its contrast
   on it, text that doesn't fit, a synopsis that scrolls, the clock, and art
   decoded on its thread.
   Set JAWAKA_SECOND_SCREEN_DUMP=<dir> to write BMPs of the pictures.
   Any host with SDL2_ttf. */
#include "cmd/jawaka-second-screen/art.h"
#include "cmd/jawaka-second-screen/backdrop.h"
#include "cmd/jawaka-second-screen/icons.h"
#include "cmd/jawaka-second-screen/paint.h"
#include "cmd/jawaka-second-screen/render.h"
#include "cmd/jawaka-second-screen/test_art.h"

#include <SDL.h>

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static char s_root[64];
static const char *s_dump_tag = "";   /* in front of every dump's name */

/* ── Fixtures ───────────────────────────────────────────────────────────── */

static const char *write_png(const char *name, int w, int h, pixel_fn pixel) {
    return test_art_png(s_root, name, w, h, pixel);
}

/* One color no view draws with, so the art can be found in a picture. */
#define ART_RGB 0xE0208Au
static uint32_t art_flat(int x, int y, int w, int h) {
    (void)x; (void)y; (void)w; (void)h;
    return 0xFF000000u | ART_RGB;
}

/* Something to look at in the dumps: a sky, a sun, hills and a band where a
   cover has its logo. */
static uint32_t art_cover(int x, int y, int w, int h) {
    double u = (double)x / w, v = (double)y / h;
    int r = (int)(40 + 60 * v), g = (int)(70 + 90 * v), b = (int)(150 + 60 * (1 - v));
    double dx = (u - 0.68) * w, dy = (v - 0.30) * h, sun = 0.16 * (w < h ? w : h);
    if (dx * dx + dy * dy < sun * sun) { r = 250; g = 205; b = 90; }
    double hill = 0.62 + 0.08 * ((x * 7 / (w > 0 ? w : 1)) % 2 ? u : 1 - u);
    if (v > hill) { r = 38; g = 120 - (int)(40 * (v - hill)); b = 70; }
    if (v > 0.80 && v < 0.93 && u > 0.08 && u < 0.92) { r = 245; g = 245; b = 240; }
    if (v > 0.84 && v < 0.89 && u > 0.14 && u < 0.60) { r = 200; g = 40; b = 50; }
    return 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}

/* A round badge on nothing: the corners are see-through. */
static uint32_t art_badge(int x, int y, int w, int h) {
    double dx = x + 0.5 - w / 2.0, dy = y + 0.5 - h / 2.0, radius = (w < h ? w : h) / 2.0;
    if (dx * dx + dy * dy > radius * radius) return 0x00FFFFFFu;   /* white, unseen */
    return 0xFF000000u | ART_RGB;
}

/* A frame around nothing: a logo whose own corners are filled. */
static uint32_t art_frame(int x, int y, int w, int h) {
    int edge = (w < h ? w : h) / 6;
    if (x >= edge && x < w - edge && y >= edge && y < h - edge) return 0x00FFFFFFu;
    return 0xFF000000u | ART_RGB;
}

static const char *write_file(const char *name, const void *data, size_t len) {
    return test_art_file(s_root, name, data, len);
}

static const jw_second_colors kNight = { 0x101216u, 0xF2F4F5u, 0x9AA0A6u, 0x4CAF50u };
static const jw_second_colors kPaper = { 0xF4F1EAu, 0x1B1B1Bu, 0x6B6B6Bu, 0xD9480Fu };
/* A theme whose muted text is short of 4.5:1 on its own background, and
   whose accent is as light as a color gets. */
static const jw_second_colors kDusk = { 0x202428u, 0xE6E6E6u, 0x5C6066u, 0xFFFFFFu };
/* A theme of two colors: its text, its muted text and its accent are one,
   and short of 7:1 on its background. */
static const jw_second_colors kClay = { 0xD3D0CCu, 0x993B41u, 0x993B41u, 0x993B41u };

static jw_second_scene game(const jw_second_colors *colors, const char *art,
                            const char *title, int lines) {
    static const char *const kLines[] = {
        "Nintendo DS", "Last played yesterday", "Played 4 h 12 min", "Favorite",
    };
    jw_second_scene scene;
    jw_second_scene_init(&scene);
    scene.view = JW_SECOND_VIEW_GAME;
    scene.colors = *colors;
    snprintf(scene.art, sizeof(scene.art), "%s", art ? art : "");
    snprintf(scene.title, sizeof(scene.title), "%s", title);
    for (int i = 0; i < lines && i < JW_SECOND_SCENE_LINES; i++) {
        snprintf(scene.lines[i], sizeof(scene.lines[i]), "%s", kLines[i]);
    }
    scene.line_count = lines;
    return scene;
}

static jw_second_scene status(const jw_second_colors *colors, int clock, int items, int hints) {
    static const jw_second_item kItems[] = {
        { JW_SECOND_ICON_BATTERY, 82, "82%" },
        { JW_SECOND_ICON_WIFI, 66, "Home Network" },
        { JW_SECOND_ICON_BLUETOOTH, -1, "Off" },
        { JW_SECOND_ICON_VOLUME, 40, "40%" },
        { JW_SECOND_ICON_BRIGHTNESS, 70, "70%" },
        { JW_SECOND_ICON_CHARGING, 15, "15%" },
        { JW_SECOND_ICON_WIFI, 0, "Not connected" },
        { JW_SECOND_ICON_NONE, -1, "Leaf 2026-12-08" },
    };
    static const jw_second_hint kHints[] = {
        { "A", "Open" }, { "B", "Back" }, { "X", "Options" }, { "Y", "Favorite" },
        { "L1", "Page Up" }, { "R1", "Page Down" }, { "MENU", "Settings" },
        { "SELECT", "Search" },
    };
    jw_second_scene scene;
    jw_second_scene_init(&scene);
    scene.view = JW_SECOND_VIEW_STATUS;
    scene.colors = *colors;
    scene.clock = clock;
    for (int i = 0; i < items; i++) scene.items[i] = kItems[i];
    scene.item_count = items;
    for (int i = 0; i < hints; i++) scene.hints[i] = kHints[i];
    scene.hint_count = hints;
    return scene;
}

/* 14:05 on some day, wherever the test runs. */
static time_t afternoon(void) {
    struct tm tm = { .tm_year = 126, .tm_mon = 11, .tm_mday = 8,
                     .tm_hour = 14, .tm_min = 5, .tm_isdst = -1 };
    return mktime(&tm);
}

/* ── What a picture holds ───────────────────────────────────────────────── */

typedef struct {
    int min_x, max_x, min_y, max_y;   /* max_x < 0: nothing */
    long count;
} bounds;

/* The pixels that are `rgb`, or that aren't when `other` is set. */
static bounds find(const uint32_t *picture, int w, int h, uint32_t rgb, bool other) {
    bounds found = { w, -1, h, -1, 0 };
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            bool same = (picture[(size_t)y * (size_t)w + (size_t)x] & 0xFFFFFFu) == rgb;
            if (same == other) continue;
            found.count++;
            if (x < found.min_x) found.min_x = x;
            if (x > found.max_x) found.max_x = x;
            if (y < found.min_y) found.min_y = y;
            if (y > found.max_y) found.max_y = y;
        }
    }
    return found;
}

/* The pixels of a picture that aren't its backdrop's: what was drawn on
   it. Left of `x1` only. A pixel of the backdrop is its row's color or a
   level from it (the dither; the synopsis's area has the row's color
   itself). */
static bounds drawn_on(const uint32_t *picture, int w, int h, int x1,
                       const jw_second_colors *colors) {
    uint32_t *behind = malloc((size_t)w * (size_t)h * sizeof(*behind));
    uint32_t *rows = malloc((size_t)h * sizeof(*rows));
    assert(behind && rows);
    jw_second_backdrop_draw(colors, behind, w, h, rows);
    bounds found = { w, -1, h, -1, 0 };
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < x1; x++) {
            uint32_t pixel = picture[(size_t)y * (size_t)w + (size_t)x];
            bool same = true;
            for (int shift = 0; shift <= 16; shift += 8) {
                if (abs((int)(pixel >> shift & 0xFF) - (int)(rows[y] >> shift & 0xFF)) > 1) same = false;
            }
            if (same) continue;
            found.count++;
            if (x < found.min_x) found.min_x = x;
            if (x > found.max_x) found.max_x = x;
            if (y < found.min_y) found.min_y = y;
            if (y > found.max_y) found.max_y = y;
        }
    }
    free(behind);
    free(rows);
    return found;
}

/* The same, in the columns left of `x1` only. */
static bounds find_left(const uint32_t *picture, int w, int h, int x1, uint32_t rgb, bool other) {
    bounds found = { w, -1, h, -1, 0 };
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < x1; x++) {
            bool same = (picture[(size_t)y * (size_t)w + (size_t)x] & 0xFFFFFFu) == rgb;
            if (same == other) continue;
            found.count++;
            if (x < found.min_x) found.min_x = x;
            if (x > found.max_x) found.max_x = x;
            if (y < found.min_y) found.min_y = y;
            if (y > found.max_y) found.max_y = y;
        }
    }
    return found;
}

static void dump(const char *name, const uint32_t *picture, int w, int h) {
    const char *dir = getenv("JAWAKA_SECOND_SCREEN_DUMP");
    if (!dir || !dir[0]) return;
    SDL_Surface *out = SDL_CreateRGBSurfaceWithFormatFrom((void *)picture, w, h, 32, w * 4,
                                                          SDL_PIXELFORMAT_RGB888);
    assert(out);
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s%s-%dx%d.bmp", dir, s_dump_tag, name, w, h);
    assert(SDL_SaveBMP(out, path) == 0);
    SDL_FreeSurface(out);
}

/* Draw `scene`, and check what every view promises: its parts inside the
   margin on every side, the art's side of a game's two columns kept to the
   art and its button, and whatever stands in the middle centered. Returns
   the picture. */
static uint32_t *draw(const char *name, const jw_second_scene *scene, time_t now, int w, int h) {
    uint32_t *picture = malloc((size_t)w * (size_t)h * sizeof(*picture));
    assert(picture);
    memset(picture, 0x5A, (size_t)w * (size_t)h * sizeof(*picture));
    assert(jw_second_screen_render(scene, now, picture, w, h) == 0);
    dump(name, picture, w, h);
    int margin = jw_second_screen_margin(w, h);
    int side_w = w * JW_SECOND_SCENE_ART_PERCENT / 100;
    const jw_second_screen_layout *layout = jw_second_screen_render_layout();
    if (layout->art_w) {
        assert(layout->art_x >= margin && layout->art_x + layout->art_w <= w - margin);
        assert(layout->art_y >= margin && layout->art_y + layout->art_h <= h - margin);
        if (layout->detail) {
            /* With room beside it for its shadow. */
            assert(layout->art_x + layout->art_w + margin / 4 <= side_w);
        } else {
            assert(abs(2 * layout->art_x + layout->art_w - w) <= 1);
        }
    }
    if (layout->action_w) {
        assert(layout->detail);
        assert(layout->action_x >= margin && layout->action_x + layout->action_w < side_w);
        assert(layout->action_y + layout->action_h <= h - margin);
        if (layout->art_w) assert(layout->action_y > layout->art_y + layout->art_h);
    }
    if (layout->text_w) {
        assert(layout->text_x >= (layout->detail ? side_w : margin));
        assert(layout->text_x + layout->text_w <= w - margin);
        assert(layout->text_y + layout->text_h <= h - margin);
    }
    /* A game and the status lie on the backdrop. */
    assert(layout->backdrop);
    /* Art has a shadow, which may reach into the margin: the parts above
       say where the art itself is. */
    if (layout->art_w) return picture;
    bounds drawn = drawn_on(picture, w, h, w, &scene->colors);
    assert(drawn.max_x >= 0);
    assert(drawn.min_x >= margin && drawn.max_x < w - margin);
    assert(drawn.min_y >= margin && drawn.max_y < h - margin);
    if (!layout->detail) {
        /* Centered, give or take what a glyph's own side bearings shift a
           line by. */
        assert(abs((drawn.min_x + drawn.max_x) - (w - 1)) <= w / 24);
    }
    return picture;
}

/* Light, as the eye weighs it, and the contrast ratio between two colors:
   WCAG's, worked out here apart from the code that is held to it. */
static double light_of(uint32_t rgb) {
    static double table[256];
    if (table[255] == 0.0) {
        for (int i = 0; i < 256; i++) {
            double c = i / 255.0;
            table[i] = c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4);
        }
    }
    return 0.2126 * table[(rgb >> 16) & 0xFFu] + 0.7152 * table[(rgb >> 8) & 0xFFu] +
           0.0722 * table[rgb & 0xFFu];
}

static double contrast_of(uint32_t a, uint32_t b) {
    double la = light_of(a), lb = light_of(b);
    return la > lb ? (la + 0.05) / (lb + 0.05) : (lb + 0.05) / (la + 0.05);
}

/* The least contrast `rgb` has against any pixel of a part of a picture. */
static double least_contrast(const uint32_t *picture, int w, int x0, int y0, int x1, int y1,
                             uint32_t rgb) {
    double least = 21.0;
    for (int y = y0; y < y1; y++) {
        for (int x = x0; x < x1; x++) {
            double ratio = contrast_of(picture[(size_t)y * (size_t)w + (size_t)x] & 0xFFFFFFu, rgb);
            if (ratio < least) least = ratio;
        }
    }
    return least;
}

static bool same_picture(const uint32_t *a, const uint32_t *b, int w, int h) {
    return memcmp(a, b, (size_t)w * (size_t)h * sizeof(*a)) == 0;
}

/* ── The checks ─────────────────────────────────────────────────────────── */

static void check_dark_and_no_font(const char *fonts) {
    enum { W = 320, H = 240 };
    static uint32_t picture[W * H];
    jw_second_scene scene;
    jw_second_scene_init(&scene);

    /* Dark is black whatever its colors say, and needs no font. */
    scene.colors.background = 0x123456u;
    setenv("CAT_FONTS_DIR", "/nonexistent", 1);
    memset(picture, 0xFF, sizeof(picture));
    assert(jw_second_screen_render(&scene, 0, picture, W, H) == 0);
    assert(find(picture, W, H, 0x000000u, true).count == 0);
    memset(picture, 0xFF, sizeof(picture));
    assert(jw_second_screen_render(NULL, 0, picture, W, H) == 0);
    assert(find(picture, W, H, 0x000000u, true).count == 0);
    assert(jw_second_screen_render(&scene, 0, NULL, W, H) == -1);
    assert(jw_second_screen_render(&scene, 0, picture, 0, H) == -1);

    /* No font: the scene's background and nothing else, and said so. */
    scene = game(&kNight, NULL, "Mario Kart DS", 3);
    assert(jw_second_screen_render(&scene, 0, picture, W, H) == -1);
    assert(find(picture, W, H, kNight.background, true).count == 0);
    jw_second_screen_render_shutdown();
    setenv("CAT_FONTS_DIR", fonts, 1);
}

static void check_game(int w, int h) {
    int margin = jw_second_screen_margin(w, h);
    const char *cover = write_png("cover.png", 600, 600, art_cover);

    /* With art: the art above, the text under it, both inside the margin. */
    jw_second_scene scene = game(&kNight, cover, "Mario Kart DS", 3);
    uint32_t *with_art = draw("game-art", &scene, 0, w, h);
    assert(!jw_second_screen_render_art_pending());
    jw_second_screen_layout placed = *jw_second_screen_render_layout();
    assert(!placed.detail && !placed.logo && placed.backdrop);
    assert(placed.art_y < h / 3);                               /* the art, in the upper part */
    assert(placed.text_y > placed.art_y + placed.art_h);        /* the text under it */
    assert(placed.text_y + placed.text_h == h - margin);        /* and down to the margin */
    /* Behind them the backdrop: washed at the top, and the theme's plain
       background at the bottom. */
    assert((with_art[0] & 0xFFFFFFu) != kNight.background);
    assert((with_art[(size_t)w * (size_t)h - 1] & 0xFFFFFFu) == kNight.background);

    /* Without: the text alone, in the middle. */
    scene = game(&kNight, NULL, "Mario Kart DS", 3);
    uint32_t *plain = draw("game-plain", &scene, 0, w, h);
    assert(jw_second_screen_render_layout()->backdrop);   /* the same one, art or none */
    bounds text = drawn_on(plain, w, h, w, &kNight);
    assert(abs((text.min_y + text.max_y) - (h - 1)) <= h / 12);
    assert(text.max_y - text.min_y < h / 2);

    /* A file that is missing, empty or not a picture draws as none does. */
    const char *bad[] = {
        "/nonexistent/art.png",
        write_file("empty.png", "", 0),
        write_file("words.png", "not a picture at all", 20),
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        scene = game(&kNight, bad[i], "Mario Kart DS", 3);
        uint32_t *picture = draw("game-bad-art", &scene, 0, w, h);
        assert(same_picture(picture, plain, w, h));
        free(picture);
    }

    /* No lines, and no text at all: the art has the room. */
    scene = game(&kPaper, cover, "Mario Kart DS", 0);
    free(draw("game-no-lines", &scene, 0, w, h));
    scene = game(&kPaper, cover, "", 0);
    uint32_t *art_only = draw("game-art-only", &scene, 0, w, h);
    placed = *jw_second_screen_render_layout();
    /* Square art: as wide or as tall as the margins allow, in the middle. */
    assert(placed.art_y == margin || placed.art_x == margin);
    assert(abs(2 * placed.art_y + placed.art_h - h) <= 1);
    assert(placed.text_h == 0);
    free(art_only);

    /* A name too long for two lines is cut, never a third line or the edge;
       the lines too. */
    scene = game(&kNight, cover,
                 "The Legend of the Exceedingly Long Title That Goes On: Chapter Twelve, "
                 "the Director's Cut, Remastered Anniversary Edition for Two Screens", 3);
    snprintf(scene.lines[1], sizeof(scene.lines[1]),
             "Last played a very long time ago, on a Tuesday if memory serves, in the "
             "afternoon, for about as long as this line goes on, which is too long");
    free(draw("game-long", &scene, 0, w, h));
    /* The same without art, where every drawn pixel is text. */
    scene.art[0] = '\0';
    uint32_t *long_title = draw("game-long-plain", &scene, 0, w, h);
    bounds long_all = drawn_on(long_title, w, h, w, &kNight);
    assert(long_all.min_y >= margin && long_all.max_y < h - margin);
    free(long_title);
    scene = game(&kNight, NULL,
                 "Supercalifragilisticexpialidocious_and_one_word_without_a_single_space_"
                 "that_is_wider_than_two_whole_lines_of_this_screen_by_a_wide_margin_indeed", 1);
    free(draw("game-one-word", &scene, 0, w, h));

    free(with_art);
    free(plain);
}

/* The shadow under a cover: darkest just below it, a little of it above,
   gone within its reach on every side, and nothing where the cover goes. */
static void check_shadow(void) {
    enum { W = 200, H = 200, X = 60, Y = 50, BW = 80, BH = 90, REACH = 24 };
    static uint32_t pixels[W * H];
    jw_second_canvas canvas = { pixels, W, H };
    jw_second_paint_fill(&canvas, 0xC0C0C0u);
    jw_second_paint_shadow(&canvas, X, Y, BW, BH, 10, REACH, 128);
    uint32_t below = pixels[(Y + BH + 2) * W + X + BW / 2], above = pixels[(Y - 2) * W + X + BW / 2];
    uint32_t beside = pixels[(Y + BH / 2) * W + X - 3];
    assert((below & 0xFFu) < (above & 0xFFu) && (above & 0xFFu) < 0xC0u);
    assert((beside & 0xFFu) < 0xC0u && (below & 0xFFu) > 0x40u);
    assert(pixels[(Y + BH / 2) * W + X + BW / 2] == 0xC0C0C0u);
    for (int y = 0; y < H; y++) {
        for (int x = 0; x < W; x++) {
            bool near = x >= X - REACH && x < X + BW + REACH && y >= Y - REACH &&
                        y < Y + BH + REACH + REACH / 3;
            if (!near) assert(pixels[y * W + x] == 0xC0C0C0u);
        }
    }
    /* Further from the box, less of it. */
    assert((pixels[(Y + BH + 20) * W + X + BW / 2] & 0xFFu) > (below & 0xFFu));
}

/* Art of every shape lands in its box at the size art.h says, centered. */
static void check_art_shapes(int w, int h) {
    int margin = jw_second_screen_margin(w, h);
    struct { const char *name; int w, h; } shapes[] = {
        { "tall", 600, 900 }, { "wide", 1280, 720 }, { "banner", 1500, 300 },
        { "tiny", 40, 36 }, { "square", 512, 512 }, { "large", 1200, 1600 },
    };
    for (size_t i = 0; i < sizeof(shapes) / sizeof(shapes[0]); i++) {
        char name[64];
        snprintf(name, sizeof(name), "flat-%s.png", shapes[i].name);
        const char *path = write_png(name, shapes[i].w, shapes[i].h, art_flat);
        jw_second_scene scene = game(&kNight, path, "Mario Kart DS", 3);
        snprintf(name, sizeof(name), "art-%s", shapes[i].name);
        uint32_t *picture = draw(name, &scene, 0, w, h);
        bounds art = find(picture, w, h, ART_RGB, false);
        assert(art.max_x >= 0);
        int art_w = art.max_x - art.min_x + 1, art_h = art.max_y - art.min_y + 1;
        /* Its aspect, to the pixel the rounding allows. */
        assert(abs(art_w * shapes[i].h - art_h * shapes[i].w) <=
               (shapes[i].w > shapes[i].h ? shapes[i].w : shapes[i].h));
        /* Never more than four times its own size. */
        assert(art_w <= shapes[i].w * 4 && art_h <= shapes[i].h * 4);
        assert(art.min_y >= margin && art.min_x >= margin && art.max_x < w - margin);
        assert(abs((art.min_x + art.max_x) - (w - 1)) <= 1);
        /* Where the view says it is, and the text is under it. */
        const jw_second_screen_layout *placed = jw_second_screen_render_layout();
        assert(placed->art_x == art.min_x && placed->art_w == art_w);
        assert(placed->art_y == art.min_y && placed->art_h == art_h);
        assert(placed->text_y > art.max_y);
        /* Its corners are rounded: the box's own corner is the background. */
        if (art_w > 60 && art_h > 60) {
            assert((picture[(size_t)art.min_y * (size_t)w + (size_t)art.min_x] & 0xFFFFFFu)
                   != ART_RGB);
        }
        free(picture);
        remove(path);
    }

    /* The size a picture takes in a box. */
    int fw, fh;
    jw_second_art_fit(600, 900, 912, 400, &fw, &fh);
    assert(fh == 400 && fw == 267);
    jw_second_art_fit(1500, 300, 912, 400, &fw, &fh);
    assert(fw == 912 && fh == 182);
    jw_second_art_fit(40, 36, 912, 400, &fw, &fh);
    assert(fw == 160 && fh == 144);
    jw_second_art_fit(0, 36, 912, 400, &fw, &fh);
    assert(fw == 0 && fh == 0);
    /* A logo: three times at most. */
    jw_second_art_fit_logo(40, 36, 912, 400, &fw, &fh);
    assert(fw == 120 && fh == 108);
    jw_second_art_fit_logo(256, 256, 512, 390, &fw, &fh);
    assert(fw == 390 && fh == 390);

    /* A JPEG, and a picture with see-through corners: the background shows
       through them, with no fringe of the color hidden there. */
    const char *jpeg = write_file("flat.jpg", flat_jpeg, sizeof(flat_jpeg));
    jw_second_scene scene = game(&kNight, jpeg, "Mario Kart DS", 2);
    uint32_t *picture = draw("art-jpeg", &scene, 0, w, h);
    long orange = 0;
    for (size_t i = 0; i < (size_t)w * (size_t)h; i++) {
        int r = (int)((picture[i] >> 16) & 0xFF), g = (int)((picture[i] >> 8) & 0xFF),
            b = (int)(picture[i] & 0xFF);
        if (abs(r - (int)((JPEG_RGB >> 16) & 0xFF)) < 12 &&
            abs(g - (int)((JPEG_RGB >> 8) & 0xFF)) < 12 && abs(b - (int)(JPEG_RGB & 0xFF)) < 12) {
            orange++;
        }
    }
    assert(orange > 1000);
    free(picture);

    /* See-through in places: a logo. No wider than half the picture. */
    const char *badge = write_png("badge.png", 300, 300, art_badge);
    scene = game(&kNight, badge, "Mario Kart DS", 2);
    picture = draw("art-badge", &scene, 0, w, h);
    const jw_second_screen_layout *placed = jw_second_screen_render_layout();
    assert(placed->logo && placed->backdrop && !placed->detail);
    bounds disc = find(picture, w, h, ART_RGB, false);
    assert(disc.max_x >= 0);
    assert(disc.min_x >= placed->art_x && disc.max_x < placed->art_x + placed->art_w);
    assert(placed->art_w <= w / 2 && placed->art_w <= 300 * 3);
    assert(abs(placed->art_w - placed->art_h) <= 1);
    for (size_t i = 0; i < (size_t)w * (size_t)h; i++) {
        /* Nothing lighter than the text: the hidden white stayed hidden. */
        assert((picture[i] & 0xFFFFFFu) != 0xFFFFFFu);
    }
    /* Through its hidden parts, the backdrop as it is. */
    uint32_t *behind = malloc((size_t)w * (size_t)h * sizeof(*behind));
    assert(behind);
    jw_second_backdrop_draw(&kNight, behind, w, h, NULL);
    size_t corner = (size_t)(placed->art_y + 2) * (size_t)w + (size_t)placed->art_x + 2;
    assert((picture[corner] & 0xFFFFFFu) == behind[corner]);
    free(behind);
    free(picture);

    /* A logo keeps its own corners: no cover's rounding, no shadow's box. */
    const char *frame = write_png("frame.png", 240, 180, art_frame);
    scene = game(&kPaper, frame, "Mario Kart DS", 2);
    picture = draw("art-frame", &scene, 0, w, h);
    placed = jw_second_screen_render_layout();
    assert(placed->logo && placed->art_w > 60);
    assert((picture[(size_t)placed->art_y * (size_t)w + (size_t)placed->art_x] & 0xFFFFFFu)
           == ART_RGB);
    assert((picture[(size_t)(placed->art_y + placed->art_h - 1) * (size_t)w +
                    (size_t)(placed->art_x + placed->art_w - 1)] & 0xFFFFFFu) == ART_RGB);
    free(picture);

    /* A small one is enlarged three times at most, by whole pixels: its
       edge stays an edge. */
    const char *small = write_png("small.png", 40, 40, art_badge);
    scene = game(&kNight, small, "Mario Kart DS", 2);
    picture = draw("art-small-logo", &scene, 0, w, h);
    placed = jw_second_screen_render_layout();
    assert(placed->logo && placed->art_w == 120 && placed->art_h == 120);
    long badge_pixels = find(picture, w, h, ART_RGB, false).count;
    /* A disc 120 across, give or take its steps: no soft rim around it. */
    assert(badge_pixels > 10900 && badge_pixels < 11700);
    free(picture);
    remove(badge);
    remove(frame);
    remove(small);
}

/* The backdrop itself (backdrop.h), on four themes. Against every single
   pixel of it the text color keeps 7:1 and the muted color 4.5:1, or nine
   tenths of what the theme's own background gives them, whichever is less.
   The wash has the accent's hue and nothing of its strength, is strongest
   in the top row, fades down the picture and is gone before the bottom
   third. A row is one color, a level up or down for the dither. A gray
   accent leaves the background plain. */
static void check_backdrop(int w, int h) {
    static const struct { const char *name; const jw_second_colors *colors; } themes[] = {
        { "night", &kNight }, { "paper", &kPaper }, { "dusk", &kDusk }, { "clay", &kClay },
    };
    uint32_t *picture = malloc((size_t)w * (size_t)h * sizeof(*picture));
    uint32_t *again = malloc((size_t)w * (size_t)h * sizeof(*again));
    uint32_t *rows = malloc((size_t)h * sizeof(*rows));
    assert(picture && again && rows);
    for (size_t t = 0; t < sizeof(themes) / sizeof(themes[0]); t++) {
        const jw_second_colors *colors = themes[t].colors;
        uint32_t back = colors->background;
        memset(picture, 0x5A, (size_t)w * (size_t)h * sizeof(*picture));
        jw_second_backdrop_draw(colors, picture, w, h, rows);
        char name[64];
        snprintf(name, sizeof(name), "backdrop-%s", themes[t].name);
        dump(name, picture, w, h);
        /* The same picture every time, with the rows or without. */
        jw_second_backdrop_draw(colors, again, w, h, NULL);
        assert(same_picture(picture, again, w, h));

        /* The rule, measured on every pixel. */
        double text_own = contrast_of(colors->text, back);
        double muted_own = contrast_of(colors->muted, back);
        double text_kept = text_own * 0.9 < 7.0 ? text_own * 0.9 : 7.0;
        double muted_kept = muted_own * 0.9 < 4.5 ? muted_own * 0.9 : 4.5;
        assert(least_contrast(picture, w, 0, 0, w, h, colors->text) >= text_kept - 0.01);
        assert(least_contrast(picture, w, 0, 0, w, h, colors->muted) >= muted_kept - 0.01);
        assert(fabs(jw_second_backdrop_contrast_kept(colors->text, back, 7.0) - text_kept) < 0.01);
        assert(fabs(jw_second_backdrop_contrast_kept(colors->muted, back, 4.5) - muted_kept) < 0.01);

        /* A row is its own color, give or take the dither's one level, and
           the bottom third is the theme's background to the bit. */
        for (int y = 0; y < h; y++) {
            for (int x = 0; x < w; x++) {
                uint32_t pixel = picture[(size_t)y * (size_t)w + (size_t)x];
                assert((pixel >> 24) == 0);
                for (int shift = 0; shift <= 16; shift += 8) {
                    assert(abs((int)(pixel >> shift & 0xFF) - (int)(rows[y] >> shift & 0xFF)) <= 1);
                }
                if (y >= h * 2 / 3) assert(pixel == back);
            }
            if (y >= h * 2 / 3) assert(rows[y] == back);
        }

        /* How far a row's color is from the background, all channels. */
        int away[3];
        const int at[3] = { 0, h / 3, h / 2 };
        for (int i = 0; i < 3; i++) {
            away[i] = 0;
            for (int shift = 0; shift <= 16; shift += 8) {
                away[i] += abs((int)(rows[at[i]] >> shift & 0xFF) - (int)(back >> shift & 0xFF));
            }
        }
        if (colors == &kDusk) {
            /* A white accent: no hue, no wash. */
            assert(away[0] == 0 && find(picture, w, h, back, true).count == 0);
            continue;
        }
        /* Strongest at the top, less a third of the way down, less again
           at the half; and something to see. */
        assert(away[0] >= 12 && away[0] > away[1] && away[1] > away[2]);
        assert(contrast_of(rows[0], back) > 1.03);
        /* The accent's hue: its strongest channel has gained on its weakest
           one. Not its strength: nowhere near the accent itself. */
        int most = 16, least = 16;
        for (int shift = 0; shift <= 16; shift += 8) {
            if ((colors->accent >> shift & 0xFF) > (colors->accent >> most & 0xFF)) most = shift;
            if ((colors->accent >> shift & 0xFF) < (colors->accent >> least & 0xFF)) least = shift;
        }
        int spread = (int)(rows[0] >> most & 0xFF) - (int)(rows[0] >> least & 0xFF);
        int spread_back = (int)(back >> most & 0xFF) - (int)(back >> least & 0xFF);
        int spread_accent = (int)(colors->accent >> most & 0xFF) - (int)(colors->accent >> least & 0xFF);
        assert(spread > spread_back + 8);
        assert(spread < spread_accent);
        /* A light theme's wash is deeper than its background, a dark
           theme's lighter: toward the text, never past the rule above. */
        bool light = contrast_of(back, 0x000000u) > contrast_of(back, 0xFFFFFFu);
        assert(light ? contrast_of(rows[0], 0x000000u) < contrast_of(back, 0x000000u)
                     : contrast_of(rows[0], 0x000000u) > contrast_of(back, 0x000000u));
    }
    free(picture);
    free(again);
    free(rows);
}

/* A scene for the two-column view: a game with everything. */
static jw_second_scene detail(const jw_second_colors *colors, const char *art) {
    jw_second_scene scene = game(colors, art, "Mario Kart DS", 3);
    scene.rating = 9;
    snprintf(scene.synopsis, sizeof(scene.synopsis),
             "Race as Mario and his friends across thirty-two courses, sixteen of them new "
             "and sixteen from the series' past, alone or against up to eight players nearby. "
             "Missions, battles and time trials fill out the cartridge, and a kart for every "
             "driver can be tuned to taste. A paragraph this long does not fit the column at "
             "any size this test draws, which is the point of it: the text must stop at the "
             "margin, on a whole line, with three dots where it was cut, and never run under "
             "the edge of the picture or over the button on the other side. One more sentence "
             "makes sure of that, and another one after it for the tall panel on its side.");
    snprintf(scene.action, sizeof(scene.action), "Tap to play");
    return scene;
}

static void add_fact(jw_second_scene *scene, const char *label, const char *value) {
    jw_second_fact *fact = &scene->facts[scene->fact_count++];
    snprintf(fact->label, sizeof(fact->label), "%s", label);
    snprintf(fact->value, sizeof(fact->value), "%s", value);
}

/* A system's page: its logo, its name, how many games, what was played. */
static jw_second_scene system_page(const jw_second_colors *colors, const char *logo, int facts) {
    static const char *const kFacts[][2] = {
        { "Played", "12 h 40 min" }, { "Most played", "Metroid Fusion, 4 h 12 min" },
        { "Last played", "Advance Wars, yesterday" }, { "Favorites", "3" },
        { "Never played", "31" }, { "Newest", "Mother 3, added last week" },
    };
    jw_second_scene scene = game(colors, logo, "Game Boy Advance", 0);
    snprintf(scene.lines[0], sizeof(scene.lines[0]), "49 games");
    scene.line_count = 1;
    snprintf(scene.action, sizeof(scene.action), "Tap to open");
    for (int i = 0; i < facts; i++) add_fact(&scene, kFacts[i][0], kFacts[i][1]);
    return scene;
}

/* How many pixels right of the art's side are `rgb`. */
static long count_right(const uint32_t *picture, int w, int h, uint32_t rgb) {
    long count = 0;
    for (int y = 0; y < h; y++) {
        for (int x = w * JW_SECOND_SCENE_ART_PERCENT / 100; x < w; x++) {
            if ((picture[(size_t)y * (size_t)w + (size_t)x] & 0xFFFFFFu) == rgb) count++;
        }
    }
    return count;
}

/* A long translation on the button is drawn smaller, not cut: its last letter
   shows, or two texts that differ only there would make the same picture. The
   button keeps its height. One too long at any size is cut inside it. */
static void check_long_action(int w, int h) {
    const char *cover = write_png("long-action.png", 600, 840, art_flat);
    jw_second_scene scene = detail(&kNight, cover);
    free(draw("long-action-english", &scene, 0, w, h));
    int height = jw_second_screen_render_layout()->action_h;

    snprintf(scene.action, sizeof(scene.action), "Toucher pour lancer");
    uint32_t *whole = draw("long-action", &scene, 0, w, h);
    assert(jw_second_screen_render_layout()->action_h == height);
    snprintf(scene.action, sizeof(scene.action), "Toucher pour lancex");
    uint32_t *other = draw("long-action-other", &scene, 0, w, h);
    assert(!same_picture(whole, other, w, h));
    free(whole);
    free(other);

    snprintf(scene.action, sizeof(scene.action), "Toucher ici avec un doigt pour lancer le jeu");
    whole = draw("long-action-cut", &scene, 0, w, h);
    assert(jw_second_screen_render_layout()->action_h == height);
    snprintf(scene.action, sizeof(scene.action), "Toucher ici avec un doigt pour lancer le jex");
    other = draw("long-action-cut-other", &scene, 0, w, h);
    assert(same_picture(whole, other, w, h));
    free(whole);
    free(other);
    remove(cover);
}

/* A game: its art on the left with the button under it, everything to read
   on the right. `six_facts` where the panel must hold a whole table. */
static void check_detail(int w, int h, bool six_facts) {
    int margin = jw_second_screen_margin(w, h);
    int side_w = w * JW_SECOND_SCENE_ART_PERCENT / 100;
    const char *cover = write_png("detail.png", 600, 840, art_flat);
    static const struct { const char *name; const jw_second_colors *colors; } themes[] = {
        { "night", &kNight }, { "paper", &kPaper },
    };
    char name[64];
    for (size_t t = 0; t < sizeof(themes) / sizeof(themes[0]); t++) {
        const jw_second_colors *colors = themes[t].colors;

        /* Everything: the art and its button on their side, to the pixel. */
        jw_second_scene scene = detail(colors, cover);
        snprintf(name, sizeof(name), "detail-full-%s", themes[t].name);
        uint32_t *full = draw(name, &scene, 0, w, h);
        jw_second_screen_layout placed = *jw_second_screen_render_layout();
        assert(placed.detail && placed.backdrop && !placed.logo && placed.action_w > 0);
        bounds art = find(full, w, h, ART_RGB, false);
        assert(art.min_x == placed.art_x && art.max_x == placed.art_x + placed.art_w - 1);
        assert(art.min_x >= margin && art.max_x < side_w);
        /* The art and its button are one group in the middle of the
           height. The right side begins near the top margin and, with this
           much to read, goes down to the bottom one. */
        assert(abs(placed.art_y + placed.action_y + placed.action_h - h) <= 1);
        assert(placed.text_y >= margin && placed.text_y <= margin * 2);
        if (six_facts) assert(placed.scroll_distance > 0);
        if (placed.scroll_distance > 0) assert(placed.text_y + placed.text_h == h - margin);
        int text_top = placed.text_y;
        /* The button's color is on the art's side; the stars carry it over
           to the other one. */
        bounds button = find_left(full, w, h, side_w, colors->accent, false);
        assert(button.count > 0 && button.min_x >= placed.action_x &&
               button.max_x < placed.action_x + placed.action_w);
        assert(count_right(full, w, h, colors->accent) > 0);
        /* The text reads on the backdrop: the rule, on the picture as
           drawn, in the strip beside the text that no glyph covers. */
        assert(least_contrast(full, w, w - margin + 2, 0, w, h, colors->text) >=
               jw_second_backdrop_contrast_kept(colors->text, colors->background, 7.0) - 0.01);
        assert(least_contrast(full, w, w - margin + 2, 0, w, h, colors->muted) >=
               jw_second_backdrop_contrast_kept(colors->muted, colors->background, 4.5) - 0.01);

        /* The stars follow the rating, half by half. */
        scene.art[0] = '\0';
        long lit[3];
        static const int kRatings[3] = { 3, 9, 10 };
        for (int i = 0; i < 3; i++) {
            scene.rating = kRatings[i];
            snprintf(name, sizeof(name), "detail-no-art-%d-%s", kRatings[i], themes[t].name);
            uint32_t *picture = draw(name, &scene, 0, w, h);
            lit[i] = count_right(picture, w, h, colors->accent);
            placed = *jw_second_screen_render_layout();
            /* No art: the text keeps the right side, a card holds the art's
               place, and the capitals stand level with the card's top. */
            assert(placed.detail && placed.backdrop && placed.art_w == 0);
            assert(placed.text_y == text_top);
            bounds left = drawn_on(picture, w, h, side_w, colors);
            bounds whole = drawn_on(picture, w, h, w, colors);
            assert(left.max_x >= 0 && left.max_x < side_w && left.min_x >= margin);
            assert(abs(whole.min_y - placed.text_y) <= 3);
            free(picture);
        }
        assert(lit[0] > 0 && lit[0] * 2 < lit[1] && lit[1] < lit[2]);
        scene.rating = 0;
        snprintf(name, sizeof(name), "detail-no-rating-%s", themes[t].name);
        uint32_t *unrated = draw(name, &scene, 0, w, h);
        /* Only the button is left in the accent color. */
        assert(count_right(unrated, w, h, colors->accent) == 0);
        free(unrated);

        /* A short synopsis ends where it ends; none at all, with only the
           button to say it is a game, still takes the two columns. */
        scene = detail(colors, cover);
        scene.rating = 0;
        snprintf(scene.synopsis, sizeof(scene.synopsis), "Race as Mario and his friends.");
        snprintf(name, sizeof(name), "detail-short-%s", themes[t].name);
        free(draw(name, &scene, 0, w, h));
        placed = *jw_second_screen_render_layout();
        assert(placed.detail && placed.text_y + placed.text_h < h - margin - h / 10);
        int short_h = placed.text_h;
        scene.synopsis[0] = '\0';
        snprintf(name, sizeof(name), "detail-action-only-%s", themes[t].name);
        free(draw(name, &scene, 0, w, h));
        placed = *jw_second_screen_render_layout();
        assert(placed.detail && placed.action_w > 0 && placed.text_h < short_h);
        assert(placed.text_y == text_top);
        /* Without the button the art has the height to itself. */
        scene = detail(colors, cover);
        int with_button = jw_second_screen_render_layout()->art_h;
        scene.action[0] = '\0';
        snprintf(name, sizeof(name), "detail-no-action-%s", themes[t].name);
        free(draw(name, &scene, 0, w, h));
        placed = *jw_second_screen_render_layout();
        assert(placed.detail && placed.action_w == 0 && placed.art_h >= with_button);
        /* And the middle of it. */
        assert(abs(2 * placed.art_y + placed.art_h - h) <= 1);
        /* A wide cover: the same text at the same place, the group still
           in the middle. */
        const char *wide = write_png("detail-wide.png", 680, 497, art_flat);
        scene = detail(colors, wide);
        snprintf(name, sizeof(name), "detail-wide-%s", themes[t].name);
        free(draw(name, &scene, 0, w, h));
        placed = *jw_second_screen_render_layout();
        assert(placed.text_y == text_top);
        assert(abs(placed.art_y + placed.action_y + placed.action_h - h) <= 1);
        assert(placed.art_y > text_top);
        remove(wide);

        /* A line break in the synopsis is a space, and a word longer than
           the column is cut, not run off the picture. */
        scene = detail(colors, NULL);
        snprintf(scene.synopsis, sizeof(scene.synopsis),
                 "One line.\nAnother.\tSupercalifragilisticexpialidocious_and_one_word_without"
                 "_a_single_space_that_is_wider_than_the_whole_column_by_a_wide_margin_indeed");
        snprintf(name, sizeof(name), "detail-one-word-%s", themes[t].name);
        free(draw(name, &scene, 0, w, h));

        /* A system: its logo as a logo, and its facts as a table. */
        const char *logo = write_png("system.png", 256, 256, art_badge);
        int rows_h = 0;
        uint32_t *before = NULL;
        for (int facts = 0; facts <= JW_SECOND_SCENE_FACTS; facts++) {
            scene = system_page(colors, logo, facts);
            if (facts == 0) scene.action[0] = '\0';
            snprintf(name, sizeof(name), "system-%d-facts-%s", facts, themes[t].name);
            uint32_t *picture = draw(name, &scene, 0, w, h);
            placed = *jw_second_screen_render_layout();
            if (facts == 0) {
                /* Nothing but a name and a line: the view in the middle. */
                assert(!placed.detail && placed.logo);
            } else {
                assert(placed.detail && placed.logo && placed.backdrop && placed.action_w > 0);
                assert(placed.text_y == text_top);
                assert(abs(placed.art_y + placed.action_y + placed.action_h - h) <= 1);
                assert(placed.art_w <= 256 * 3 && placed.art_x + placed.art_w < side_w);
                bounds disc = find(picture, w, h, ART_RGB, false);
                assert(disc.min_x >= placed.art_x && disc.max_x < side_w);
                /* Each fact adds a row; where the panel must hold six, down
                   to the last. One that doesn't fit is left out whole. */
                assert(placed.text_h >= rows_h);
                if (six_facts) assert(placed.text_h > rows_h);
                if (placed.text_h > rows_h) assert(!same_picture(before, picture, w, h));
                rows_h = placed.text_h;
            }
            free(before);
            before = picture;
        }
        free(before);
        /* More title and more lines than the table leaves room for: facts
           go, the type stays. */
        scene = system_page(colors, logo, JW_SECOND_SCENE_FACTS);
        snprintf(scene.title, sizeof(scene.title),
                 "A System With a Name That Takes All of Its Three Lines and Then Some More");
        for (int i = 1; i < JW_SECOND_SCENE_LINES; i++) {
            snprintf(scene.lines[i], sizeof(scene.lines[i]), "Another line, number %d", i + 1);
        }
        scene.line_count = JW_SECOND_SCENE_LINES;
        snprintf(scene.synopsis, sizeof(scene.synopsis), "And a word about it after the facts.");
        snprintf(name, sizeof(name), "system-crowded-%s", themes[t].name);
        free(draw(name, &scene, 0, w, h));
        remove(logo);
    }
    remove(cover);
}

/* About 150 words: more than the right side holds at any size here. */
static const char kLongSynopsis[] =
    "Samus Aran returns to the surface of SR388 and is attacked by an unknown parasite, the "
    "X. Saved by a vaccine made from the last Metroid, she is sent to the Biologic Space "
    "Laboratories station in orbit, where an explosion has just gone off. Something aboard "
    "wears her old Power Suit, hunts as she once did and cannot be fought head on. Explore "
    "the station sector by sector, recover your abilities one at a time, and find out what "
    "the Federation has been keeping there before the station falls into the planet. The "
    "fourth Metroid adventure is tighter and more guided than the ones before it, with a "
    "computer that briefs you between missions, and it is all the more tense for it. Every "
    "sector has its own climate, its own creatures and its own way of turning against you "
    "once the parasite has copied them, and the way back is rarely the way you came.";

/* The most contrast `rgb` has against any pixel of a part of a picture:
   how strong the strongest thing drawn there is. */
static double most_contrast(const uint32_t *picture, int w, int x0, int y0, int x1, int y1,
                            uint32_t rgb) {
    double most = 1.0;
    for (int y = y0; y < y1; y++) {
        for (int x = x0; x < x1; x++) {
            double ratio = contrast_of(picture[(size_t)y * (size_t)w + (size_t)x] & 0xFFFFFFu, rgb);
            if (ratio > most) most = ratio;
        }
    }
    return most;
}

/* How many pixels of a part of a picture aren't `rgb`. */
static long drawn_in(const uint32_t *picture, int w, int x0, int y0, int x1, int y1,
                     uint32_t rgb) {
    long count = 0;
    for (int y = y0; y < y1; y++) {
        for (int x = x0; x < x1; x++) {
            if ((picture[(size_t)y * (size_t)w + (size_t)x] & 0xFFFFFFu) != rgb) count++;
        }
    }
    return count;
}

/* A synopsis too long for its place scrolls there: at rest at the top, on
   its way, at rest at the end, fading out and in again, each at the moment
   render.h says, with the moment given here and no clock asked. One that
   fits stays where it is. */
static void check_scroll(int w, int h, bool cjk) {
    const char *cover = write_png("scroll.png", 600, 840, art_flat);
    size_t bytes = (size_t)w * (size_t)h * sizeof(uint32_t);
    char name[64];

    /* Thirty words fit, and never move. */
    jw_second_scene scene = detail(&kNight, cover);
    snprintf(scene.synopsis, sizeof(scene.synopsis),
             "Race as Mario and his friends across thirty-two courses, sixteen of them new and "
             "sixteen from the series' past, alone or against up to eight players nearby on "
             "their own consoles.");
    uint32_t *still = draw("scroll-fits", &scene, 0, w, h);
    jw_second_screen_layout placed = *jw_second_screen_render_layout();
    assert(placed.scroll_w > 0 && placed.scroll_distance == 0);
    assert(jw_second_screen_scroll_wait(0) == -1 && jw_second_screen_scroll_wait(50000) == -1);
    uint32_t *later = malloc(bytes);
    assert(later && jw_second_screen_render_at(&scene, 0, 20000, later, w, h) == 0);
    assert(same_picture(still, later, w, h));
    assert(!jw_second_screen_render_scroll(20000, later, w, h, NULL));
    free(still);

    for (int kind = 0; kind < (cjk ? 3 : 2); kind++) {
        scene = detail(kind == 1 ? &kPaper : &kNight, cover);
        snprintf(scene.synopsis, sizeof(scene.synopsis), "%s", kLongSynopsis);
        if (kind == 1) {
            /* Facts and a synopsis: the table first, the rest scrolls in
               what is left. */
            add_fact(&scene, "Played", "12 h 40 min");
            add_fact(&scene, "Last played", "Yesterday");
        }
        if (kind == 2) {
            /* Japanese: no spaces to wrap at. */
            scene.synopsis[0] = '\0';
            for (int i = 0; i < 14; i++) {
                strncat(scene.synopsis,
                        "\xe3\x83\x97\xe3\x83\x97\xe3\x83\x97\xe3\x83\xa9\xe3\x83\xb3\xe3\x83\x89"
                        "\xe3\x81\xae\xe9\xa3\x9f\xe3\x81\xb9\xe7\x89\xa9\xe3\x81\x8c\xe5\xa5\xaa"
                        "\xe3\x82\x8f\xe3\x82\x8c\xe3\x81\xa6\xe3\x81\x97\xe3\x81\xbe\xe3\x81\x84"
                        "\xe3\x81\xbe\xe3\x81\x97\xe3\x81\x9f\xe3\x80\x82",
                        sizeof(scene.synopsis) - strlen(scene.synopsis) - 1);
            }
        }
        const jw_second_colors *colors = &scene.colors;
        const char *kinds[3] = { "long", "facts", "japanese" };
        snprintf(name, sizeof(name), "scroll-%s-rest", kinds[kind]);
        uint32_t *rest = draw(name, &scene, 0, w, h);
        placed = *jw_second_screen_render_layout();
        int x0 = placed.scroll_x, y0 = placed.scroll_y;
        int x1 = x0 + placed.scroll_w, y1 = y0 + placed.scroll_h;
        int move = placed.scroll_move_ms;
        assert(placed.scroll_distance > placed.scroll_h / 4 && move > 3000);
        assert(y1 == h - jw_second_screen_margin(w, h) && x1 <= w);
        if (kind == 1) assert(y0 > h / 2 - h / 10);
        /* At rest at the top: whole letters from the first row on, and no
           hard edge at the bottom, where the text is cut: the last row is
           fainter than one a line further up. */
        assert(drawn_in(rest, w, x0, y0, x1, y0 + placed.scroll_h / 8, colors->background) > 0);
        assert(most_contrast(rest, w, x0, y1 - 1, x1, y1, colors->background) < 1.6);
        assert(most_contrast(rest, w, x0, y0, x1, y0 + placed.scroll_h / 2,
                              colors->background) > 10.0);
        assert(jw_second_screen_scroll_wait(0) == JW_SECOND_SCROLL_REST_MS);
        assert(jw_second_screen_scroll_wait(1000) == JW_SECOND_SCROLL_REST_MS - 1000);
        assert(jw_second_screen_render_at(&scene, 0, JW_SECOND_SCROLL_REST_MS - 1, later, w, h) == 0);
        assert(same_picture(rest, later, w, h));

        /* On its way: another picture, different only in the synopsis's
           area, and soft at the top now too. */
        uint64_t middle_ms = JW_SECOND_SCROLL_REST_MS + (uint64_t)move / 2;
        uint32_t *middle = malloc(bytes);
        assert(middle && jw_second_screen_render_at(&scene, 0, middle_ms, middle, w, h) == 0);
        snprintf(name, sizeof(name), "scroll-%s-middle", kinds[kind]);
        dump(name, middle, w, h);
        assert(jw_second_screen_scroll_wait(middle_ms) == 0);
        assert(!same_picture(rest, middle, w, h));
        for (int y = 0; y < h; y++) {
            for (int x = 0; x < w; x++) {
                if (x >= x0 && x < x1 && y >= y0 && y < y1) continue;
                assert(rest[(size_t)y * (size_t)w + (size_t)x] ==
                       middle[(size_t)y * (size_t)w + (size_t)x]);
            }
        }
        assert(most_contrast(middle, w, x0, y0, x1, y0 + 1, colors->background) < 1.6);
        assert(most_contrast(middle, w, x0, y1 - 1, x1, y1, colors->background) < 1.6);
        /* The frame in between, drawn into the picture already there, is
           the picture a whole render gives for that moment. */
        memcpy(later, rest, bytes);
        jw_second_screen_area area = { 0, 0, 0, 0 };
        assert(jw_second_screen_render_scroll(middle_ms, later, w, h, &area));
        assert(area.x == x0 && area.y == y0 && area.w == placed.scroll_w &&
               area.h == placed.scroll_h);
        assert(same_picture(later, middle, w, h));
        /* It moves a little with every frame. */
        assert(jw_second_screen_render_at(&scene, 0, middle_ms + 100, later, w, h) == 0);
        assert(!same_picture(later, middle, w, h));

        /* At the end: at rest again, the last line whole above the margin
           and the top soft. */
        uint64_t end_ms = JW_SECOND_SCROLL_REST_MS + (uint64_t)move;
        uint32_t *end = malloc(bytes);
        assert(end && jw_second_screen_render_at(&scene, 0, end_ms + 10, end, w, h) == 0);
        snprintf(name, sizeof(name), "scroll-%s-end", kinds[kind]);
        dump(name, end, w, h);
        assert(jw_second_screen_scroll_wait(end_ms + 10) == JW_SECOND_SCROLL_END_MS - 10);
        assert(!same_picture(end, middle, w, h) && !same_picture(end, rest, w, h));
        assert(most_contrast(end, w, x0, y1 - placed.scroll_h / 6, x1, y1,
                              colors->background) > 10.0);
        assert(most_contrast(end, w, x0, y0, x1, y0 + 1, colors->background) < 1.6);

        /* Then it fades out where it is, and in again at the top. */
        uint64_t out_ms = end_ms + JW_SECOND_SCROLL_END_MS + JW_SECOND_SCROLL_FADE_MS / 2;
        assert(jw_second_screen_render_at(&scene, 0, out_ms, later, w, h) == 0);
        snprintf(name, sizeof(name), "scroll-%s-fading", kinds[kind]);
        dump(name, later, w, h);
        assert(jw_second_screen_scroll_wait(out_ms) == 0);
        double faded = most_contrast(later, w, x0, y0, x1, y1, colors->background);
        assert(faded > 1.5 && faded < most_contrast(end, w, x0, y0, x1, y1, colors->background) * 0.7);
        assert(jw_second_screen_render_at(&scene, 0, out_ms + JW_SECOND_SCROLL_FADE_MS / 2, later,
                                          w, h) == 0);
        /* Faded out: each row of the area is the backdrop's color there. */
        uint32_t *behind = malloc((size_t)w * (size_t)h * sizeof(*behind));
        uint32_t *rows = malloc((size_t)h * sizeof(*rows));
        assert(behind && rows);
        jw_second_backdrop_draw(colors, behind, w, h, rows);
        for (int y = y0; y < y1; y++) assert(drawn_in(later, w, x0, y, x1, y + 1, rows[y]) == 0);
        free(behind);
        free(rows);
        uint64_t round_ms = end_ms + JW_SECOND_SCROLL_END_MS + 2 * JW_SECOND_SCROLL_FADE_MS;
        assert(jw_second_screen_render_at(&scene, 0, round_ms, later, w, h) == 0);
        assert(same_picture(later, rest, w, h));
        assert(jw_second_screen_scroll_wait(round_ms) == JW_SECOND_SCROLL_REST_MS);

        /* Long after the panel has gone dark it rests at the top for good. */
        uint64_t late_ms = JW_SECOND_SCROLL_STOP_MS + round_ms + middle_ms;
        assert(jw_second_screen_scroll_wait(late_ms) == -1);
        assert(jw_second_screen_render_at(&scene, 0, late_ms, later, w, h) == 0);
        assert(same_picture(later, rest, w, h));
        assert(jw_second_screen_scroll_wait(JW_SECOND_SCROLL_STOP_MS - 1) >= 0 ||
               round_ms * 2 > JW_SECOND_SCROLL_STOP_MS);
        free(rest);
        free(middle);
        free(end);
    }
    free(later);
    remove(cover);
}

static void check_scripts(const char *fonts, int w, int h) {
    char path[1024];
    struct stat st;
    snprintf(path, sizeof(path), "%s/fonts/SourceHanSansCN/SourceHanSansCN-Regular.otf", fonts);
    if (stat(path, &st) != 0) {
        puts("SKIP CJK names: no SourceHanSansCN under CAT_FONTS_DIR");
        return;
    }
    /* A Japanese name under an English UI: drawn, not boxes. The UI's face
       has no kana, so the same name in it alone is a different picture. */
    const char *cover = write_png("cover.png", 600, 900, art_cover);
    jw_second_scene scene = game(&kNight, cover,
        "\xe3\x83\x9e\xe3\x83\xaa\xe3\x82\xaa\xe3\x82\xab\xe3\x83\xbc\xe3\x83\x88"
        "\xef\xbc\xa4\xef\xbc\xb3 \xe5\xae\x8c\xe5\x85\xa8\xe7\x89\x88", 3);
    snprintf(scene.lines[0], sizeof(scene.lines[0]),
             "\xe3\x83\x8b\xe3\x83\xb3\xe3\x83\x86\xe3\x83\xb3\xe3\x83\x89\xe3\x83\xbc DS");
    uint32_t *picture = draw("game-japanese", &scene, 0, w, h);
    setenv("CAT_CJK_FONT_PATH", "/nonexistent/face.otf", 1);
    jw_second_screen_render_shutdown();
    snprintf(path, sizeof(path), "%s/fonts/SourceHanSansCN", fonts);
    /* Hide the default face too: only the UI's is left. */
    setenv("CAT_FONTS_DIR", "/nonexistent", 1);
    snprintf(path, sizeof(path), "%s/font.ttf", fonts);
    setenv("CAT_FONT_PATH", path, 1);
    uint32_t *tofu = malloc((size_t)w * (size_t)h * sizeof(*tofu));
    assert(tofu && jw_second_screen_render(&scene, 0, tofu, w, h) == 0);
    assert(!same_picture(picture, tofu, w, h));
    free(tofu);
    free(picture);
    unsetenv("CAT_CJK_FONT_PATH");
    unsetenv("CAT_FONT_PATH");
    setenv("CAT_FONTS_DIR", fonts, 1);
    jw_second_screen_render_shutdown();

    /* Korean, where the checkout has its face. */
    snprintf(path, sizeof(path), "%s/fonts/LeafHanSansKR/LeafHanSansKR-Regular.otf", fonts);
    if (stat(path, &st) == 0) {
        scene = game(&kPaper, cover,
                     "\xeb\xa7\x88\xeb\xa6\xac\xec\x98\xa4 \xec\xb9\xb4\xed\x8a\xb8 DS", 2);
        free(draw("game-korean", &scene, 0, w, h));
    }
}

static void check_clock_text(void) {
    char text[16], suffix[8];
    struct tm tm = { .tm_hour = 14, .tm_min = 5 };
    jw_second_screen_clock_text(24, &tm, text, sizeof(text), suffix, sizeof(suffix));
    assert(strcmp(text, "14:05") == 0 && suffix[0] == '\0');
    jw_second_screen_clock_text(12, &tm, text, sizeof(text), suffix, sizeof(suffix));
    assert(strcmp(text, "2:05") == 0 && strcmp(suffix, "PM") == 0);
    tm.tm_hour = 0;
    jw_second_screen_clock_text(24, &tm, text, sizeof(text), suffix, sizeof(suffix));
    assert(strcmp(text, "00:05") == 0);
    jw_second_screen_clock_text(12, &tm, text, sizeof(text), suffix, sizeof(suffix));
    assert(strcmp(text, "12:05") == 0 && strcmp(suffix, "AM") == 0);
    tm.tm_hour = 12;
    jw_second_screen_clock_text(12, &tm, text, sizeof(text), suffix, sizeof(suffix));
    assert(strcmp(text, "12:05") == 0 && strcmp(suffix, "PM") == 0);
    jw_second_screen_clock_text(0, &tm, text, sizeof(text), suffix, sizeof(suffix));
    assert(text[0] == '\0' && suffix[0] == '\0');
    jw_second_screen_clock_text(7, &tm, text, sizeof(text), suffix, sizeof(suffix));
    assert(text[0] == '\0');

    assert(jw_second_icon_steps(-1) == 3 && jw_second_icon_steps(0) == 0);
    assert(jw_second_icon_steps(1) == 1 && jw_second_icon_steps(33) == 1);
    assert(jw_second_icon_steps(34) == 2 && jw_second_icon_steps(67) == 3);
    assert(jw_second_icon_steps(100) == 3);
}

static void check_status(int w, int h) {
    time_t now = afternoon();
    int margin = jw_second_screen_margin(w, h);

    /* Everything at once: the clock, eight items, eight hints. */
    jw_second_scene scene = status(&kNight, 24, 8, 8);
    uint32_t *full = draw("status-full", &scene, now, w, h);
    bounds all = drawn_on(full, w, h, w, &kNight);
    assert(all.max_y >= h - margin - h / 16);        /* the hints sit at the bottom */
    /* Behind them the backdrop: washed at the top, plain at the bottom. */
    assert((full[0] & 0xFFFFFFu) != kNight.background);
    assert((full[(size_t)w * (size_t)h - 1] & 0xFFFFFFu) == kNight.background);

    /* The clock is the program's own: another minute is another picture,
       the same minute the same one. */
    uint32_t *again = draw("status-full", &scene, now + 20, w, h);
    assert(same_picture(full, again, w, h));
    free(again);
    uint32_t *later = draw("status-later", &scene, now + 60, w, h);
    assert(!same_picture(full, later, w, h));
    free(later);
    free(full);

    /* The usual five, on paper, with AM and PM. */
    scene = status(&kPaper, 12, 5, 4);
    free(draw("status-usual", &scene, now, w, h));

    /* The clock alone sits in the middle; so do items alone. */
    scene = status(&kNight, 24, 0, 0);
    uint32_t *clock = draw("status-clock", &scene, now, w, h);
    bounds digits = drawn_on(clock, w, h, w, &kNight);
    assert(abs((digits.min_y + digits.max_y) - (h - 1)) <= h / 8);
    free(clock);
    scene = status(&kNight, 0, 3, 0);
    uint32_t *items = draw("status-items", &scene, now, w, h);
    bounds row = drawn_on(items, w, h, w, &kNight);
    assert(abs((row.min_y + row.max_y) - (h - 1)) <= h / 8);
    free(items);
    scene = status(&kPaper, 0, 0, 3);
    free(draw("status-hints", &scene, now, w, h));

    /* Nothing to show: the backdrop, and no complaint. */
    scene = status(&kPaper, 0, 0, 0);
    uint32_t *nothing = malloc((size_t)w * (size_t)h * sizeof(*nothing));
    assert(nothing && jw_second_screen_render(&scene, now, nothing, w, h) == 0);
    assert(drawn_on(nothing, w, h, w, &kPaper).count == 0);
    free(nothing);

    /* Text longer than its place is cut. */
    scene = status(&kNight, 12, 2, 2);
    snprintf(scene.items[1].text, sizeof(scene.items[1].text),
             "A Network Name As Long As A Network Name Can Possibly Be In");
    snprintf(scene.hints[1].label, sizeof(scene.hints[1].label),
             "Go back to wherever it was that you came here from, eventually");
    free(draw("status-long", &scene, now, w, h));
}

/* Art decoded on its thread: left out at first, there after the notice, and
   then the picture a decode on the spot gives. */
static void check_async(int w, int h) {
    const char *cover = write_png("async.png", 900, 1200, art_cover);
    jw_second_scene scene = game(&kNight, cover, "Mario Kart DS", 3);
    uint32_t *wanted = draw("async-wanted", &scene, 0, w, h);
    jw_second_screen_layout wanted_layout = *jw_second_screen_render_layout();
    jw_second_screen_render_shutdown();

    int pipe_fds[2];
    assert(pipe(pipe_fds) == 0);
    assert(jw_second_art_async_start(pipe_fds[1]) == 0);
    uint32_t *first = malloc((size_t)w * (size_t)h * sizeof(*first));
    assert(first && jw_second_screen_render(&scene, 0, first, w, h) == 0);
    assert(jw_second_screen_render_art_pending());
    dump("async-first", first, w, h);
    /* The text is where it will stay, and nothing is where the art goes. */
    bounds text = drawn_on(first, w, h, w, &kNight);
    assert(text.min_y >= wanted_layout.text_y && text.min_y > h / 2);
    assert(text.max_y < wanted_layout.text_y + wanted_layout.text_h);
    assert(jw_second_screen_render_layout()->backdrop);   /* it doesn't wait for the art */

    struct pollfd pfd = { .fd = pipe_fds[0], .events = POLLIN };
    assert(poll(&pfd, 1, 10000) == 1);
    char byte;
    assert(read(pipe_fds[0], &byte, 1) == 1);
    uint32_t *second = malloc((size_t)w * (size_t)h * sizeof(*second));
    assert(second && jw_second_screen_render(&scene, 0, second, w, h) == 0);
    assert(!jw_second_screen_render_art_pending());
    assert(same_picture(second, wanted, w, h));

    /* A file that fails on the thread: the notice comes all the same, and
       the view settles on the one without art. */
    scene = game(&kNight, "/nonexistent/later.png", "Mario Kart DS", 3);
    assert(jw_second_screen_render(&scene, 0, first, w, h) == 0);
    assert(jw_second_screen_render_art_pending());
    assert(poll(&pfd, 1, 10000) == 1 && read(pipe_fds[0], &byte, 1) == 1);
    assert(jw_second_screen_render(&scene, 0, first, w, h) == 0);
    assert(!jw_second_screen_render_art_pending());
    scene.art[0] = '\0';
    assert(jw_second_screen_render(&scene, 0, second, w, h) == 0);
    assert(same_picture(first, second, w, h));

    jw_second_screen_render_shutdown();
    close(pipe_fds[0]);
    close(pipe_fds[1]);
    free(first);
    free(second);
    free(wanted);
}

/* The picture's art is there, and the byte that says so is read. */
static void wait_notice(int fd) {
    struct pollfd pfd = { .fd = fd, .events = POLLIN };
    char byte;
    assert(poll(&pfd, 1, 10000) == 1 && read(fd, &byte, 1) == 1);
}

/* A picture's file that the thread gets stuck in, until this test lets it go:
   a pipe, which can't be opened for reading before it is for writing. */
static void make_stuck(char path[JW_SECOND_SCENE_PATH_MAX], const char *name) {
    char png[32];
    snprintf(png, sizeof(png), "%s.png", name);
    snprintf(path, JW_SECOND_SCENE_PATH_MAX, "%s", write_png(png, 8, 8, art_cover));
    assert(unlink(path) == 0 && mkfifo(path, 0600) == 0);
}

/* Returns once the thread has got to it, and so is done with all before. */
static void let_go(const char *path) {
    int fd = open(path, O_WRONLY);
    assert(fd >= 0 && close(fd) == 0);
}

/* Art read ahead, and art passed by. */
static void check_expected(void) {
    const jw_second_art_place place = { .box_w = 300, .box_h = 400, .logo_w = 300,
                                        .logo_h = 400, .room_h = 400 };
    enum { PICTURES = 6, MANY = 10 };
    char paths[PICTURES][JW_SECOND_SCENE_PATH_MAX], many[MANY][JW_SECOND_SCENE_PATH_MAX];
    char ahead[3][JW_SECOND_SCENE_PATH_MAX], stuck[JW_SECOND_SCENE_PATH_MAX];
    for (int i = 0; i < PICTURES; i++) {
        char name[32];
        snprintf(name, sizeof(name), "ahead-%d.png", i);
        snprintf(paths[i], sizeof(paths[i]), "%s", write_png(name, 900, 1200, art_cover));
    }
    for (int i = 0; i < MANY; i++) {
        char name[32];
        snprintf(name, sizeof(name), "many-%d.png", i);
        snprintf(many[i], sizeof(many[i]), "%s", write_png(name, 30, 40, art_cover));
    }
    const jw_second_art *art = NULL;
    alarm(120);   /* a thread that never comes to one would keep let_go */
    int pipe_fds[2];
    assert(pipe(pipe_fds) == 0);
    struct pollfd pfd = { .fd = pipe_fds[0], .events = POLLIN };

    /* Nothing is read ahead without the thread. */
    jw_second_art_expect((const char (*)[JW_SECOND_SCENE_PATH_MAX])paths, 1);
    assert(jw_second_art_async_start(pipe_fds[1]) == 0);

    /* Where art goes is known from a game that has none: the next one's is
       read ahead for that place, with no word of it. */
    assert(jw_second_art_get("", &place, &art) == JW_SECOND_ART_NONE);
    make_stuck(ahead[1], "stuck-0");
    memcpy(ahead[0], paths[5], sizeof(ahead[0]));
    jw_second_art_expect((const char (*)[JW_SECOND_SCENE_PATH_MAX])ahead, 2);
    let_go(ahead[1]);
    assert(poll(&pfd, 1, 0) == 0);
    assert(jw_second_art_get(paths[5], &place, &art) == JW_SECOND_ART_READY);

    /* Asked for one after another, as by a list that scrolls: one may have
       been started, the one asked for last follows it, and none of those
       passed is worked through first. */
    make_stuck(stuck, "stuck-1");
    assert(jw_second_art_get(stuck, &place, &art) == JW_SECOND_ART_PENDING);
    usleep(50000);
    for (int i = 1; i < 5; i++) {
        assert(jw_second_art_get(paths[i], &place, &art) == JW_SECOND_ART_PENDING);
    }
    /* Opened this way it lets the thread go if it is in there, and doesn't
       wait for a thread that never was. */
    int fd = open(stuck, O_RDWR);
    assert(fd >= 0);
    usleep(50000);
    close(fd);
    wait_notice(pipe_fds[0]);
    assert(jw_second_art_get(paths[4], &place, &art) == JW_SECOND_ART_READY);
    assert(art && art->w == 300 && art->h == 400);
    assert(poll(&pfd, 1, 300) == 0);

    /* Expected ones are there when they are asked for, with no word of it
       before. */
    make_stuck(ahead[2], "stuck-2");
    memcpy(ahead[0], paths[1], sizeof(ahead[0]));
    memcpy(ahead[1], paths[2], sizeof(ahead[1]));
    jw_second_art_expect((const char (*)[JW_SECOND_SCENE_PATH_MAX])ahead, 3);
    let_go(ahead[2]);
    assert(poll(&pfd, 1, 0) == 0);
    assert(jw_second_art_get(paths[1], &place, &art) == JW_SECOND_ART_READY);
    assert(jw_second_art_get(paths[2], &place, &art) == JW_SECOND_ART_READY);
    assert(jw_second_art_get(paths[4], &place, &art) == JW_SECOND_ART_READY);

    /* One asked for while it is only expected is announced like any other. */
    jw_second_art_expect((const char (*)[JW_SECOND_SCENE_PATH_MAX])&paths[0], 1);
    if (jw_second_art_get(paths[0], &place, &art) == JW_SECOND_ART_PENDING) {
        wait_notice(pipe_fds[0]);
        assert(jw_second_art_get(paths[0], &place, &art) == JW_SECOND_ART_READY);
    }

    /* What is expected never takes the place of what the screen waits for,
       however long that takes and however much there is. */
    for (int i = 0; i < MANY - 1; i++) {
        if (jw_second_art_get(many[i], &place, &art) == JW_SECOND_ART_PENDING) {
            wait_notice(pipe_fds[0]);
        }
    }
    make_stuck(stuck, "stuck-3");
    assert(jw_second_art_get(stuck, &place, &art) == JW_SECOND_ART_PENDING);
    usleep(50000);
    jw_second_art_expect((const char (*)[JW_SECOND_SCENE_PATH_MAX])many, MANY);
    let_go(stuck);
    wait_notice(pipe_fds[0]);
    assert(jw_second_art_get(stuck, &place, &art) == JW_SECOND_ART_NONE);

    alarm(0);
    jw_second_screen_render_shutdown();
    close(pipe_fds[0]);
    close(pipe_fds[1]);
}

/* What is kept between pictures (an icon's and a star's shape) changes none:
   drawn first, and drawn after others, each is the same. */
static void check_kept(int w, int h) {
    jw_second_scene rated = game(&kNight, NULL, "Rated", 3), plain = game(&kNight, NULL, "Plain", 2);
    rated.rating = 7;
    plain.colors.text = 0x202428u;
    plain.colors.background = 0xF4F1EAu;
    jw_second_scene bar = status(&kNight, 24, 3, 2);
    const jw_second_scene *const scenes[] = { &rated, &plain, &bar };
    uint32_t *fresh[3];
    for (int i = 0; i < 3; i++) {
        jw_second_screen_render_shutdown();
        fresh[i] = draw("kept-fresh", scenes[i], 0, w, h);
    }
    for (int i = 0; i < 6; i++) {
        uint32_t *again = draw("kept-again", scenes[i % 3], 0, w, h);
        assert(same_picture(again, fresh[i % 3], w, h));
        free(again);
    }
    for (int i = 0; i < 3; i++) free(fresh[i]);
}

int main(void) {
    const char *fonts = getenv("CAT_FONTS_DIR");
    assert(fonts && fonts[0]);
    char *fonts_dir = strdup(fonts);
    assert(fonts_dir);
    snprintf(s_root, sizeof(s_root), "/tmp/jw-second-screen-XXXXXX");
    assert(mkdtemp(s_root));
    setenv("UMRK_INTERNAL_DATA_PATH", s_root, 1);
    setenv("UMRK_PLATFORM_PATH", s_root, 1);
    unsetenv("CAT_FONT_PATH");
    unsetenv("CAT_CJK_FONT_PATH");
    unsetenv("CAT_HANGUL_FONT_PATH");
    setenv("SDL_VIDEODRIVER", "dummy", 1);
    assert(SDL_Init(0) == 0);

    check_clock_text();
    check_shadow();
    check_dark_and_no_font(fonts_dir);

    /* The RG DS Plus's bottom panel, then a panel on its side and the MLP1's. */
    static const int sizes[][2] = { { 1024, 768 }, { 720, 960 }, { 960, 720 } };
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        check_game(sizes[i][0], sizes[i][1]);
        check_status(sizes[i][0], sizes[i][1]);
    }
    check_art_shapes(1024, 768);
    check_art_shapes(720, 960);
    check_backdrop(1024, 768);
    check_backdrop(720, 960);
    check_detail(1024, 768, true);
    check_detail(960, 720, true);
    check_detail(720, 960, false);
    check_long_action(1024, 768);
    check_long_action(960, 720);
    char cjk_face[1024];
    struct stat cjk_stat;
    snprintf(cjk_face, sizeof(cjk_face), "%s/fonts/SourceHanSansCN/SourceHanSansCN-Regular.otf",
             fonts_dir);
    bool cjk = stat(cjk_face, &cjk_stat) == 0;
    check_scroll(1024, 768, cjk);
    check_scroll(960, 720, false);
    check_scripts(fonts_dir, 1024, 768);
    check_async(1024, 768);
    check_expected();
    check_kept(1024, 768);

    /* A larger font setting still fits. */
    setenv("CAT_FONT_BUMP", "5", 1);
    s_dump_tag = "large-font-";
    jw_second_screen_render_shutdown();
    check_game(1024, 768);
    check_detail(1024, 768, false);
    check_long_action(1024, 768);
    check_long_action(960, 720);
    check_status(1024, 768);
    check_status(720, 960);
    /* The widest of the fonts to choose from. */
    setenv("CAT_FONT_PATH", "fonts/SpaceGrotesk/SpaceGrotesk-Regular.ttf", 1);
    s_dump_tag = "wide-font-";
    jw_second_screen_render_shutdown();
    check_long_action(1024, 768);
    check_long_action(960, 720);
    unsetenv("CAT_FONT_PATH");
    unsetenv("CAT_FONT_BUMP");

    jw_second_screen_render_shutdown();
    SDL_Quit();
    free(fonts_dir);
    puts("PASS second-screen-render-test");
    return 0;
}

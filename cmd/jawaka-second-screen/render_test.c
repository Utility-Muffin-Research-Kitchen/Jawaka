/* The second screen's views (render.h), drawn with the real font and no
   display: every view at the RG DS Plus's size and at two others, art of
   every shape, text that doesn't fit, the clock, and art decoded on its
   thread. Set JAWAKA_SECOND_SCREEN_DUMP=<dir> to write BMPs of the pictures.
   Built with -DJW_OS_XYLEM; any host with SDL2_ttf. */
#include "cmd/jawaka-second-screen/art.h"
#include "cmd/jawaka-second-screen/icons.h"
#include "cmd/jawaka-second-screen/render.h"
#include "cmd/jawaka-second-screen/test_art.h"

#include <SDL.h>

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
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


static const char *write_file(const char *name, const void *data, size_t len) {
    return test_art_file(s_root, name, data, len);
}

static const jw_second_colors kNight = { 0x101216u, 0xF2F4F5u, 0x9AA0A6u, 0x4CAF50u };
static const jw_second_colors kPaper = { 0xF4F1EAu, 0x1B1B1Bu, 0x6B6B6Bu, 0xD9480Fu };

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

/* Draw `scene`, and check what every view promises: something drawn, inside
   the margin on every side, and centered across. Returns the picture. */
static uint32_t *draw(const char *name, const jw_second_scene *scene, time_t now, int w, int h) {
    uint32_t *picture = malloc((size_t)w * (size_t)h * sizeof(*picture));
    assert(picture);
    memset(picture, 0x5A, (size_t)w * (size_t)h * sizeof(*picture));
    assert(jw_second_screen_render(scene, now, picture, w, h) == 0);
    dump(name, picture, w, h);
    bounds drawn = find(picture, w, h, scene->colors.background, true);
    int margin = jw_second_screen_margin(w, h);
    assert(drawn.max_x >= 0);
    assert(drawn.min_x >= margin && drawn.max_x < w - margin);
    assert(drawn.min_y >= margin && drawn.max_y < h - margin);
    /* Centered, give or take what a glyph's own side bearings shift a line by. */
    assert(abs((drawn.min_x + drawn.max_x) - (w - 1)) <= w / 24);
    return picture;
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
    bounds all = find(with_art, w, h, kNight.background, true);
    assert(all.min_y < h / 3);                       /* the art, in the upper part */
    assert(all.max_y >= h - margin - h / 16);        /* the text ends at the margin */

    /* Without: the text alone, in the middle. */
    scene = game(&kNight, NULL, "Mario Kart DS", 3);
    uint32_t *plain = draw("game-plain", &scene, 0, w, h);
    bounds text = find(plain, w, h, kNight.background, true);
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
    bounds alone = find(art_only, w, h, kPaper.background, true);
    /* Square art: as wide or as tall as the margins allow, in the middle. */
    assert(alone.min_y == margin || alone.min_x == margin);
    assert(abs((alone.min_y + alone.max_y) - (h - 1)) <= 1);
    free(art_only);

    /* A name too long for two lines is cut, never a third line or the edge;
       the lines too. */
    scene = game(&kNight, cover,
                 "The Legend of the Exceedingly Long Title That Goes On: Chapter Twelve, "
                 "the Director's Cut, Remastered Anniversary Edition for Two Screens", 3);
    snprintf(scene.lines[1], sizeof(scene.lines[1]),
             "Last played a very long time ago, on a Tuesday if memory serves, in the "
             "afternoon, for about as long as this line goes on, which is too long");
    uint32_t *long_title = draw("game-long", &scene, 0, w, h);
    bounds long_all = find(long_title, w, h, kNight.background, true);
    assert(long_all.min_y >= margin && long_all.max_y < h - margin);
    free(long_title);
    scene = game(&kNight, NULL,
                 "Supercalifragilisticexpialidocious_and_one_word_without_a_single_space_"
                 "that_is_wider_than_two_whole_lines_of_this_screen_by_a_wide_margin_indeed", 1);
    free(draw("game-one-word", &scene, 0, w, h));

    free(with_art);
    free(plain);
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
        /* The text is under it. */
        bounds all = find(picture, w, h, kNight.background, true);
        assert(all.max_y > art.max_y);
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

    const char *badge = write_png("badge.png", 300, 300, art_badge);
    scene = game(&kNight, badge, "Mario Kart DS", 2);
    picture = draw("art-badge", &scene, 0, w, h);
    bounds disc = find(picture, w, h, ART_RGB, false);
    assert(disc.max_x >= 0);
    for (size_t i = 0; i < (size_t)w * (size_t)h; i++) {
        /* Nothing lighter than the text: the hidden white stayed hidden. */
        assert((picture[i] & 0xFFFFFFu) != 0xFFFFFFu);
    }
    free(picture);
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
    bounds all = find(full, w, h, kNight.background, true);
    assert(all.max_y >= h - margin - h / 16);        /* the hints sit at the bottom */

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
    bounds digits = find(clock, w, h, kNight.background, true);
    assert(abs((digits.min_y + digits.max_y) - (h - 1)) <= h / 8);
    free(clock);
    scene = status(&kNight, 0, 3, 0);
    uint32_t *items = draw("status-items", &scene, now, w, h);
    bounds row = find(items, w, h, kNight.background, true);
    assert(abs((row.min_y + row.max_y) - (h - 1)) <= h / 8);
    free(items);
    scene = status(&kPaper, 0, 0, 3);
    free(draw("status-hints", &scene, now, w, h));

    /* Nothing to show: the background, and no complaint. */
    scene = status(&kPaper, 0, 0, 0);
    uint32_t *nothing = malloc((size_t)w * (size_t)h * sizeof(*nothing));
    assert(nothing && jw_second_screen_render(&scene, now, nothing, w, h) == 0);
    assert(find(nothing, w, h, kPaper.background, true).count == 0);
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
    jw_second_screen_render_shutdown();

    int pipe_fds[2];
    assert(pipe(pipe_fds) == 0);
    assert(jw_second_art_async_start(pipe_fds[1]) == 0);
    uint32_t *first = malloc((size_t)w * (size_t)h * sizeof(*first));
    assert(first && jw_second_screen_render(&scene, 0, first, w, h) == 0);
    assert(jw_second_screen_render_art_pending());
    dump("async-first", first, w, h);
    /* The text is where it will stay, and nothing is where the art goes. */
    bounds text = find(first, w, h, kNight.background, true);
    bounds text_wanted = find(wanted, w, h, kNight.background, true);
    assert(text.max_y == text_wanted.max_y && text.min_y > h / 2);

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
    check_dark_and_no_font(fonts_dir);

    /* The RG DS Plus's bottom panel, then a panel on its side and the MLP1's. */
    static const int sizes[][2] = { { 1024, 768 }, { 720, 960 }, { 960, 720 } };
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        check_game(sizes[i][0], sizes[i][1]);
        check_status(sizes[i][0], sizes[i][1]);
    }
    check_art_shapes(1024, 768);
    check_art_shapes(720, 960);
    check_scripts(fonts_dir, 1024, 768);
    check_async(1024, 768);

    /* A larger font setting still fits. */
    setenv("CAT_FONT_BUMP", "5", 1);
    s_dump_tag = "large-font-";
    jw_second_screen_render_shutdown();
    check_game(1024, 768);
    check_status(1024, 768);
    check_status(720, 960);
    unsetenv("CAT_FONT_BUMP");

    jw_second_screen_render_shutdown();
    SDL_Quit();
    free(fonts_dir);
    puts("PASS second-screen-render-test");
    return 0;
}

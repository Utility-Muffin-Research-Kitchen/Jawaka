/* The fade between two pictures (fade.h): the blend to the last bit, how
   its weight runs, and that a new picture in the middle of a fade starts
   from what the screen shows at that moment. No display, any host. With
   JAWAKA_SECOND_SCREEN_BENCH=1 it also says how long one frame of the RG DS
   Plus's panel takes to blend here. */
#include "cmd/jawaka-second-screen/fade.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum { W = 9, H = 5, COUNT = W * H };   /* an odd count: the blend's last pixels too */

static uint32_t s_seed = 12345;
static uint32_t noise(void) {
    s_seed = s_seed * 1664525u + 1013904223u;
    return s_seed >> 8;
}

/* One channel of a blend, as fade.h says it: rounded to the nearest. */
static uint32_t mix(uint32_t from, uint32_t to, int weight) {
    return (from * (uint32_t)(256 - weight) + to * (uint32_t)weight + 128u) >> 8;
}

static void fill(uint32_t *picture, uint32_t rgb) {
    for (int i = 0; i < COUNT; i++) picture[i] = rgb;
}

static bool all_are(const uint32_t *picture, uint32_t rgb) {
    for (int i = 0; i < COUNT; i++) {
        if ((picture[i] & 0xFFFFFFu) != rgb) return false;
    }
    return true;
}

static void check_weight(void) {
    assert(jw_second_fade_weight(0) == 0);
    assert(jw_second_fade_weight(JW_SECOND_FADE_MS) == 256);
    assert(jw_second_fade_weight(JW_SECOND_FADE_MS * 10) == 256);
    /* Never back, and most of the way in the first half. */
    for (uint64_t ms = 1; ms <= JW_SECOND_FADE_MS; ms++) {
        assert(jw_second_fade_weight(ms) >= jw_second_fade_weight(ms - 1));
    }
    assert(jw_second_fade_weight(JW_SECOND_FADE_MS / 2) > 160);
    assert(jw_second_fade_weight(JW_SECOND_FADE_MS / 2) < 256);
    /* The last frame comes a little early rather than twice. */
    assert(jw_second_fade_weight(JW_SECOND_FADE_MS - 4) == 256);
}

static void check_blend(void) {
    enum { MANY = 1027 };
    static uint32_t from[MANY], to[MANY], out[MANY];
    for (int i = 0; i < MANY; i++) {
        from[i] = noise() & 0xFFFFFFu;
        to[i] = noise() & 0xFFFFFFu;
    }
    from[0] = 0x000000u; to[0] = 0xFFFFFFu;
    from[1] = 0xFFFFFFu; to[1] = 0x000000u;
    from[2] = 0xFFFFFFu; to[2] = 0xFFFFFFu;
    for (int weight = 0; weight <= 256; weight++) {
        /* From an odd start too: the pixels before and after the wide steps. */
        for (int start = 0; start < 2; start++) {
            memset(out, 0, sizeof(out));
            jw_second_fade_blend(out + start, from + start, to + start, (size_t)(MANY - start),
                                 weight);
            for (int i = start; i < MANY; i++) {
                assert(out[i] >> 24 == 0xFFu);   /* opaque, for the window's buffer */
                for (int shift = 0; shift <= 16; shift += 8) {
                    assert(((out[i] >> shift) & 0xFFu) ==
                           mix((from[i] >> shift) & 0xFFu, (to[i] >> shift) & 0xFFu, weight));
                }
            }
        }
    }
    /* The ends are the pictures themselves, and white stays white. */
    jw_second_fade_blend(out, from, to, MANY, 0);
    for (int i = 0; i < MANY; i++) assert((out[i] & 0xFFFFFFu) == from[i]);
    jw_second_fade_blend(out, from, to, MANY, 256);
    for (int i = 0; i < MANY; i++) assert((out[i] & 0xFFFFFFu) == to[i]);
    jw_second_fade_blend(out, from, to, MANY, 77);
    assert((out[2] & 0xFFFFFFu) == 0xFFFFFFu);
    /* In place: `out` may be `from`. */
    static uint32_t held[MANY];
    memcpy(held, from, sizeof(held));
    jw_second_fade_blend(held, held, to, MANY, 100);
    jw_second_fade_blend(out, from, to, MANY, 100);
    assert(memcmp(held, out, sizeof(out)) == 0);
}

static void check_fade(void) {
    jw_second_fade fade = { 0 };
    static uint32_t frame[COUNT];
    assert(jw_second_fade_resize(&fade, 0, 4) == -1 && !fade.to);
    assert(jw_second_fade_resize(&fade, W, H) == 0);
    assert(!fade.active && all_are(fade.to, 0x000000u));

    /* The first picture is shown at once. */
    fill(jw_second_fade_next(&fade), 0x000000u);
    jw_second_fade_cut(&fade);
    assert(!fade.active && all_are(fade.to, 0x000000u));
    /* The same picture again: nothing to fade. */
    fill(jw_second_fade_next(&fade), 0x000000u);
    assert(!jw_second_fade_begin(&fade, 500) && !fade.active);

    /* From black to gray: every frame nearer, the last one the picture. */
    fill(jw_second_fade_next(&fade), 0xC8C8C8u);
    assert(jw_second_fade_begin(&fade, 1000) && fade.active);
    assert(jw_second_fade_ends_ms(&fade) == 1000 + JW_SECOND_FADE_MS);
    assert(!jw_second_fade_frame(&fade, 1000, frame) && all_are(frame, 0x000000u));
    uint32_t before = 0;
    for (uint64_t ms = 1010; ms < 1000 + JW_SECOND_FADE_MS - 20; ms += 16) {
        assert(!jw_second_fade_frame(&fade, ms, frame));
        uint32_t level = frame[0] & 0xFFu;
        assert(all_are(frame, level * 0x010101u));
        assert(level > before && level < 0xC8u);
        before = level;
    }
    /* A clock that steps back takes nothing back. */
    assert(!jw_second_fade_frame(&fade, 900, frame) && (frame[0] & 0xFFu) == before);
    assert(jw_second_fade_frame(&fade, 1000 + JW_SECOND_FADE_MS, frame));
    assert(!fade.active && all_are(frame, 0xC8C8C8u) && all_are(fade.to, 0xC8C8C8u));

    /* A new picture in the middle of a fade: it starts from the blend on
       screen, not from the picture the fade began with nor the one it was
       going to. */
    fill(jw_second_fade_next(&fade), 0x000000u);
    assert(jw_second_fade_begin(&fade, 2000));
    assert(!jw_second_fade_frame(&fade, 2060, frame));
    uint32_t on_screen = frame[0] & 0xFFFFFFu;
    assert(on_screen != 0xC8C8C8u && on_screen != 0x000000u);
    fill(jw_second_fade_next(&fade), 0x0000FFu);
    assert(jw_second_fade_begin(&fade, 2060) && fade.active);
    assert(jw_second_fade_ends_ms(&fade) == 2060 + JW_SECOND_FADE_MS);
    assert(!jw_second_fade_frame(&fade, 2060, frame) && all_are(frame, on_screen));
    uint32_t gray = on_screen >> 16, blue = on_screen & 0xFFu;
    for (uint64_t ms = 2076; ms < 2060 + JW_SECOND_FADE_MS - 20; ms += 16) {
        assert(!jw_second_fade_frame(&fade, ms, frame));
        /* Red and green fall from where they were, blue rises: no step
           toward the gray or the black left behind. */
        assert((frame[0] >> 16 & 0xFFu) < gray && (frame[0] >> 8 & 0xFFu) < gray);
        assert((frame[0] & 0xFFu) > blue);
        gray = frame[0] >> 16 & 0xFFu;
        blue = frame[0] & 0xFFu;
    }
    assert(jw_second_fade_frame(&fade, 2060 + JW_SECOND_FADE_MS, frame));
    assert(all_are(frame, 0x0000FFu) && !fade.active);

    /* Two new pictures before a single frame was drawn: the screen still
       shows the old one, and that is where the second fade starts. */
    fill(jw_second_fade_next(&fade), 0x00FF00u);
    assert(jw_second_fade_begin(&fade, 3000));
    fill(jw_second_fade_next(&fade), 0xFF0000u);
    assert(jw_second_fade_begin(&fade, 3005));
    assert(!jw_second_fade_frame(&fade, 3005, frame) && all_are(frame, 0x0000FFu));
    assert(!jw_second_fade_frame(&fade, 3060, frame));
    assert((frame[0] >> 8 & 0xFFu) == 0);   /* no green ever shows */

    /* The picture it is already fading to, drawn again: the fade goes on
       as it was. */
    fill(jw_second_fade_next(&fade), 0xFF0000u);
    assert(!jw_second_fade_begin(&fade, 3100) && fade.active);
    assert(jw_second_fade_ends_ms(&fade) == 3005 + JW_SECOND_FADE_MS);
    assert(jw_second_fade_frame(&fade, 3005 + JW_SECOND_FADE_MS, frame));
    assert(all_are(frame, 0xFF0000u));

    /* Cut in the middle of a fade, and ended with no frame to draw. */
    fill(jw_second_fade_next(&fade), 0x123456u);
    assert(jw_second_fade_begin(&fade, 4000));
    fill(jw_second_fade_next(&fade), 0x654321u);
    jw_second_fade_cut(&fade);
    assert(!fade.active && all_are(fade.to, 0x654321u));
    fill(jw_second_fade_next(&fade), 0x111111u);
    assert(jw_second_fade_begin(&fade, 5000));
    jw_second_fade_end(&fade);
    assert(!fade.active && all_are(fade.to, 0x111111u));
    /* And the next fade starts from there. */
    fill(jw_second_fade_next(&fade), 0x999999u);
    assert(jw_second_fade_begin(&fade, 6000));
    assert(!jw_second_fade_frame(&fade, 6000, frame) && all_are(frame, 0x111111u));

    jw_second_fade_free(&fade);
    assert(!fade.to && !fade.from && !fade.next);
}

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

static void bench(void) {
    enum { PANEL = 1024 * 768, RUNS = 300 };
    uint32_t *from = malloc(sizeof(uint32_t) * PANEL), *to = malloc(sizeof(uint32_t) * PANEL);
    uint32_t *out = malloc(sizeof(uint32_t) * PANEL);
    assert(from && to && out);
    for (int i = 0; i < PANEL; i++) {
        from[i] = noise() & 0xFFFFFFu;
        to[i] = noise() & 0xFFFFFFu;
    }
    double best = 1e9, start = now_ms();
    for (int run = 0; run < RUNS; run++) {
        double t0 = now_ms();
        jw_second_fade_blend(out, from, to, PANEL, 1 + run % 255);
        double took = now_ms() - t0;
        if (took < best) best = took;
    }
    double mean = (now_ms() - start) / RUNS;
    printf("blend 1024x768: %.3f ms a frame (best %.3f)\n", mean, best);
    free(from);
    free(to);
    free(out);
}

int main(void) {
    check_weight();
    check_blend();
    check_fade();
    const char *wanted = getenv("JAWAKA_SECOND_SCREEN_BENCH");
    if (wanted && wanted[0]) bench();
    puts("PASS second-screen-fade-test");
    return 0;
}

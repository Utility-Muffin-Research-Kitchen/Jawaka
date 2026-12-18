/* The fade between two pictures; see fade.h. */
#include "cmd/jawaka-second-screen/fade.h"

#include <stdlib.h>
#include <string.h>

#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif

/* Within this of the end, the frame is the last one: no frame that differs
   from it by less than the eye can tell. */
#define JW_FADE_LAST_MS 8

int jw_second_fade_weight(uint64_t elapsed_ms) {
    if (elapsed_ms + JW_FADE_LAST_MS >= JW_SECOND_FADE_MS) return 256;
    /* 1 - (1 - t)^2: most of the change in the first half. */
    uint64_t left = JW_SECOND_FADE_MS - elapsed_ms;
    uint64_t whole = (uint64_t)JW_SECOND_FADE_MS * JW_SECOND_FADE_MS;
    return (int)(256u - (left * left * 256u + whole / 2u) / whole);
}

void jw_second_fade_blend(uint32_t *out, const uint32_t *from, const uint32_t *to,
                          size_t count, int weight) {
    size_t i = 0;
    if (weight <= 0 || weight >= 256) {
        const uint32_t *whole = weight <= 0 ? from : to;
        for (; i < count; i++) out[i] = whole[i] | 0xFF000000u;
        return;
    }
#if defined(__ARM_NEON)
    /* Sixteen bytes a step: each channel is from * (256 - weight) + to *
       weight, rounded, as the plain loop under this has it. */
    const uint8x8_t keep8 = vdup_n_u8((uint8_t)(256 - weight));
    const uint8x8_t weight8 = vdup_n_u8((uint8_t)weight);
    const uint32x4_t opaque = vdupq_n_u32(0xFF000000u);
    for (; i + 4 <= count; i += 4) {
        uint8x16_t a = vreinterpretq_u8_u32(vld1q_u32(from + i));
        uint8x16_t b = vreinterpretq_u8_u32(vld1q_u32(to + i));
        uint16x8_t low = vmlal_u8(vmull_u8(vget_low_u8(a), keep8), vget_low_u8(b), weight8);
        uint16x8_t high = vmlal_u8(vmull_u8(vget_high_u8(a), keep8), vget_high_u8(b), weight8);
        uint8x16_t mixed = vcombine_u8(vrshrn_n_u16(low, 8), vrshrn_n_u16(high, 8));
        vst1q_u32(out + i, vorrq_u32(vreinterpretq_u32_u8(mixed), opaque));
    }
#endif
    uint32_t keep = (uint32_t)(256 - weight), share = (uint32_t)weight;
    for (; i < count; i++) {
        uint32_t a = from[i], b = to[i];
        /* Red and blue in one multiplication, green in another: there is
           room for the eight more bits between them. */
        uint32_t red_blue = (((a & 0xFF00FFu) * keep + (b & 0xFF00FFu) * share + 0x800080u) >> 8) &
                            0xFF00FFu;
        uint32_t green = (((a & 0x00FF00u) * keep + (b & 0x00FF00u) * share + 0x008000u) >> 8) &
                         0x00FF00u;
        out[i] = 0xFF000000u | red_blue | green;
    }
}

void jw_second_fade_free(jw_second_fade *fade) {
    if (!fade) return;
    free(fade->from);
    free(fade->to);
    free(fade->next);
    memset(fade, 0, sizeof(*fade));
}

int jw_second_fade_resize(jw_second_fade *fade, int w, int h) {
    jw_second_fade_free(fade);
    if (w <= 0 || h <= 0) return -1;
    size_t count = (size_t)w * (size_t)h;
    fade->from = calloc(count, sizeof(uint32_t));
    fade->to = calloc(count, sizeof(uint32_t));
    fade->next = calloc(count, sizeof(uint32_t));
    if (!fade->from || !fade->to || !fade->next) {
        jw_second_fade_free(fade);
        return -1;
    }
    fade->w = w;
    fade->h = h;
    fade->weight = 256;
    return 0;
}

uint32_t *jw_second_fade_next(jw_second_fade *fade) {
    return fade->next;
}

static size_t jw__bytes(const jw_second_fade *fade) {
    return (size_t)fade->w * (size_t)fade->h * sizeof(uint32_t);
}

static void jw__swap(uint32_t **a, uint32_t **b) {
    uint32_t *held = *a;
    *a = *b;
    *b = held;
}

void jw_second_fade_cut(jw_second_fade *fade) {
    jw__swap(&fade->to, &fade->next);
    fade->active = false;
    fade->weight = 256;
}

bool jw_second_fade_begin(jw_second_fade *fade, uint64_t now_ms) {
    if (!fade->to || memcmp(fade->to, fade->next, jw__bytes(fade)) == 0) return false;
    if (fade->active) {
        /* In the middle of another: what the screen shows now is the blend
           drawn last, and that is where this one starts. */
        jw_second_fade_blend(fade->from, fade->from, fade->to, (size_t)fade->w * (size_t)fade->h,
                             fade->weight);
    } else {
        jw__swap(&fade->from, &fade->to);
    }
    jw__swap(&fade->to, &fade->next);
    fade->active = true;
    fade->began_ms = now_ms;
    fade->weight = 0;
    return true;
}

void jw_second_fade_end(jw_second_fade *fade) {
    fade->active = false;
    fade->weight = 256;
}

uint64_t jw_second_fade_ends_ms(const jw_second_fade *fade) {
    return fade->began_ms + JW_SECOND_FADE_MS;
}

bool jw_second_fade_frame(jw_second_fade *fade, uint64_t now_ms, uint32_t *out) {
    int weight = 256;
    if (fade->active) {
        weight = jw_second_fade_weight(now_ms > fade->began_ms ? now_ms - fade->began_ms : 0);
        /* A clock that stepped back never takes the picture back. */
        if (weight < fade->weight) weight = fade->weight;
    }
    jw_second_fade_blend(out, fade->from, fade->to, (size_t)fade->w * (size_t)fade->h, weight);
    fade->weight = weight;
    if (weight >= 256) fade->active = false;
    return !fade->active;
}

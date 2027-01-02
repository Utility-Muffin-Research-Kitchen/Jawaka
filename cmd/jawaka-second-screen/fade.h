#ifndef JW_SECOND_SCREEN_FADE_H
#define JW_SECOND_SCREEN_FADE_H

/* From one picture to the next without a cut: for a short while the screen
   shows the two blended, more of the new one with every frame.
 *
 * The views know nothing of this. jw_second_screen_render draws a whole
 * picture for a scene; the program's loop draws it into jw_second_fade_next
 * and then asks for the frames in between, one for each time the compositor
 * is ready for one. A new picture in the middle of a fade starts from the
 * blend that is on screen at that moment, never from the picture the old
 * fade left behind.
 *
 * Three pictures and no clock of its own: the caller says what time it is,
 * so a test can. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* As long as the launcher's list takes to move to the next row
   (CAT__LIST_PANE_ANIM_MS), so that both screens come to rest together. */
#define JW_SECOND_FADE_MS 80

typedef struct {
    uint32_t *from;      /* what the screen showed when the fade began */
    uint32_t *to;        /* what it ends on; between fades, what it shows */
    uint32_t *next;      /* the picture being drawn */
    int w, h;
    bool active;
    uint64_t began_ms;
    int weight;          /* of the frame last drawn: 0 `from` .. 256 `to` */
} jw_second_fade;

/* Pictures of this size, all black, and no fade. 0, or -1 without memory
   (and then no pictures at all). */
int  jw_second_fade_resize(jw_second_fade *fade, int w, int h);
void jw_second_fade_free(jw_second_fade *fade);

/* Where to draw the next picture. */
uint32_t *jw_second_fade_next(jw_second_fade *fade);

/* The picture drawn there is what the screen should come to show: fade to
   it from what it shows now. False when it already is what the screen
   shows, or is fading to: nothing changes then. */
bool jw_second_fade_begin(jw_second_fade *fade, uint64_t now_ms);

/* Or show it at once, as the first picture is, and one of another size:
   it is `to` after this. */
void jw_second_fade_cut(jw_second_fade *fade);

/* The frame for this moment, into `out` (the pictures' size). True when it
   was the last: the screen then shows `to`. */
bool jw_second_fade_frame(jw_second_fade *fade, uint64_t now_ms, uint32_t *out);

/* No more frames: the screen is taken to show `to`. */
void jw_second_fade_end(jw_second_fade *fade);

/* When the last frame is due. */
uint64_t jw_second_fade_ends_ms(const jw_second_fade *fade);

/* How much of the new picture `elapsed_ms` into a fade, 0..256: quick at
   first, then easing in. */
int jw_second_fade_weight(uint64_t elapsed_ms);

/* `count` pixels of `from` and `to` blended, `weight` (0..256) of `to`; the
   top byte of each is set, as a window's buffer wants it. `out` may be
   `from`. */
void jw_second_fade_blend(uint32_t *out, const uint32_t *from, const uint32_t *to,
                          size_t count, int weight);

#endif /* JW_SECOND_SCREEN_FADE_H */

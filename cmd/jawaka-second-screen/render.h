#ifndef JW_SECOND_SCREEN_RENDER_H
#define JW_SECOND_SCREEN_RENDER_H

/* A scene (internal/second_screen/scene.h) as the picture the second screen
   shows: w x h pixels of 0xRRGGBB, in the scene's colors and Leaf's font.
 *
 *   game     a game: its box art on the left, its corners rounded, on a
 *            soft shadow, with what a tap does as a button under it; on
 *            the right its title, bold, its lines, muted, its rating as
 *            stars, its facts as a small table and what it is about. The
 *            left side is JW_SECOND_SCENE_ART_PERCENT of the width.
 *            A synopsis too long for the height it has scrolls there by
 *            itself, a picture at a time (jw_second_screen_render_scroll).
 *            A scene with none of rating, facts, synopsis and action (a
 *            system, an app) is its icon with its title and lines under
 *            it, all in the middle; without art, the text alone.
 *   status   the clock large, the items under it in rows with their icons,
 *            the button hints along the bottom.
 *   dark     black.
 *
 * Behind a game and behind the status lies the same backdrop (backdrop.h).
 *
 * Everything keeps a margin from the edges and is sized from the
 * picture's own size (1024x768 on the RG DS Plus's bottom panel), so another
 * panel gets the same view. Text that doesn't fit is cut with "...". No
 * display: a host test draws every view. */

#include "internal/second_screen/scene.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <time.h>

/* Draw `scene` as it looks at `now` (the status view's clock). 0 when drawn;
   -1, with the picture the scene's background alone, when there is no font.
   Art that is still being decoded (art.h) is left out; draw again when it is
   ready. */
int  jw_second_screen_render(const jw_second_scene *scene, time_t now,
                             uint32_t *picture, int w, int h);

/* The same, with the synopsis where it is `scroll_ms` after the picture
   came to rest on screen: at the top for JW_SECOND_SCROLL_REST_MS, then
   moving up at a reading pace, at its end for JW_SECOND_SCROLL_END_MS, then
   fading out and in again at the top, JW_SECOND_SCROLL_FADE_MS each way,
   and round again. No new round starts after JW_SECOND_SCROLL_STOP_MS. A
   synopsis that fits never moves. */
#define JW_SECOND_SCROLL_REST_MS 3000
#define JW_SECOND_SCROLL_END_MS  2500
#define JW_SECOND_SCROLL_FADE_MS 250
#define JW_SECOND_SCROLL_STOP_MS 90000
int  jw_second_screen_render_at(const jw_second_scene *scene, time_t now, uint64_t scroll_ms,
                                uint32_t *picture, int w, int h);

/* For the pictures in between: only the synopsis's part of the picture
   drawn last, as it is at `scroll_ms`, which is all that changes. False,
   and nothing drawn, when the last picture's synopsis doesn't scroll.
   `*area` is the part that was drawn. */
typedef struct {
    int x, y, w, h;
} jw_second_screen_area;
bool jw_second_screen_render_scroll(uint64_t scroll_ms, uint32_t *picture, int w, int h,
                                    jw_second_screen_area *area);

/* How long from `scroll_ms` the last picture's synopsis stays as it is: 0
   while it moves, the rest of a pause in ms, -1 when it won't move again
   (or never did). */
int  jw_second_screen_scroll_wait(uint64_t scroll_ms);

/* The last picture left its art out because it wasn't decoded yet. */
bool jw_second_screen_render_art_pending(void);

/* Where the last game picture has its parts, for the tests. A part that
   isn't there has no width. */
typedef struct {
    bool detail;                 /* art left, text right */
    bool backdrop;               /* the backdrop lies behind it */
    bool logo;                   /* the art was drawn as a logo */
    int art_x, art_y, art_w, art_h;
    int action_x, action_y, action_w, action_h;   /* the button */
    int text_x, text_y, text_w, text_h;           /* the text's column, as tall as the text */
    int scroll_x, scroll_y, scroll_w, scroll_h;   /* the synopsis's area */
    int scroll_distance;                          /* how far it scrolls there; 0: it fits */
    int scroll_move_ms;                           /* and for how long, one way */
} jw_second_screen_layout;
const jw_second_screen_layout *jw_second_screen_render_layout(void);

/* The clock as the launcher's status bar writes it: "14:05" for 24 hours;
   "2:05" and "PM" for 12. Both empty for no clock. */
void jw_second_screen_clock_text(int clock, const struct tm *tm, char *time_text,
                                 size_t time_size, char *suffix, size_t suffix_size);

/* The margin the views keep from every edge of a w x h picture. */
int  jw_second_screen_margin(int w, int h);

/* Close the fonts and drop the art. */
void jw_second_screen_render_shutdown(void);

#endif /* JW_SECOND_SCREEN_RENDER_H */

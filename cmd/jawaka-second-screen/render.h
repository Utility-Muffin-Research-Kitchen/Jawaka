#ifndef JW_SECOND_SCREEN_RENDER_H
#define JW_SECOND_SCREEN_RENDER_H

/* A scene (internal/second_screen/scene.h) as the picture the second screen
   shows: w x h pixels of 0xRRGGBB, in the scene's colors and Leaf's font.
 *
 *   game     the box art as large as the space above the text allows, its
 *            corners rounded; under it the title, bold, on two lines at
 *            most, and the scene's lines, muted. Without art the text sits
 *            in the middle.
 *   status   the clock large, the items under it in rows with their icons,
 *            the button hints along the bottom.
 *   dark     black.
 *
 * Everything is centered, keeps a margin from the edges and is sized from the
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

/* The last picture left its art out because it wasn't decoded yet. */
bool jw_second_screen_render_art_pending(void);

/* The clock as the launcher's status bar writes it: "14:05" for 24 hours;
   "2:05" and "PM" for 12. Both empty for no clock. */
void jw_second_screen_clock_text(int clock, const struct tm *tm, char *time_text,
                                 size_t time_size, char *suffix, size_t suffix_size);

/* The margin the views keep from every edge of a w x h picture. */
int  jw_second_screen_margin(int w, int h);

/* Close the fonts and drop the art. */
void jw_second_screen_render_shutdown(void);

#endif /* JW_SECOND_SCREEN_RENDER_H */

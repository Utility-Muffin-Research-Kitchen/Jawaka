#ifndef JW_SECOND_SCREEN_ICONS_H
#define JW_SECOND_SCREEN_ICONS_H

/* The status view's pictures, drawn rather than loaded: a battery with its
   level, a battery on a charger, Wi-Fi bars, the Bluetooth rune, a speaker
   and a sun. They hold up at any size and need no file on the card. */

#include "cmd/jawaka-second-screen/paint.h"
#include "internal/second_screen/scene.h"

/* `icon` in a size x size box. `level` is 0..100, or -1 for none: it fills
   the battery, lights the Wi-Fi's bars and the speaker's waves. What the
   level doesn't reach is drawn in `dim_rgb`. Nothing for
   JW_SECOND_ICON_NONE. */
void jw_second_icon_draw(jw_second_canvas *canvas, jw_second_icon icon, int level,
                         int x, int y, int size, uint32_t lit_rgb, uint32_t dim_rgb);

/* How many of the icon's three steps (bars, waves) a level lights: all of
   them without a level, none at 0. */
int jw_second_icon_steps(int level);

#endif /* JW_SECOND_SCREEN_ICONS_H */

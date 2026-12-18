#ifndef JW_SECOND_SCREEN_WINDOW_H
#define JW_SECOND_SCREEN_WINDOW_H

/* The second screen's window: a Wayland client of its own, as the OSD is
   (cmd/jawaka-osd/osd_wayland.c), with one full-screen surface that takes no
   input and shows the picture it is given.
 *
 * The OS's display configuration puts it on the second panel and keeps focus
 * away from it by the app id it carries, JW_SECOND_SCREEN_APP_ID, which is
 * set before the surface's first commit: the shell places a window at its
 * first commit with content, and one without an app id would land on the
 * launcher's panel.
 *
 * Its size is the compositor's to say. The first configure may carry
 * another output's size and a second one follow, so the size can change
 * after the window is up: ask jw_second_window_resized after each tick. */

#include <stdbool.h>
#include <stdint.h>

/* Connect, make the surface and wait for its first configure. 0 when the
   window is ready for a picture. */
int  jw_second_window_init(void);
void jw_second_window_shutdown(void);

/* The size a picture must have now. */
void jw_second_window_size(int *w, int *h);
/* True once after the size changed: draw again at the new one. */
bool jw_second_window_resized(void);

/* Show w x h pixels of 0xRRGGBB. 0 when submitted; -1 when the size is no
   longer the window's or there is no buffer for it. */
int  jw_second_window_show(const uint32_t *picture, int w, int h);

/* The same in two steps, for a picture made in place (a fade's frame): the
   w x h pixels to fill, the top byte of each set, or NULL as above; then
   show them. */
uint32_t *jw_second_window_begin(int w, int h);
int  jw_second_window_commit(void);

/* Show a picture of which only a part has changed since it was last shown:
   `which` (not 0) names the picture, the same number for as long as the
   rest of it stays the same. A buffer that already holds it gets the part
   alone, and the compositor is told that only the part is new. */
int  jw_second_window_show_area(const uint32_t *picture, int w, int h, unsigned long which,
                                int x, int y, int area_w, int area_h);

/* The compositor has shown the last picture and would show another: the
   moment for a fade's next frame. False while it hasn't, which is also
   while the panel shows nothing at all. Always true with a compositor that
   has never said so for any picture. */
bool jw_second_window_frame_ready(void);

/* The connection's descriptor for the main loop's poll (-1 once it is lost),
   and what to do when it is readable or anything was sent: read what there
   is without blocking and send what is waiting. */
int  jw_second_window_event_fd(void);
void jw_second_window_tick(void);

/* The compositor is gone for good: a client can't move to a new one. */
bool jw_second_window_lost(void);
/* The compositor asked the window to close. */
bool jw_second_window_closed(void);

#endif /* JW_SECOND_SCREEN_WINDOW_H */

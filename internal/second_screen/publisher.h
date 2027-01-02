/* The launcher's side of the second screen (scene.h): it says what
 * the screen shows, and never waits to say it.
 *
 * The render thread offers a scene every frame. Offering is a comparison and,
 * when the scene changed, a copy: the round trip to jawakad happens on a
 * thread of its own, at once, so that both screens change together. Only one
 * is on its way at a time, and the next to go is the newest: a list that
 * scrolls faster than jawakad answers skips the rows it has passed.
 *
 * Nothing happens before jw_second_publisher_start, or when jawakad didn't
 * say there is a second screen in use ($JAWAKA_SECOND_SCREEN=1, set for a
 * launcher it starts while the display runs on both). */
#ifndef JW_SECOND_SCREEN_PUBLISHER_H
#define JW_SECOND_SCREEN_PUBLISHER_H

#include <stdbool.h>

#include "internal/second_screen/scene.h"

/* One jawakad didn't take is offered again this often, while it stays the
   newest. */
#define JW_SECOND_PUBLISHER_RETRY_MS  1000

/* Start the thread, when there is a second screen in use. `socket_path` is
   jawakad's. */
void jw_second_publisher_start(const char *socket_path);

/* A second screen is in use and the thread runs: scenes are worth building. */
bool jw_second_publisher_active(void);

/* What the second screen should show now. Cheap when it is what was offered
   last. */
void jw_second_publisher_offer(const jw_second_scene *scene);

/* Stop the thread. A scene not sent yet is dropped: the launcher is going,
   and jawakad forgets its scene with it. */
void jw_second_publisher_stop(void);

#endif /* JW_SECOND_SCREEN_PUBLISHER_H */

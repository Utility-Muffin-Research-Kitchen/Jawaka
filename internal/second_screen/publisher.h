/* The launcher's side of the second screen (OS=xylem; scene.h): it says what
 * the screen shows, and never waits to say it.
 *
 * The render thread offers a scene every frame. Offering is a comparison and,
 * when the scene changed, a copy: the round trip to jawakad happens on a
 * thread of its own, once the scene has stood still for a moment. Scrolling a
 * list offers a new game on every row, and only the one the list stops on is
 * worth decoding box art for.
 *
 * Nothing happens before jw_second_publisher_start, or when jawakad didn't
 * say there is a second screen in use ($JAWAKA_SECOND_SCREEN=1, set for a
 * launcher it starts while the display runs on both). */
#ifndef JW_SECOND_SCREEN_PUBLISHER_H
#define JW_SECOND_SCREEN_PUBLISHER_H

#include <stdbool.h>

#include "internal/second_screen/scene.h"

/* A scene is sent once nothing newer has been offered for this long. */
#define JW_SECOND_PUBLISHER_SETTLE_MS 150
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

/* The same, for a scene that is more of what was offered before it: the
   highlight has rested on its subject for `stood_ms` already, and that much
   of the wait is done. The launcher reads a game's description only once the
   list has stopped on it, and that read should not start the wait again. */
void jw_second_publisher_offer_after(const jw_second_scene *scene, int stood_ms);

/* Stop the thread. A scene not sent yet is dropped: the launcher is going,
   and jawakad forgets its scene with it. */
void jw_second_publisher_stop(void);

#endif /* JW_SECOND_SCREEN_PUBLISHER_H */

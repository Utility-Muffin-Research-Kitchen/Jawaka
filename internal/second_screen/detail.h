/* What the library knows of a game or a system beyond its row, for the
 * second screen (scene.h): a game's scraped facts, a system's statistics.
 *
 * Each is a database round trip, and the render thread has no time for one:
 * the launcher would stand still for it, longer while jawakad writes. So a
 * thread reads them, for what is highlighted now and for what the highlight
 * may come to next. When it comes there, the second screen can say all of it
 * at once.
 *
 * An answer is kept for as long as it is wanted, and read again when the
 * library has changed. */
#ifndef JW_SECOND_SCREEN_DETAIL_H
#define JW_SECOND_SCREEN_DETAIL_H

#include <stdbool.h>

#include "internal/db/db.h"
#include "internal/second_screen/scene.h"

typedef struct {
    int  game_id;      /* a game, when above 0 */
    char system[64];   /* else a system, by its code */
} jw_second_detail_key;

typedef struct {
    jw_game_meta    meta;    /* a game's; all empty when nothing is known */
    jw_system_stats stats;   /* a system's */
} jw_second_detail;

/* The one highlighted now and the ones that may be next. */
#define JW_SECOND_DETAIL_WANTED (1 + JW_SECOND_SCENE_NEXT)

/* Start the thread. False when it didn't: nothing is ever ready then. */
bool jw_second_detail_start(const char *db_path);

/* Say what is wanted, the most urgent first; what isn't among it is
   forgotten. `generation` is the library's: what was read at another one is
   read again. Cheap when nothing changed, so it can be said every frame. */
void jw_second_detail_want(const jw_second_detail_key *keys, int count, int generation);

/* What was read of `key`. False when it isn't wanted or hasn't been read yet.
   While it is read again the older answer is still given. */
bool jw_second_detail_get(const jw_second_detail_key *key, jw_second_detail *out);

/* Something wanted is still to be read. */
bool jw_second_detail_pending(const jw_second_detail_key *key);

void jw_second_detail_stop(void);

#endif /* JW_SECOND_SCREEN_DETAIL_H */

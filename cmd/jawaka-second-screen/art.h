#ifndef JW_SECOND_SCREEN_ART_H
#define JW_SECOND_SCREEN_ART_H

/* A game's box art for the second screen: a PNG or JPEG decoded and scaled
   to fit the space the game view gives it, aspect kept, and kept for as long
   as the same games stay near the selection.
 *
 * A picture that is see-through in places is a logo, not a cover: a
 * system's icon, an app's. It gets a box of its own and is never stretched
 * far.
 *
 * Decoding a large cover takes longer than the gap between two selections
 * while a list scrolls, so the program decodes on a thread of its own
 * (jw_second_art_async_start): the view draws without the art first and
 * again when it is ready. The thread only ever works for the picture asked
 * for last: one that was asked for before it and isn't decoded yet is
 * dropped, so a list that stops has no backlog in front of the art it
 * stopped on. With nothing asked for, it decodes what is expected next
 * (jw_second_art_expect). Without that call, as in the tests, a picture is
 * decoded where it is asked for. */

#include "internal/second_screen/scene.h"

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    int w, h;
    uint8_t *rgba;         /* premultiplied, w * h * 4 bytes */
    bool logo;             /* see-through in places */
} jw_second_art;

/* Where the art goes. Plain ints, so two can be compared as bytes. */
typedef struct {
    int box_w, box_h;      /* a cover: as large as fits, four times its own
                              size at most */
    int logo_w, logo_h;    /* a logo: three times at most */
    int room_y, room_h;    /* the rows it is centered in, */
    int below;             /*   together with this much under it (a button) */
} jw_second_art_place;

typedef enum {
    JW_SECOND_ART_NONE = 0,   /* no file named, or one that isn't a picture */
    JW_SECOND_ART_PENDING,    /* being decoded: ask again after the notice */
    JW_SECOND_ART_READY,
} jw_second_art_state;

/* The picture at `path`, scaled for `place`. `*out` is set only for READY,
   and stays good until the next call. */
jw_second_art_state jw_second_art_get(const char *path, const jw_second_art_place *place,
                                      const jw_second_art **out);

/* The pictures likely to be asked for next, the likeliest first: the thread
   decodes them when it has nothing else to do, for the same place as the
   last picture asked for. They take the place of those expected before.
   Nothing happens without the thread. */
void jw_second_art_expect(const char (*paths)[JW_SECOND_SCENE_PATH_MAX], int count);

/* Decode on a thread from here on; a byte is written to `notify_fd` each
   time a picture that was asked for and pending is ready or has failed. 0
   when the thread started. */
int  jw_second_art_async_start(int notify_fd);
void jw_second_art_shutdown(void);

/* Where art `art_h` tall has its top in `place`. */
int  jw_second_art_top(const jw_second_art_place *place, int art_h);

/* The size a w x h cover takes in a box, and a logo. */
void jw_second_art_fit(int w, int h, int box_w, int box_h, int *out_w, int *out_h);
void jw_second_art_fit_logo(int w, int h, int box_w, int box_h, int *out_w, int *out_h);

#endif /* JW_SECOND_SCREEN_ART_H */

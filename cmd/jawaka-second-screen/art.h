#ifndef JW_SECOND_SCREEN_ART_H
#define JW_SECOND_SCREEN_ART_H

/* A game's box art for the second screen: a PNG or JPEG decoded and scaled
   to fit the space the game view gives it, aspect kept, and kept for as long
   as the same games stay near the selection.
 *
 * Decoding a large cover takes longer than the gap between two selections
 * while a list scrolls, so the program decodes on a thread of its own
 * (jw_second_art_async_start): the view draws without the art first and
 * again when it is ready. Without that call, as in the tests, a picture is
 * decoded where it is asked for. */

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    int w, h;
    uint8_t *rgba;   /* premultiplied, w * h * 4 bytes */
} jw_second_art;

typedef enum {
    JW_SECOND_ART_NONE = 0,   /* no file named, or one that isn't a picture */
    JW_SECOND_ART_PENDING,    /* being decoded: ask again after the notice */
    JW_SECOND_ART_READY,
} jw_second_art_state;

/* The picture at `path`, scaled to fit box_w x box_h (never more than four
   times its own size). `*out` is set only for READY, and stays good until
   the next call. */
jw_second_art_state jw_second_art_get(const char *path, int box_w, int box_h,
                                      const jw_second_art **out);

/* Decode on a thread from here on; a byte is written to `notify_fd` each
   time a picture that was pending is ready or has failed. 0 when the thread
   started. */
int  jw_second_art_async_start(int notify_fd);
void jw_second_art_shutdown(void);

/* The size a w x h picture takes in a box. */
void jw_second_art_fit(int w, int h, int box_w, int box_h, int *out_w, int *out_h);

#endif /* JW_SECOND_SCREEN_ART_H */

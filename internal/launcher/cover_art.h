#ifndef JW_LAUNCHER_COVER_ART_H
#define JW_LAUNCHER_COVER_ART_H

#include "internal/launcher/cover_loader.h"

#include <stdbool.h>
#include <stddef.h>

/* ---- Cover art: the SDL half of the cover loader ----------------------------
   Shared by the launcher and the in-game menu (its game switcher), so both
   decode art the same way and read and write one thumbnail cache: a cover the
   launcher has already thumbnailed is a small file for the switcher too, and
   the other way round.

   Thumbnails live in $UMRK_INTERNAL_DATA_PATH/thumbs, named by an FNV-1a hash
   of the key (normally the art's absolute path) and written at
   JW_COVER_THUMB_MAX on the longest edge. Nothing in a thumbnail records the
   size it was written at, so everything that shares a key must ask for the
   same size. */

/* Box-art covers are large (~1MB, ~1000px PNGs) and decoding one costs
   ~200ms on the device; the thumbnail of one decodes in a few ms. */
#define JW_COVER_THUMB_MAX 384

/* The thumbnail directory, resolved and created once. "" when it cannot be
   prepared: art still loads downscaled, just without on-disk persistence. */
const char *jw_cover_thumb_dir(void);

/* The thumbnail file for `key`. False when there is no thumbnail directory or
   the name does not fit. */
bool jw_cover_thumb_path(const char *key, char *out, size_t out_size);

/* Loader callbacks: decode through Catastrophe's thumbnail cache, free SDL
   surfaces, ask the disk whether a thumbnail landed, and SDL's clock.
   default_max_dim is JW_COVER_THUMB_MAX. */
void jw_cover_art_ops(jw_cover_loader_ops *ops);

#endif

#include "internal/launcher/cover_art.h"

#include "internal/platform/paths.h"

#include "catastrophe.h"

#include <SDL2/SDL.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

const char *jw_cover_thumb_dir(void) {
    static char dir[PATH_MAX] = "";
    static bool resolved = false;
    if (!resolved) {
        resolved = true;
        char *state = jw_state_dir();         /* creates the dir; caller frees */
        if (state && state[0]) {
            int n = snprintf(dir, sizeof(dir), "%s/thumbs", state);
            if (n > 0 && n < (int)sizeof(dir)) {
                mkdir(dir, 0775);             /* parent (state dir) already exists */
            } else {
                dir[0] = '\0';
            }
        }
        free(state);
    }
    return dir;
}

bool jw_cover_thumb_path(const char *key, char *out, size_t out_size) {
    const char *dir = jw_cover_thumb_dir();
    if (!dir[0] || !key) return false;
    /* FNV-1a hash of the key -> stable, collision-resistant name. */
    uint64_t h = 1469598103934665603ULL;
    for (const unsigned char *p = (const unsigned char *)key; *p; ++p) {
        h ^= (uint64_t)*p;
        h *= 1099511628211ULL;
    }
    int n = snprintf(out, out_size, "%s/%016llx.png", dir, (unsigned long long)h);
    return n > 0 && n < (int)out_size;
}

static void *jw__cover_art_decode(const char *path, const char *thumb, int max_dim,
                                  void *userdata) {
    (void)userdata;
    return cat_decode_thumbnail_surface(path, thumb, max_dim);
}

static void jw__cover_art_free(void *surface, void *userdata) {
    (void)userdata;
    SDL_FreeSurface((SDL_Surface *)surface);
}

static bool jw__cover_art_persisted(const char *path, const char *thumb, void *userdata) {
    (void)userdata;
    return cat_thumbnail_is_cached(path, thumb);
}

static uint32_t jw__cover_art_now_ms(void *userdata) {
    (void)userdata;
    return SDL_GetTicks();
}

void jw_cover_art_ops(jw_cover_loader_ops *ops) {
    memset(ops, 0, sizeof(*ops));
    ops->decode = jw__cover_art_decode;
    ops->free_surface = jw__cover_art_free;
    ops->is_persisted = jw__cover_art_persisted;
    ops->now_ms = jw__cover_art_now_ms;
    ops->default_max_dim = JW_COVER_THUMB_MAX;
}

#ifndef JW_LAUNCHER_GAME_SWITCHER_H
#define JW_LAUNCHER_GAME_SWITCHER_H

#include "internal/db/db.h"
#include "internal/launcher/cover_loader.h"

#include <limits.h>
#include <stdbool.h>
#include <stdint.h>

/* JW_MAX_RECENTS (64, defined in the launcher) plus one slot for the in-game
   current-game injection that may not have reached Recents yet. */
#define JW_GAME_SWITCHER_MAX 65

/* Tile art thumbnails a render may decode on the render thread, the rule the
   launcher's pages follow (JW_PAGE_SYNC_DECODES_PER_FRAME): enough that the
   first frame of an open shows the selected tile when its thumbnail exists,
   while the other tiles arrive from the worker over the next frames. */
#define JW_SWITCHER_SYNC_DECODES_PER_FRAME 1

/* How long opening waits for the save-state thumbnail lookup before drawing
   without it (jw_game_switcher_resolve_thumbnails_async). Long enough for a
   States/ folder the kernel has cached; a cold card is not waited for. */
#define JW_SWITCHER_THUMBS_WAIT_MS 30

struct jw_switcher_thumb_job;

/* Shared recents/resume carousel used by both the launcher (Select opens a
   dedicated switcher view) and the in-game overlay (Menu + Select pauses the
   game and overlays the same carousel). The module owns the entry list,
   selection, and slide animation, and renders the carousel art/title/system
   into a caller-provided content rect. The caller owns the backdrop (launcher:
   clear + status bar; in-game: paused still + scrim) and the footer hints,
   which differ per context. */
typedef struct {
    jw_game_entry entries[JW_GAME_SWITCHER_MAX];
    int           count;
    int           cursor;          /* logical selected index */
    bool          in_game;         /* true = in-game overlay, false = launcher view */
    int           current_index;   /* index of the running game, or -1 when none */
    /* Borrowed (not owned) texture used as the current game's tile art — the
       in-game overlay passes its live paused-frame still here so the current
       tile shows a real screenshot instantly. NULL falls back to cover/thumb. */
    struct SDL_Texture *current_tex;
    char          sdcard_root[PATH_MAX];
    char          states_dir[PATH_MAX]; /* RetroArch States/ root for thumbnails */
    /* Carousel slide animation. The cursor jumps to the new selection at once;
       anim_from_offset is the strip's visual displacement (in tile units) at the
       start of the slide, relative to the new cursor, and eases to 0. Tracking a
       relative offset (rather than an absolute target index) makes every move a
       single-tile slide in the press direction — including the seam crossing of
       the infinite wrap, which no longer rewinds across the whole strip. */
    float         anim_from_offset;
    uint32_t      anim_start_ms;
    bool          anim_active;
    /* Tile art decodes on this loader's worker (borrowed; see
       jw_game_switcher_set_art_loader). NULL draws every tile as a
       placeholder. */
    jw_cover_loader *art_loader;
    /* Set by a caller whose next render is followed by a long stretch with
       no frames (the launcher's first frame, before input init): that render
       waits for the save-state lookup and decodes every on-screen thumbnail
       inline, so the screen is not left half drawn. */
    bool          art_inline_frame;
    int           art_sync_decodes;  /* inline thumbnail decodes this render */
    /* The save-state thumbnail lookup running in the background, or NULL. */
    struct jw_switcher_thumb_job *thumb_job;
} jw_game_switcher;

/* Reset to an empty carousel. in_game selects the overlay footer/behavior;
   sdcard_root resolves relative cover-art paths; states_dir (may be NULL/empty)
   is the RetroArch States/ root searched for savestate thumbnails. Reset does
   not read the old contents, so a lookup still running from an earlier open
   must be dropped first (jw_game_switcher_release). */
void jw_game_switcher_reset(jw_game_switcher *sw, bool in_game,
                            const char *sdcard_root, const char *states_dir);

/* Load the recents list from the library DB (most-recently-played first).
   Returns 0 on success. Safe to call repeatedly to refresh after a removal. */
int  jw_game_switcher_load(jw_game_switcher *sw, const char *db_path);

/* Inject the currently running game (in-game overlay only) and start the
   carousel on it. If a recents entry already matches (same system + ROM file)
   that entry becomes the current one; otherwise a synthetic entry is inserted
   at the front. Only known visible library games are injected; the caller's
   independent Resume action stays available. Synthetic entries carry id < 0. */
void jw_game_switcher_set_current(jw_game_switcher *sw, const char *db_path,
                                  const char *system,
                                  const char *rom_path, const char *name,
                                  const char *image_path);

/* Move the cursor to the entry matching system + ROM path without marking it as
   the running game (current_index is untouched, so Y removal still works). Used
   when reopening the launcher straight into the switcher seeded on a game.
   Returns true when a matching entry was found and selected. */
bool jw_game_switcher_select(jw_game_switcher *sw, const char *system,
                             const char *rom_path);

/* Provide a borrowed texture (not owned by the switcher) to render as the
   current game's tile art, overriding cover/savestate-thumb art for that tile.
   The in-game overlay passes its captured paused-frame still so the current tile
   shows the live game instantly. Pass NULL to clear. The caller keeps ownership
   and must outlive the switcher's use of it. */
void jw_game_switcher_set_current_texture(jw_game_switcher *sw,
                                          struct SDL_Texture *tex);

/* Prefer a savestate thumbnail over the cover for any entry that has one. Uses
   the resolved storage sources when available so recents from secondary cards
   search their own States/ root first. Call after load (and set_current) so
   every entry is considered. Walks the States/ folders on the calling
   thread. */
void jw_game_switcher_resolve_thumbnails(jw_game_switcher *sw);

/* The same lookup on a background thread: the storage sources are resolved
   here (they read the environment), the States/ folders are walked off the
   render thread. Waits up to JW_SWITCHER_THUMBS_WAIT_MS for it; until it
   lands, tiles draw the placeholder rather than a cover that a save-state
   still would replace a moment later. Each render checks for the result and
   applies it by ROM path, so a removal or reload in the meantime is fine.
   Falls back to the synchronous lookup when no thread can be started. */
void jw_game_switcher_resolve_thumbnails_async(jw_game_switcher *sw);

/* True while the background lookup has not been applied yet. Applies it when
   it has finished. */
bool jw_game_switcher_thumbnails_pending(jw_game_switcher *sw);

/* Drop the background lookup without waiting for it: it frees itself when it
   finishes. Call before the switcher's memory goes away or is reset. */
void jw_game_switcher_release(jw_game_switcher *sw);

/* Decode tile art on `loader`'s worker (borrowed; the caller owns its
   lifetime and shuts it down). Each render uploads what the worker handed
   back, decodes at most JW_SWITCHER_SYNC_DECODES_PER_FRAME existing
   thumbnails itself, queues the rest (and the tiles just off screen), and
   draws the placeholder for a tile still on its way. Art is decoded at
   JW_COVER_THUMB_MAX through the launcher's thumbnail cache, so covers the
   launcher has already thumbnailed are small files here. Art that fails to
   decode is remembered by the loader and not tried again every frame. Set
   after every reset. */
void jw_game_switcher_set_art_loader(jw_game_switcher *sw, jw_cover_loader *loader);

/* Move the selection by delta (callers pass +/-1), animating a single-tile
   slide. With 5+ entries the carousel is an infinite ring: stepping past either
   end wraps seamlessly to the other in the press direction. Below that the seam
   would show the same tile on both sides of the window, so it clamps instead. */
void jw_game_switcher_move(jw_game_switcher *sw, int delta);

/* The selected entry, or NULL when the carousel is empty. */
const jw_game_entry *jw_game_switcher_selected(const jw_game_switcher *sw);

/* True when the selection is the running game (in-game overlay). */
bool jw_game_switcher_selected_is_current(const jw_game_switcher *sw);

bool jw_game_switcher_is_empty(const jw_game_switcher *sw);

/* Drop the selected entry from the in-memory list after its Recents row was
   deleted by the caller. Refuses (returns false) when the selection is the
   running game. Keeps the cursor and current_index in range. */
bool jw_game_switcher_remove_selected(jw_game_switcher *sw);

/* Draw the carousel (cover art + title + system) within the content rect.
   Renders a quiet centered empty state when there are no entries, and requests
   an animation frame while a slide is in flight, and frames every 40 ms while
   art or the save-state lookup is on its way. */
void jw_game_switcher_render(jw_game_switcher *sw, int x, int y, int w, int h);

#endif /* JW_LAUNCHER_GAME_SWITCHER_H */

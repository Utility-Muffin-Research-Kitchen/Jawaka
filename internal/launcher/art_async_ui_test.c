/* The launcher's art paths with SDL's dummy renderer and the real worker:
   system and app icons are not decoded on the render thread, and arrive at
   their own size; a corrupt preferred icon still falls through and a cached
   fallback stays on screen while the preferred one loads; a page decodes at
   most JW_PAGE_SYNC_DECODES_PER_FRAME thumbnails a frame and the rest arrive
   from the worker; the list pre-warm queues nearest the cursor first and
   fills one page either side; and the Grid pre-warm runs again only when its
   window moves or what it queued is gone. The first frame, drawn before input
   exists, still decodes its on-screen art inline. The Select switcher's tiles
   go through the same loader and thumbnails. Same TU as the launcher, so the
   loaders under test are the ones it draws with. */
#define main jw_launcher_main
#include "cmd/jawaka-launcher/main.c"
#undef main
#include <assert.h>

static char g_root[PATH_MAX];

static void aa_dirs(const char *path) {
    char copy[PATH_MAX]; snprintf(copy, sizeof(copy), "%s", path);
    for (char *p = copy + 1; *p; p++) if (*p == '/') { *p = 0; mkdir(copy, 0700); *p = '/'; }
    mkdir(copy, 0700);
}

static void aa_png(const char *path, int edge) {
    SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, edge, edge, 32, SDL_PIXELFORMAT_RGBA32);
    assert(s); SDL_FillRect(s, NULL, 0xff8040ff);
    assert(!IMG_SavePNG(s, path)); SDL_FreeSurface(s);
}

static void aa_file(const char *path, const char *text) {
    FILE *f = fopen(path, "wb"); assert(f); fputs(text, f); fclose(f);
}

/* The shared flat icon, spelled the way the candidate list spells it: the
   texture cache and the loader key art by that string. */
static void bundled_icon(char *out, size_t n, const char *code) {
    snprintf(out, n, "%s/res/themes/../system_icons/%s.png", g_root, code);
}

/* One frame's worth of the loop's own bookkeeping. */
static void aa_frame(void) {
    jw__page_sync_decodes_this_frame = 0;
    jw__collect_delivered_art();
}

static void aa_wait_worker(void) {
    jw_cover_loader *L = jw__covers();
    for (int i = 0; i < 3000; i++) {
        pthread_mutex_lock(&L->lock);
        bool idle = !L->has_req && L->u_count == 0 && L->inflight_path[0] == '\0' &&
                    (L->q_count == 0 || L->hb_count == JW_COVER_HANDBACK_MAX);
        pthread_mutex_unlock(&L->lock);
        if (idle) return;
        SDL_Delay(1);
    }
    fprintf(stderr, "worker did not settle\n"); abort();
}

/* Queued, decoding, or decoded and waiting to be collected: the worker has
   it. (A test that asked "pending?" alone would race a fast worker.) */
static bool aa_on_its_way(const char *path) {
    jw_cover_loader *L = jw__covers();
    if (jw_cover_loader_is_pending(L, path)) return true;
    pthread_mutex_lock(&L->lock);
    bool handed = false;
    for (int i = 0; i < L->hb_count; i++)
        if (!strcmp(L->hb_path[(L->hb_head + i) % JW_COVER_HANDBACK_MAX], path)) handed = true;
    pthread_mutex_unlock(&L->lock);
    return handed;
}

/* Let the worker finish and collect everything it delivered. */
static void aa_settle(void) {
    for (int i = 0; i < 400; i++) {
        aa_wait_worker();
        aa_frame();
        if (!jw_cover_loader_delivering(jw__covers())) return;
        SDL_Delay(2);
    }
    fprintf(stderr, "deliveries did not settle\n"); abort();
}

/* Draw the system's icon once a frame until it is there. */
static SDL_Texture *aa_icon_until(jw_launcher_state *state, const char *code, int *w, int *h) {
    for (int i = 0; i < 300; i++) {
        bool pending = false;
        aa_frame();
        SDL_Texture *t = jw__load_system_icon_status(state, code, false, w, h, &pending);
        if (t) return t;
        assert(pending);
        SDL_Delay(5);
    }
    return NULL;
}

static void test_icons_off_the_render_thread(jw_launcher_state *state) {
    char small[PATH_MAX], big[PATH_MAX], huge[PATH_MAX];
    bundled_icon(small, sizeof(small), "SMALL"); aa_png(small, 256);
    bundled_icon(big, sizeof(big), "BIG");       aa_png(big, 600);
    bundled_icon(huge, sizeof(huge), "HUGE");    aa_png(huge, 1100);

    /* The first draw never decodes: it queues the file and reports pending. */
    int w = 0, h = 0;
    bool pending = false;
    assert(!jw__load_system_icon_status(state, "SMALL", false, &w, &h, &pending));
    assert(pending);
    assert(!cat_cache_get(small, NULL, NULL));

    /* Then it arrives at its own size, as IMG_LoadTexture loaded it. */
    assert(aa_icon_until(state, "SMALL", &w, &h) && w == 256 && h == 256);
    assert(aa_icon_until(state, "BIG", &w, &h) && w == 600);
    /* Only an icon over the theme cap is shrunk, to the cap. */
    assert(aa_icon_until(state, "HUGE", &w, &h) && w == JW_ICON_DECODE_MAX);
    /* Warm: a cached icon is answered from the cache, no worker involved. */
    assert(jw__load_system_icon_status(state, "SMALL", false, &w, &h, &pending) && !pending);

    /* App icons take the same path. */
    char app_dir[PATH_MAX], app_icon[PATH_MAX];
    snprintf(app_dir, sizeof(app_dir), "%s/Apps/mlp1/Tool.pak", g_root); aa_dirs(app_dir);
    snprintf(app_icon, sizeof(app_icon), "%s/icon.png", app_dir); aa_png(app_icon, 128);
    assert(!jw__load_icon_file(app_icon, false, &w, &h, &pending) && pending);
    SDL_Texture *t = NULL;
    for (int i = 0; i < 300 && !t; i++) {
        aa_frame(); SDL_Delay(5);
        t = jw__load_icon_file(app_icon, false, &w, &h, &pending);
    }
    assert(t && w == 128);
    /* A missing file is not pending: the caller falls back at once. */
    char missing[PATH_MAX];
    snprintf(missing, sizeof(missing), "%s/no-icon.png", app_dir);
    assert(!jw__load_icon_file(missing, false, &w, &h, &pending) && !pending);
    puts("PASS icons: queued not decoded inline, own size, cap, app icons, missing");
}

static void test_icon_fallbacks(jw_launcher_state *state) {
    /* A corrupt user override still falls through to the bundled icon. */
    char rom_dir[PATH_MAX], rom_icon[PATH_MAX], bundled[PATH_MAX];
    snprintf(rom_dir, sizeof(rom_dir), "%s/Roms/FALL", g_root); aa_dirs(rom_dir);
    snprintf(rom_icon, sizeof(rom_icon), "%s/icon.png", rom_dir);
    aa_file(rom_icon, "not a PNG");
    bundled_icon(bundled, sizeof(bundled), "FALL"); aa_png(bundled, 200);
    int w = 0, h = 0;
    assert(aa_icon_until(state, "FALL", &w, &h) && w == 200);

    /* Replace the override with a good one. While it decodes, the cached
       bundled icon stays on screen instead of a blank pane. */
    unlink(rom_icon); aa_png(rom_icon, 96);
    memset(jw__img_miss, 0, sizeof(jw__img_miss));
    jw_cover_loader_forget_failures(jw__covers());
    bool pending = true;
    SDL_Texture *t = jw__load_system_icon_status(state, "FALL", false, &w, &h, &pending);
    assert(t && w == 200);
    assert(aa_on_its_way(rom_icon));
    assert(aa_icon_until(state, "FALL", &w, &h));
    for (int i = 0; i < 300 && w != 96; i++) {
        aa_frame(); SDL_Delay(5);
        jw__load_system_icon_status(state, "FALL", false, &w, &h, &pending);
    }
    assert(w == 96);
    puts("PASS icon fallbacks: corrupt override, cached fallback while the preferred icon loads");
}

static void test_page_sync_cap(void) {
    enum { N = 6 };
    char path[N][PATH_MAX];
    int w = 0, h = 0;
    bool failed = false;
    for (int i = 0; i < N; i++) {
        snprintf(path[i], sizeof(path[i]), "%s/tiles/tile-%d.png", g_root, i);
        aa_png(path[i], 400);
    }
    /* Build every thumbnail, then forget the textures: the state after a
       return from a game, thumbnails on disk and an empty texture cache. */
    for (int round = 0; round < 400; round++) {
        int ready = 0;
        aa_frame();
        for (int i = 0; i < N; i++)
            if (jw__load_page_image_status(path[i], JW_GRID_TILE_MAX, &w, &h, NULL, &failed)) ready++;
        if (ready == N) break;
        SDL_Delay(5);
    }
    for (int i = 0; i < N; i++) assert(cat_cache_get(path[i], NULL, NULL));
    aa_settle();
    jw__drop_textures();

    /* One frame draws the page: one thumbnail decodes here, the rest are
       handed to the worker. */
    aa_frame();
    int sync = 0;
    for (int i = 0; i < N; i++) {
        if (jw__load_page_image_status(path[i], JW_GRID_TILE_MAX, &w, &h, NULL, &failed)) {
            sync++;
            assert(w == JW_GRID_TILE_MAX);
        } else {
            assert(!failed && aa_on_its_way(path[i]));
        }
    }
    assert(sync == JW_PAGE_SYNC_DECODES_PER_FRAME);
    assert(jw__page_sync_decodes_this_frame == JW_PAGE_SYNC_DECODES_PER_FRAME);

    /* Later frames collect them; none decodes a second time inline. */
    int frames = 0, ready = sync;
    while (ready < N && frames < 400) {
        SDL_Delay(5);
        aa_frame();
        frames++;
        ready = 0;
        for (int i = 0; i < N; i++)
            if (jw__load_page_image_status(path[i], JW_GRID_TILE_MAX, &w, &h, NULL, &failed)) ready++;
        assert(jw__page_sync_decodes_this_frame <= JW_PAGE_SYNC_DECODES_PER_FRAME);
    }
    assert(ready == N);
    printf("PASS page cap: %d of %d tiles decoded inline in the frame that shows the page, the rest in %d frames\n",
           sync, N, frames);
}

static void test_first_frame_draws_whole(jw_launcher_state *state) {
    char icon[PATH_MAX], tile[3][PATH_MAX];
    bundled_icon(icon, sizeof(icon), "FIRST"); aa_png(icon, 160);
    for (int i = 0; i < 3; i++) {
        snprintf(tile[i], sizeof(tile[i]), "%s/tiles/first-%d.png", g_root, i);
        aa_png(tile[i], 300);
    }
    int w = 0, h = 0;
    bool pending = false, failed = false;
    /* Build the tiles' thumbnails, as a previous run would have. */
    for (int round = 0; round < 400; round++) {
        int ready = 0;
        aa_frame();
        for (int i = 0; i < 3; i++)
            if (jw__load_page_image_status(tile[i], JW_GRID_TILE_MAX, &w, &h, NULL, &failed)) ready++;
        if (ready == 3) break;
        SDL_Delay(5);
    }
    aa_settle();
    jw__drop_textures();

    jw__art_inline_frame = true;
    aa_frame();
    SDL_Texture *t = jw__load_system_icon_status(state, "FIRST", false, &w, &h, &pending);
    assert(t && !pending && w == 160);
    for (int i = 0; i < 3; i++)
        assert(jw__load_page_image_status(tile[i], JW_GRID_TILE_MAX, &w, &h, NULL, &failed));
    jw__art_inline_frame = false;
    puts("PASS first frame: on-screen icons and tiles decode inline before input exists");
}

static void test_list_prewarm(jw_launcher_state *state) {
    enum { COUNT = 20 };
    char icon[COUNT][PATH_MAX];
    state->system_count = COUNT;
    for (int i = 0; i < COUNT; i++) {
        snprintf(state->systems[i].name, sizeof(state->systems[i].name), "W%02d", i);
        bundled_icon(icon[i], sizeof(icon[i]), state->systems[i].name);
        aa_png(icon[i], 64);
    }
    aa_settle();
    jw__drop_textures();

    /* Rows 8-11 are on screen with the cursor on 9: the sweep covers 4-15,
       nearest the cursor first, a couple of lookups a frame. */
    cat_list_state ls = { .cursor = 9, .scroll_offset = 8, .visible_rows = 4 };
    jw__warm_icons(state, JW_ICON_WARM_SYSTEMS, COUNT, &ls);
    jw_cover_loader *L = jw__covers();
    assert(aa_on_its_way(icon[9]) && aa_on_its_way(icon[10]));
    assert(!aa_on_its_way(icon[8]) && !cat_cache_get(icon[8], NULL, NULL));

    for (int i = 0; i < 400; i++) {
        aa_frame();
        jw__warm_icons(state, JW_ICON_WARM_SYSTEMS, COUNT, &ls);
        bool all = true;
        for (int k = 4; k <= 15; k++) all = all && cat_cache_get(icon[k], NULL, NULL);
        if (all) break;
        SDL_Delay(5);
    }
    for (int k = 4; k <= 15; k++) assert(cat_cache_get(icon[k], NULL, NULL));
    aa_settle();
    assert(!cat_cache_get(icon[3], NULL, NULL) && !cat_cache_get(icon[16], NULL, NULL));
    assert(!jw_cover_loader_is_pending(L, icon[3]) && !jw_cover_loader_is_pending(L, icon[16]));

    /* The first pressed neighbour now draws on the frame it is selected. */
    int w = 0, h = 0;
    bool pending = true;
    assert(jw__load_system_icon_status(state, state->systems[10].name, false, &w, &h, &pending));
    assert(!pending && w == 64);
    puts("PASS list pre-warm: nearest first, one page either side, neighbours drawn without waiting");
}

static void test_grid_prewarm_guard(jw_launcher_state *state) {
    enum { COUNT = 12 };
    char icon[COUNT][PATH_MAX];
    state->system_count = COUNT;
    state->flat_count = COUNT;
    for (int i = 0; i < COUNT; i++) {
        snprintf(state->systems[i].name, sizeof(state->systems[i].name), "G%02d", i);
        state->flat_items[i] = (jw_flat_item){ JW_FLAT_SYSTEM, i };
        bundled_icon(icon[i], sizeof(icon[i]), state->systems[i].name);
        aa_png(icon[i], 96);
    }
    jw__system_icon_memo_clear(state);
    aa_settle();
    jw__drop_textures();

    /* Page 2 of 3 (tiles 4-7) on screen: the sweep queues pages 1 and 3. */
    state->grid.cols = 2; state->grid.rows = 2; state->grid.scroll_row = 2;
    jw__grid_prewarm_icons(state);
    for (int i = 0; i < 400; i++) {
        aa_frame();
        bool all = true;
        for (int k = 0; k < COUNT; k++)
            if (k < 4 || k > 7) all = all && cat_cache_get(icon[k], NULL, NULL);
        if (all) break;
        SDL_Delay(5);
    }
    for (int k = 0; k < COUNT; k++) {
        if (k >= 4 && k <= 7) assert(!cat_cache_get(icon[k], NULL, NULL)); /* drawn, not warmed */
        else assert(cat_cache_get(icon[k], NULL, NULL));
    }

    /* Same window: nothing is queued again, even with the textures gone
       behind its back (only an LRU eviction does that). */
    aa_settle();
    cat_cache_clear();
    jw__grid_prewarm_icons(state);
    for (int k = 0; k < COUNT; k++) assert(!aa_on_its_way(icon[k]));

    /* A texture-cache drop or a moved window queues it again. */
    jw__drop_textures();
    jw__grid_prewarm_icons(state);
    bool queued = false;
    for (int k = 8; k < COUNT; k++) queued = queued || aa_on_its_way(icon[k]) ||
                                         cat_cache_get(icon[k], NULL, NULL);
    for (int i = 0; i < 400 && !queued; i++) {
        aa_frame(); SDL_Delay(5);
        for (int k = 8; k < COUNT; k++) queued = queued || cat_cache_get(icon[k], NULL, NULL);
    }
    assert(queued);
    puts("PASS grid pre-warm: pages either side, skipped while the window holds, again after a drop");
}


/* The Select switcher draws through the launcher's loader and thumbnails:
   covers the launcher has thumbnailed are small files to it. Its first frame
   after a game (before input init) decodes every on-screen tile inline;
   later frames one, with the rest from the worker. */
static void test_switcher_view(jw_launcher_state *state) {
    enum { N = 6 };
    char abs[N][PATH_MAX], dir[PATH_MAX];
    snprintf(dir, sizeof(dir), "%s/switcher", g_root); aa_dirs(dir);
    for (int i = 0; i < N; i++) {
        snprintf(abs[i], sizeof(abs[i]), "%s/cover-%d.png", dir, i);
        SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, 1000, 750, 32, SDL_PIXELFORMAT_RGBA32);
        assert(s); SDL_FillRect(s, NULL, 0xff8040ff);
        assert(!IMG_SavePNG(s, abs[i])); SDL_FreeSurface(s);
    }
    /* Browse them as the cover views do: each decodes once on the worker and
       leaves its thumbnail behind. */
    int w = 0, h = 0;
    for (int i = 0; i < N; i++) {
        bool pending = false;
        SDL_Texture *t = NULL;
        for (int round = 0; round < 400 && !t; round++) {
            aa_frame();
            t = jw__load_cover(state, abs[i], &w, &h, &pending);
            if (!t) SDL_Delay(5);
        }
        assert(t && w == JW_COVER_THUMB_MAX);
    }
    aa_settle();
    jw__drop_textures();

    jw__open_switcher(NULL, state);
    assert(state->switcher_open && state->switcher.art_loader == jw__covers());
    jw_game_switcher *sw = &state->switcher;
    sw->count = N;
    for (int i = 0; i < N; i++) {
        snprintf(sw->entries[i].system, sizeof(sw->entries[i].system), "GB");
        snprintf(sw->entries[i].rom_path, sizeof(sw->entries[i].rom_path), "Roms/GB/C%d.gb", i);
        snprintf(sw->entries[i].image_path, sizeof(sw->entries[i].image_path), "%s", abs[i]);
    }

    /* The first frame: the five on-screen tiles from their thumbnails here;
       only the one past the window (entry 3, both ways round) goes to the
       worker. */
    g_defer_present = true;
    jw__art_inline_frame = true;
    aa_frame();
    jw__render_switcher(state);
    jw__art_inline_frame = false;
    for (int i = 0; i < N; i++) {
        if (i == 3) {
            assert(!cat_cache_get(abs[i], NULL, NULL) && aa_on_its_way(abs[i]));
        } else {
            assert(cat_cache_get(abs[i], &w, &h) && w == JW_COVER_THUMB_MAX && h == 288);
        }
    }
    aa_settle();

    /* Any later frame: one inline, the rest from the worker. */
    jw__drop_textures();
    aa_frame();
    jw__render_switcher(state);
    assert(sw->art_sync_decodes == JW_SWITCHER_SYNC_DECODES_PER_FRAME);
    int inline_count = 0;
    for (int i = 0; i < N; i++) {
        if (cat_cache_get(abs[i], NULL, NULL)) inline_count++;
        else assert(aa_on_its_way(abs[i]));
    }
    assert(inline_count == 1 && cat_cache_get(abs[0], NULL, NULL));
    int frames = 0, ready = 1;
    while (ready < N && frames < 400) {
        SDL_Delay(5);
        aa_frame();
        jw__render_switcher(state);
        assert(sw->art_sync_decodes <= JW_SWITCHER_SYNC_DECODES_PER_FRAME);
        frames++;
        ready = 0;
        for (int i = 0; i < N; i++) ready += cat_cache_get(abs[i], NULL, NULL) != NULL;
    }
    assert(ready == N);
    g_defer_present = false;
    state->switcher_open = false;
    jw_game_switcher_release(sw);
    printf("PASS switcher: launcher thumbnails reused, first frame whole, then 1 inline and "
           "the rest in %d frames\n", frames);
}

int main(void) {
    snprintf(g_root, sizeof(g_root), "/tmp/jw-art-async-XXXXXX"); assert(mkdtemp(g_root));
    char path[PATH_MAX], font[PATH_MAX];
    snprintf(path, sizeof(path), "%s/res/themes/Test", g_root); aa_dirs(path);
    snprintf(path, sizeof(path), "%s/res/themes/Test/stylesheet.json", g_root); aa_file(path, "{}");
    snprintf(path, sizeof(path), "%s/res/system_icons", g_root); aa_dirs(path);
    snprintf(path, sizeof(path), "%s/tiles", g_root); aa_dirs(path);
    snprintf(path, sizeof(path), "%s/res/themes", g_root); setenv("CAT_THEMES_DIR", path, 1);
    setenv("CAT_THEME_NAME", "Test", 1);
    snprintf(path, sizeof(path), "%s/state", g_root); aa_dirs(path); setenv("UMRK_INTERNAL_DATA_PATH", path, 1);
    setenv("SDL_VIDEODRIVER", "dummy", 1);
    snprintf(font, sizeof(font), "%s/fonts/Nunito/Nunito-Bold.ttf", getenv("CAT_FONTS_DIR"));
    cat_config config = {.start_hidden = true, .defer_input_init = true,
                         .disable_background = true, .font_path = font};
    assert(cat_init(&config) == CAT_OK);

    jw_launcher_state *state = calloc(1, sizeof(*state)); assert(state);
    snprintf(state->sdcard_root, sizeof(state->sdcard_root), "%s", g_root);
    snprintf(state->apps[0].pak_dir, sizeof(state->apps[0].pak_dir), "Apps/mlp1/Tool.pak");

    test_icons_off_the_render_thread(state);
    test_icon_fallbacks(state);
    test_page_sync_cap();
    test_first_frame_draws_whole(state);
    test_list_prewarm(state);
    test_grid_prewarm_guard(state);
    test_switcher_view(state);

    jw_cover_loader_shutdown(jw__covers());
    free(state);
    cat_quit();
    puts("PASS art-async-ui-test");
    return 0;
}

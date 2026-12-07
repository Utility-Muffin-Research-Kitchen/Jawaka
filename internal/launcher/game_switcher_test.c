/* Exercise the actual resident-menu footer and input paths with a dummy
   renderer; only the footer sink and daemon Continue request are intercepted. */
#define CAT_IMPLEMENTATION
#include "catastrophe.h"
#define CAT_WIDGETS_IMPLEMENTATION
#include "catastrophe_widgets.h"
#include <assert.h>
#include <pthread.h>
#include <SDL2/SDL_image.h>

static cat_footer_item test_footer[3];
static int test_footer_count;
static int test_continue_count;
static int test_continue_result;

static void test_draw_footer(cat_footer_item *items, int count) {
    assert(count <= 3);
    memcpy(test_footer, items, (size_t)count * sizeof(*items));
    test_footer_count = count;
}

#define cat_draw_footer test_draw_footer
#define jw_ipc_retroarch_action test_retroarch_action
#define main jw_menu_main
#include "cmd/jawaka-menu/main.c"
#undef main
#undef jw_ipc_retroarch_action
#undef cat_draw_footer

int test_retroarch_action(const char *socket_path, const char *action,
                          int value, char *status, int status_len) {
    (void)socket_path;
    (void)status;
    (void)status_len;
    assert(strcmp(action, "continue") == 0 && value == 0);
    test_continue_count++;
    return test_continue_result;
}


/* ── Switcher art ─────────────────────────────────────────────────────────
   The in-game menu's loader with a decode that counts what the worker
   decodes, per path, so a test can tell worker decodes from inline ones. */
static pthread_mutex_t test_decode_lock = PTHREAD_MUTEX_INITIALIZER;
static int test_decodes;
static char test_counted_path[PATH_MAX];
static int test_counted_decodes;
static void *(*test_real_decode)(const char *, const char *, int, void *);

static void *test_counting_decode(const char *path, const char *thumb, int max_dim,
                                  void *userdata) {
    pthread_mutex_lock(&test_decode_lock);
    test_decodes++;
    if (strcmp(path, test_counted_path) == 0) test_counted_decodes++;
    pthread_mutex_unlock(&test_decode_lock);
    return test_real_decode(path, thumb, max_dim, userdata);
}

static int test_decode_count(void) {
    pthread_mutex_lock(&test_decode_lock);
    int n = test_decodes;
    pthread_mutex_unlock(&test_decode_lock);
    return n;
}

static int test_counted_count(void) {
    pthread_mutex_lock(&test_decode_lock);
    int n = test_counted_decodes;
    pthread_mutex_unlock(&test_decode_lock);
    return n;
}

static void test_remove_tree(const char *path) {
    struct stat st;
    if (lstat(path, &st) != 0) return;
    if (S_ISDIR(st.st_mode)) {
        DIR *d = opendir(path);
        struct dirent *ent;
        while (d && (ent = readdir(d)) != NULL) {
            if (!strcmp(ent->d_name, ".") || !strcmp(ent->d_name, "..")) continue;
            char child[PATH_MAX];
            snprintf(child, sizeof(child), "%s/%s", path, ent->d_name);
            test_remove_tree(child);
        }
        if (d) closedir(d);
    }
    remove(path);
}

static void test_png(const char *path, int w, int h) {
    SDL_Surface *s = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_RGBA32);
    assert(s);
    SDL_FillRect(s, NULL, 0xff8040ff);
    assert(IMG_SavePNG(s, path) == 0);
    SDL_FreeSurface(s);
}

static void test_mkdirs(const char *path) {
    char copy[PATH_MAX];
    snprintf(copy, sizeof(copy), "%s", path);
    for (char *p = copy + 1; *p; p++) {
        if (*p == '/') { *p = '\0'; mkdir(copy, 0700); *p = '/'; }
    }
    mkdir(copy, 0700);
}

/* The worker is done with everything it was given (or is holding delivered
   work back for a full handback ring). */
static void test_wait_worker(jw_cover_loader *L) {
    for (int i = 0; i < 3000; i++) {
        pthread_mutex_lock(&L->lock);
        bool idle = !L->has_req && L->inflight_path[0] == '\0' &&
                    ((L->u_count == 0 && L->q_count == 0) ||
                     L->hb_count == JW_COVER_HANDBACK_MAX);
        pthread_mutex_unlock(&L->lock);
        if (idle) return;
        SDL_Delay(1);
    }
    fprintf(stderr, "worker did not settle\n");
    abort();
}

static bool test_on_its_way(jw_cover_loader *L, const char *path) {
    if (jw_cover_loader_is_pending(L, path)) return true;
    pthread_mutex_lock(&L->lock);
    bool handed = false;
    for (int i = 0; i < L->hb_count; i++)
        if (!strcmp(L->hb_path[(L->hb_head + i) % JW_COVER_HANDBACK_MAX], path)) handed = true;
    pthread_mutex_unlock(&L->lock);
    return handed;
}

static void test_render(jw_game_switcher *sw) {
    jw_game_switcher_render(sw, 0, 0, 960, 600);
}

/* Render until every entry's art is in the texture cache, checking the
   inline budget on every frame. Returns the frames it took. */
static int test_render_until_art(jw_game_switcher *sw, char (*abs)[PATH_MAX], int n) {
    for (int frame = 1; frame <= 600; frame++) {
        test_render(sw);
        assert(sw->art_sync_decodes <= JW_SWITCHER_SYNC_DECODES_PER_FRAME);
        int ready = 0;
        for (int i = 0; i < n; i++) ready += cat_cache_get(abs[i], NULL, NULL) != NULL;
        if (ready == n) return frame;
        SDL_Delay(2);
    }
    fprintf(stderr, "switcher art did not arrive\n");
    abort();
}

static void test_switcher_art(const char *root) {
    /* Count the worker's decodes on the menu's own loader. */
    jw_cover_loader_ops ops;
    jw_cover_art_ops(&ops);
    test_real_decode = ops.decode;
    ops.decode = test_counting_decode;
    jw_cover_loader_init(&g_menu_covers, &ops);
    g_menu_covers_ready = true;
    jw_cover_loader *L = jw__menu_covers();
    setenv("SDCARD_PATH", root, 1);

    enum { N = 6 };
    char db_path[PATH_MAX], dir[PATH_MAX];
    snprintf(db_path, sizeof(db_path), "%s/art.db", root);
    snprintf(dir, sizeof(dir), "%s/Images/GB", root);
    test_mkdirs(dir);
    snprintf(dir, sizeof(dir), "%s/Roms/GB", root);
    test_mkdirs(dir);
    sqlite3 *db = NULL;
    assert(jw_db_open(db_path, &db) == 0);
    assert(jw_db_apply_schema(db) == 0);
    assert(jw_db_scan_begin(db) == 0);
    char rom[N][64], image[N][64], abs[N][PATH_MAX];
    for (int i = 0; i < N; i++) {
        snprintf(rom[i], sizeof(rom[i]), "Roms/GB/G%d.gb", i);
        snprintf(image[i], sizeof(image[i]), "Images/GB/G%d.png", i);
        snprintf(abs[i], sizeof(abs[i]), "%s/%s", root, image[i]);
        char name[16];
        snprintf(name, sizeof(name), "G%d", i);
        assert(jw_db_insert_game(db, "GB", name, rom[i], image[i]) == 0);
        test_png(abs[i], 1000, 750);
    }
    jw_db_close(db);
    for (int i = 0; i < N; i++) {
        jw_game_entry game;
        assert(jw_db_get_game_by_rom_path(db_path, rom[i], &game) == 0);
        assert(jw_db_record_play_by_id(db_path, game.id, 1) == 0);
    }

    /* The launcher has been through these covers: their thumbnails are on
       disk, under the names the launcher gives them. */
    for (int i = 0; i < N; i++) {
        char thumb[PATH_MAX];
        assert(jw_cover_thumb_path(abs[i], thumb, sizeof(thumb)));
        SDL_FreeSurface(cat_decode_thumbnail_surface(abs[i], thumb, JW_COVER_THUMB_MAX));
        assert(cat_thumbnail_is_cached(abs[i], thumb));
    }

    jw_ingame_state state = { .show_hints = true, .db_path = db_path };
    jw_game_switcher sw;
    jw__ingame_switcher_prepare(db_path, &state, &sw);
    assert(sw.count == N && sw.art_loader == L);
    for (int i = 0; i < 200 && jw_game_switcher_thumbnails_pending(&sw); i++) SDL_Delay(2);
    assert(!jw_game_switcher_thumbnails_pending(&sw));

    /* The first frame: the selection decodes from its thumbnail here, at
       thumbnail size; every other tile goes to the worker, the one just off
       screen too. */
    int cursor_idx = -1;
    for (int i = 0; i < N; i++)
        if (strcmp(sw.entries[sw.cursor].rom_path, rom[i]) == 0) cursor_idx = i;
    assert(cursor_idx >= 0);
    test_render(&sw);
    assert(sw.art_sync_decodes == JW_SWITCHER_SYNC_DECODES_PER_FRAME);
    int w = 0, h = 0;
    assert(cat_cache_get(abs[cursor_idx], &w, &h) && w == JW_COVER_THUMB_MAX && h == 288);
    for (int i = 0; i < N; i++) {
        if (i == cursor_idx) continue;
        assert(!cat_cache_get(abs[i], NULL, NULL));
        assert(test_on_its_way(L, abs[i]));
    }
    int frames = test_render_until_art(&sw, abs, N);
    /* The worker decoded the other five, each once; nothing inline but the
       selection. */
    test_wait_worker(L);
    assert(test_decode_count() == N - 1);
    for (int i = 0; i < N; i++) {
        assert(cat_cache_get(abs[i], &w, &h) && w == JW_COVER_THUMB_MAX && h == 288);
    }
    printf("PASS switcher art: 1 of %d tiles decoded inline on the first frame, the rest "
           "from the worker in %d frames\n", N, frames);

    /* Hide, then reveal with the art still cached: no decode, no thread. */
    jw_game_switcher_release(&sw);
    jw__ingame_park(&state);
    assert(!L->started && L->u_count == 0 && L->q_count == 0 && L->hb_count == 0);
    jw__ingame_switcher_prepare(db_path, &state, &sw);
    test_render(&sw);
    assert(sw.art_sync_decodes == 0 && !L->started);
    for (int i = 0; i < N; i++) assert(cat_cache_get(abs[i], NULL, NULL));

    /* Hide with work queued and in flight: the worker is joined and its queue
       and handbacks dropped. The next reveal starts it again. */
    jw_game_switcher_release(&sw);
    jw__ingame_park(&state);
    cat_cache_clear();
    jw__ingame_switcher_prepare(db_path, &state, &sw);
    test_render(&sw);
    assert(L->started);
    jw_game_switcher_release(&sw);
    jw__ingame_park(&state);
    assert(!L->started && L->u_count == 0 && L->q_count == 0 && L->hb_count == 0 &&
           L->inflight_path[0] == '\0' && !L->has_done);
    cat_cache_clear();
    jw__ingame_switcher_prepare(db_path, &state, &sw);
    test_render_until_art(&sw, abs, N);
    assert(L->started);
    jw_game_switcher_release(&sw);
    jw__ingame_park(&state);
    assert(!L->started);
    puts("PASS switcher art: the menu's worker stops on hide and starts again on reveal");

    /* Art that cannot be decoded is tried once, then drawn as the
       placeholder: no retry every frame, and no frames asked for it. */
    char bad[PATH_MAX];
    snprintf(bad, sizeof(bad), "%s/Images/GB/Bad.png", root);
    FILE *f = fopen(bad, "wb");
    assert(f);
    fputs("not a PNG", f);
    fclose(f);
    snprintf(test_counted_path, sizeof(test_counted_path), "%s", bad);
    jw_game_switcher one;
    jw_game_switcher_reset(&one, true, root, NULL);
    jw_game_switcher_set_art_loader(&one, L);
    one.count = 1;
    snprintf(one.entries[0].system, sizeof(one.entries[0].system), "GB");
    snprintf(one.entries[0].rom_path, sizeof(one.entries[0].rom_path), "Roms/GB/Bad.gb");
    snprintf(one.entries[0].image_path, sizeof(one.entries[0].image_path), "Images/GB/Bad.png");
    test_render(&one);
    test_wait_worker(L);
    for (int i = 0; i < 60; i++) {
        test_render(&one);
        assert(one.art_sync_decodes == 0);
        assert(!cat_cache_get(bad, NULL, NULL));
        SDL_Delay(2);
    }
    assert(test_counted_count() == 1);
    assert(jw_cover_loader_is_failed(L, bad));
    assert(!jw_cover_loader_is_pending(L, bad) && !jw_cover_loader_delivering(L));
    /* It stays failed across a hide and reveal. */
    jw__ingame_park(&state);
    test_render(&one);
    assert(test_counted_count() == 1 && !L->started);
    puts("PASS switcher art: undecodable art is decoded once, not every frame");

    /* Save-state thumbnails are found off the render thread and replace the
       cover. */
    snprintf(dir, sizeof(dir), "%s/States/Gambatte", root);
    test_mkdirs(dir);
    char state_png[PATH_MAX];
    snprintf(state_png, sizeof(state_png), "%s/G2.state.auto.png", dir);
    test_png(state_png, 320, 240);
    cat_cache_clear();
    jw__ingame_switcher_prepare(db_path, &state, &sw);
    for (int i = 0; i < 500 && jw_game_switcher_thumbnails_pending(&sw); i++) SDL_Delay(2);
    assert(!jw_game_switcher_thumbnails_pending(&sw) && !sw.thumb_job);
    int g2 = -1;
    for (int i = 0; i < sw.count; i++)
        if (strcmp(sw.entries[i].rom_path, rom[2]) == 0) g2 = i;
    assert(g2 >= 0 && strcmp(sw.entries[g2].image_path, state_png) == 0);
    char wanted[N][PATH_MAX];
    for (int i = 0; i < N; i++)
        snprintf(wanted[i], sizeof(wanted[i]), "%s", i == 2 ? state_png : abs[i]);
    test_render_until_art(&sw, wanted, N);
    assert(cat_cache_get(state_png, &w, &h) && w == 320 && h == 240);
    jw_game_switcher_release(&sw);

    /* A lookup dropped before it lands frees itself. */
    jw__ingame_switcher_prepare(db_path, &state, &sw);
    jw_game_switcher_release(&sw);
    assert(!sw.thumb_job);
    jw__ingame_park(&state);
    puts("PASS switcher art: save-state thumbnails found in the background");
}

int main(void) {
    char root[] = "/tmp/jw-game-switcher-XXXXXX";
    assert(mkdtemp(root));
    char db_path[PATH_MAX], absolute_rom[PATH_MAX];
    snprintf(db_path, sizeof(db_path), "%s/library.db", root);
    snprintf(absolute_rom, sizeof(absolute_rom), "%s/Roms/GB/First.gb", root);
    sqlite3 *db = NULL;
    assert(jw_db_open(db_path, &db) == 0);
    assert(jw_db_apply_schema(db) == 0);
    assert(jw_db_scan_begin(db) == 0);
    assert(jw_db_insert_game(db, "GB", "First", "Roms/GB/First.gb", NULL) == 0);
    assert(jw_db_insert_game_stable(db, "GB", "Second", "secondary", "GB/Second.gb",
                                  "/secondary/Roms/GB/Second.gb", "", "", "") == 0);
    jw_db_close(db);

    jw_game_entry first, second;
    assert(jw_db_get_game_by_rom_path(db_path, "Roms/GB/First.gb", &first) == 0);
    assert(jw_db_get_game_by_rom_path(db_path, "/secondary/Roms/GB/Second.gb", &second) == 0);
    jw_game_switcher sw;
    jw_game_switcher_reset(&sw, true, root, NULL);
    assert(jw_game_switcher_load(&sw, db_path) == 0);
    assert(sw.count == 0);
    jw_game_switcher_set_current(&sw, db_path, "GB", absolute_rom, "First", NULL);
    assert(sw.count == 1 && sw.current_index == 0 && sw.entries[0].id == -1);

    assert(jw_db_set_game_hidden(db_path, first.id, 1) == 0);
    assert(jw_game_switcher_load(&sw, db_path) == 0);
    jw_game_switcher_set_current(&sw, db_path, "GB", absolute_rom, "First", NULL);
    assert(jw_game_switcher_is_empty(&sw) && sw.current_index == -1);
    assert(jw_db_set_game_hidden(db_path, second.id, 1) == 0);
    jw_game_switcher_set_current(&sw, db_path, "GB", second.rom_path, "Second", NULL);
    assert(jw_game_switcher_is_empty(&sw));

    /* Files may disappear and be pruned while the process remains running. */
    assert(jw_db_open(db_path, &db) == 0);
    assert(sqlite3_exec(db, "DELETE FROM games WHERE source_id='secondary';",
                        NULL, NULL, NULL) == SQLITE_OK);
    jw_db_close(db);
    jw_game_switcher_set_current(&sw, db_path, "GB", second.rom_path, "Second", NULL);
    assert(jw_game_switcher_is_empty(&sw));
    jw_game_switcher_set_current(&sw, db_path, "GB", "Roms/GB/Unknown.gb", "Unknown", NULL);
    assert(jw_game_switcher_is_empty(&sw));
    jw_game_switcher_set_current(&sw, root, "GB", absolute_rom, "First", NULL);
    assert(jw_game_switcher_is_empty(&sw)); /* Database lookup failed. */

    /* An empty carousel still renders and accepts its independent Resume. */
    setenv("UMRK_INTERNAL_DATA_PATH", root, 1);
    setenv("SDL_VIDEODRIVER", "dummy", 1);
    setenv("CAT_THEMES_DIR", "res/themes", 1);
    setenv("CAT_THEME_NAME", "Jawaka-Tabs", 1);
    char font[PATH_MAX];
    snprintf(font, sizeof(font), "%s/fonts/Nunito/Nunito-Bold.ttf", getenv("CAT_FONTS_DIR"));
    cat_config config = { .start_hidden = true, .defer_input_init = true,
                         .disable_background = true, .font_path = font };
    assert(cat_init(&config) == CAT_OK);
    jw_ingame_state state = { .show_hints = true, .db_path = db_path };
    state.session.active = true;
    snprintf(state.session.rom_path, sizeof(state.session.rom_path), "%s", "Roms/GB/Unknown.gb");
    /* Without a requested frame, an idle cat_present() sleeps to the next minute. */
    cat_request_frame();
    jw__render_ingame_switcher(&state, &sw);
    assert(test_footer_count == 1 && test_footer[0].button == CAT_BTN_B);
    assert(strcmp(test_footer[0].label, "Resume") == 0);
    bool running = true;
    jw__handle_ingame_switcher_input(NULL, db_path, &state, &sw, CAT_BTN_A, &running);
    assert(running && test_continue_count == 0);
    jw__handle_ingame_switcher_input(NULL, db_path, &state, &sw, CAT_BTN_B, &running);
    assert(!running && test_continue_count == 1);
    running = true;
    test_continue_result = -1;
    jw__handle_ingame_switcher_input(NULL, db_path, &state, &sw, CAT_BTN_B, &running);
    assert(running && test_continue_count == 2);
    test_switcher_art(root);
    cat_quit();

    /* Reload sees a direct Unhide without a scanner/generation update. */
    assert(jw_db_set_game_hidden(db_path, first.id, 0) == 0);
    assert(jw_db_record_play_by_id(db_path, first.id, 1) == 0);
    assert(jw_game_switcher_load(&sw, db_path) == 0 && sw.count == 1);
    jw_game_switcher_set_current(&sw, db_path, "GB", first.rom_path, "First", NULL);
    assert(sw.count == 1 && sw.current_index == 0 && sw.entries[0].id == first.id);
    assert(jw_db_set_game_hidden(db_path, first.id, 1) == 0);
    assert(jw_game_switcher_load(&sw, db_path) == 0 && sw.count == 0);
    jw_game_switcher_set_current(&sw, db_path, "GB", absolute_rom, "First", NULL);
    assert(jw_game_switcher_is_empty(&sw));

    test_remove_tree(root);
    puts("game-switcher-test: hidden current games, reload, empty Resume hint/input, tile art passed");
    return 0;
}

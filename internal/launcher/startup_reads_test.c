/* The launcher's first library and settings load, split around cat_init() in
   main(): the reads run first, alongside SDL's joystick init on
   cat_prepare_input()'s helper, and the rest after. Checks that the first half
   neither needs nor starts SDL or Catastrophe, and that the split ends in the
   state the launcher reached when it loaded everything after cat_init(). */
#define main jw_launcher_main
#include "cmd/jawaka-launcher/main.c"
#undef main
#include <assert.h>

static void make_library(const char *db_path) {
    sqlite3 *db = NULL;
    assert(jw_db_open(db_path, &db) == 0);
    assert(jw_db_apply_schema(db) == 0);
    assert(jw_db_scan_begin(db) == 0);
    assert(jw_db_insert_game_stable(db, "SFC", "Alpha", "primary", "SFC/Alpha.zip",
                                    "Roms/SFC/Alpha.zip", "", "", "") == 0);
    assert(jw_db_insert_game_stable(db, "SFC", "Zelda", "primary", "SFC/Zelda.zip",
                                    "Roms/SFC/Zelda.zip", "", "", "") == 0);
    assert(jw_db_insert_game_stable(db, "FC", "Mario", "primary", "FC/Mario.zip",
                                    "Roms/FC/Mario.zip", "", "", "") == 0);
    jw_db_close(db);

    jw_game_entry zelda;
    assert(jw_db_get_game_by_rom_path(db_path, "Roms/SFC/Zelda.zip", &zelda) == 0);
    assert(jw_db_set_favorite(db_path, "game", zelda.id, 1) == 0);
    assert(jw_db_set_setting(db_path, "font_size_index", "2") == 0);
    assert(jw_db_set_setting(db_path, "show_hints", "0") == 0);
    assert(jw_db_set_setting(db_path, "accent_color", "#FF0000") == 0);
}

static jw_launcher_state *new_state(const char *root, const char *db_path) {
    jw_launcher_state *s = calloc(1, sizeof(*s));
    assert(s);
    s->library_generation = -1;
    s->storage_generation_seen = -1;
    jw__load_visible_tabs(s, db_path);
    s->current_tab = JW_TAB_GAMES;
    snprintf(s->sdcard_root, sizeof(s->sdcard_root), "%s", root);
    snprintf(s->db_path, sizeof(s->db_path), "%s", db_path);
    return s;
}

/* cat_init() and the theme, as main() does them. */
static void start_catastrophe(void) {
    char font[PATH_MAX];
    snprintf(font, sizeof(font), "%s/fonts/Nunito/Nunito-Bold.ttf", getenv("CAT_FONTS_DIR"));
    cat_config config = { .start_hidden = true, .defer_input_init = true,
                          .disable_background = true, .font_path = font };
    assert(cat_init(&config) == CAT_OK);
    cat_stylesheet ss;
    assert(cat_stylesheet_load_theme(&ss, "Jawaka-Tabs") == CAT_OK);
    cat_stylesheet_apply(&ss);
}

int main(void) {
    char root[] = "/tmp/jw-startup-reads-XXXXXX";
    assert(mkdtemp(root));
    setenv("SDCARD_PATH", root, 1);
    setenv("UMRK_INTERNAL_DATA_PATH", root, 1);
    setenv("SDL_VIDEODRIVER", "dummy", 1);
    setenv("CAT_THEMES_DIR", "res/themes", 1);
    char db_path[PATH_MAX];
    snprintf(db_path, sizeof(db_path), "%s/library.db", root);
    make_library(db_path);

    /* The first half, before cat_init(): SDL stays down and Catastrophe has
       no renderer, so nothing here can have raced the helper. */
    jw_launcher_state *split = new_state(root, db_path);
    jw_library_preload pre;
    jw__library_preload("", db_path, split, &pre);
    jw_settings_ui_init_read(&split->settings, db_path, "Jawaka-Tabs", "");
    assert(SDL_WasInit(SDL_INIT_EVERYTHING) == 0);
    assert(cat_get_renderer() == NULL);
    assert(pre.read_ok && pre.read.result == 0 && !pre.have_status);
    assert(split->system_count == 2 && split->favorites_count == 1);
    assert(split->settings.font_size_index == 2 && !split->settings.show_hints);

    start_catastrophe();
    assert(jw__library_preload_finish(db_path, split, &pre) == 0);
    jw_settings_ui_init_finish(&split->settings);
    cat_theme split_theme = *cat_get_theme();
    cat_stylesheet split_style = *cat_get_stylesheet();
    cat_draw_color red = cat_hex_to_color("#FF0000");
    assert(memcmp(&split_theme.accent, &red, sizeof(red)) == 0);
    cat_quit();

    /* The old order in a fresh Catastrophe: everything after cat_init(). */
    start_catastrophe();
    jw_launcher_state *whole = new_state(root, db_path);
    assert(jw__reload_library_from_db(db_path, whole) == 0);
    jw__format_library_counts(whole->status, sizeof(whole->status),
                              whole->summary.game_count, whole->system_count,
                              whole->summary.app_count);
    jw_settings_ui_init(&whole->settings, db_path, "Jawaka-Tabs", "");

    assert(memcmp(&split->summary, &whole->summary, sizeof(whole->summary)) == 0);
    assert(split->system_count == whole->system_count);
    assert(memcmp(split->systems, whole->systems,
                  sizeof(whole->systems[0]) * (size_t)whole->system_count) == 0);
    assert(split->app_count == whole->app_count);
    assert(split->recents_count == whole->recents_count);
    assert(split->favorites_count == whole->favorites_count);
    assert(memcmp(split->favorites, whole->favorites,
                  sizeof(whole->favorites[0]) * (size_t)whole->favorites_count) == 0);
    assert(split->flat_count == whole->flat_count);
    /* anim_start_ms is the jump's clock time; the rest must agree. */
    assert(split->list.cursor == whole->list.cursor);
    assert(split->list.scroll_offset == whole->list.scroll_offset);
    assert(split->list.visible_rows == whole->list.visible_rows);
    assert(split->list.anim_active == whole->list.anim_active);
    assert(split->scan_ready == whole->scan_ready);
    assert(split->library_generation == whole->library_generation);
    assert(strcmp(split->status, whole->status) == 0);
    assert(split->art_catalog_adopted && whole->art_catalog_adopted);
    assert(split->art_catalog_present == whole->art_catalog_present);
    assert(strcmp(split->art_catalog_identity, whole->art_catalog_identity) == 0);
    assert(memcmp(&split->settings, &whole->settings, sizeof(whole->settings)) == 0);
    cat_theme whole_theme = *cat_get_theme();
    assert(memcmp(&split_theme, &whole_theme, sizeof(whole_theme)) == 0);
    assert(split_style.launcher.layout == cat_get_stylesheet()->launcher.layout);
    cat_quit();

    /* A library that can't be read fails the same way, after cat_init(). */
    char missing[PATH_MAX];
    snprintf(missing, sizeof(missing), "%s/missing/library.db", root);
    jw_launcher_state *broken = new_state(root, missing);
    jw__library_preload("", missing, broken, &pre);
    assert(!pre.read_ok);
    start_catastrophe();
    assert(jw__library_preload_finish(missing, broken, &pre) != 0);
    assert(strcmp(broken->status, "library cache unavailable") == 0);
    assert(!broken->scan_ready);
    cat_quit();

    jw_ra_catalog_free(split->system_catalog);
    jw_ra_catalog_free(whole->system_catalog);
    free(split);
    free(whole);
    free(broken);
    char cmd[PATH_MAX + 16];
    snprintf(cmd, sizeof(cmd), "rm -rf %s", root);
    assert(system(cmd) == 0);
    puts("startup reads: the reads before cat_init touch no SDL and end in the same state");
    return 0;
}

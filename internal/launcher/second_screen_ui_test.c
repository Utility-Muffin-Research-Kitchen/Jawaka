/* What the launcher says the second screen shows, and what a tap there does:
   the launcher's own handlers and renderers, with a disposable library, SDL's
   dummy driver, and stand-ins for what only a board has. The sending thread,
   the thread that reads ahead and the touchscreen have tests of their own. */
#define jw_ipc_second_screen_tap test_second_screen_tap
/* settings.h has more in it on a board, and the settings this links with are
   the host's: so it comes before the launcher is told it is on one. */
#define CAT_IMPLEMENTATION
#define CAT_WIDGETS_IMPLEMENTATION
#include "catastrophe.h"
#include "catastrophe_widgets.h"
#include "internal/settings/settings.h"
#define JW_LEAF_DEVICE 1
#define main jw_launcher_main
#include "cmd/jawaka-launcher/main.c"
#undef main
#include <assert.h>

/* ── The stand-ins ── */

static jw_second_scene told;   /* the scene offered last */
static int told_count;

void jw_second_publisher_start(const char *socket_path) { (void)socket_path; }
bool jw_second_publisher_active(void) { return true; }
void jw_second_publisher_offer(const jw_second_scene *scene) { told = *scene; told_count++; }
void jw_second_publisher_stop(void) {}

bool jw_second_detail_start(const char *db_path) { (void)db_path; return true; }
void jw_second_detail_want(const jw_second_detail_key *keys, int count, int generation) {
    (void)keys; (void)count; (void)generation;
}
bool jw_second_detail_get(const jw_second_detail_key *key, jw_second_detail *out) {
    (void)key; (void)out;
    return false;
}
bool jw_second_detail_pending(const jw_second_detail_key *key) { (void)key; return false; }
void jw_second_detail_stop(void) {}

static bool finger_tapped;     /* on the art, once */

int jw_xylem_touch_watch_fd(const jw_xylem_touch_watch *watch) { (void)watch; return -1; }
bool jw_xylem_touch_watch_tick(jw_xylem_touch_watch *watch, uint64_t now_ms) {
    (void)watch; (void)now_ms;
    return finger_tapped;
}
bool jw_xylem_touch_watch_began(jw_xylem_touch_watch *watch) { (void)watch; return finger_tapped; }
bool jw_xylem_touch_watch_take_tap(jw_xylem_touch_watch *watch, int *x, int *y) {
    (void)watch;
    bool tapped = finger_tapped;
    finger_tapped = false;
    if (x) *x = 100;
    if (y) *y = 500;
    return tapped;
}
bool jw_xylem_touch_watch_take_swipe(jw_xylem_touch_watch *watch, int *right, int *down) {
    (void)watch; (void)right; (void)down;
    return false;
}

/* The panel is lit. */
int test_second_screen_tap(const char *socket_path, bool *out_lit) {
    (void)socket_path;
    *out_lit = true;
    return 0;
}

/* ── Checks: all of them run, so one run names every fault ── */

static int failures;

static void expect(bool ok, const char *what) {
    if (ok) return;
    fprintf(stderr, "FAIL %s\n", what);
    failures++;
}

static void expect_str(const char *got, const char *want, const char *what) {
    if (strcmp(got, want) == 0) return;
    fprintf(stderr, "FAIL %s: \"%s\", expected \"%s\"\n", what, got, want);
    failures++;
}

/* "B Back, A Select": the hints of the scene offered last. */
static const char *told_hints(void) {
    static char text[512];
    text[0] = '\0';
    for (int i = 0; i < told.hint_count; i++) {
        size_t n = strlen(text);
        snprintf(text + n, sizeof(text) - n, "%s%s %s", i ? ", " : "",
                 told.hints[i].button, told.hints[i].label);
    }
    return text;
}

/* One pass of the main loop's second half. The frame isn't presented, since
   an idle cat_present sleeps, so what jw__present does for the second screen
   is done here. */
static void frame(jw_launcher_state *state) {
    memset(&told, 0, sizeof(told));
    g_defer_present = true;
    jw__second_screen_update(state);
    jw__render_launcher(state);
    g_defer_present = false;
    jw__second_status_offer();
}

static void press(jw_launcher_state *state, cat_button button) {
    bool running = true;
    jw__handle_input("", state->db_path, state, button, &running);
}

/* A tap on the second screen's art, on what it has shown for long enough. */
static void tap(jw_launcher_state *state) {
    bool running = true;
    frame(state);
    SDL_Delay(JW_SECOND_TAP_STOOD_MS + 20);
    finger_tapped = true;
    jw__second_touch_input("", state->db_path, state, &running);
}

static void expect_scene(const char *title, const char *action, const char *what) {
    expect(told.view == JW_SECOND_VIEW_GAME, what);
    expect_str(told.title, title, what);
    expect_str(told.action, action, what);
}

static void set_layout(jw_launcher_state *state, cat_launcher_layout layout) {
    cat_stylesheet *style = (cat_stylesheet *)cat_get_stylesheet();
    style->launcher.layout = layout;
    jw__rebuild_for_layout(state);
}

/* ── The tests ── */

/* Recents, Favorites, Games and Apps, in both layouts that have them. */
static void test_channels(jw_launcher_state *state) {
    static const struct { cat_launcher_layout layout; const char *name; } kLayouts[] = {
        { CAT_LAUNCHER_TABBED, "Tabs" }, { CAT_LAUNCHER_COVERFLOW, "Cover Flow" },
    };
    for (int i = 0; i < 2; i++) {
        char what[64];
        set_layout(state, kLayouts[i].layout);

        state->current_tab = JW_TAB_RECENTS;
        cat_list_state_jump(&state->list, 1, state->recents_count);
        frame(state);
        snprintf(what, sizeof(what), "%s, Recents", kLayouts[i].name);
        expect_scene("Beta", "Tap to play", what);

        state->current_tab = JW_TAB_FAVORITES;
        cat_list_state_jump(&state->list, 0, state->favorites_count);
        frame(state);
        snprintf(what, sizeof(what), "%s, Favorites", kLayouts[i].name);
        expect_scene("Gamma", "Tap to play", what);

        state->current_tab = JW_TAB_APPS;
        cat_list_state_jump(&state->list, 0, state->app_count);
        frame(state);
        snprintf(what, sizeof(what), "%s, Apps", kLayouts[i].name);
        expect_scene("Some App", "Tap to open", what);

        state->current_tab = JW_TAB_GAMES;
        cat_list_state_jump(&state->list, 1, state->system_count);
        frame(state);
        snprintf(what, sizeof(what), "%s, Games", kLayouts[i].name);
        expect_scene(state->systems[1].display_name, "Tap to open", what);

        /* A tab with nothing in it: the status. */
        int recents = state->recents_count;
        state->recents_count = 0;
        state->current_tab = JW_TAB_RECENTS;
        cat_list_state_jump(&state->list, 0, 0);
        frame(state);
        snprintf(what, sizeof(what), "%s, no Recents", kLayouts[i].name);
        expect(told.view == JW_SECOND_VIEW_STATUS, what);
        state->recents_count = recents;
    }
}

static void test_game_count(jw_launcher_state *state) {
    set_layout(state, CAT_LAUNCHER_TABBED);
    state->current_tab = JW_TAB_GAMES;
    for (int i = 0; i < state->system_count; i++) {
        bool one = state->systems[i].game_count == 1;
        cat_list_state_jump(&state->list, i, state->system_count);
        frame(state);
        expect_str(told.lines[0], one ? "1 game" : "3 games", "a console's number of games");
    }
}

/* Picking games for 5-Game Mode: A puts the game in the set. */
static void test_pick(jw_launcher_state *state) {
    static const cat_launcher_layout kLayouts[] = {
        CAT_LAUNCHER_TABBED, CAT_LAUNCHER_COVERFLOW, CAT_LAUNCHER_GRID,
    };
    for (int i = 0; i < 3; i++) {
        set_layout(state, kLayouts[i]);
        jw__focus_setup_begin(state);
        assert(state->focus_pick_active && state->focus_setup_count == 0);
        frame(state);
        expect_scene(state->systems[0].display_name, "Tap to open", "5-Game Mode, a console");
        tap(state);
        expect(state->games_open, "5-Game Mode: a tap on a console opens it");
        if (!state->games_open) press(state, CAT_BTN_A);

        frame(state);
        expect_str(told.action, "Tap to select", "5-Game Mode, a game");
        int id = jw__browse_selected_game(state)->id;
        tap(state);
        expect(state->focus_setup_count == 1 && state->focus_setup_ids[0] == id,
               "5-Game Mode: a tap on a game selects it");
        jw__pick_cancel(state);

        /* And the same game outside of it. */
        assert(jw__open_system_games(state->db_path, state->systems[0].name, state) == 0);
        frame(state);
        expect_str(told.action, "Tap to play", "a game after 5-Game Mode");
        jw__close_game_browser(state);
    }
}

/* Cover Flow's search: A is the keyboard's while that has the focus. */
static void test_coverflow_search(jw_launcher_state *state) {
    set_layout(state, CAT_LAUNCHER_COVERFLOW);
    jw__cf_open_search(state, state->db_path);
    s_cf_kb_row = 2;   /* 'a' */
    s_cf_kb_col = 0;
    press(state, CAT_BTN_A);
    expect_str(state->search_query, "a", "Cover Flow search: A types");
    assert(state->search_count > 0);

    frame(state);
    expect(told.view == JW_SECOND_VIEW_GAME && told.title[0],
           "Cover Flow search, keyboard: the result is shown");
    expect_str(told.action, "", "Cover Flow search, keyboard: no tap offered");
    tap(state);
    expect_str(state->search_query, "a", "Cover Flow search, keyboard: a tap types nothing");

    s_cf_focus_results = true;
    frame(state);
    expect_str(told.action, "Tap to play", "Cover Flow search, results");
    SDL_Delay(JW_SECOND_TAP_STOOD_MS + 20);
    finger_tapped = true;
    expect(jw__second_tap_on_art("", state), "Cover Flow search, results: a tap is taken");
    press(state, CAT_BTN_X);
    assert(!state->search_open);

    /* The list of results in the other layouts has no keyboard: A plays. */
    set_layout(state, CAT_LAUNCHER_TABBED);
    s_cf_focus_results = false;
    assert(jw__perform_search(state->db_path, state, "a") == 0);
    state->search_open = true;
    frame(state);
    expect_str(told.action, "Tap to play", "search in Tabs");
    state->search_open = false;
}

/* The hosted pages have a loop of their own, which ends with B. */
static void *press_b_soon(void *unused) {
    (void)unused;
    SDL_Delay(300);
    SDL_Event key;
    memset(&key, 0, sizeof(key));
    key.type = SDL_KEYDOWN;
    key.key.state = SDL_PRESSED;
    key.key.keysym.sym = SDLK_b;
    SDL_PushEvent(&key);
    key.type = SDL_KEYUP;
    key.key.state = SDL_RELEASED;
    SDL_PushEvent(&key);
    return NULL;
}

static void test_hosted_pages(jw_launcher_state *state) {
    static const struct { jw_settings_screen screen; const char *hints; const char *name; } kPages[] = {
        { JW_SETTINGS_ABOUT,    "B Back",                       "Info, Device" },
        { JW_SETTINGS_LIBRARY,  "B Back",                       "Info, Library" },
        { JW_SETTINGS_PLAYTIME, "B Back",                       "Info, Playtime" },
        { JW_SETTINGS_UPDATE,   "X Releases, B Back, A Select", "System Update" },
    };
    set_layout(state, CAT_LAUNCHER_TABBED);
    jw__open_menu(state);
    jw__switch_system_tab(state, +1);
    for (int i = 0; i < 4; i++) {
        frame(state);
        expect(told.view == JW_SECOND_VIEW_STATUS, "the menu: the status");
        char menu_hints[512];
        snprintf(menu_hints, sizeof(menu_hints), "%s", told_hints());
        expect(menu_hints[0] != '\0', "the menu: its hints");

        pthread_t thread;
        assert(pthread_create(&thread, NULL, press_b_soon, NULL) == 0);
        jw__menu_host_setting("", state->db_path, state, kPages[i].screen);
        pthread_join(thread, NULL);
        expect(told.view == JW_SECOND_VIEW_STATUS, kPages[i].name);
        expect_str(told_hints(), kPages[i].hints, kPages[i].name);

        assert(state->menu_open);
        frame(state);
        expect_str(told_hints(), menu_hints, "the menu, back from a page");
    }

    /* With Button Hints off neither screen has any. */
    state->settings.show_hints = false;
    pthread_t thread;
    assert(pthread_create(&thread, NULL, press_b_soon, NULL) == 0);
    jw__menu_host_setting("", state->db_path, state, JW_SETTINGS_ABOUT);
    pthread_join(thread, NULL);
    expect_str(told_hints(), "", "Button Hints off, Info");
    state->settings.show_hints = true;
    press(state, CAT_BTN_MENU);
    assert(!state->menu_open);
}

/* The page of apps of the layouts without tabs. */
static void test_no_apps(jw_launcher_state *state) {
    int apps = state->app_count;
    state->app_count = 0;
    set_layout(state, CAT_LAUNCHER_VERTICAL);
    jw__open_apps(state);
    frame(state);
    expect(told.view == JW_SECOND_VIEW_STATUS, "no apps: the status");
    expect_str(told_hints(), "X Search, B Back, A Launch", "no apps: the hints");
    state->apps_open = false;
    state->app_count = apps;
}

static void add_game(sqlite3 *db, const char *system, const char *name) {
    char relpath[256], rom_path[300];
    snprintf(relpath, sizeof(relpath), "%s/%s.zip", system, name);
    snprintf(rom_path, sizeof(rom_path), "Roms/%s", relpath);
    assert(jw_db_insert_game_stable(db, system, name, "primary", relpath, rom_path,
                                    "", "", "") == 0);
}

static jw_game_entry game_at(const jw_launcher_state *state, const char *rom_path) {
    jw_game_entry game;
    assert(jw_db_get_game_by_rom_path(state->db_path, rom_path, &game) == 0);
    return game;
}

int main(void) {
    alarm(120);   /* a hosted page that never ends */
    char root[] = "/tmp/jw-second-screen-ui-XXXXXX";
    assert(mkdtemp(root));
    setenv("SDCARD_PATH", root, 1);
    setenv("UMRK_INTERNAL_DATA_PATH", root, 1);
    setenv("SDL_VIDEODRIVER", "dummy", 1);
    setenv("CAT_THEMES_DIR", "res/themes", 1);
    setenv("CAT_THEME_NAME", "Jawaka-Tabs", 1);
    char font[PATH_MAX];
    snprintf(font, sizeof(font), "%s/fonts/Nunito/Nunito-Bold.ttf", getenv("CAT_FONTS_DIR"));
    cat_config config = { .start_hidden = true, .defer_input_init = true,
                         .disable_background = true, .font_path = font };
    assert(cat_init(&config) == CAT_OK);

    jw_launcher_state *state = calloc(1, sizeof(*state));
    assert(state);
    snprintf(state->db_path, sizeof(state->db_path), "%s/library.db", root);
    snprintf(state->sdcard_root, sizeof(state->sdcard_root), "%s", root);
    state->visible_tab_count = JW_TAB_COUNT;
    for (int i = 0; i < JW_TAB_COUNT; ++i) state->visible_tabs[i] = (jw_tab)i;
    state->haptics_muted = true;
    state->scan_ready = true;
    cat_list_state_init(&state->list, 7);

    sqlite3 *db = NULL;
    assert(jw_db_open(state->db_path, &db) == 0);
    assert(jw_db_apply_schema(db) == 0);
    assert(jw_db_scan_begin(db) == 0);
    add_game(db, "GBA", "Alpha");
    add_game(db, "SFC", "Beta");
    add_game(db, "SFC", "Delta");
    add_game(db, "SFC", "Gamma");
    assert(jw_db_insert_app(db, "Apps/shared/Some App.pak", "Some App", "", "shared", "1.0",
                            "", "") == 0);
    jw_db_close(db);

    jw_settings_ui_init(&state->settings, state->db_path, "Jawaka-Tabs", "");
    state->settings.show_hints = true;
    assert(jw__reload_library_from_db(state->db_path, state) == 0);
    assert(state->system_count == 2 && state->app_count == 1);
    state->recents[0] = game_at(state, "Roms/GBA/Alpha.zip");
    state->recents[1] = game_at(state, "Roms/SFC/Beta.zip");
    state->recents_count = 2;
    state->favorites[0] = game_at(state, "Roms/SFC/Gamma.zip");
    state->favorites_count = 1;

    test_channels(state);
    test_game_count(state);
    test_pick(state);
    test_coverflow_search(state);
    test_hosted_pages(state);
    test_no_apps(state);

    jw_settings_ui_close(&state->settings);
    free(state);
    cat_quit();
    if (failures) {
        fprintf(stderr, "second_screen_ui_test: %d failed\n", failures);
        return 1;
    }
    printf("second_screen_ui_test: ok\n");
    return 0;
}

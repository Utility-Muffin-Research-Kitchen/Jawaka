/* A second screen's scene (scene.h): what goes to JSON and comes back, what a
   reader makes of JSON it didn't write, and which scenes draw alike. No
   display, no Linux headers: any host. */
#include "internal/second_screen/scene.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void set(char *out, size_t size, const char *text) {
    snprintf(out, size, "%s", text);
}

static jw_second_scene game_scene(void) {
    jw_second_scene scene;
    jw_second_scene_init(&scene);
    scene.view = JW_SECOND_VIEW_GAME;
    scene.colors = (jw_second_colors){ 0x101216u, 0xFFFFFFu, 0x9AA0A6u, 0x4CAF50u };
    set(scene.art, sizeof(scene.art), "/mnt/sdcard/Images/NDS/Mario Kart DS.png");
    set(scene.title, sizeof(scene.title), "Mario Kart DS");
    set(scene.lines[0], sizeof(scene.lines[0]), "Nintendo DS");
    set(scene.lines[1], sizeof(scene.lines[1]), "Last played yesterday");
    set(scene.lines[2], sizeof(scene.lines[2]), "Played 4 h 12 min");
    scene.line_count = 3;
    return scene;
}

static jw_second_scene status_scene(void) {
    jw_second_scene scene;
    jw_second_scene_init(&scene);
    scene.view = JW_SECOND_VIEW_STATUS;
    scene.colors = (jw_second_colors){ 0xF4F1EAu, 0x1B1B1Bu, 0x6B6B6Bu, 0xD9480Fu };
    scene.clock = 12;
    scene.items[0] = (jw_second_item){ JW_SECOND_ICON_BATTERY, 82, "82%" };
    scene.items[1] = (jw_second_item){ JW_SECOND_ICON_WIFI, 66, "Home" };
    scene.items[2] = (jw_second_item){ JW_SECOND_ICON_BLUETOOTH, -1, "Off" };
    scene.item_count = 3;
    scene.hints[0] = (jw_second_hint){ "A", "Open" };
    scene.hints[1] = (jw_second_hint){ "B", "Back" };
    scene.hint_count = 2;
    return scene;
}

/* Through text, as it travels. */
static jw_second_scene round_trip(const jw_second_scene *in) {
    cJSON *json = jw_second_scene_to_json(in);
    assert(json);
    char *text = cJSON_PrintUnformatted(json);
    assert(text);
    cJSON_Delete(json);
    cJSON *parsed = cJSON_Parse(text);
    assert(parsed);
    cJSON_free(text);
    jw_second_scene out;
    assert(jw_second_scene_from_json(parsed, &out));
    cJSON_Delete(parsed);
    return out;
}

static jw_second_scene parse(const char *text, bool expect) {
    cJSON *json = cJSON_Parse(text);
    jw_second_scene out;
    memset(&out, 0xA5, sizeof(out));
    assert(jw_second_scene_from_json(json, &out) == expect);
    cJSON_Delete(json);
    return out;
}

static void check_names(void) {
    assert(strcmp(jw_second_view_name(JW_SECOND_VIEW_DARK), "dark") == 0);
    assert(strcmp(jw_second_view_name(JW_SECOND_VIEW_GAME), "game") == 0);
    assert(strcmp(jw_second_view_name(JW_SECOND_VIEW_STATUS), "status") == 0);
    assert(strcmp(jw_second_view_name((jw_second_view)99), "dark") == 0);
    assert(strcmp(jw_second_icon_name(JW_SECOND_ICON_CHARGING), "charging") == 0);
    assert(strcmp(jw_second_icon_name(JW_SECOND_ICON_BRIGHTNESS), "brightness") == 0);
    assert(strcmp(jw_second_icon_name((jw_second_icon)-1), "none") == 0);
}

static void check_round_trip(void) {
    jw_second_scene dark;
    jw_second_scene_init(&dark);
    assert(dark.view == JW_SECOND_VIEW_DARK);
    assert(dark.colors.background == 0x000000u && dark.colors.text == 0xFFFFFFu);
    jw_second_scene back = round_trip(&dark);
    assert(back.view == JW_SECOND_VIEW_DARK && jw_second_scene_equal(&dark, &back));

    jw_second_scene game = game_scene();
    back = round_trip(&game);
    assert(jw_second_scene_equal(&game, &back));
    assert(back.colors.accent == 0x4CAF50u && back.line_count == 3);
    assert(strcmp(back.art, game.art) == 0 && strcmp(back.lines[2], "Played 4 h 12 min") == 0);
    /* Nothing of the other view travels with it. */
    assert(back.clock == 0 && back.item_count == 0 && back.hint_count == 0);

    /* What the game is about, its rating and what a tap does travel too, and
       each makes it another picture. */
    assert(back.rating == 0 && back.synopsis[0] == '\0' && back.action[0] == '\0');
    jw_second_scene told = game;
    told.rating = 9;
    snprintf(told.synopsis, sizeof(told.synopsis), "%s", "Race as Mario and his friends.");
    snprintf(told.action, sizeof(told.action), "%s", "Tap to play");
    assert(!jw_second_scene_equal(&game, &told));
    back = round_trip(&told);
    assert(jw_second_scene_equal(&told, &back));
    assert(back.rating == 9 && strcmp(back.action, "Tap to play") == 0 &&
           strcmp(back.synopsis, "Race as Mario and his friends.") == 0);
    told.rating = 25;
    back = round_trip(&told);
    assert(back.rating == 10);

    /* A system's facts: each a label and a value, in their order. */
    jw_second_scene system = game;
    snprintf(system.facts[0].label, sizeof(system.facts[0].label), "%s", "Most played");
    snprintf(system.facts[0].value, sizeof(system.facts[0].value), "%s", "Mario Kart DS, 4 h 12 min");
    snprintf(system.facts[1].label, sizeof(system.facts[1].label), "%s", "Favorites");
    snprintf(system.facts[1].value, sizeof(system.facts[1].value), "%s", "3");
    system.fact_count = 2;
    assert(!jw_second_scene_equal(&game, &system));
    back = round_trip(&system);
    assert(jw_second_scene_equal(&system, &back));
    assert(back.fact_count == 2 && strcmp(back.facts[1].label, "Favorites") == 0 &&
           strcmp(back.facts[0].value, "Mario Kart DS, 4 h 12 min") == 0);

    jw_second_scene status = status_scene();
    back = round_trip(&status);
    assert(jw_second_scene_equal(&status, &back));
    assert(back.clock == 12 && back.item_count == 3 && back.hint_count == 2);
    /* The clock's zone and its AM or PM: the program's own and shown, unless
       the launcher says otherwise. */
    assert(back.timezone[0] == '\0' && back.clock_suffix);
    snprintf(status.timezone, sizeof(status.timezone), "%s", "Europe/Brussels");
    status.clock_suffix = false;
    assert(!jw_second_scene_equal(&status, &back));
    back = round_trip(&status);
    assert(jw_second_scene_equal(&status, &back));
    assert(strcmp(back.timezone, "Europe/Brussels") == 0 && !back.clock_suffix);
    assert(back.items[1].icon == JW_SECOND_ICON_WIFI && back.items[1].level == 66);
    assert(back.items[2].level == -1 && strcmp(back.items[2].text, "Off") == 0);
    assert(strcmp(back.hints[1].button, "B") == 0 && strcmp(back.hints[1].label, "Back") == 0);
    assert(back.title[0] == '\0' && back.art[0] == '\0' && back.line_count == 0);

    /* Only what the view draws is written. */
    cJSON *json = jw_second_scene_to_json(&dark);
    assert(cJSON_GetArraySize(json) == 1);
    cJSON_Delete(json);
    json = jw_second_scene_to_json(&game);
    assert(!cJSON_GetObjectItemCaseSensitive(json, "clock"));
    assert(!cJSON_GetObjectItemCaseSensitive(json, "hints"));
    cJSON_Delete(json);
    game.art[0] = '\0';
    json = jw_second_scene_to_json(&game);
    assert(!cJSON_GetObjectItemCaseSensitive(json, "art"));
    cJSON_Delete(json);
    assert(!jw_second_scene_to_json(NULL));

    /* An empty line is no line, either way. */
    game = game_scene();
    game.lines[1][0] = '\0';
    back = round_trip(&game);
    assert(back.line_count == 2 && strcmp(back.lines[1], "Played 4 h 12 min") == 0);
}

static void check_reading(void) {
    jw_second_scene scene;

    /* Not a scene: dark, and said so. */
    scene = parse("[1,2]", false);
    assert(scene.view == JW_SECOND_VIEW_DARK && scene.colors.text == 0xFFFFFFu && scene.title[0] == '\0');
    scene = parse("{\"title\":\"no view\"}", false);
    assert(scene.view == JW_SECOND_VIEW_DARK);
    scene = parse("{\"view\":\"hologram\"}", false);
    assert(scene.view == JW_SECOND_VIEW_DARK);
    scene = parse("{\"view\":7}", false);
    assert(scene.view == JW_SECOND_VIEW_DARK);
    assert(!jw_second_scene_from_json(NULL, &scene) && scene.view == JW_SECOND_VIEW_DARK);
    assert(!jw_second_scene_from_json(NULL, NULL));

    /* The view alone is enough: everything else takes its default. */
    scene = parse("{\"view\":\"game\"}", true);
    assert(scene.view == JW_SECOND_VIEW_GAME && scene.title[0] == '\0' && scene.art[0] == '\0');
    assert(scene.line_count == 0 && scene.colors.background == 0x000000u && scene.colors.text == 0xFFFFFFu);
    scene = parse("{\"view\":\"status\"}", true);
    assert(scene.view == JW_SECOND_VIEW_STATUS && scene.clock == 0 && scene.item_count == 0);

    /* Wrong types and values out of range take the default too. */
    scene = parse("{\"view\":\"game\",\"title\":5,\"art\":[],\"lines\":\"one\","
              "\"colors\":{\"background\":\"black\",\"text\":-1,\"muted\":16777216,"
              "\"accent\":255}}", true);
    assert(scene.title[0] == '\0' && scene.art[0] == '\0' && scene.line_count == 0);
    assert(scene.colors.background == 0x000000u && scene.colors.text == 0xFFFFFFu);
    assert(scene.colors.muted == 0xA0A0A0u && scene.colors.accent == 0x0000FFu);
    scene = parse("{\"view\":\"status\",\"clock\":13,\"items\":[5,{\"icon\":\"sun\",\"level\":250,"
              "\"text\":\"x\"},{\"icon\":\"volume\",\"level\":-4}],\"hints\":[null,{}]}", true);
    assert(scene.clock == 0 && scene.item_count == 2 && scene.hint_count == 1);
    assert(scene.items[0].icon == JW_SECOND_ICON_NONE && scene.items[0].level == 100);
    assert(scene.items[1].icon == JW_SECOND_ICON_VOLUME && scene.items[1].level == -1);
    assert(scene.items[1].text[0] == '\0' && scene.hints[0].button[0] == '\0');

    /* Lists longer than there is room for are cut. */
    char many[2048] = "{\"view\":\"status\",\"clock\":24,\"items\":[";
    for (int i = 0; i < 20; i++) {
        strcat(many, i ? ",{\"icon\":\"wifi\",\"text\":\"n\"}" : "{\"icon\":\"wifi\",\"text\":\"n\"}");
    }
    strcat(many, "],\"hints\":[");
    for (int i = 0; i < 20; i++) {
        strcat(many, i ? ",{\"button\":\"A\",\"label\":\"l\"}" : "{\"button\":\"A\",\"label\":\"l\"}");
    }
    strcat(many, "]}");
    scene = parse(many, true);
    assert(scene.item_count == JW_SECOND_SCENE_ITEMS && scene.hint_count == JW_SECOND_SCENE_HINTS);
    scene = parse("{\"view\":\"game\",\"lines\":[\"1\",\"2\",\"3\",\"4\",\"5\",\"6\"]}", true);
    assert(scene.line_count == JW_SECOND_SCENE_LINES && strcmp(scene.lines[3], "4") == 0);

    /* Text past a field's size is cut at a character, never inside one: 40
       three-byte characters into a 64-byte field leave 21 whole ones. */
    char text[512] = "{\"view\":\"status\",\"hints\":[{\"button\":\"A\",\"label\":\"";
    for (int i = 0; i < 40; i++) {
        strcat(text, "\xe6\xb8\xb8");
    }
    strcat(text, "\"}]}");
    scene = parse(text, true);
    assert(strlen(scene.hints[0].label) == 63);
    assert(((unsigned char)scene.hints[0].label[62] & 0xC0) == 0x80);
    assert(((unsigned char)scene.hints[0].label[60] & 0xF0) == 0xE0);
    /* A button's name is short. */
    scene = parse("{\"view\":\"status\",\"hints\":[{\"button\":\"ABCDEFGHIJKLMNOPQRSTUVWXYZ\"}]}", true);
    assert(strlen(scene.hints[0].button) == 15);
}

static void check_equal(void) {
    jw_second_scene game_a = game_scene(), game_b = game_scene();
    assert(jw_second_scene_equal(&game_a, &game_b));
    set(game_b.title, sizeof(game_b.title), "Mario Kart 7");
    assert(!jw_second_scene_equal(&game_a, &game_b));
    game_b = game_a;
    game_b.colors.muted = 0x123456u;
    assert(!jw_second_scene_equal(&game_a, &game_b));
    game_b = game_a;
    set(game_b.lines[2], sizeof(game_b.lines[2]), "Played 4 h 13 min");
    assert(!jw_second_scene_equal(&game_a, &game_b));
    game_b = game_a;
    game_b.art[0] = '\0';
    assert(!jw_second_scene_equal(&game_a, &game_b));
    /* What a game doesn't draw doesn't count. */
    game_b = game_a;
    game_b.clock = 24;
    game_b.item_count = 1;
    assert(jw_second_scene_equal(&game_a, &game_b));

    jw_second_scene status_a = status_scene(), status_b = status_scene();
    assert(jw_second_scene_equal(&status_a, &status_b));
    status_b.items[0].level = 81;
    assert(!jw_second_scene_equal(&status_a, &status_b));
    status_b = status_a;
    set(status_b.hints[1].label, sizeof(status_b.hints[1].label), "Close");
    assert(!jw_second_scene_equal(&status_a, &status_b));
    status_b = status_a;
    status_b.clock = 24;
    assert(!jw_second_scene_equal(&status_a, &status_b));
    status_b = status_a;
    set(status_b.title, sizeof(status_b.title), "ignored");
    assert(jw_second_scene_equal(&status_a, &status_b));
    assert(!jw_second_scene_equal(&game_a, &status_a));

    /* Dark is dark. */
    jw_second_scene dark_a, dark_b;
    jw_second_scene_init(&dark_a);
    dark_b = game_a;
    dark_b.view = JW_SECOND_VIEW_DARK;
    assert(jw_second_scene_equal(&dark_a, &dark_b));
    assert(!jw_second_scene_equal(&dark_a, NULL) && jw_second_scene_equal(NULL, NULL));
}

/* What may be shown next travels with the scene, and is no part of its
   picture. */
static void check_next(void) {
    jw_second_scene plain = game_scene(), scene = plain;
    set(scene.next_art[0], sizeof(scene.next_art[0]), "/mnt/sdcard/Images/NDS/Next.png");
    set(scene.next_art[2], sizeof(scene.next_art[2]), "/mnt/sdcard/Images/NDS/After.png");
    scene.next_art_count = 3;
    jw_second_scene back = round_trip(&scene);
    assert(back.next_art_count == 2);   /* the one without a name is left out */
    assert(strcmp(back.next_art[0], "/mnt/sdcard/Images/NDS/Next.png") == 0);
    assert(strcmp(back.next_art[1], "/mnt/sdcard/Images/NDS/After.png") == 0);
    assert(jw_second_scene_equal(&plain, &scene) && !jw_second_scene_next_equal(&plain, &scene));
    assert(jw_second_scene_next_equal(&scene, &scene));
    jw_second_scene other = back;
    set(other.next_art[1], sizeof(other.next_art[1]), "/mnt/sdcard/Images/NDS/Before.png");
    assert(!jw_second_scene_next_equal(&back, &other));
    assert(!jw_second_scene_next_equal(&back, NULL) && jw_second_scene_next_equal(NULL, NULL));

    /* More than there is room for, and what is no name. */
    scene = parse("{\"view\":\"game\",\"next_art\":[1,\"\",\"a\",\"b\",\"c\",\"d\",\"e\"]}", true);
    assert(scene.next_art_count == JW_SECOND_SCENE_NEXT && strcmp(scene.next_art[3], "d") == 0);
    scene = parse("{\"view\":\"game\",\"next_art\":\"a\"}", true);
    assert(scene.next_art_count == 0);

    /* The same subject: another line, or its synopsis come in, is no other
       game. */
    scene = plain;
    set(scene.lines[2], sizeof(scene.lines[2]), "Played 4 h 13 min");
    set(scene.synopsis, sizeof(scene.synopsis), "What it is about.");
    assert(jw_second_scene_same_subject(&plain, &scene));
    set(scene.title, sizeof(scene.title), "Another");
    assert(!jw_second_scene_same_subject(&plain, &scene));
    scene = plain;
    set(scene.art, sizeof(scene.art), "/mnt/sdcard/Images/NDS/Another.png");
    assert(!jw_second_scene_same_subject(&plain, &scene));
    jw_second_scene status = status_scene(), later = status;
    later.items[0].level = 12;
    assert(jw_second_scene_same_subject(&status, &later));
    assert(!jw_second_scene_same_subject(&status, &plain));
    assert(!jw_second_scene_same_subject(&status, NULL) && jw_second_scene_same_subject(NULL, NULL));
}

static void check_socket(void) {
    char path[64];
    unsetenv("JAWAKA_SECOND_SCREEN_SOCKET");
    assert(jw_second_screen_socket_path("/run/leaf", path, sizeof(path)));
    assert(strcmp(path, "/run/leaf/jawaka-second-screen.sock") == 0);
    assert(!jw_second_screen_socket_path(NULL, path, sizeof(path)) && path[0] == '\0');
    assert(!jw_second_screen_socket_path("", path, sizeof(path)));
    assert(!jw_second_screen_socket_path("/a/runtime/directory/too/long/for/the/buffer/it/gets",
                                         path, sizeof(path)));
    assert(path[0] == '\0');
    setenv("JAWAKA_SECOND_SCREEN_SOCKET", "/tmp/other.sock", 1);
    assert(jw_second_screen_socket_path("/run/leaf", path, sizeof(path)));
    assert(strcmp(path, "/tmp/other.sock") == 0);
    assert(jw_second_screen_socket_path(NULL, path, sizeof(path)));
    unsetenv("JAWAKA_SECOND_SCREEN_SOCKET");
    assert(strcmp(JW_SECOND_SCREEN_APP_ID, "jawaka-second-screen") == 0);
}

int main(void) {
    check_names();
    check_round_trip();
    check_reading();
    check_equal();
    check_next();
    check_socket();
    puts("PASS second-screen-scene-test");
    return 0;
}

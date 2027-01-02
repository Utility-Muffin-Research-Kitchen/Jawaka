/* What Leaf shows on a second screen, on a board
 * with two panels while the display runs on both (the RG DS Plus's bottom
 * one; umrk-workspace/plans/xylem/two-screens/switch.md).
 *
 * The launcher stays on the first screen. The second one is passive: a window
 * of its own program, jawaka-second-screen, that never takes focus or input
 * and draws one scene at a time:
 *
 *   game     the highlighted game: its box art on the left, and on the
 *            right its name, a few lines (system and year, last played, play
 *            time), its rating and what it is about. The same view shows a
 *            system or an app: its icon, its name, a line, and for a system
 *            what the library knows of it as "facts", a label and a value
 *            each (how long it was played, its most played game). Where the launcher
 *            says so ("action"), a tap on the art does what A does on the
 *            first screen: the launcher watches the touchscreen for it, and
 *            asks jawakad whether the panel was lit under the finger
 *   status   where no game is highlighted (settings, apps): the clock, the
 *            battery and radios, volume and brightness, the button hints
 *   dark     nothing: jawakad turns the panel's backlight off
 *
 * The launcher says what the scene is, in the user's language and the
 * theme's colors, so the program that draws it needs neither the library
 * nor the translations. It sends the scene to jawakad ("second-screen"),
 * which lights the panel by it and passes it on to jawaka-second-screen:
 *
 *   {"type":"show","scene":{...}}   -> {"type":"ok"} or {"type":"error"}
 *   {"type":"shutdown"}             -> {"type":"ok"}, and the program exits
 *
 * one request for each connection to its socket, in jawakad's frames
 * (internal/ipc/ipc.h), as the OSD's are.
 *
 * A scene as JSON, every key but "view" optional:
 *
 *   {"view":"game",
 *    "colors":{"background":1052694,"text":16777215,"muted":10133674,"accent":5025616},
 *    "art":"/mnt/sdcard/Images/NDS/Mario Kart DS.png",
 *    "title":"Mario Kart DS",
 *    "lines":["Nintendo DS, 2005","Last played yesterday","Played 4 h 12 min"],
 *    "rating":9,"synopsis":"Race as Mario and his friends ...",
 *    "action":"Tap to play",
 *    "next_art":["/mnt/sdcard/Images/NDS/Metroid Prime Hunters.png"]}
 *
 * "next_art" is no part of the picture: it names the art of what the
 * highlight may come to next, the likeliest first, so that it is decoded by
 * the time it is asked for.
 *
 *   {"view":"status","colors":{...},"clock":24,"timezone":"Europe/Brussels",
 *    "clock_suffix":true,
 *    "items":[{"icon":"battery","level":82,"text":"82%"},
 *             {"icon":"wifi","level":66,"text":"Home"}],
 *    "hints":[{"button":"A","label":"Open"},{"button":"B","label":"Back"}]}
 *
 *   {"view":"dark"}
 *
 * Colors are 0xRRGGBB numbers. Text past a field's size is cut at a
 * character, never inside one.
 *
 * Plain data and cJSON, no display: every binary and test can use it. */
#ifndef JW_SECOND_SCREEN_SCENE_H
#define JW_SECOND_SCREEN_SCENE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"

#define JW_SECOND_SCENE_PATH_MAX   1024
#define JW_SECOND_SCENE_TEXT_MAX   256
#define JW_SECOND_SCENE_LONG_MAX   1536
#define JW_SECOND_SCENE_SHORT_MAX  64
#define JW_SECOND_SCENE_LINES      4
#define JW_SECOND_SCENE_ITEMS      8
#define JW_SECOND_SCENE_HINTS      8
#define JW_SECOND_SCENE_FACTS      6
#define JW_SECOND_SCENE_NEXT       4

typedef enum {
    JW_SECOND_VIEW_DARK = 0,
    JW_SECOND_VIEW_GAME,
    JW_SECOND_VIEW_STATUS,
} jw_second_view;

/* 0xRRGGBB, as the theme has them. */
typedef struct {
    uint32_t background;
    uint32_t text;
    uint32_t muted;     /* secondary text */
    uint32_t accent;    /* the theme's highlight */
} jw_second_colors;

/* What a status item is about: the picture drawn beside its text. */
typedef enum {
    JW_SECOND_ICON_NONE = 0,
    JW_SECOND_ICON_BATTERY,
    JW_SECOND_ICON_CHARGING,     /* the battery, on a charger */
    JW_SECOND_ICON_WIFI,
    JW_SECOND_ICON_BLUETOOTH,
    JW_SECOND_ICON_VOLUME,
    JW_SECOND_ICON_BRIGHTNESS,
} jw_second_icon;

typedef struct {
    jw_second_icon icon;
    int  level;                               /* 0..100 where the icon has one; -1 none */
    char text[JW_SECOND_SCENE_SHORT_MAX];     /* "82%", a network's name, "Off" */
} jw_second_item;

typedef struct {
    char button[16];                          /* as it reads on the device: "A", "L1", "MENU" */
    char label[JW_SECOND_SCENE_SHORT_MAX];    /* what it does, translated */
} jw_second_hint;

typedef struct {
    char label[JW_SECOND_SCENE_SHORT_MAX];    /* "Most played", translated */
    char value[JW_SECOND_SCENE_TEXT_MAX];     /* "Mario Kart DS, 4 h 12 min" */
} jw_second_fact;

typedef struct {
    jw_second_view   view;
    jw_second_colors colors;

    /* game */
    char art[JW_SECOND_SCENE_PATH_MAX];       /* an image file (PNG or JPEG); "" for none */
    char title[JW_SECOND_SCENE_TEXT_MAX];
    char lines[JW_SECOND_SCENE_LINES][JW_SECOND_SCENE_TEXT_MAX];
    int  line_count;
    int  rating;                              /* in half stars, 1 to 10; 0 for none */
    char synopsis[JW_SECOND_SCENE_LONG_MAX];  /* what the game is about; "" for none */
    char action[JW_SECOND_SCENE_SHORT_MAX];   /* what a tap on the art does ("Tap to play"),
                                                 drawn under it; "" when a tap does nothing */
    jw_second_fact facts[JW_SECOND_SCENE_FACTS];
    int  fact_count;
    char next_art[JW_SECOND_SCENE_NEXT][JW_SECOND_SCENE_PATH_MAX];   /* not drawn: see above */
    int  next_art_count;

    /* status */
    int  clock;                               /* 12 or 24 hours; 0 for no clock */
    bool clock_suffix;                        /* with 12: AM or PM after it (the default) */
    char timezone[JW_SECOND_SCENE_SHORT_MAX]; /* the zone the launcher's clock is in (its TZ);
                                                 "" for the program's own */
    jw_second_item items[JW_SECOND_SCENE_ITEMS];
    int  item_count;
    jw_second_hint hints[JW_SECOND_SCENE_HINTS];
    int  hint_count;
} jw_second_scene;

/* A dark scene in the default colors (white on black). */
void jw_second_scene_init(jw_second_scene *scene);

/* The scene as a JSON object the caller owns (cJSON_Delete); NULL when out of
   memory. Only what the view draws is written. */
cJSON *jw_second_scene_to_json(const jw_second_scene *scene);

/* Read a scene back. False, with `out` dark, when `json` isn't an object or
   names no view this knows; anything else missing or of the wrong type takes
   its default, and lists longer than there is room for are cut. */
bool jw_second_scene_from_json(const cJSON *json, jw_second_scene *out);

/* Same picture: the two would draw alike. "next_art" makes no difference. */
bool jw_second_scene_equal(const jw_second_scene *a, const jw_second_scene *b);

/* The two expect the same art next. */
bool jw_second_scene_next_equal(const jw_second_scene *a, const jw_second_scene *b);

/* The two are about the same thing, though one may say more of it: the same
   view, name and art. */
bool jw_second_scene_same_subject(const jw_second_scene *a, const jw_second_scene *b);

const char *jw_second_view_name(jw_second_view view);
const char *jw_second_icon_name(jw_second_icon icon);

/* The program's socket: $JAWAKA_SECOND_SCREEN_SOCKET, else
   jawaka-second-screen.sock in `runtime_dir`. False when it doesn't fit. */
bool jw_second_screen_socket_path(const char *runtime_dir, char *out, size_t size);

/* The art's side of the game view: this share of the width from the left, in
   percent. The program draws the art in it, and the launcher takes a tap
   there as one on the art, so the two agree without the program reading
   touches. */
#define JW_SECOND_SCENE_ART_PERCENT 42

/* The app id its window carries, which the OS's display configuration names
   to keep it on the second panel and out of focus. */
#define JW_SECOND_SCREEN_APP_ID "jawaka-second-screen"

#endif /* JW_SECOND_SCREEN_SCENE_H */

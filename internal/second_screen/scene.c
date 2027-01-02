/* A second screen's scene, to and from JSON; see scene.h. */
#include "internal/second_screen/scene.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define JW_SECOND_SOCKET_NAME "jawaka-second-screen.sock"

static const char *const kViewNames[] = { "dark", "game", "status" };
static const char *const kIconNames[] = {
    "none", "battery", "charging", "wifi", "bluetooth", "volume", "brightness",
};

#define JW_SECOND_VIEW_COUNT ((int)(sizeof(kViewNames) / sizeof(kViewNames[0])))
#define JW_SECOND_ICON_COUNT ((int)(sizeof(kIconNames) / sizeof(kIconNames[0])))

const char *jw_second_view_name(jw_second_view view) {
    return (int)view >= 0 && (int)view < JW_SECOND_VIEW_COUNT ? kViewNames[view] : "dark";
}

const char *jw_second_icon_name(jw_second_icon icon) {
    return (int)icon >= 0 && (int)icon < JW_SECOND_ICON_COUNT ? kIconNames[icon] : "none";
}

void jw_second_scene_init(jw_second_scene *scene) {
    if (!scene) {
        return;
    }
    memset(scene, 0, sizeof(*scene));
    scene->view = JW_SECOND_VIEW_DARK;
    scene->colors.background = 0x000000u;
    scene->colors.text = 0xFFFFFFu;
    scene->colors.muted = 0xA0A0A0u;
    scene->colors.accent = 0xFFFFFFu;
    scene->clock_suffix = true;
}

/* As much of `text` as fits, cut at a character: a cut inside a multibyte
   sequence is text the font renders as nothing at all. */
static void jw__copy_text(char *out, size_t size, const char *text) {
    if (!out || size == 0) {
        return;
    }
    out[0] = '\0';
    if (!text) {
        return;
    }
    size_t len = strlen(text);
    if (len >= size) {
        len = size - 1;
        while (len > 0 && ((unsigned char)text[len] & 0xC0) == 0x80) {
            len--;
        }
    }
    memcpy(out, text, len);
    out[len] = '\0';
}

static void jw__add_colors(cJSON *root, const jw_second_colors *colors) {
    cJSON *obj = cJSON_AddObjectToObject(root, "colors");
    if (!obj) {
        return;
    }
    cJSON_AddNumberToObject(obj, "background", (double)(colors->background & 0xFFFFFFu));
    cJSON_AddNumberToObject(obj, "text", (double)(colors->text & 0xFFFFFFu));
    cJSON_AddNumberToObject(obj, "muted", (double)(colors->muted & 0xFFFFFFu));
    cJSON_AddNumberToObject(obj, "accent", (double)(colors->accent & 0xFFFFFFu));
}

cJSON *jw_second_scene_to_json(const jw_second_scene *scene) {
    if (!scene) {
        return NULL;
    }
    cJSON *root = cJSON_CreateObject();
    if (!root) {
        return NULL;
    }
    cJSON_AddStringToObject(root, "view", jw_second_view_name(scene->view));
    if (scene->view == JW_SECOND_VIEW_GAME) {
        jw__add_colors(root, &scene->colors);
        if (scene->art[0]) {
            cJSON_AddStringToObject(root, "art", scene->art);
        }
        cJSON_AddStringToObject(root, "title", scene->title);
        cJSON *lines = cJSON_AddArrayToObject(root, "lines");
        int count = scene->line_count < JW_SECOND_SCENE_LINES ? scene->line_count
                                                              : JW_SECOND_SCENE_LINES;
        /* An empty line draws nothing, and reading drops it too. */
        for (int i = 0; lines && i < count; i++) {
            if (scene->lines[i][0]) {
                cJSON_AddItemToArray(lines, cJSON_CreateString(scene->lines[i]));
            }
        }
        if (scene->rating > 0) {
            cJSON_AddNumberToObject(root, "rating", scene->rating > 10 ? 10 : scene->rating);
        }
        if (scene->synopsis[0]) {
            cJSON_AddStringToObject(root, "synopsis", scene->synopsis);
        }
        if (scene->action[0]) {
            cJSON_AddStringToObject(root, "action", scene->action);
        }
        if (scene->fact_count > 0) {
            cJSON *facts = cJSON_AddArrayToObject(root, "facts");
            int fact_count = scene->fact_count < JW_SECOND_SCENE_FACTS ? scene->fact_count
                                                                       : JW_SECOND_SCENE_FACTS;
            /* A fact with no value says nothing, and reading drops it too. */
            for (int i = 0; facts && i < fact_count; i++) {
                if (!scene->facts[i].value[0]) {
                    continue;
                }
                cJSON *fact = cJSON_CreateObject();
                if (!fact) {
                    break;
                }
                cJSON_AddStringToObject(fact, "label", scene->facts[i].label);
                cJSON_AddStringToObject(fact, "value", scene->facts[i].value);
                cJSON_AddItemToArray(facts, fact);
            }
        }
        if (scene->next_art_count > 0) {
            cJSON *next = cJSON_AddArrayToObject(root, "next_art");
            for (int i = 0; next && i < scene->next_art_count && i < JW_SECOND_SCENE_NEXT; i++) {
                if (scene->next_art[i][0]) {
                    cJSON_AddItemToArray(next, cJSON_CreateString(scene->next_art[i]));
                }
            }
        }
    } else if (scene->view == JW_SECOND_VIEW_STATUS) {
        jw__add_colors(root, &scene->colors);
        cJSON_AddNumberToObject(root, "clock", scene->clock);
        if (scene->timezone[0]) {
            cJSON_AddStringToObject(root, "timezone", scene->timezone);
        }
        if (!scene->clock_suffix) {
            cJSON_AddBoolToObject(root, "clock_suffix", false);
        }
        cJSON *items = cJSON_AddArrayToObject(root, "items");
        int item_count = scene->item_count < JW_SECOND_SCENE_ITEMS ? scene->item_count
                                                                   : JW_SECOND_SCENE_ITEMS;
        for (int i = 0; items && i < item_count; i++) {
            cJSON *item = cJSON_CreateObject();
            if (!item) {
                break;
            }
            cJSON_AddStringToObject(item, "icon", jw_second_icon_name(scene->items[i].icon));
            if (scene->items[i].level >= 0) {
                cJSON_AddNumberToObject(item, "level", scene->items[i].level);
            }
            cJSON_AddStringToObject(item, "text", scene->items[i].text);
            cJSON_AddItemToArray(items, item);
        }
        cJSON *hints = cJSON_AddArrayToObject(root, "hints");
        int hint_count = scene->hint_count < JW_SECOND_SCENE_HINTS ? scene->hint_count
                                                                   : JW_SECOND_SCENE_HINTS;
        for (int i = 0; hints && i < hint_count; i++) {
            cJSON *hint = cJSON_CreateObject();
            if (!hint) {
                break;
            }
            cJSON_AddStringToObject(hint, "button", scene->hints[i].button);
            cJSON_AddStringToObject(hint, "label", scene->hints[i].label);
            cJSON_AddItemToArray(hints, hint);
        }
    }
    return root;
}

static const char *jw__string(const cJSON *obj, const char *key) {
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, key);
    return cJSON_IsString(item) && item->valuestring ? item->valuestring : NULL;
}

static void jw__read_color(const cJSON *colors, const char *key, uint32_t *out) {
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(colors, key);
    if (cJSON_IsNumber(item) && item->valuedouble >= 0 && item->valuedouble <= 16777215.0) {
        *out = (uint32_t)item->valuedouble & 0xFFFFFFu;
    }
}

static void jw__read_colors(const cJSON *json, jw_second_colors *out) {
    const cJSON *colors = cJSON_GetObjectItemCaseSensitive(json, "colors");
    if (!cJSON_IsObject(colors)) {
        return;
    }
    jw__read_color(colors, "background", &out->background);
    jw__read_color(colors, "text", &out->text);
    jw__read_color(colors, "muted", &out->muted);
    jw__read_color(colors, "accent", &out->accent);
}

static jw_second_icon jw__icon_named(const char *name) {
    for (int i = 0; name && i < JW_SECOND_ICON_COUNT; i++) {
        if (strcmp(kIconNames[i], name) == 0) {
            return (jw_second_icon)i;
        }
    }
    return JW_SECOND_ICON_NONE;
}

bool jw_second_scene_from_json(const cJSON *json, jw_second_scene *out) {
    if (!out) {
        return false;
    }
    jw_second_scene_init(out);
    if (!cJSON_IsObject(json)) {
        return false;
    }
    const char *view = jw__string(json, "view");
    int found = -1;
    for (int i = 0; view && i < JW_SECOND_VIEW_COUNT; i++) {
        if (strcmp(kViewNames[i], view) == 0) {
            found = i;
        }
    }
    if (found < 0) {
        return false;
    }
    out->view = (jw_second_view)found;
    if (out->view == JW_SECOND_VIEW_DARK) {
        return true;
    }
    jw__read_colors(json, &out->colors);

    if (out->view == JW_SECOND_VIEW_GAME) {
        jw__copy_text(out->art, sizeof(out->art), jw__string(json, "art"));
        jw__copy_text(out->title, sizeof(out->title), jw__string(json, "title"));
        const cJSON *lines = cJSON_GetObjectItemCaseSensitive(json, "lines");
        const cJSON *line = NULL;
        cJSON_ArrayForEach(line, lines) {
            if (out->line_count >= JW_SECOND_SCENE_LINES) {
                break;
            }
            if (cJSON_IsString(line) && line->valuestring && line->valuestring[0]) {
                jw__copy_text(out->lines[out->line_count], sizeof(out->lines[0]),
                              line->valuestring);
                out->line_count++;
            }
        }
        const cJSON *rating = cJSON_GetObjectItemCaseSensitive(json, "rating");
        if (cJSON_IsNumber(rating) && rating->valuedouble >= 1) {
            out->rating = rating->valuedouble > 10 ? 10 : rating->valueint;
        }
        jw__copy_text(out->synopsis, sizeof(out->synopsis), jw__string(json, "synopsis"));
        jw__copy_text(out->action, sizeof(out->action), jw__string(json, "action"));
        const cJSON *facts = cJSON_GetObjectItemCaseSensitive(json, "facts");
        const cJSON *fact = NULL;
        cJSON_ArrayForEach(fact, facts) {
            if (out->fact_count >= JW_SECOND_SCENE_FACTS) {
                break;
            }
            const char *value = cJSON_IsObject(fact) ? jw__string(fact, "value") : NULL;
            if (!value || !value[0]) {
                continue;
            }
            jw_second_fact *to = &out->facts[out->fact_count++];
            jw__copy_text(to->label, sizeof(to->label), jw__string(fact, "label"));
            jw__copy_text(to->value, sizeof(to->value), value);
        }
        const cJSON *next = cJSON_GetObjectItemCaseSensitive(json, "next_art");
        const cJSON *path = NULL;
        cJSON_ArrayForEach(path, next) {
            if (out->next_art_count >= JW_SECOND_SCENE_NEXT) {
                break;
            }
            if (cJSON_IsString(path) && path->valuestring && path->valuestring[0]) {
                jw__copy_text(out->next_art[out->next_art_count++], sizeof(out->next_art[0]),
                              path->valuestring);
            }
        }
        return true;
    }

    const cJSON *clock = cJSON_GetObjectItemCaseSensitive(json, "clock");
    if (cJSON_IsNumber(clock) && (clock->valueint == 12 || clock->valueint == 24)) {
        out->clock = clock->valueint;
    }
    jw__copy_text(out->timezone, sizeof(out->timezone), jw__string(json, "timezone"));
    out->clock_suffix = !cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(json, "clock_suffix"));
    const cJSON *items = cJSON_GetObjectItemCaseSensitive(json, "items");
    const cJSON *item = NULL;
    cJSON_ArrayForEach(item, items) {
        if (out->item_count >= JW_SECOND_SCENE_ITEMS) {
            break;
        }
        if (!cJSON_IsObject(item)) {
            continue;
        }
        jw_second_item *to = &out->items[out->item_count++];
        to->icon = jw__icon_named(jw__string(item, "icon"));
        to->level = -1;
        const cJSON *level = cJSON_GetObjectItemCaseSensitive(item, "level");
        if (cJSON_IsNumber(level) && level->valuedouble >= 0) {
            to->level = level->valuedouble > 100 ? 100 : level->valueint;
        }
        jw__copy_text(to->text, sizeof(to->text), jw__string(item, "text"));
    }
    const cJSON *hints = cJSON_GetObjectItemCaseSensitive(json, "hints");
    const cJSON *hint = NULL;
    cJSON_ArrayForEach(hint, hints) {
        if (out->hint_count >= JW_SECOND_SCENE_HINTS) {
            break;
        }
        if (!cJSON_IsObject(hint)) {
            continue;
        }
        jw_second_hint *to = &out->hints[out->hint_count++];
        jw__copy_text(to->button, sizeof(to->button), jw__string(hint, "button"));
        jw__copy_text(to->label, sizeof(to->label), jw__string(hint, "label"));
    }
    return true;
}

static bool jw__colors_equal(const jw_second_colors *a, const jw_second_colors *b) {
    return (a->background & 0xFFFFFFu) == (b->background & 0xFFFFFFu) &&
           (a->text & 0xFFFFFFu) == (b->text & 0xFFFFFFu) &&
           (a->muted & 0xFFFFFFu) == (b->muted & 0xFFFFFFu) &&
           (a->accent & 0xFFFFFFu) == (b->accent & 0xFFFFFFu);
}

bool jw_second_scene_equal(const jw_second_scene *a, const jw_second_scene *b) {
    if (!a || !b) {
        return a == b;
    }
    if (a->view != b->view) {
        return false;
    }
    /* Dark is dark, whatever else the two carry. */
    if (a->view == JW_SECOND_VIEW_DARK) {
        return true;
    }
    if (!jw__colors_equal(&a->colors, &b->colors)) {
        return false;
    }
    if (a->view == JW_SECOND_VIEW_GAME) {
        if (strcmp(a->art, b->art) != 0 || strcmp(a->title, b->title) != 0 ||
            a->line_count != b->line_count || a->rating != b->rating ||
            strcmp(a->synopsis, b->synopsis) != 0 || strcmp(a->action, b->action) != 0) {
            return false;
        }
        for (int i = 0; i < a->line_count && i < JW_SECOND_SCENE_LINES; i++) {
            if (strcmp(a->lines[i], b->lines[i]) != 0) {
                return false;
            }
        }
        if (a->fact_count != b->fact_count) {
            return false;
        }
        for (int i = 0; i < a->fact_count && i < JW_SECOND_SCENE_FACTS; i++) {
            if (strcmp(a->facts[i].label, b->facts[i].label) != 0 ||
                strcmp(a->facts[i].value, b->facts[i].value) != 0) {
                return false;
            }
        }
        return true;
    }
    if (a->clock != b->clock || a->clock_suffix != b->clock_suffix ||
        strcmp(a->timezone, b->timezone) != 0 ||
        a->item_count != b->item_count || a->hint_count != b->hint_count) {
        return false;
    }
    for (int i = 0; i < a->item_count && i < JW_SECOND_SCENE_ITEMS; i++) {
        if (a->items[i].icon != b->items[i].icon || a->items[i].level != b->items[i].level ||
            strcmp(a->items[i].text, b->items[i].text) != 0) {
            return false;
        }
    }
    for (int i = 0; i < a->hint_count && i < JW_SECOND_SCENE_HINTS; i++) {
        if (strcmp(a->hints[i].button, b->hints[i].button) != 0 ||
            strcmp(a->hints[i].label, b->hints[i].label) != 0) {
            return false;
        }
    }
    return true;
}

bool jw_second_scene_next_equal(const jw_second_scene *a, const jw_second_scene *b) {
    if (!a || !b) {
        return a == b;
    }
    if (a->next_art_count != b->next_art_count) {
        return false;
    }
    for (int i = 0; i < a->next_art_count && i < JW_SECOND_SCENE_NEXT; i++) {
        if (strcmp(a->next_art[i], b->next_art[i]) != 0) {
            return false;
        }
    }
    return true;
}

bool jw_second_scene_same_subject(const jw_second_scene *a, const jw_second_scene *b) {
    if (!a || !b) {
        return a == b;
    }
    return a->view == b->view &&
           (a->view != JW_SECOND_VIEW_GAME ||
            (strcmp(a->title, b->title) == 0 && strcmp(a->art, b->art) == 0));
}

bool jw_second_screen_socket_path(const char *runtime_dir, char *out, size_t size) {
    if (!out || size == 0) {
        return false;
    }
    out[0] = '\0';
    const char *env = getenv("JAWAKA_SECOND_SCREEN_SOCKET");
    int n;
    if (env && env[0]) {
        n = snprintf(out, size, "%s", env);
    } else if (runtime_dir && runtime_dir[0]) {
        n = snprintf(out, size, "%s/%s", runtime_dir, JW_SECOND_SOCKET_NAME);
    } else {
        return false;
    }
    if (n <= 0 || (size_t)n >= size) {
        out[0] = '\0';
        return false;
    }
    return true;
}

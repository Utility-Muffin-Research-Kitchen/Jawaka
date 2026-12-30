/* The second screen's fonts; see fonts.h. */
#include "cmd/jawaka-second-screen/fonts.h"

#include "internal/core/log.h"
#include "internal/platform/paths.h"

#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define JW_FONT_CJK_DEFAULT    "fonts/SourceHanSansCN/SourceHanSansCN-Regular.otf"
#define JW_FONT_HANGUL_DEFAULT "fonts/LeafHanSansKR/LeafHanSansKR-Regular.otf"

typedef enum {
    JW_FACE_UI = 0,
    JW_FACE_CJK,
    JW_FACE_HANGUL,
} jw_face;
#define JW_FACE_COUNT 3

typedef struct {
    bool looked;
    bool found;
    char path[PATH_MAX];
} jw_face_file;

typedef struct {
    jw_face face;
    int px;
    bool bold;
    TTF_Font *font;
} jw_open_font;

/* Five roles at one size each, in up to three faces: fifteen for one output
   size, and a few more where a button's text is made smaller to fit. Past
   JW_FONTS_KEPT_MAX at the start of a picture (the output changed size, and
   so did every role), all are closed and opened again as asked for. */
#define JW_FONTS_OPEN_MAX 48
#define JW_FONTS_KEPT_MAX 24

static jw_face_file s_faces[JW_FACE_COUNT];
static jw_open_font s_open[JW_FONTS_OPEN_MAX];
static int s_open_count;

static bool jw__readable(const char *path) {
    return path && path[0] && access(path, R_OK) == 0;
}

static bool jw__join(char *out, size_t size, const char *root, const char *rel) {
    if (!root || !root[0] || !rel || !rel[0]) return false;
    int n = snprintf(out, size, "%s/%s", root, rel);
    return n > 0 && (size_t)n < size && jw__readable(out);
}

/* `rel` as it is when absolute, else under CAT_FONTS_DIR, else in the
   launcher's res tree; `fallback` (a name in those two) when it isn't
   found or isn't given. */
static bool jw__resolve(const char *rel, const char *fallback, char *out, size_t size) {
    if (rel && rel[0] == '/') {
        if (jw__readable(rel)) {
            snprintf(out, size, "%s", rel);
            return true;
        }
        rel = NULL;
    }
    char *res = jw_launcher_res_dir();
    const char *roots[] = { getenv("CAT_FONTS_DIR"), res };
    bool found = false;
    for (size_t i = 0; !found && i < sizeof(roots) / sizeof(roots[0]); i++) {
        found = jw__join(out, size, roots[i], rel) || jw__join(out, size, roots[i], fallback);
    }
    free(res);
    return found;
}

static const jw_face_file *jw__face_file(jw_face face) {
    if ((unsigned)face >= JW_FACE_COUNT) face = JW_FACE_UI;
    jw_face_file *file = &s_faces[face];
    if (file->looked) return file;
    file->looked = true;
    switch (face) {
        case JW_FACE_UI:
            file->found = jw__resolve(getenv("CAT_FONT_PATH"), "font.ttf",
                                      file->path, sizeof(file->path));
            break;
        case JW_FACE_CJK:
            file->found = jw__resolve(getenv("CAT_CJK_FONT_PATH"), JW_FONT_CJK_DEFAULT,
                                      file->path, sizeof(file->path));
            break;
        case JW_FACE_HANGUL:
            file->found = jw__resolve(getenv("CAT_HANGUL_FONT_PATH"), JW_FONT_HANGUL_DEFAULT,
                                      file->path, sizeof(file->path));
            break;
    }
    if (!file->found) {
        jw_log_warn("second screen: no %s font", face == JW_FACE_UI ? "UI"
                    : face == JW_FACE_CJK ? "CJK" : "Hangul");
    }
    return file;
}

/* The scripts the UI's faces lack, by Catastrophe's ranges
   (cat__text_has_cjk and cat__text_has_hangul). */
typedef struct {
    uint32_t first, last;
} jw_codepoint_range;

static const jw_codepoint_range kHangul[] = {
    { 0x1100u, 0x11FFu },   /* Jamo */
    { 0x3130u, 0x318Fu },   /* Compatibility Jamo */
    { 0x3200u, 0x321Eu },   /* Parenthesized Hangul */
    { 0x3260u, 0x327Eu },   /* Circled Hangul */
    { 0xA960u, 0xA97Fu },   /* Jamo Extended-A */
    { 0xAC00u, 0xD7FFu },   /* Syllables, Jamo Extended-B */
};
static const jw_codepoint_range kCjk[] = {
    { 0x3000u, 0x30FFu },   /* CJK punctuation and kana */
    { 0x3400u, 0x4DBFu },   /* CJK Unified Ext-A */
    { 0x4E00u, 0x9FFFu },   /* CJK Unified */
    { 0xF900u, 0xFAFFu },   /* compatibility ideographs */
    { 0xFF00u, 0xFFEFu },   /* fullwidth and halfwidth forms */
};

static bool jw__in_ranges(uint32_t codepoint, const jw_codepoint_range *ranges, size_t count) {
    for (size_t i = 0; i < count; i++) {
        if (codepoint >= ranges[i].first && codepoint <= ranges[i].last) return true;
    }
    return false;
}

/* Any Hangul sends the string to the Hangul face; else any Chinese
   character, kana or full-width form sends it to the CJK one. Malformed
   bytes are skipped. */
static jw_face jw__face_for(const char *text) {
    bool cjk = false;
    for (const unsigned char *at = (const unsigned char *)(text ? text : ""); *at; ) {
        uint32_t codepoint;
        int len;
        if (*at < 0x80) { at++; continue; }
        else if ((*at & 0xE0) == 0xC0) { codepoint = *at & 0x1Fu; len = 2; }
        else if ((*at & 0xF0) == 0xE0) { codepoint = *at & 0x0Fu; len = 3; }
        else if ((*at & 0xF8) == 0xF0) { codepoint = *at & 0x07u; len = 4; }
        else { at++; continue; }
        int i = 1;
        for (; i < len; i++) {
            if ((at[i] & 0xC0) != 0x80) break;
            codepoint = (codepoint << 6) | (uint32_t)(at[i] & 0x3Fu);
        }
        if (i < len) { at++; continue; }
        at += len;
        if (jw__in_ranges(codepoint, kHangul, sizeof(kHangul) / sizeof(kHangul[0]))) {
            return JW_FACE_HANGUL;
        }
        if (jw__in_ranges(codepoint, kCjk, sizeof(kCjk) / sizeof(kCjk[0]))) cjk = true;
    }
    return cjk ? JW_FACE_CJK : JW_FACE_UI;
}

static TTF_Font *jw__open(jw_face face, int px, bool bold) {
    for (int i = 0; i < s_open_count; i++) {
        if (s_open[i].face == face && s_open[i].px == px && s_open[i].bold == bold) {
            return s_open[i].font;
        }
    }
    const jw_face_file *file = jw__face_file(face);
    if (!file->found || s_open_count == JW_FONTS_OPEN_MAX) return NULL;
    if (!TTF_WasInit() && TTF_Init() != 0) {
        jw_log_error("second screen: SDL_ttf init failed: %s", TTF_GetError());
        return NULL;
    }
    TTF_Font *font = TTF_OpenFont(file->path, px);
    if (!font) {
        jw_log_error("second screen: could not open font %s: %s", file->path, TTF_GetError());
        return NULL;
    }
    TTF_SetFontStyle(font, bold ? TTF_STYLE_BOLD : TTF_STYLE_NORMAL);
    s_open[s_open_count++] = (jw_open_font){ face, px, bold, font };
    return font;
}

void jw_second_fonts_begin(void) {
    if (s_open_count <= JW_FONTS_KEPT_MAX) return;
    for (int i = 0; i < s_open_count; i++) TTF_CloseFont(s_open[i].font);
    s_open_count = 0;
}

TTF_Font *jw_second_font(const char *text, int px, bool bold) {
    if (px < 8) px = 8;
    jw_face face = jw__face_for(text);
    if (face != JW_FACE_UI) {
        TTF_Font *font = jw__open(face, px, false);
        if (font) return font;
    }
    return jw__open(JW_FACE_UI, px, bold);
}

bool jw_second_fonts_ready(void) {
    return jw__face_file(JW_FACE_UI)->found;
}

void jw_second_fonts_shutdown(void) {
    for (int i = 0; i < s_open_count; i++) TTF_CloseFont(s_open[i].font);
    s_open_count = 0;
    memset(s_faces, 0, sizeof(s_faces));
    if (TTF_WasInit()) TTF_Quit();
}

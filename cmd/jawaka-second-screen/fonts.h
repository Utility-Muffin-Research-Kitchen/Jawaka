#ifndef JW_SECOND_SCREEN_FONTS_H
#define JW_SECOND_SCREEN_FONTS_H

/* The second screen's text, in the font Leaf's launcher and OSD use: the one
   CAT_FONT_PATH names, found by the same rules (cmd/jawaka-osd/osd_text.c),
   at whatever sizes the views ask for.
 *
 * The text arrives translated, and a game's name is in whatever script its
 * file has, so a string the UI's face can't draw goes to another one whole,
 * as Catastrophe does it: one with Hangul to CAT_HANGUL_FONT_PATH (Leaf Han
 * Sans KR), one with Chinese characters or kana to CAT_CJK_FONT_PATH (Source
 * Han Sans CN). Those two are never emboldened: their strokes already fill
 * the glyph's box. */

#include <SDL_ttf.h>
#include <stdbool.h>

/* The face for `text` at `px` pixels, opened once and kept. NULL when there
   is no font to draw with. Measure and draw a string with the same call's
   answer. */
TTF_Font *jw_second_font(const char *text, int px, bool bold);

/* Before each picture: the one moment fonts opened for another output size
   may be closed, since nothing holds one then. */
void jw_second_fonts_begin(void);

/* The UI's own font can be found. */
bool jw_second_fonts_ready(void);
void jw_second_fonts_shutdown(void);

#endif /* JW_SECOND_SCREEN_FONTS_H */

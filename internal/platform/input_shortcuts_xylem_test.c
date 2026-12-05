/* xylem's in-game shortcuts (built with -DJW_OS_XYLEM): game recording has no
   button there, since xylem has no MPP encoder. The other actions are as on
   stock (input_shortcuts_test.c). */
#include "internal/platform/input_shortcuts.h"

#include <assert.h>
#include <stdio.h>

#ifndef JW_OS_XYLEM
#error "build with -DJW_OS_XYLEM"
#endif

int main(void) {
    jw_input_shortcuts s;
    bool invalid[JW_INPUT_SHORTCUT_ACTION_COUNT];
    int duplicate[JW_INPUT_SHORTCUT_ACTION_COUNT];
    const char *values[JW_INPUT_SHORTCUT_ACTION_COUNT];

    /* A fresh card: recording has no button, the others keep theirs. */
    jw_input_shortcuts_defaults(&s);
    assert(s.buttons[JW_INPUT_SHORTCUT_GAME_SWITCHER] == JW_INPUT_SHORTCUT_BUTTON_SELECT);
    assert(s.buttons[JW_INPUT_SHORTCUT_SCREENSHOT] == JW_INPUT_SHORTCUT_BUTTON_L1);
    assert(s.buttons[JW_INPUT_SHORTCUT_RECORDING] == JW_INPUT_SHORTCUT_BUTTON_NONE);
    assert(jw_input_shortcuts_valid(&s));

    /* Nothing stored: the same. */
    values[JW_INPUT_SHORTCUT_GAME_SWITCHER] = NULL;
    values[JW_INPUT_SHORTCUT_SCREENSHOT] = NULL;
    values[JW_INPUT_SHORTCUT_RECORDING] = NULL;
    assert(jw_input_shortcuts_resolve(values, &s, invalid, duplicate) == 0);
    assert(s.buttons[JW_INPUT_SHORTCUT_RECORDING] == JW_INPUT_SHORTCUT_BUTTON_NONE);

    /* A card from stock with recording on R1: ignored, without counting it
       as a bad value, and Menu + R1 is nobody's. */
    values[JW_INPUT_SHORTCUT_RECORDING] = "r1";
    assert(jw_input_shortcuts_resolve(values, &s, invalid, duplicate) == 0);
    assert(s.buttons[JW_INPUT_SHORTCUT_RECORDING] == JW_INPUT_SHORTCUT_BUTTON_NONE);
    assert(!invalid[JW_INPUT_SHORTCUT_RECORDING]);
    assert(duplicate[JW_INPUT_SHORTCUT_RECORDING] == -1);
    jw_input_shortcut_action action;
    assert(!jw_input_shortcuts_action_for_button(&s, JW_INPUT_SHORTCUT_BUTTON_R1, &action));

    /* So the screenshot can take R1 without a clash, from a stored recording
       binding the user can no longer see. */
    values[JW_INPUT_SHORTCUT_SCREENSHOT] = "r1";
    assert(jw_input_shortcuts_resolve(values, &s, invalid, duplicate) == 0);
    assert(s.buttons[JW_INPUT_SHORTCUT_SCREENSHOT] == JW_INPUT_SHORTCUT_BUTTON_R1);
    assert(duplicate[JW_INPUT_SHORTCUT_SCREENSHOT] == -1);
    assert(jw_input_shortcuts_action_for_button(&s, JW_INPUT_SHORTCUT_BUTTON_R1, &action));
    assert(action == JW_INPUT_SHORTCUT_SCREENSHOT);
    assert(jw_input_shortcuts_valid(&s));

    /* A bad stored value for recording isn't reported either: it isn't read. */
    values[JW_INPUT_SHORTCUT_RECORDING] = "";
    assert(jw_input_shortcuts_resolve(values, &s, invalid, duplicate) == 0);
    assert(!invalid[JW_INPUT_SHORTCUT_RECORDING]);

    printf("input_shortcuts_xylem_test: ok\n");
    return 0;
}

/* What differs between the boards Leaf runs on under xylem (OS=xylem,
 * -DJW_OS_XYLEM), in one table: the input devices behind the Leaf Gamepad, the
 * panel's backlight, the sound outputs, the second card slot and the rumble
 * motor. The code that reads it is shared. Add an entry for a new board; its
 * id, name, screen size and whether it has the LED ring are compile-time facts
 * in platform_id.h.
 *
 * Plain data, with no Linux headers, so every binary and test can use it. */
#ifndef JW_PLATFORM_XYLEM_BOARD_H
#define JW_PLATFORM_XYLEM_BOARD_H

#include "internal/platform/calibration.h"

#include <stdbool.h>
#include <stddef.h>

/* How a board's d-pad arrives. */
typedef enum {
    JW_LEAF_DPAD_BUTTONS,   /* BTN_DPAD_UP/DOWN/LEFT/RIGHT, turned into the hat */
    JW_LEAF_DPAD_HAT,       /* its own ABS_HAT0X/ABS_HAT0Y, passed through */
} jw_leaf_dpad_source;

/* What an input device beside the pad's own is for. Each is grabbed, so that
   nothing else acts on it. */
typedef enum {
    JW_LEAF_SOURCE_STICK,    /* the sticks' axes, where the pad's device has none */
    JW_LEAF_SOURCE_VOLUME,   /* the volume keys, jawakad's: they never reach the pad */
    JW_LEAF_SOURCE_KEYS,     /* keys with no place on the pad: a press is activity
                                (it lights a dark screen) and nothing else */
    JW_LEAF_SOURCE_IGNORED,  /* held and never read */
} jw_leaf_source_role;

typedef struct {
    const char         *name;   /* evdev name; NULL ends the list */
    jw_leaf_source_role role;
} jw_leaf_pad_source;

#define JW_LEAF_PAD_MAX_SOURCES 4

/* The evdev devices (by name) behind the Leaf Gamepad, and how to read them. */
typedef struct {
    const char *pad_name;          /* the device with the buttons */
    const char *power_key_name;
    jw_leaf_pad_source sources[JW_LEAF_PAD_MAX_SOURCES];   /* the devices beside it */
    jw_leaf_dpad_source dpad;
    bool thumbr;                   /* R3 is a real button */
    /* ABS_X/ABS_Y in the board's raw units: the default when there is no
       profile. deadzone covers what the driver lets a resting stick read, and
       is the floor for a profile's; out_min/out_max are the pad's stick
       range. */
    jw_stick_calibration left_stick;
    /* ABS_RX/ABS_RY the same way; loaded=false when there is no right stick,
       and then the axes are dropped. */
    jw_stick_calibration right_stick;
} jw_leaf_pad_board;

/* Stick range after calibration: symmetric, so centre is exactly 0. */
#define JW_LEAF_PAD_STICK_MIN (-32767)
#define JW_LEAF_PAD_STICK_MAX 32767

typedef struct {
    const char *id;                /* the platform id (JW_LEAF_DEVICE_ID) */

    jw_leaf_pad_board pad;

    /* The panel Leaf draws on: its backlight's directory, and the raw values
       0% and 100% stand for. A second panel Leaf doesn't use is blanked with
       it and never lit; NULL when there is none. */
    const char *backlight;
    int         backlight_raw_min, backlight_raw_max;
    const char *unused_backlight;
    /* Its DRM connector, for finding its CRTC where there is more than one;
       NULL where there is only the one. */
    const char *connector;

    /* The headphone jack's input device (SW_HEADPHONE_INSERT), and a shell
       command that prints the jack's ALSA control, for when it's missing. */
    const char *jack_name;
    const char *jack_cmd;
    /* Two PulseAudio sinks, one for each output, which the OS gives these
       names. NULL on a board with one sink, whose output is switched in the
       mixer by the commands below: `route_cmd` before every switch, then the
       speaker's amplifier on or off. */
    const char *speaker_sink, *headphone_sink;
    const char *route_cmd, *speaker_on_cmd, *speaker_off_cmd;

    /* The second slot's SD controller, as its platform device is named. */
    const char *secondary_mmc;

    /* The rumble motor's force-feedback device, by evdev name; NULL when the
       motor isn't one. */
    const char *rumble_name;
} jw_xylem_board;

extern const jw_xylem_board jw_xylem_boards[];
extern const size_t jw_xylem_board_count;

/* The board with this platform id, or NULL. */
const jw_xylem_board *jw_xylem_board_by_id(const char *id);

/* The board this build is for; never NULL. */
const jw_xylem_board *jw_xylem_board_current(void);

#endif /* JW_PLATFORM_XYLEM_BOARD_H */

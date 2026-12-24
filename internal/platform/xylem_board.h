/* What differs between the boards Leaf runs on under xylem, in one table:
 * the input devices behind the Leaf Gamepad, the panel's backlight, the sound
 * outputs, the second card slot, the rumble motor, the touchscreen and the
 * lid. The code that reads it is shared. Add an entry for a new board; its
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

/* The raw values 0% and 100% stand for. What a raw value means is the device
   tree's brightness table, which sysfs shows only by its max_brightness, so a
   range belongs to the table with that max_brightness. gamma_x100 is the
   perceptual exponent * 100 (0 or 100 = linear; 180 = 1.8 power curve). */
typedef struct {
    int max_brightness;
    int raw_min, raw_max;
    int gamma_x100;
} jw_xylem_backlight_range;

#define JW_XYLEM_BACKLIGHT_RANGES 2

typedef struct {
    const char *id;                /* the platform id (JW_LEAF_DEVICE_ID) */

    jw_leaf_pad_board pad;

    /* The panel Leaf draws on: its backlight's directory, and its ranges, one
       per brightness table the board's trees have had (unused entries zero). */
    const char *backlight;
    jw_xylem_backlight_range backlight_ranges[JW_XYLEM_BACKLIGHT_RANGES];
    /* A second panel's backlight, on the same ranges; NULL when there is
       none. While the display runs on one screen nothing draws behind it: it
       goes dark with the screen and is never lit. While it runs on both, it
       is lit when jawakad says something shows there (device_mlp1_xylem.h). */
    const char *second_backlight;
    /* Its DRM connector, for finding its CRTC where there is more than one
       panel; NULL where there is only the one. */
    const char *connector;
    /* The picture programs draw, upright, on a board with an HDMI port: a TV
       shows it pixel for pixel in the middle of its own mode, so that is what a
       capture of the TV is cut to. 0 where there is no port. */
    int picture_width, picture_height;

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
       board has no rumble motor. */
    const char *rumble_name;

    /* The touchscreen, by evdev name; NULL when there is none. Never grabbed
       and never acted on: its touches are the game's or the app's. jawakad
       only watches it, so that a touch counts as someone using the device
       (xylem_touch_watch.h). */
    const char *touch_name;

    /* The lid's switch (SW_LID), by evdev name; NULL on a board that doesn't
       fold shut. Never grabbed. jawakad sleeps when it closes
       (xylem_lid_watch.h). */
    const char *lid_name;

    /* Awake low-battery voltage cutoff in microvolts (off-charger), or <= 0 to
       disable awake voltage power-off until measured under load on hardware.
       Asleep RTC wake checks still enforce JW_XYLEM_LOW_BATTERY_UV. */
    long low_battery_awake_uv;
} jw_xylem_board;

extern const jw_xylem_board jw_xylem_boards[];
extern const size_t jw_xylem_board_count;

/* The board with this platform id, or NULL. */
const jw_xylem_board *jw_xylem_board_by_id(const char *id);

/* The board this build is for; never NULL. */
const jw_xylem_board *jw_xylem_board_current(void);

/* The board's range for a backlight with this max_brightness; the first one
   when none matches or the max couldn't be read (negative). Never NULL. */
const jw_xylem_backlight_range *jw_xylem_board_backlight_range(const jw_xylem_board *board,
                                                               int max_brightness);

/* Convert between user-facing 0-100% and a range's raw sysfs brightness,
   applying the range's gamma_x100 curve when non-linear. */
int jw_xylem_backlight_percent_to_raw(const jw_xylem_backlight_range *r, int percent);
int jw_xylem_backlight_raw_to_percent(const jw_xylem_backlight_range *r, int raw);

#endif /* JW_PLATFORM_XYLEM_BOARD_H */

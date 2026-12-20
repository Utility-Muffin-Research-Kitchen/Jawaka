#include "internal/platform/xylem_board.h"

#include "internal/platform/platform_id.h"

#include <math.h>
#include <string.h>

/* Measured on the units; see umrk-workspace/plans/xylem/utilities.md for each
   board's devices. */
const jw_xylem_board jw_xylem_boards[] = {
    {
        .id = "mlp1",
        .pad = {
            /* Miniloong Pocket 1: ROCKNIX's rocknix-joypad, named by the device
               tree's joypad-name. The tree also lists BTN_THUMBR (GPIO4 A7), but
               the MLP1 has no R3, and its ABS_RX/ABS_RY read SARADC channels 0
               and 1 with no stick behind them. Axes are -1800..1800 with fuzz and
               flat 54, centred at 0, and every unit reaches the full range. */
            .pad_name = "retrogame_joypad",
            .power_key_name = "rk805 pwrkey",
            .sources = {
                { "gpio-keys-vol", JW_LEAF_SOURCE_VOLUME },
            },
            .dpad = JW_LEAF_DPAD_BUTTONS,
            .thumbr = false,
            .left_stick = {
                .loaded = true,
                .x_min = -1800, .x_max = 1800,
                .y_min = -1800, .y_max = 1800,
                .x_zero = 0, .y_zero = 0,
                .deadzone = 54,
                .out_min = JW_LEAF_PAD_STICK_MIN, .out_max = JW_LEAF_PAD_STICK_MAX,
                .radial_clamp = false,
            },
            .right_stick = { .loaded = false },
        },
        /* The usable range measured on stock (raw 56 to 135 of its table; see
           device_mlp1.c) is PWM levels 55 to 123 of 220: the panel shows no
           change above 123. Both tables drive the same PWM (25 us, scaled to
           their top level, 220).
           - Green Genes' tree (ROCKNIX's, xylem beta 1): 141 levels, 80 to
             220, so max_brightness 140. Level 123 is raw 43; its lowest, 80,
             is already stock's raw 86 (38% on stock), so the dark end isn't
             reachable.
             Stock's 56 to 135 here is levels 136 to 215, all past 123, and
             every percent looked the same.
           - Stock's tree: 256 levels, 0 to 220, max_brightness 255. */
        .backlight = "/sys/class/backlight/backlight",
        .backlight_ranges = {
            { .max_brightness = 140, .raw_min = 0, .raw_max = 43, .gamma_x100 = 0 },
            { .max_brightness = 255, .raw_min = 56, .raw_max = 135, .gamma_x100 = 0 },
        },
        /* rk817_ext is card 0 on mainline. The one speaker is fed from the
           codec's headphone outputs, so "Playback Mux" stays HP whatever plays:
           SPK drives a path with nothing on it and gives only hiss. The speaker
           amp is the "Internal Speakers Switch", off while headphones are in. */
        .jack_name = "rk817_ext Headphones",
        .jack_cmd = "amixer -c 0 cget name='Headphones Jack' 2>/dev/null",
        .route_cmd = "amixer -c 0 cset name='Playback Mux' HP >/dev/null 2>&1",
        .speaker_on_cmd = "amixer -c 0 cset name='Internal Speakers Switch' on >/dev/null 2>&1",
        .speaker_off_cmd = "amixer -c 0 cset name='Internal Speakers Switch' off >/dev/null 2>&1",
        /* sdmmc2 (sdmmc1 is the Wi-Fi). */
        .secondary_mmc = "fe000000.mmc",
        .rumble_name = "pwm-vibrator",
        /* Awake voltage cutoff: 3.50 V (2026-12-13 load run at -1.03 to -1.09 A
           stayed at 3.614-3.630 V at 6% and 3.615 V at 5%, idle 3.678 V; 114 mV
           below the 6% load trough and 100 mV above DTS voltage-min-design
           3.40 V). Asleep 90-minute RTC wake checks enforce 3.50 V too. */
        .low_battery_awake_uv = 3500000L,
    },
    {
        .id = "rgdsplus",
        .pad = {
            /* Anbernic RG DS Plus: buttons on gpio-keys, the one stick on
               adc-joystick, each key group a device of its own. The same button
               codes as the MLP1's, the d-pad as four buttons. BTN_THUMBR is
               declared (GPIO2 D3) with no button behind it. All four gpio-keys
               devices share one bus, vendor and product: only the names differ.
               adc-keys-home is the Return key (BTN_BACK). adc-keys-play is the
               headphone jack's mic line, which fires while a plug goes in or
               out and has no button behind it. */
            .pad_name = "gpio-keys-control",
            .power_key_name = "rk805 pwrkey",
            .sources = {
                { "adc-joystick",     JW_LEAF_SOURCE_STICK },
                { "gpio-keys-volume", JW_LEAF_SOURCE_VOLUME },
                { "adc-keys-home",    JW_LEAF_SOURCE_KEYS },
                { "adc-keys-play",    JW_LEAF_SOURCE_IGNORED },
            },
            .dpad = JW_LEAF_DPAD_BUTTONS,
            .thumbr = false,
            /* adc-joystick declares 15..940, X inverted by the driver, fuzz and
               flat 32, polled every 60 ms. The unit reached X 44..840 and Y
               162..894; these are 2% inside that, so a full push reaches the
               pad's full range. At rest it read 426 and 511, wandering by 12:
               the deadzone is the fuzz, which can latch that far off, and the
               wander. The driver turns X round and leaves Y, which reads
               higher as the stick is pushed up: up moved the launcher down
               until Y was turned round here (y_reversed). */
            .left_stick = {
                .loaded = true,
                .x_min = 60, .x_max = 825,
                .y_min = 175, .y_max = 880,
                .x_zero = 426, .y_zero = 511,
                .deadzone = 48,
                .out_min = JW_LEAF_PAD_STICK_MIN, .out_max = JW_LEAF_PAD_STICK_MAX,
                .radial_clamp = false,
                .y_reversed = true,
            },
            .right_stick = { .loaded = false },
        },
        /* The top panel (DSI-2) is backlight1's, the bottom one (DSI-1)
           backlight0's. Measured on burrow: the panels go dark below ~75 of
           1666, and steps look even to the eye along a 1.8 power curve. */
        .backlight = "/sys/class/backlight/backlight1",
        .backlight_ranges = {
            { .max_brightness = 1666, .raw_min = 75, .raw_max = 1666, .gamma_x100 = 180 },
        },
        .second_backlight = "/sys/class/backlight/backlight0",
        .connector = "DSI-2",
        /* Two sound cards, aw88166 (speakers) and rk817hp (headphones). */
        .jack_name = "rk817_hp Headphones",
        .jack_cmd = "amixer -c rk817hp cget name='Headphones Jack' 2>/dev/null",
        .speaker_sink = "leaf_speaker",
        .headphone_sink = "leaf_headphones",
        .secondary_mmc = "fe2c0000.mmc",
        .rumble_name = "pwm-vibrator",
        /* A Goodix GT911 under the bottom panel's glass. */
        .touch_name = "Goodix Capacitive TouchScreen",
        /* A hall sensor in the lower half; it wakes the unit when the lid
           opens (the device tree's wakeup-source). */
        .lid_name = "gpio-keys-hall",
        /* Awake voltage cutoff: 3.35 V (2026-12-13 load run at -1.5 to -1.7 A
           dipped to 3.467 V at 10% and 3.415 V at 6%, while idling down to
           3.089 V at 0%; 65 mV below the worst 6% heavy-load trough). Asleep
           90-minute RTC wake checks enforce JW_XYLEM_LOW_BATTERY_UV (3.50 V). */
        .low_battery_awake_uv = 3350000L,
    },
};
const size_t jw_xylem_board_count = sizeof(jw_xylem_boards) / sizeof(jw_xylem_boards[0]);

const jw_xylem_board *jw_xylem_board_by_id(const char *id) {
    for (size_t i = 0; id && i < jw_xylem_board_count; i++) {
        if (strcmp(jw_xylem_boards[i].id, id) == 0) {
            return &jw_xylem_boards[i];
        }
    }
    return NULL;
}

const jw_xylem_board *jw_xylem_board_current(void) {
    const jw_xylem_board *board = jw_xylem_board_by_id(JW_LEAF_DEVICE_ID);
    return board ? board : &jw_xylem_boards[0];
}

const jw_xylem_backlight_range *jw_xylem_board_backlight_range(const jw_xylem_board *board,
                                                               int max_brightness) {
    if (!board) {
        board = jw_xylem_board_current();
    }
    for (size_t i = 0; max_brightness > 0 && i < JW_XYLEM_BACKLIGHT_RANGES; i++) {
        if (board->backlight_ranges[i].max_brightness == max_brightness) {
            return &board->backlight_ranges[i];
        }
    }
    return &board->backlight_ranges[0];
}

int jw_xylem_backlight_percent_to_raw(const jw_xylem_backlight_range *r, int percent) {
    if (!r) {
        return -1;
    }
    if (percent <= 0) {
        return r->raw_min;
    }
    if (percent >= 100) {
        return r->raw_max;
    }
    int range = r->raw_max - r->raw_min;
    if (range <= 0) {
        return r->raw_min;
    }
    if (r->gamma_x100 > 0 && r->gamma_x100 != 100) {
        double gamma = (double)r->gamma_x100 / 100.0;
        int raw = r->raw_min + (int)ceil((double)range * pow((double)percent / 100.0, gamma) - 1e-9);
        if (raw < r->raw_min) {
            raw = r->raw_min;
        }
        if (raw > r->raw_max) {
            raw = r->raw_max;
        }
        return raw;
    }
    return r->raw_min + (percent * range + 50) / 100;
}

int jw_xylem_backlight_raw_to_percent(const jw_xylem_backlight_range *r, int raw) {
    if (raw < 0 || !r || r->raw_max <= r->raw_min) {
        return -1;
    }
    if (raw <= r->raw_min) {
        return 0;
    }
    if (raw >= r->raw_max) {
        return 100;
    }
    int range = r->raw_max - r->raw_min;
    if (r->gamma_x100 > 0 && r->gamma_x100 != 100) {
        double gamma = (double)r->gamma_x100 / 100.0;
        double norm = (double)(raw - r->raw_min) / (double)range;
        int percent = (int)floor(100.0 * pow(norm, 1.0 / gamma) + 1e-9);
        if (percent < 0) {
            percent = 0;
        }
        if (percent > 100) {
            percent = 100;
        }
        return percent;
    }
    return ((raw - r->raw_min) * 100 + range / 2) / range;
}

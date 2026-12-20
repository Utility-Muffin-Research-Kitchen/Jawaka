/* The Leaf Gamepad on xylem: the board table, the pad's descriptor, the
 * translation from the board's pad, and the xylem stick calibration.
 *
 * Linux hosts only (<linux/input.h>), built by `make xylem-input-tests`. No device is opened: everything here is pure,
 * apart from the profile files, which live in a temp directory. */

#define _GNU_SOURCE

#include "internal/platform/leaf_gamepad.h"
#include "internal/platform/platform_id.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* No <assert.h>: a release-profile build defines NDEBUG. */
static int g_failures;

static void expect(const char *what, bool ok) {
    if (!ok) {
        fprintf(stderr, "leaf-gamepad-test: FAIL %s\n", what);
        g_failures++;
    }
}

static const jw_leaf_pad_board *mlp1(void) { return &jw_xylem_board_by_id("mlp1")->pad; }
static const jw_leaf_pad_board *rgdsplus(void) {
    return &jw_xylem_board_by_id("rgdsplus")->pad;
}

static bool source_is(const jw_leaf_pad_board *board, const char *name,
                      jw_leaf_source_role role) {
    int i = jw_leaf_pad_source_index(board, name);
    return i >= 0 && board->sources[i].role == role;
}

/* Translate one event; returns whether it produced one, *out set if so. */
static bool tr(jw_leaf_pad_state *st, uint16_t type, uint16_t code, int32_t value,
               struct input_event *out) {
    struct input_event in;
    memset(&in, 0, sizeof(in));
    in.type = type;
    in.code = code;
    in.value = value;
    in.input_event_sec = 12;
    in.input_event_usec = 345;
    return jw_leaf_pad_translate(st, &in, out);
}

static bool hat_is(jw_leaf_pad_state *st, uint16_t code, int32_t value,
                   uint16_t want_code, int32_t want_value) {
    struct input_event out;
    return tr(st, EV_KEY, code, value, &out) && out.type == EV_ABS &&
           out.code == want_code && out.value == want_value &&
           out.input_event_sec == 12 && out.input_event_usec == 345;
}

static bool silent(jw_leaf_pad_state *st, uint16_t type, uint16_t code, int32_t value) {
    struct input_event out;
    return !tr(st, type, code, value, &out);
}

static char g_dir[64];

static void write_file(const char *path, const char *text) {
    FILE *fp = fopen(path, "w");
    if (!fp) exit(2);
    fputs(text, fp);
    fclose(fp);
}

static void write_profile(const char *path, int x_min, int x_max, int y_min,
                          int y_max, int center_noise) {
    char json[512];
    snprintf(json, sizeof(json),
             "{ \"version\": 1, \"left\": {"
             " \"x_min\": %d, \"x_max\": %d, \"y_min\": %d, \"y_max\": %d,"
             " \"x_zero\": 0, \"y_zero\": 0, \"center_noise\": %d },"
             " \"derived\": { \"normalized_abs_min\": -32768,"
             " \"normalized_abs_max\": 32767 } }",
             x_min, x_max, y_min, y_max, center_noise);
    write_file(path, json);
}

static void describe_print(const jw_leaf_pad_descriptor *d) {
    printf("descriptor: \"%s\" bus 0x%04x vendor 0x%04x product 0x%04x version 0x%04x\n",
           d->setup.name, d->setup.id.bustype, d->setup.id.vendor,
           d->setup.id.product, d->setup.id.version);
    printf("  keys:");
    for (int i = 0; i < d->key_count; i++) printf(" %u", d->keys[i]);
    printf("\n");
    for (int i = 0; i < d->abs_count; i++) {
        printf("  abs %u: %d..%d fuzz %d flat %d\n", d->abs[i].code,
               d->abs[i].absinfo.minimum, d->abs[i].absinfo.maximum,
               d->abs[i].absinfo.fuzz, d->abs[i].absinfo.flat);
    }
}

int main(void) {
    struct input_event out;

    /* ── board table ── */
    expect("no board by an unknown id", jw_xylem_board_by_id("tg5040") == NULL &&
           jw_xylem_board_by_id("") == NULL && jw_xylem_board_by_id(NULL) == NULL);
    expect("this build's board is in the table",
           strcmp(jw_xylem_board_current()->id, JW_LEAF_DEVICE_ID) == 0);
    for (size_t i = 0; i < jw_xylem_board_count; i++) {
        const jw_xylem_board *b = &jw_xylem_boards[i];
        bool sinks = b->speaker_sink != NULL;
        expect("every board: id, pad, power key, backlight, jack and second card",
               b->id && b->pad.pad_name && b->pad.power_key_name && b->backlight &&
               b->backlight_ranges[0].max_brightness > 0 &&
               b->jack_name && b->secondary_mmc && b->pad.left_stick.loaded);
        for (size_t r = 0; r < JW_XYLEM_BACKLIGHT_RANGES; r++) {
            const jw_xylem_backlight_range *br = &b->backlight_ranges[r];
            expect("every board: each backlight range lies inside its table",
                   br->max_brightness == 0 ||
                   (br->raw_min >= 0 && br->raw_max > br->raw_min &&
                    br->raw_max <= br->max_brightness));
        }
        expect("every board: sinks or mixer commands, never half of one",
               sinks == (b->headphone_sink != NULL) &&
               (sinks || (b->speaker_on_cmd && b->speaker_off_cmd)));
        expect("every board: the Leaf Gamepad is none of its devices",
               !jw_leaf_pad_is_pad(&b->pad, JW_LEAF_PAD_NAME, NULL) &&
               jw_leaf_pad_source_index(&b->pad, JW_LEAF_PAD_NAME) < 0);
        expect("every board: the rumble motor is none of the pad's devices",
               !b->rumble_name ||
               (!jw_leaf_pad_is_pad(&b->pad, b->rumble_name, NULL) &&
                jw_leaf_pad_source_index(&b->pad, b->rumble_name) < 0));
    }
    expect("both boards name pwm-vibrator as their rumble motor",
           jw_xylem_board_by_id("mlp1")->rumble_name != NULL &&
           strcmp(jw_xylem_board_by_id("mlp1")->rumble_name, "pwm-vibrator") == 0 &&
           jw_xylem_board_by_id("rgdsplus")->rumble_name != NULL &&
           strcmp(jw_xylem_board_by_id("rgdsplus")->rumble_name, "pwm-vibrator") == 0);
    /* The MLP1's backlight range follows the tree's brightness table: beta 1's
       (ROCKNIX's, max 140) or stock's (max 255). */
    {
        const jw_xylem_board *m = jw_xylem_board_by_id("mlp1");
        const jw_xylem_backlight_range *r140 = jw_xylem_board_backlight_range(m, 140);
        const jw_xylem_backlight_range *r255 = jw_xylem_board_backlight_range(m, 255);
        expect("mlp1 on Green Genes' table: raw 0 to 43 (PWM levels 80 to 123)",
               r140->raw_min == 0 && r140->raw_max == 43);
        expect("mlp1 on stock's table: stock's raw 56 to 135",
               r255->raw_min == 56 && r255->raw_max == 135);
        expect("mlp1 with an unknown or unreadable table: the first range",
               jw_xylem_board_backlight_range(m, 1000) == r140 &&
               jw_xylem_board_backlight_range(m, -1) == r140 &&
               jw_xylem_board_backlight_range(m, 0) == r140);
        const jw_xylem_backlight_range *ds =
            jw_xylem_board_backlight_range(jw_xylem_board_by_id("rgdsplus"), 1666);
        expect("rgdsplus uses raw 75 to 1666 with 1.8 power curve",
               ds->raw_min == 75 && ds->raw_max == 1666 && ds->gamma_x100 == 180);
        expect("rgdsplus endpoints and midpoint",
               jw_xylem_backlight_percent_to_raw(ds, -5) == 75 &&
               jw_xylem_backlight_percent_to_raw(ds, 0) == 75 &&
               jw_xylem_backlight_percent_to_raw(ds, 50) == 532 &&
               jw_xylem_backlight_percent_to_raw(ds, 100) == 1666 &&
               jw_xylem_backlight_percent_to_raw(ds, 105) == 1666 &&
               jw_xylem_backlight_raw_to_percent(ds, -1) == -1 &&
               jw_xylem_backlight_raw_to_percent(ds, 0) == 0 &&
               jw_xylem_backlight_raw_to_percent(ds, 75) == 0 &&
               jw_xylem_backlight_raw_to_percent(ds, 532) == 50 &&
               jw_xylem_backlight_raw_to_percent(ds, 1666) == 100 &&
               jw_xylem_backlight_raw_to_percent(ds, 2000) == 100);
        {
            bool mono = true;
            bool roundtrip = true;
            int prev = -1;
            for (int p = 0; p <= 100; p++) {
                int raw = jw_xylem_backlight_percent_to_raw(ds, p);
                if (raw <= prev) {
                    mono = false;
                }
                prev = raw;
                if (jw_xylem_backlight_raw_to_percent(ds, raw) != p) {
                    roundtrip = false;
                }
            }
            expect("rgdsplus curve is strictly monotonic across 0..100", mono);
            expect("rgdsplus curve round-trips every integer percent 0..100", roundtrip);
        }
        expect("mlp1 stays linear",
               r140->gamma_x100 == 0 && r255->gamma_x100 == 0 &&
               jw_xylem_backlight_percent_to_raw(r140, 0) == 0 &&
               jw_xylem_backlight_percent_to_raw(r140, 50) == 22 &&
               jw_xylem_backlight_percent_to_raw(r140, 100) == 43 &&
               jw_xylem_backlight_raw_to_percent(r140, 0) == 0 &&
               jw_xylem_backlight_raw_to_percent(r140, 22) == 51 &&
               jw_xylem_backlight_raw_to_percent(r140, 43) == 100 &&
               jw_xylem_backlight_percent_to_raw(r255, 0) == 56 &&
               jw_xylem_backlight_percent_to_raw(r255, 50) == 96 &&
               jw_xylem_backlight_percent_to_raw(r255, 100) == 135 &&
               jw_xylem_backlight_raw_to_percent(r255, 56) == 0 &&
               jw_xylem_backlight_raw_to_percent(r255, 96) == 51 &&
               jw_xylem_backlight_raw_to_percent(r255, 135) == 100);
    }
    expect("mlp1 is found by its pad's name",
           jw_leaf_pad_is_pad(mlp1(), "retrogame_joypad", NULL));
    expect("stock's pad is not a xylem board's",
           !jw_leaf_pad_is_pad(mlp1(), "Loong Gamepad", NULL));
    expect("an override names the board's pad",
           jw_leaf_pad_is_pad(mlp1(), "rocknix-joypad", "rocknix-joypad") &&
           !jw_leaf_pad_is_pad(mlp1(), "retrogame_joypad", "rocknix-joypad"));
    expect("an empty override is no override",
           jw_leaf_pad_is_pad(mlp1(), "retrogame_joypad", ""));
    expect("mlp1 devices", source_is(mlp1(), "gpio-keys-vol", JW_LEAF_SOURCE_VOLUME) &&
           strcmp(mlp1()->power_key_name, "rk805 pwrkey") == 0 &&
           !jw_leaf_pad_has_stick_source(mlp1()) &&
           mlp1()->dpad == JW_LEAF_DPAD_BUTTONS && !mlp1()->thumbr &&
           !mlp1()->right_stick.loaded);

    /* The RG DS Plus: buttons, stick, volume and Return on four devices, told
       apart by name alone. */
    expect("rgdsplus pad", jw_leaf_pad_is_pad(rgdsplus(), "gpio-keys-control", NULL) &&
           !jw_leaf_pad_is_pad(rgdsplus(), "gpio-keys-volume", NULL) &&
           !jw_leaf_pad_is_pad(rgdsplus(), "gpio-keys-hall", NULL) &&
           !jw_leaf_pad_is_pad(rgdsplus(), "retrogame_joypad", NULL));
    expect("rgdsplus sources",
           source_is(rgdsplus(), "adc-joystick", JW_LEAF_SOURCE_STICK) &&
           source_is(rgdsplus(), "gpio-keys-volume", JW_LEAF_SOURCE_VOLUME) &&
           source_is(rgdsplus(), "adc-keys-home", JW_LEAF_SOURCE_KEYS) &&
           source_is(rgdsplus(), "adc-keys-play", JW_LEAF_SOURCE_IGNORED) &&
           jw_leaf_pad_has_stick_source(rgdsplus()));
    expect("rgdsplus: the lid, the touchscreen and the motor are nobody's",
           jw_leaf_pad_source_index(rgdsplus(), "gpio-keys-hall") < 0 &&
           jw_leaf_pad_source_index(rgdsplus(), "Goodix Capacitive TouchScreen") < 0 &&
           jw_leaf_pad_source_index(rgdsplus(), "pwm-vibrator") < 0);
    expect("rgdsplus power key and layout",
           strcmp(rgdsplus()->power_key_name, "rk805 pwrkey") == 0 &&
           rgdsplus()->dpad == JW_LEAF_DPAD_BUTTONS && !rgdsplus()->thumbr &&
           !rgdsplus()->right_stick.loaded);

    /* ── descriptor ── */
    jw_leaf_pad_descriptor d;
    jw_leaf_pad_describe(mlp1(), &d);
    describe_print(&d);
    expect("identity", strcmp(d.setup.name, "Leaf Gamepad") == 0 &&
           d.setup.id.bustype == BUS_VIRTUAL && d.setup.id.vendor == 0x4c46 &&
           d.setup.id.product == 0x0001 && d.setup.id.version == 0x0100 &&
           d.setup.ff_effects_max == 0);
    {
        static const uint16_t want[] = {
            BTN_SOUTH, BTN_EAST, BTN_NORTH, BTN_WEST, BTN_TL, BTN_TR,
            BTN_TL2, BTN_TR2, BTN_SELECT, BTN_START, BTN_MODE, BTN_THUMBL,
        };
        bool ok = d.key_count == 12;
        for (int i = 0; ok && i < 12; i++) ok = d.keys[i] == want[i];
        expect("mlp1: the twelve standard buttons in code order", ok);
    }
    expect("mlp1: sticks then hats",
           d.abs_count == 4 &&
           d.abs[0].code == ABS_X && d.abs[1].code == ABS_Y &&
           d.abs[2].code == ABS_HAT0X && d.abs[3].code == ABS_HAT0Y);
    expect("stick range -32767..32767, no fuzz or flat",
           d.abs[0].absinfo.minimum == -32767 && d.abs[0].absinfo.maximum == 32767 &&
           d.abs[1].absinfo.minimum == -32767 && d.abs[1].absinfo.maximum == 32767 &&
           d.abs[0].absinfo.fuzz == 0 && d.abs[0].absinfo.flat == 0 &&
           d.abs[1].absinfo.fuzz == 0 && d.abs[1].absinfo.flat == 0);
    expect("hat -1..1", d.abs[2].absinfo.minimum == -1 && d.abs[2].absinfo.maximum == 1 &&
           d.abs[3].absinfo.minimum == -1 && d.abs[3].absinfo.maximum == 1);
    expect("mlp1: no R3, right stick or board codes",
           !jw_leaf_pad_has_key(mlp1(), BTN_THUMBR) &&
           !jw_leaf_pad_has_key(mlp1(), BTN_DPAD_UP) &&
           !jw_leaf_pad_has_key(mlp1(), KEY_VOLUMEUP) &&
           !jw_leaf_pad_has_abs(mlp1(), ABS_RX) && !jw_leaf_pad_has_abs(mlp1(), ABS_RY));

    /* The same pad on the RG DS Plus, down to the last bit. */
    {
        jw_leaf_pad_descriptor ds;
        jw_leaf_pad_describe(rgdsplus(), &ds);
        expect("rgdsplus: the MLP1's descriptor", memcmp(&ds, &d, sizeof(d)) == 0);
    }

    /* A board with R3 and a right stick: both appear, after everything
       else, so no standard index moves. */
    jw_leaf_pad_board full = *mlp1();
    full.thumbr = true;
    full.right_stick = full.left_stick;
    jw_leaf_pad_describe(&full, &d);
    expect("R3 is button 12", d.key_count == 13 && d.keys[11] == BTN_THUMBL &&
           d.keys[12] == BTN_THUMBR);
    expect("right stick is axes 2 and 3",
           d.abs_count == 6 && d.abs[2].code == ABS_RX && d.abs[3].code == ABS_RY &&
           d.abs[4].code == ABS_HAT0X && d.abs[5].code == ABS_HAT0Y);

    /* ── translation ── */
    jw_leaf_pad_state st;
    jw_leaf_pad_state_init(&st, mlp1());
    {
        static const uint16_t pass[] = {
            BTN_SOUTH, BTN_EAST, BTN_NORTH, BTN_WEST, BTN_TL, BTN_TR,
            BTN_TL2, BTN_TR2, BTN_SELECT, BTN_START, BTN_MODE, BTN_THUMBL,
            KEY_VOLUMEDOWN, KEY_VOLUMEUP,
        };
        bool ok = true;
        for (size_t i = 0; i < sizeof(pass) / sizeof(pass[0]); i++) {
            for (int v = 0; v <= 2; v++) {
                ok = ok && tr(&st, EV_KEY, pass[i], v, &out) && out.type == EV_KEY &&
                     out.code == pass[i] && out.value == v &&
                     out.input_event_sec == 12 && out.input_event_usec == 345;
            }
        }
        expect("buttons and volume keys pass with their codes", ok);
    }
    expect("R3 is dropped on the MLP1", silent(&st, EV_KEY, BTN_THUMBR, 1) &&
           silent(&st, EV_KEY, BTN_THUMBR, 0));
    expect("other keys are dropped", silent(&st, EV_KEY, KEY_UP, 1) &&
           silent(&st, EV_KEY, BTN_TRIGGER_HAPPY1, 1));
    expect("the stick passes raw",
           tr(&st, EV_ABS, ABS_X, -1234, &out) && out.code == ABS_X && out.value == -1234 &&
           tr(&st, EV_ABS, ABS_Y, 1800, &out) && out.code == ABS_Y && out.value == 1800);
    expect("RX/RY are dropped", silent(&st, EV_ABS, ABS_RX, 900) &&
           silent(&st, EV_ABS, ABS_RY, -900));
    expect("a board hat is dropped when the d-pad is buttons",
           silent(&st, EV_ABS, ABS_HAT0X, 1));
    expect("SYN passes", tr(&st, EV_SYN, SYN_REPORT, 0, &out) && out.type == EV_SYN &&
           tr(&st, EV_SYN, SYN_DROPPED, 0, &out) && out.code == SYN_DROPPED);
    expect("other types are dropped", silent(&st, EV_MSC, MSC_SCAN, 7) &&
           silent(&st, EV_FF, 0, 1));

    /* D-pad: one direction at a time. */
    expect("up", hat_is(&st, BTN_DPAD_UP, 1, ABS_HAT0Y, -1));
    expect("up released", hat_is(&st, BTN_DPAD_UP, 0, ABS_HAT0Y, 0));
    expect("down", hat_is(&st, BTN_DPAD_DOWN, 1, ABS_HAT0Y, 1));
    expect("down released", hat_is(&st, BTN_DPAD_DOWN, 0, ABS_HAT0Y, 0));
    expect("left", hat_is(&st, BTN_DPAD_LEFT, 1, ABS_HAT0X, -1));
    expect("left released", hat_is(&st, BTN_DPAD_LEFT, 0, ABS_HAT0X, 0));
    expect("right", hat_is(&st, BTN_DPAD_RIGHT, 1, ABS_HAT0X, 1));
    expect("right released", hat_is(&st, BTN_DPAD_RIGHT, 0, ABS_HAT0X, 0));

    /* Opposite directions overlapping, released in both orders. */
    expect("up, then down wins", hat_is(&st, BTN_DPAD_UP, 1, ABS_HAT0Y, -1) &&
           hat_is(&st, BTN_DPAD_DOWN, 1, ABS_HAT0Y, 1));
    expect("releasing the loser keeps the winner", silent(&st, EV_KEY, BTN_DPAD_UP, 0));
    expect("releasing the winner centres", hat_is(&st, BTN_DPAD_DOWN, 0, ABS_HAT0Y, 0));
    expect("left, then right wins", hat_is(&st, BTN_DPAD_LEFT, 1, ABS_HAT0X, -1) &&
           hat_is(&st, BTN_DPAD_RIGHT, 1, ABS_HAT0X, 1));
    expect("releasing the winner hands back to the one still held",
           hat_is(&st, BTN_DPAD_RIGHT, 0, ABS_HAT0X, -1));
    expect("and then centres", hat_is(&st, BTN_DPAD_LEFT, 0, ABS_HAT0X, 0));

    /* A repeat is not a press: it must not take the hat back. */
    expect("down, then up wins", hat_is(&st, BTN_DPAD_DOWN, 1, ABS_HAT0Y, 1) &&
           hat_is(&st, BTN_DPAD_UP, 1, ABS_HAT0Y, -1));
    expect("a repeat of the loser changes nothing", silent(&st, EV_KEY, BTN_DPAD_DOWN, 2));
    expect("the winner still holds", hat_is(&st, BTN_DPAD_UP, 0, ABS_HAT0Y, 1) &&
           hat_is(&st, BTN_DPAD_DOWN, 0, ABS_HAT0Y, 0));
    expect("a stray release changes nothing", silent(&st, EV_KEY, BTN_DPAD_DOWN, 0));

    /* Diagonals: the two axes are independent. */
    expect("up-right", hat_is(&st, BTN_DPAD_UP, 1, ABS_HAT0Y, -1) &&
           hat_is(&st, BTN_DPAD_RIGHT, 1, ABS_HAT0X, 1) &&
           hat_is(&st, BTN_DPAD_UP, 0, ABS_HAT0Y, 0) &&
           hat_is(&st, BTN_DPAD_RIGHT, 0, ABS_HAT0X, 0));

    /* ── resync ── */
    {
        unsigned char keys[(KEY_MAX + 8) / 8];
        memset(keys, 0, sizeof(keys));
        int set[] = { BTN_DPAD_UP, BTN_DPAD_LEFT, BTN_THUMBR, BTN_EAST, KEY_VOLUMEUP, KEY_UP };
        for (size_t i = 0; i < sizeof(set) / sizeof(set[0]); i++)
            keys[set[i] / 8] |= (unsigned char)(1u << (set[i] % 8));
        jw_leaf_pad_state_init(&st, mlp1());
        jw_leaf_pad_resync(&st, keys, sizeof(keys));
#define KEY_SET(c) ((keys[(c) / 8] & (1u << ((c) % 8))) != 0)
        expect("resync reads the hat", jw_leaf_pad_hat(&st, ABS_HAT0X) == -1 &&
               jw_leaf_pad_hat(&st, ABS_HAT0Y) == -1 && jw_leaf_pad_hat(&st, ABS_X) == 0);
        expect("resync keeps the pad's keys and the volume keys",
               KEY_SET(BTN_EAST) && KEY_SET(KEY_VOLUMEUP));
        expect("resync drops the board's own codes",
               !KEY_SET(BTN_DPAD_UP) && !KEY_SET(BTN_DPAD_LEFT) &&
               !KEY_SET(BTN_THUMBR) && !KEY_SET(KEY_UP));
        expect("after a resync, releases centre the hat",
               hat_is(&st, BTN_DPAD_UP, 0, ABS_HAT0Y, 0) &&
               hat_is(&st, BTN_DPAD_LEFT, 0, ABS_HAT0X, 0));

        /* Both directions down: the last press seen still wins; with none
           seen the hat reads centred. */
        expect("down seen", hat_is(&st, BTN_DPAD_DOWN, 1, ABS_HAT0Y, 1));
        memset(keys, 0, sizeof(keys));
        keys[BTN_DPAD_UP / 8] |= (unsigned char)(1u << (BTN_DPAD_UP % 8));
        keys[BTN_DPAD_DOWN / 8] |= (unsigned char)(1u << (BTN_DPAD_DOWN % 8));
        jw_leaf_pad_resync(&st, keys, sizeof(keys));
        expect("both held, down last", jw_leaf_pad_hat(&st, ABS_HAT0Y) == 1);
        jw_leaf_pad_state_init(&st, mlp1());
        keys[BTN_DPAD_UP / 8] |= (unsigned char)(1u << (BTN_DPAD_UP % 8));
        keys[BTN_DPAD_DOWN / 8] |= (unsigned char)(1u << (BTN_DPAD_DOWN % 8));
        jw_leaf_pad_resync(&st, keys, sizeof(keys));
        expect("both held, order unknown", jw_leaf_pad_hat(&st, ABS_HAT0Y) == 0);
        expect("then a release resolves it", hat_is(&st, BTN_DPAD_UP, 0, ABS_HAT0Y, 1));
#undef KEY_SET
    }

    /* A board whose d-pad is already a hat passes it through. */
    {
        jw_leaf_pad_board hat_board = *mlp1();
        hat_board.dpad = JW_LEAF_DPAD_HAT;
        jw_leaf_pad_state_init(&st, &hat_board);
        expect("a board hat passes", tr(&st, EV_ABS, ABS_HAT0X, -1, &out) &&
               out.code == ABS_HAT0X && out.value == -1);
        expect("d-pad buttons are dropped on a hat board",
               silent(&st, EV_KEY, BTN_DPAD_UP, 1));
    }

    /* ── the RG DS Plus ── */
    jw_leaf_pad_state_init(&st, rgdsplus());
    {
        /* gpio-keys-control's codes (utilities.md): MENU, the Anbernic-logo
           button, is BTN_MODE; R3 is declared with nothing behind it. */
        static const uint16_t pass[] = {
            BTN_SOUTH, BTN_EAST, BTN_NORTH, BTN_WEST, BTN_TL, BTN_TR,
            BTN_TL2, BTN_TR2, BTN_SELECT, BTN_START, BTN_MODE, BTN_THUMBL,
        };
        bool ok = true;
        for (size_t i = 0; i < sizeof(pass) / sizeof(pass[0]); i++) {
            ok = ok && tr(&st, EV_KEY, pass[i], 1, &out) && out.code == pass[i];
        }
        expect("rgdsplus buttons pass with their codes", ok);
    }
    expect("rgdsplus R3 and Return never reach the pad",
           silent(&st, EV_KEY, BTN_THUMBR, 1) && silent(&st, EV_KEY, BTN_BACK, 1) &&
           silent(&st, EV_KEY, KEY_PLAYPAUSE, 1));
    expect("rgdsplus d-pad is the hat", hat_is(&st, BTN_DPAD_UP, 1, ABS_HAT0Y, -1) &&
           hat_is(&st, BTN_DPAD_RIGHT, 1, ABS_HAT0X, 1) &&
           hat_is(&st, BTN_DPAD_UP, 0, ABS_HAT0Y, 0) &&
           hat_is(&st, BTN_DPAD_RIGHT, 0, ABS_HAT0X, 0));
    {
        struct input_event in;
        memset(&in, 0, sizeof(in));
        in.type = EV_ABS;
        in.code = ABS_X;
        in.value = 426;
        in.input_event_sec = 12;
        expect("its stick device gives the stick raw",
               jw_leaf_pad_translate_stick(rgdsplus(), &in, &out) && out.type == EV_ABS &&
               out.code == ABS_X && out.value == 426 && out.input_event_sec == 12);
        in.code = ABS_RX;
        expect("and no right stick", !jw_leaf_pad_translate_stick(rgdsplus(), &in, &out));
        in.code = ABS_HAT0X;
        expect("or hat", !jw_leaf_pad_translate_stick(rgdsplus(), &in, &out));
        in.type = EV_KEY;
        in.code = BTN_SOUTH;
        expect("or buttons", !jw_leaf_pad_translate_stick(rgdsplus(), &in, &out));
        in.type = EV_SYN;
        in.code = SYN_REPORT;
        expect("but its frames", jw_leaf_pad_translate_stick(rgdsplus(), &in, &out));
    }
    {
        /* Its centre is nowhere near the middle of its range, and a full push
           each way reaches the pad's full range. */
        const jw_stick_calibration *c = &rgdsplus()->left_stick;
        expect("rgdsplus stick: full throw",
               jw_calibration_axis(c, true, 840) == 32767 &&
               jw_calibration_axis(c, true, 44) == -32767);
        /* Its Y reads higher as the stick goes up, and up is negative on the
           pad: the high end is the pad's minimum. */
        expect("rgdsplus stick: up is the pad's up",
               c->y_reversed &&
               jw_calibration_axis(c, false, 894) == -32767 &&
               jw_calibration_axis(c, false, 162) == 32767);
        bool rest = true;
        for (int v = -44; v <= 44; v++)
            rest = rest && jw_calibration_axis(c, true, 426 + v) == 0 &&
                   jw_calibration_axis(c, false, 511 + v) == 0;
        expect("rgdsplus stick: at rest, fuzz and wander read 0", rest);
        expect("rgdsplus stick: the ramp starts at the deadzone",
               jw_calibration_axis(c, true, 426 + 49) > 0 &&
               jw_calibration_axis(c, true, 426 + 49) < 200 &&
               jw_calibration_axis(c, false, 511 - 49) > 0 &&
               jw_calibration_axis(c, false, 511 + 49) < 0);
        expect("the MLP1's stick is as it reads", !mlp1()->left_stick.y_reversed &&
               jw_calibration_axis(&mlp1()->left_stick, false, 1800) == 32767);
    }

    /* ── calibration ── */
    const jw_stick_calibration *board = &mlp1()->left_stick;
    jw_stick_calibration cal = *board;
    expect("default: full throw at the driver's range",
           jw_calibration_axis(&cal, true, 1800) == 32767 &&
           jw_calibration_axis(&cal, true, -1800) == -32767 &&
           jw_calibration_axis(&cal, false, 1800) == 32767 &&
           jw_calibration_axis(&cal, false, -1800) == -32767);
    {
        /* The input core's fuzz (54) can leave a released stick anywhere
           strictly inside +/-54. */
        bool rest = true;
        for (int v = -54; v <= 54; v++)
            rest = rest && jw_calibration_axis(&cal, true, v) == 0 &&
                   jw_calibration_axis(&cal, false, v) == 0;
        expect("default: the driver's flat reads 0", rest);
    }
    expect("default: the ramp starts just past the flat",
           jw_calibration_axis(&cal, true, 55) > 0 &&
           jw_calibration_axis(&cal, true, 55) < 100 &&
           jw_calibration_axis(&cal, true, -55) < 0);
    expect("default: half throw is about half",
           jw_calibration_axis(&cal, true, 927) > 16000 &&
           jw_calibration_axis(&cal, true, 927) < 16800);

    snprintf(g_dir, sizeof(g_dir), "/tmp/leaf-gamepad-test-XXXXXX");
    if (!mkdtemp(g_dir)) exit(2);
    char input_dir[128], stock_path[192], leaf_path[192];
    snprintf(input_dir, sizeof(input_dir), "%s/input", g_dir);
    snprintf(stock_path, sizeof(stock_path), "%s/loong-gamepad-calibration.json", input_dir);
    snprintf(leaf_path, sizeof(leaf_path), "%s/leaf-gamepad-calibration.json", input_dir);
    if (mkdir(input_dir, 0700) != 0) exit(2);
    unsetenv("JAWAKA_STICK_CAL_PROFILE");
    setenv("USERDATA_PATH", g_dir, 1);

    expect("no profile", !jw_calibration_load_board(&cal, board) && !cal.loaded);

    /* Stock's profile in the same userdata is never read on xylem. */
    write_profile(stock_path, -21180, 23256, -21765, 25056, 1800);
    expect("stock's profile file is not xylem's", !jw_calibration_load_board(&cal, board));

    /* Nor is a stock profile handed in by path: it is off this stick's scale. */
    setenv("JAWAKA_STICK_CAL_PROFILE", stock_path, 1);
    expect("a stock profile is ignored", !jw_calibration_load_board(&cal, board) &&
           !cal.loaded);
    unsetenv("JAWAKA_STICK_CAL_PROFILE");

    /* A xylem profile: the deadzone floor is the board's 54, not stock's
       1800, and the output range is the pad's whatever the profile says. */
    write_profile(leaf_path, -1700, 1750, -1720, 1790, 0);
    expect("a xylem profile loads", jw_calibration_load_board(&cal, board) && cal.loaded);
    expect("its deadzone floor is the driver's flat", cal.deadzone == 54);
    expect("its output range is the pad's", cal.out_min == -32767 && cal.out_max == 32767);
    expect("its extents are used", cal.x_min == -1700 && cal.x_max == 1750 &&
           jw_calibration_axis(&cal, true, 1750) == 32767 &&
           jw_calibration_axis(&cal, true, -1700) == -32767 &&
           jw_calibration_axis(&cal, true, 54) == 0);

    write_profile(leaf_path, -1700, 1750, -1720, 1790, 120);
    expect("a larger measured noise is kept", jw_calibration_load_board(&cal, board) &&
           cal.deadzone == 120);

    write_profile(leaf_path, -2400, 2600, -2000, 2100, 0);
    expect("more reach than the default still loads",
           jw_calibration_load_board(&cal, board));
    write_profile(leaf_path, -1700, 1750, -1720, 3700, 0);
    expect("beyond twice the board's extents is ignored",
           !jw_calibration_load_board(&cal, board));

    /* The RG DS Plus's scale is not centred on 0: a profile of a unit with a
       little more reach than the table's, and its own rest, is on it. */
    write_file(leaf_path, "{ \"version\": 1, \"left\": { \"x_min\": 44, \"x_max\": 840,"
               " \"y_min\": 162, \"y_max\": 894, \"x_zero\": 440, \"y_zero\": 500,"
               " \"center_noise\": 12 } }");
    expect("an rgdsplus profile loads",
           jw_calibration_load_board(&cal, &rgdsplus()->left_stick) &&
           cal.x_min == 44 && cal.x_zero == 440 && cal.deadzone == 48 &&
           jw_calibration_axis(&cal, true, 440) == 0 &&
           jw_calibration_axis(&cal, true, 840) == 32767);
    expect("and keeps the way the board's Y runs: a profile doesn't say which way is up",
           cal.y_reversed && jw_calibration_axis(&cal, false, 894) == -32767 &&
           jw_calibration_axis(&cal, false, 162) == 32767);
    write_profile(leaf_path, -1700, 1750, -1720, 1790, 0);
    expect("but not the MLP1's",
           !jw_calibration_load_board(&cal, &rgdsplus()->left_stick));

    unlink(stock_path);
    unlink(leaf_path);
    rmdir(input_dir);
    rmdir(g_dir);

    if (g_failures) {
        fprintf(stderr, "leaf-gamepad-test: %d failure(s)\n", g_failures);
        return 1;
    }
    puts("leaf gamepad tests passed");
    return 0;
}

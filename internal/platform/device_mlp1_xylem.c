/* The Leaf device backend's xylem side; see device_mlp1_xylem.h. */
#include "internal/platform/device_mlp1_xylem.h"

#include "internal/core/log.h"
#include "internal/platform/aw20036_i2c.h"
#include "internal/platform/platform_id.h"
#include "internal/platform/power_supply_sysfs.h"
#include "internal/platform/xylem_bt_audio.h"
#include "internal/platform/xylem_display.h"
#include "internal/platform/xylem_radio.h"

#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <limits.h>
#include <linux/input.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* Without the device, look for it again this often rather than on every pass
   of the daemon loop, which asks for the fd each time. */
#define JW_XYLEM_JACK_RESCAN_MS 5000LL
/* A route PulseAudio refused (it may start after jawakad) is tried again this
   often. */
#ifndef JW_XYLEM_ROUTE_RETRY_MS
#define JW_XYLEM_ROUTE_RETRY_MS 2000LL
#endif
/* How long a sleep waits for the TV's picture to be off: the OS takes well
   under 100 ms, and gives up after 1 s. */
#define JW_XYLEM_PICTURE_OFF_MS 1000
/* PulseAudio, 3 s at most: a stuck one would otherwise hold each call for
   libpulse's 30 s (xylem 2026-12-20). KILL, since pactl takes a TERM like
   Ctrl-C and exits 0 with nothing done. */
#define JW_XYLEM_PACTL "timeout -s KILL 3 pactl"
#define JW_XYLEM_PACTL_SH "pactl() { timeout -s KILL 3 pactl \"$@\"; }; "

static long long jw__xylem_monotonic_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (long long)ts.tv_sec * 1000LL + (long long)(ts.tv_nsec / 1000000L);
}

static int jw__xylem_shell(const char *cmd) {
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
        _exit(127);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) return -1;
    }
    return WIFEXITED(status) && WEXITSTATUS(status) == 0 ? 0 : -1;
}

static int jw__xylem_write_int(const char *path, int value) {
    FILE *fp = fopen(path, "w");
    if (!fp) {
        return -1;
    }
    int rc = fprintf(fp, "%d\n", value) > 0 ? 0 : -1;
    if (fclose(fp) != 0) {
        rc = -1;
    }
    return rc;
}

/* ── Backlight ──────────────────────────────────────────────────────────── */

static int jw__xylem_backlight_write(const char *dir, const char *attr, int value) {
    char path[128];
    snprintf(path, sizeof(path), "%s/%s", dir, attr);
    return jw__xylem_write_int(path, value);
}

const char *jw_mlp1_xylem_backlight(const char *attr) {
    static _Thread_local char path[128];
    snprintf(path, sizeof(path), "%s/%s", jw_xylem_board_current()->backlight, attr);
    return path;
}

/* The second panel: whether something shows there (jawakad's word, and never
   so while the display runs on one screen), and whether the screen is
   blanked. Set from jawakad's loop, read by its threads. */
static atomic_bool s_second_panel_shows;
static atomic_bool s_screen_blanked;

static int jw__xylem_backlight_read(const char *dir, const char *attr) {
    char path[128];
    snprintf(path, sizeof(path), "%s/%s", dir, attr);
    FILE *fp = fopen(path, "re");
    if (!fp) {
        return -1;
    }
    int value = -1;
    if (fscanf(fp, "%d", &value) != 1) {
        value = -1;
    }
    fclose(fp);
    return value;
}

/* Lit at the first panel's level, or dark. */
static void jw__xylem_second_panel_light(const jw_xylem_board *board, bool lit) {
    if (lit) {
        int raw = jw__xylem_backlight_read(board->backlight, "brightness");
        if (raw > 0) {
            (void)jw__xylem_backlight_write(board->second_backlight, "brightness", raw);
        }
    }
    if (jw__xylem_backlight_write(board->second_backlight, "bl_power", lit ? 0 : 4) != 0) {
        jw_log_warn("platform: second panel's backlight %s failed: %s",
                    lit ? "on" : "off", strerror(errno));
    }
}

int jw_mlp1_xylem_panel_power(const char *backlight_dir, bool blank) {
    bool dark = blank || jw_xylem_display_tv_alone();
    return jw__xylem_backlight_write(backlight_dir, "bl_power", dark ? 4 : 0);
}

/* The panels' part of a blank. */
static int jw__xylem_backlights_blank(bool blank) {
    /* FB_BLANK: 0 unblank, 4 powerdown. A second panel goes dark with the
       screen. It is lit again only when something shows there: with nothing
       drawn, there is no picture behind its backlight. */
    const jw_xylem_board *board = jw_xylem_board_current();
    if (board->second_backlight) {
        if (blank || !atomic_load(&s_second_panel_shows)) {
            (void)jw__xylem_backlight_write(board->second_backlight, "bl_power", 4);
        } else {
            jw__xylem_second_panel_light(board, true);
        }
    }
    return jw_mlp1_xylem_panel_power(board->backlight, blank);
}

int jw_mlp1_xylem_blank(bool blank) {
    atomic_store(&s_screen_blanked, blank);
    int rc = jw__xylem_backlights_blank(blank);
    int saved_errno = errno;
    jw_xylem_display_set_picture(!blank);
    errno = saved_errno;
    return rc;
}

void jw_mlp1_xylem_follow_tv(void) {
    static bool was_alone;
    bool alone = jw_xylem_display_tv_alone();
    bool blanked = atomic_load(&s_screen_blanked);
    /* The kernel lights a panel's backlight when it turns the panel on, which
       it may do after the screen went dark again. */
    bool lit_by_kernel = (alone || blanked) &&
        jw__xylem_backlight_read(jw_xylem_board_current()->backlight, "bl_power") == 0;
    if (alone == was_alone && !lit_by_kernel) {
        return;
    }
    if (alone != was_alone) {
        was_alone = alone;
        jw_log_info("display: %s", alone ? "the TV has the picture, the panel is off"
                                         : "the panel has the picture again");
    }
    if (jw__xylem_backlights_blank(blanked) != 0) {
        jw_log_warn("platform: backlight after a TV change failed: %s", strerror(errno));
    }
}

void jw_mlp1_xylem_second_panel(bool shows) {
    const jw_xylem_board *board = jw_xylem_board_current();
    if (!board->second_backlight) {
        return;
    }
    atomic_store(&s_second_panel_shows, shows);
    jw__xylem_second_panel_light(board, shows && !atomic_load(&s_screen_blanked));
}

void jw_mlp1_xylem_second_panel_level(int raw) {
    const jw_xylem_board *board = jw_xylem_board_current();
    if (board->second_backlight && raw > 0 && atomic_load(&s_second_panel_shows)) {
        (void)jw__xylem_backlight_write(board->second_backlight, "brightness", raw);
    }
}

/* ── Power supplies ─────────────────────────────────────────────────────── */

static char s_xylem_battery_dir[JW_POWER_SUPPLY_PATH_MAX];

void jw_mlp1_xylem_get_power_status(jw_platform_status *out) {
    if (!out) {
        return;
    }
    int capacity = jw_power_supply_battery_capacity(s_xylem_battery_dir);
    if (capacity >= 0) {
        out->battery_percent = capacity;
    }
    int online = jw_power_supply_charger_online();
    if (online >= 0) {
        out->charging = online;
    }
}

/* ── Actions ────────────────────────────────────────────────────────────── */

bool jw_mlp1_xylem_action_unsupported(jw_platform_action action) {
    switch (action) {
        /* jawakad owns idle sleep directly; there is no separate power daemon
           auto-sleep timer to configure. */
        case JW_PLATFORM_ACTION_SET_AUTO_SLEEP:
            return true;
        default:
            return false;
    }
}

/* ── Audio ──────────────────────────────────────────────────────────────── */

/* The jack's input device, opened once by name. -2 = not probed yet (or due a
   rescan), -1 = absent until s_xylem_jack_rescan_at_ms. */
static int s_xylem_jack_fd = -2;
static int s_xylem_jack_state = -1;   /* 1 plugged, 0 unplugged, -1 unknown */
static long long s_xylem_jack_rescan_at_ms = 0;
/* The route last applied, so status polls cost no amixer fork. */
static jw_platform_audio_output s_xylem_route = JW_PLATFORM_AUDIO_OUTPUT_UNKNOWN;
/* A board whose speaker and jack share one sink: another output's may be the
   default, so the way back has to name that one again. */
static bool s_xylem_own_sink_left = false;
/* The levels as jawakad keeps them: a TV has its own, full until it is turned
   down (a TV has a volume too), the others share one. -1 until jawakad tells
   them, which is after the first route: a jawakad that starts again with a game
   on the TV leaves that one as loud as it is. */
static int s_xylem_tv_level = -1;
static int s_xylem_level = -1;

static void jw__xylem_jack_close(void) {
    if (s_xylem_jack_fd >= 0) {
        close(s_xylem_jack_fd);
    }
    s_xylem_jack_fd = -2;
    s_xylem_jack_state = -1;
}

/* Re-read the switch: on open, after SYN_DROPPED, and on reconcile (a wake,
   where events may have been lost). */
static void jw__xylem_jack_resync(void) {
    if (s_xylem_jack_fd < 0) {
        return;
    }
    unsigned long bits[2] = {0};   /* SW_HEADPHONE_INSERT (2) lives in word 0 */
    if (ioctl(s_xylem_jack_fd, EVIOCGSW(sizeof(bits)), bits) < 0) {
        jw__xylem_jack_close();
        return;
    }
    s_xylem_jack_state = (bits[0] >> SW_HEADPHONE_INSERT) & 1UL ? 1 : 0;
}

int jw_mlp1_xylem_jack_fd(void) {
    if (s_xylem_jack_fd >= 0) {
        return s_xylem_jack_fd;
    }
    long long now = jw__xylem_monotonic_ms();
    if (s_xylem_jack_fd == -1 && now < s_xylem_jack_rescan_at_ms) {
        return -1;
    }
    for (int i = 0; i < 32; i++) {
        char path[32];
        snprintf(path, sizeof(path), "/dev/input/event%d", i);
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) {
            continue;
        }
        char name[128] = {0};
        if (ioctl(fd, EVIOCGNAME(sizeof(name)), name) >= 0 &&
            strstr(name, jw_xylem_board_current()->jack_name)) {
            s_xylem_jack_fd = fd;
            jw__xylem_jack_resync();
            if (s_xylem_jack_fd >= 0) {
                jw_log_info("audio: headphone jack is %s (%s)", path, name);
            }
            return s_xylem_jack_fd;
        }
        close(fd);
    }
    /* The codec's input device can appear after jawakad starts. */
    s_xylem_jack_fd = -1;
    s_xylem_jack_rescan_at_ms = now + JW_XYLEM_JACK_RESCAN_MS;
    return -1;
}

/* 1 plugged, 0 unplugged, -1 no device. Drains the queued switch events. */
static int jw__xylem_jack_state(void) {
    int fd = jw_mlp1_xylem_jack_fd();
    if (fd < 0) {
        return -1;
    }
    struct input_event ev;
    for (;;) {
        ssize_t got = read(fd, &ev, sizeof(ev));
        if (got == (ssize_t)sizeof(ev)) {
            if (ev.type == EV_SW && ev.code == SW_HEADPHONE_INSERT) {
                s_xylem_jack_state = ev.value ? 1 : 0;
            } else if (ev.type == EV_SYN && ev.code == SYN_DROPPED) {
                jw__xylem_jack_resync();
                if (s_xylem_jack_fd < 0) {
                    return -1;
                }
            }
            continue;
        }
        if (got < 0 && errno == EINTR) {
            continue;
        }
        if (got < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            break;
        }
        /* ENODEV or a short read: the node went stale. */
        jw__xylem_jack_close();
        return -1;
    }
    return s_xylem_jack_state;
}

/* The ALSA "Headphones Jack" control, for when the input device is missing.
   Its value line reads ": values=on" or "=off". */
static bool jw__xylem_jack_amixer(void) {
    FILE *fp = popen(jw_xylem_board_current()->jack_cmd, "r");
    if (!fp) {
        return false;
    }
    char line[256];
    bool present = false;
    while (fgets(line, sizeof(line), fp)) {
        const char *v = strstr(line, ": values=");
        if (v) {
            v += strlen(": values=");
            present = strncmp(v, "on", 2) == 0 || v[0] == '1';
            break;
        }
    }
    pclose(fp);
    return present;
}

static bool jw__xylem_headphones_in(void) {
    int state = jw__xylem_jack_state();
    return state >= 0 ? state == 1 : jw__xylem_jack_amixer();
}

/* A USB sound card (USB-C headphones, a DAC) plays through the sink the OS
   names leaf_usb while the card is plugged in. Its card is in
   /proc/asound/cards as "USB-Audio", behind the card's number: a file read,
   cheap enough for every tick. A USB microphone or webcam is there too, with
   nothing to play on and no leaf_usb: only a card with a playback device
   counts. The sink may come a moment after the card; routing to it before then
   fails and the retry tick tries again. */
#define JW_XYLEM_USB_SINK "leaf_usb"
#ifndef JW_XYLEM_ASOUND_CARDS
#define JW_XYLEM_ASOUND_CARDS "/proc/asound/cards"
#endif
#ifndef JW_XYLEM_SND_DIR
#define JW_XYLEM_SND_DIR "/dev/snd"
#endif

static bool jw__xylem_usb_audio_present(void) {
    FILE *fp = fopen(JW_XYLEM_ASOUND_CARDS, "re");
    if (!fp) {
        return false;
    }
    char line[256];
    bool present = false;
    while (fgets(line, sizeof(line), fp)) {
        int card = -1;
        if (!strstr(line, ": USB-Audio - ") || sscanf(line, "%d", &card) != 1) {
            continue;
        }
        char pcm[256];
        snprintf(pcm, sizeof(pcm), "%s/pcmC%dD0p", JW_XYLEM_SND_DIR, card);
        if (access(pcm, F_OK) == 0) {
            present = true;
            break;
        }
    }
    fclose(fp);
    return present;
}

/* A TV that plays sound has the sink leaf_hdmi for as long as it shows the
   picture, and the OS says so in this file: "leaf_hdmi", else "off". */
#define JW_XYLEM_TV_SINK "leaf_hdmi"
#ifndef JW_XYLEM_TV_AUDIO_FILE
#define JW_XYLEM_TV_AUDIO_FILE "/run/xylem/display/hdmi-audio"
#endif

static bool jw__xylem_tv_audio_present(void) {
    FILE *fp = fopen(JW_XYLEM_TV_AUDIO_FILE, "re");
    if (!fp) {
        return false;
    }
    char line[32] = "";
    bool present = fgets(line, sizeof(line), fp) != NULL;
    fclose(fp);
    line[strcspn(line, "\r\n")] = '\0';
    return present && strcmp(line, JW_XYLEM_TV_SINK) == 0;
}

/* USB-C headphones have no power in a sleep on a board whose one USB port can
   be a computer's too (the MLP1), and take a few seconds to come back after it:
   3.5 s for a Logitech G430. PulseAudio plays on the board's own sink
   meanwhile. Its speaker stays off from before the sleep until they are back,
   or for JW_XYLEM_USB_BACK_MS after the wake, so that a game doesn't go on out
   loud. Nothing to do where the mixer doesn't switch the speaker. */
#ifndef JW_XYLEM_USB_BACK_MS
#define JW_XYLEM_USB_BACK_MS 5000LL
#endif
static bool s_xylem_speaker_held = false;
static long long s_xylem_speaker_held_until_ms = 0;   /* 0: not awake yet */

static void jw__xylem_hold_speaker(void) {
    const jw_xylem_board *board = jw_xylem_board_current();
    if (s_xylem_route != JW_PLATFORM_AUDIO_OUTPUT_USB || !board->speaker_off_cmd) {
        return;
    }
    s_xylem_speaker_held = true;
    s_xylem_speaker_held_until_ms = 0;
    if (jw__xylem_shell(board->speaker_off_cmd) != 0) {
        jw_log_warn("audio: could not turn the internal speaker off for the sleep");
    }
}

static void jw__xylem_hold_speaker_awake(void) {
    if (s_xylem_speaker_held) {
        s_xylem_speaker_held_until_ms = jw__xylem_monotonic_ms() + JW_XYLEM_USB_BACK_MS;
    }
}

/* Not back in time: pulled out in the sleep, most likely. */
static void jw__xylem_hold_speaker_tick(void) {
    if (!s_xylem_speaker_held || s_xylem_speaker_held_until_ms == 0 ||
        jw__xylem_monotonic_ms() < s_xylem_speaker_held_until_ms) {
        return;
    }
    s_xylem_speaker_held = false;
    if (s_xylem_route == JW_PLATFORM_AUDIO_OUTPUT_SPEAKER) {
        (void)jw_mlp1_xylem_route_audio(s_xylem_route);
    }
}

static jw_platform_audio_output jw__xylem_desired_output(void) {
    /* Wired before wireless: a plugged headphone cable, then a USB sound card,
       then a connected Bluetooth headset. Then a TV, which everyone in the room
       hears, else the speaker. */
    return jw__xylem_headphones_in()       ? JW_PLATFORM_AUDIO_OUTPUT_HEADSET
           : jw__xylem_usb_audio_present() ? JW_PLATFORM_AUDIO_OUTPUT_USB
           : jw_xylem_bt_audio_present()   ? JW_PLATFORM_AUDIO_OUTPUT_BLUETOOTH
           : jw__xylem_tv_audio_present()  ? JW_PLATFORM_AUDIO_OUTPUT_HDMI
                                           : JW_PLATFORM_AUDIO_OUTPUT_SPEAKER;
}

jw_platform_audio_output jw_mlp1_xylem_audio_output(void) {
    return s_xylem_route != JW_PLATFORM_AUDIO_OUTPUT_UNKNOWN ? s_xylem_route
                                                             : jw__xylem_desired_output();
}

unsigned jw_mlp1_xylem_audio_outputs(void) {
    unsigned mask = JW_PLATFORM_AUDIO_OUTPUT_BIT(JW_PLATFORM_AUDIO_OUTPUT_SPEAKER);
    if (jw__xylem_headphones_in()) {
        mask |= JW_PLATFORM_AUDIO_OUTPUT_BIT(JW_PLATFORM_AUDIO_OUTPUT_HEADSET);
    }
    if (jw__xylem_usb_audio_present()) {
        mask |= JW_PLATFORM_AUDIO_OUTPUT_BIT(JW_PLATFORM_AUDIO_OUTPUT_USB);
    }
    if (jw_xylem_bt_audio_present()) {
        mask |= JW_PLATFORM_AUDIO_OUTPUT_BIT(JW_PLATFORM_AUDIO_OUTPUT_BLUETOOTH);
    }
    if (jw__xylem_tv_audio_present()) {
        mask |= JW_PLATFORM_AUDIO_OUTPUT_BIT(JW_PLATFORM_AUDIO_OUTPUT_HDMI);
    }
    return mask;
}

/* The one sink a board has for its speaker and jack: PulseAudio names it after
   the card, so it is the one that is no other output's. */
#define JW_XYLEM_OWN_SINK \
    "$(pactl list short sinks | awk '$2 !~ /^(bluez_sink\\.|leaf_usb$|leaf_hdmi$|auto_null$)/ " \
    "{ print $2; exit }')"

/* Make the output's sink the default and bring the streams playing along.
   PulseAudio moves those that follow the default; one that is told to
   move remembers the sink and would start there next time, so only what is
   left elsewhere is told. The level comes along too, since Leaf keeps one for
   its outputs: the new sink would otherwise play at whatever it last had, full
   by default. Not to or from a TV, which has its own: `level` is set then, also
   on a sink that is the default already (a TV that goes takes its sink along,
   and PulseAudio picks another), and before the sound moves. -1 copies. */
static int jw__xylem_route_sink(const char *sink, int level) {
    char cmd[1536], force[16] = "", shared[16] = "";
    if (level >= 0) {
        snprintf(force, sizeof(force), "%d", level);
    }
    if (s_xylem_level >= 0) {
        snprintf(shared, sizeof(shared), "%d", s_xylem_level);
    }
    snprintf(cmd, sizeof(cmd),
             JW_XYLEM_PACTL_SH
             "exec 2>/dev/null; s=%s; [ -n \"$s\" ] || exit 1; "
             "cur=$(pactl get-default-sink) || exit 1; "
             "v=%s; if [ -z \"$v\" ] && [ \"$cur\" != \"$s\" ]; then "
             "if [ \"$cur\" = " JW_XYLEM_TV_SINK " ]; then v=%s; "
             "else v=$(pactl get-sink-volume @DEFAULT_SINK@ | "
             "sed -n 's#^[^/]*/ *\\([0-9]*\\)%%.*#\\1#p'); fi; fi; "
             "[ -z \"$v\" ] || pactl set-sink-volume \"$s\" \"$v%%\"; "
             "[ \"$cur\" = \"$s\" ] || pactl set-default-sink \"$s\" || exit 1; "
             "at=$(pactl list short sinks | awk -v s=\"$s\" '$2 == s { print $1 }'); "
             "pactl list short sink-inputs | while read -r id on _rest; do "
             "[ \"$on\" = \"$at\" ] || pactl move-sink-input \"$id\" \"$s\"; done; exit 0",
             sink, force, shared);
    return jw__xylem_shell(cmd);
}

static void jw__xylem_give_level(int percent) {
    char cmd[96];
    snprintf(cmd, sizeof(cmd), JW_XYLEM_PACTL " set-sink-volume @DEFAULT_SINK@ %d%% 2>/dev/null",
             percent);
    (void)jw__xylem_shell(cmd);
}

/* Off the headset, onto the board's sink for this output; on a board with one
   sink, onto that one. */
static void jw__xylem_leave_bluetooth(jw_platform_audio_output output) {
    const jw_xylem_board *board = jw_xylem_board_current();
    jw_xylem_bt_audio_leave(output == JW_PLATFORM_AUDIO_OUTPUT_USB      ? JW_XYLEM_USB_SINK
                            : output == JW_PLATFORM_AUDIO_OUTPUT_HDMI    ? JW_XYLEM_TV_SINK
                            : output == JW_PLATFORM_AUDIO_OUTPUT_HEADSET ? board->headphone_sink
                                                                         : board->speaker_sink);
}

void jw_mlp1_xylem_levels(int shared, int tv) {
    s_xylem_level = shared;
    s_xylem_tv_level = tv >= 0 ? tv : 100;
}

void jw_mlp1_xylem_level_set(int percent) {
    if (jw_mlp1_xylem_audio_output() == JW_PLATFORM_AUDIO_OUTPUT_HDMI) {
        s_xylem_tv_level = percent;
    } else {
        s_xylem_level = percent;
    }
}

int jw_mlp1_xylem_route_audio(jw_platform_audio_output output) {
    /* From a TV: the level the others share, not the TV's. */
    static bool from_tv = false;
    if (s_xylem_route != JW_PLATFORM_AUDIO_OUTPUT_UNKNOWN) {
        from_tv = s_xylem_route == JW_PLATFORM_AUDIO_OUTPUT_HDMI;
    }
    int level = from_tv ? s_xylem_level : -1;
    if (output == JW_PLATFORM_AUDIO_OUTPUT_BLUETOOTH) {
        if (jw_xylem_bt_audio_route() != 0) {
            jw_log_warn("audio: could not route to the Bluetooth headset");
            return -1;
        }
        s_xylem_route = output;
        return 0;
    }
    if (output == JW_PLATFORM_AUDIO_OUTPUT_HDMI) {
        static bool tv_warned = false;
        s_xylem_own_sink_left = true;
        if (jw__xylem_route_sink(JW_XYLEM_TV_SINK, s_xylem_tv_level) != 0) {
            if (!tv_warned) {
                tv_warned = true;
                jw_log_warn("audio: could not make " JW_XYLEM_TV_SINK " the default sink");
            }
            s_xylem_route = JW_PLATFORM_AUDIO_OUTPUT_UNKNOWN;   /* the tick tries again */
            return -1;
        }
        tv_warned = false;
        s_xylem_route = output;
        return 0;
    }
    if (s_xylem_route == JW_PLATFORM_AUDIO_OUTPUT_BLUETOOTH) {
        jw__xylem_leave_bluetooth(output);
    }
    if (output == JW_PLATFORM_AUDIO_OUTPUT_USB) {
        static bool usb_warned = false;
        s_xylem_own_sink_left = true;
        /* PulseAudio may have made it the default by itself, at the level it
           last had: full, the first time. */
        if (s_xylem_route != output) {
            level = s_xylem_level;
        }
        if (jw__xylem_route_sink(JW_XYLEM_USB_SINK, level) != 0) {
            if (!usb_warned) {
                usb_warned = true;
                jw_log_warn("audio: could not make " JW_XYLEM_USB_SINK " the default sink");
            }
            s_xylem_route = JW_PLATFORM_AUDIO_OUTPUT_UNKNOWN;   /* the tick tries again */
            return -1;
        }
        usb_warned = false;
        s_xylem_route = output;
        return 0;
    }
    if (output != JW_PLATFORM_AUDIO_OUTPUT_SPEAKER &&
        output != JW_PLATFORM_AUDIO_OUTPUT_HEADSET) {
        return -1;
    }
    const jw_xylem_board *board = jw_xylem_board_current();
    bool headphones = output == JW_PLATFORM_AUDIO_OUTPUT_HEADSET;
    if (board->speaker_sink) {
        const char *sink = headphones ? board->headphone_sink : board->speaker_sink;
        static bool sink_warned = false;
        if (jw__xylem_route_sink(sink, level) != 0) {
            if (!sink_warned) {
                sink_warned = true;
                jw_log_warn("audio: could not make %s the default sink", sink);
            }
            s_xylem_route = JW_PLATFORM_AUDIO_OUTPUT_UNKNOWN;   /* the tick tries again */
            return -1;
        }
        sink_warned = false;
        s_xylem_route = output;
        return 0;
    }
    /* Re-asserted on every route: nothing else on xylem owns the codec, but an
       alsactl restore or a mixer client could have moved it. */
    static bool mux_warned = false;
    if (jw__xylem_shell(board->route_cmd) != 0) {
        if (!mux_warned) {
            mux_warned = true;
            jw_log_warn("audio: could not set rk817 Playback Mux to HP");
        }
    } else {
        mux_warned = false;
    }
    bool quiet = headphones || s_xylem_speaker_held;
    if (jw__xylem_shell(quiet ? board->speaker_off_cmd : board->speaker_on_cmd) != 0) {
        jw_log_warn("audio: could not turn the internal speaker %s", quiet ? "off" : "on");
        return -1;
    }
    /* After the switch: what comes back must not blare past the headphones. */
    if (s_xylem_own_sink_left) {
        static bool own_warned = false;
        if (jw__xylem_route_sink(JW_XYLEM_OWN_SINK, level) != 0) {
            if (!own_warned) {
                own_warned = true;
                jw_log_warn("audio: could not make the board's own sink the default");
            }
            s_xylem_route = JW_PLATFORM_AUDIO_OUTPUT_UNKNOWN;   /* the tick tries again */
            return -1;
        }
        own_warned = false;
        s_xylem_own_sink_left = false;
    }
    s_xylem_route = output;
    return 0;
}

void jw_mlp1_xylem_init(void) {
    /* The jawakad before this one may have left another output's the default. */
    s_xylem_own_sink_left = jw__xylem_usb_audio_present() || jw__xylem_tv_audio_present();
    jw_platform_audio_output target = jw__xylem_desired_output();
    if (jw_mlp1_xylem_route_audio(target) == 0) {
        jw_log_info("audio: %s, routed to %s",
                    jw_xylem_board_current()->speaker_sink ? "two sinks" : "rk817 mux HP",
                    jw_platform_audio_output_label(target));
    }
}

void jw_mlp1_xylem_shutdown(void) {
    jw_xylem_bt_audio_stop();
    jw__xylem_jack_close();
}

/* A Bluetooth headset connected or disconnected on its own: connecting takes
   over from the speaker or a TV only; disconnecting returns playback to what
   comes first then. */
static unsigned jw__xylem_bt_tick(void) {
    static int last_bt = -1;
    jw_xylem_bt_audio_tick();
    int bt = jw_xylem_bt_audio_present() ? 1 : 0;
    int prev = last_bt;
    last_bt = bt;
    if (bt == prev || (!bt && prev < 0)) {
        return 0;
    }
    jw_platform_audio_output current = jw_mlp1_xylem_audio_output();
    jw_platform_audio_output target = jw__xylem_desired_output();
    if (bt) {
        if ((current == JW_PLATFORM_AUDIO_OUTPUT_SPEAKER ||
             current == JW_PLATFORM_AUDIO_OUTPUT_HDMI) &&
            target == JW_PLATFORM_AUDIO_OUTPUT_BLUETOOTH) {
            (void)jw_mlp1_xylem_route_audio(target);
        } else if (current != JW_PLATFORM_AUDIO_OUTPUT_BLUETOOTH) {
            /* PulseAudio may have made it the default by itself. */
            jw__xylem_leave_bluetooth(current);
            (void)jw_mlp1_xylem_route_audio(current);
        }
        jw_log_info("audio: bluetooth connected, playing on %s",
                    jw_platform_audio_output_label(jw_mlp1_xylem_audio_output()));
        return JW_PLATFORM_AUDIO_EVENT_BLUETOOTH_CONNECTED |
               JW_PLATFORM_AUDIO_EVENT_OUTPUT_CHANGED;
    }
    if (current != JW_PLATFORM_AUDIO_OUTPUT_BLUETOOTH) {
        return 0;
    }
    (void)jw_mlp1_xylem_route_audio(target);
    jw_log_info("audio: bluetooth disconnected, routed to %s",
                jw_platform_audio_output_label(target));
    return JW_PLATFORM_AUDIO_EVENT_BLUETOOTH_DISCONNECTED |
           JW_PLATFORM_AUDIO_EVENT_OUTPUT_CHANGED;
}

/* A USB sound card plugged in or pulled out: route to whatever comes first now. */
static unsigned jw__xylem_usb_tick(void) {
    static int last_usb = -1;
    int usb = jw__xylem_usb_audio_present() ? 1 : 0;
    int prev = last_usb;
    last_usb = usb;
    if (usb == prev || (!usb && prev < 0)) {
        return 0;
    }
    if (usb) {
        s_xylem_speaker_held = false;   /* back after a sleep */
    }
    jw_platform_audio_output target = jw__xylem_desired_output();
    (void)jw_mlp1_xylem_route_audio(target);
    /* Its sink may have gone first: PulseAudio then played on by itself on the
       next one, at the level that one last had. It would also go back to
       leaf_usb by itself, at the level of now, unless told that this one is the
       default. */
    if (!usb) {
        (void)jw__xylem_shell(JW_XYLEM_PACTL_SH
                              "pactl set-default-sink \"$(pactl get-default-sink)\" 2>/dev/null");
        if (s_xylem_level >= 0 && target != JW_PLATFORM_AUDIO_OUTPUT_HDMI) {
            jw__xylem_give_level(s_xylem_level);
        }
    }
    jw_log_info("audio: USB audio %s, routed to %s",
                usb ? "connected" : "removed",
                jw_platform_audio_output_label(target));
    return JW_PLATFORM_AUDIO_EVENT_OUTPUT_CHANGED;
}

/* A TV's sound came or went. Coming, it takes over from the speaker only, and
   going, it leaves alone what plays elsewhere. */
static unsigned jw__xylem_tv_tick(void) {
    static int last_tv = -1;
    int tv = jw__xylem_tv_audio_present() ? 1 : 0;
    int prev = last_tv;
    last_tv = tv;
    if (tv == prev || (!tv && prev < 0)) {
        return 0;
    }
    jw_platform_audio_output target = jw__xylem_desired_output();
    if (tv ? target != JW_PLATFORM_AUDIO_OUTPUT_HDMI
           : s_xylem_route != JW_PLATFORM_AUDIO_OUTPUT_HDMI &&
                 s_xylem_route != JW_PLATFORM_AUDIO_OUTPUT_UNKNOWN) {
        return 0;
    }
    (void)jw_mlp1_xylem_route_audio(target);
    jw_log_info("audio: TV %s, routed to %s", tv ? "connected" : "gone",
                jw_platform_audio_output_label(target));
    return JW_PLATFORM_AUDIO_EVENT_OUTPUT_CHANGED;
}

unsigned jw_mlp1_xylem_audio_tick(void) {
    static int last_present = -1;
    unsigned events = jw__xylem_bt_tick() | jw__xylem_usb_tick() | jw__xylem_tv_tick();
    jw__xylem_hold_speaker_tick();
    int present = jw__xylem_jack_state();
    if (present < 0 || present == last_present) {
        return events;
    }
    last_present = present;
    jw_platform_audio_output target = jw__xylem_desired_output();
    (void)jw_mlp1_xylem_route_audio(target);
    jw_log_info("audio: headphone jack %s, routed to %s",
                present ? "inserted" : "removed",
                jw_platform_audio_output_label(target));
    return events | JW_PLATFORM_AUDIO_EVENT_OUTPUT_CHANGED;
}

/* A level set while PulseAudio was down, or -1. */
static int s_xylem_refused_volume = -1;

void jw_mlp1_xylem_volume_refused(int percent) {
    s_xylem_refused_volume = percent;
}

/* PulseAudio's socket. A PulseAudio that starts makes a new one, once its sinks
   are there, so a stat a tick tells that it started again (xylem-radio does
   that to one that no longer answers). It knows nothing of the one before: it
   plays on the speaker, whatever is plugged in, at the OS's own low level. */
#ifndef JW_XYLEM_PULSE_SOCKET
#define JW_XYLEM_PULSE_SOCKET "/run/pulse/native"
#endif

static bool jw__xylem_pulse_is_new(void) {
    static ino_t last_ino = 0;
    static struct timespec last_at = { 0, 0 };
    struct stat st;
    if (stat(JW_XYLEM_PULSE_SOCKET, &st) != 0 ||
        (st.st_ino == last_ino && st.st_mtim.tv_sec == last_at.tv_sec &&
         st.st_mtim.tv_nsec == last_at.tv_nsec)) {
        return false;
    }
    bool first = last_ino == 0;
    last_ino = st.st_ino;
    last_at = st.st_mtim;
    return !first;
}

unsigned jw_mlp1_xylem_audio_retry(void) {
    static long long retry_at_ms = 0;
    /* A PulseAudio that started again and hasn't been told anything yet, and
       where the sound was before: it may have been chosen by hand. */
    static bool fresh = false;
    static jw_platform_audio_output back_to = JW_PLATFORM_AUDIO_OUTPUT_UNKNOWN;
    if (jw__xylem_pulse_is_new()) {
        jw_log_info("audio: PulseAudio started again");
        if (s_xylem_route != JW_PLATFORM_AUDIO_OUTPUT_UNKNOWN) {
            back_to = s_xylem_route;
        }
        s_xylem_route = JW_PLATFORM_AUDIO_OUTPUT_UNKNOWN;
        s_xylem_refused_volume = s_xylem_level;
        /* It may have kept another output's sink as its default. */
        s_xylem_own_sink_left = true;
        fresh = true;
        retry_at_ms = 0;
    }
    if (!fresh && (s_xylem_route != JW_PLATFORM_AUDIO_OUTPUT_UNKNOWN ||
                   (!jw_xylem_board_current()->speaker_sink && !s_xylem_own_sink_left))) {
        return 0;
    }
    long long now = jw__xylem_monotonic_ms();
    if (now < retry_at_ms) {
        return 0;
    }
    retry_at_ms = now + JW_XYLEM_ROUTE_RETRY_MS;
    jw_platform_audio_output target = jw_mlp1_xylem_audio_output();
    if (s_xylem_route == JW_PLATFORM_AUDIO_OUTPUT_UNKNOWN &&
        back_to != JW_PLATFORM_AUDIO_OUTPUT_UNKNOWN &&
        (jw_mlp1_xylem_audio_outputs() & JW_PLATFORM_AUDIO_OUTPUT_BIT(back_to))) {
        target = back_to;
    }
    if (jw_mlp1_xylem_route_audio(target) != 0) {
        return 0;
    }
    fresh = false;
    back_to = JW_PLATFORM_AUDIO_OUTPUT_UNKNOWN;
    /* A TV has got its own with the route. */
    if (s_xylem_refused_volume >= 0 && s_xylem_level >= 0 &&
        target != JW_PLATFORM_AUDIO_OUTPUT_HDMI) {
        jw__xylem_give_level(s_xylem_level);
    }
    s_xylem_refused_volume = -1;
    jw_log_info("audio: routed to %s", jw_platform_audio_output_label(target));
    return JW_PLATFORM_AUDIO_EVENT_OUTPUT_CHANGED;
}

void jw_mlp1_xylem_audio_reconcile(const char *reason) {
    const char *why = (reason && reason[0]) ? reason : "unknown";
    /* Switch events can be lost across a suspend; take the kernel's word. */
    jw__xylem_jack_resync();
    jw_xylem_bt_audio_resync();
    jw_xylem_bt_audio_tick();
    jw_platform_audio_output target = jw__xylem_desired_output();
    if (jw_mlp1_xylem_route_audio(target) != 0) {
        jw_log_warn("audio: reconcile %s -> %s failed",
                    why, jw_platform_audio_output_label(target));
        return;
    }
    jw_log_info("audio: reconcile %s -> %s",
                why, jw_platform_audio_output_label(target));
}

bool jw_mlp1_xylem_sink_open(void) {
    FILE *fp = popen(JW_XYLEM_PACTL " list short sinks 2>/dev/null", "r");
    if (!fp) {
        return false;
    }
    char line[256];
    bool open_sink = false;
    while (fgets(line, sizeof(line), fp)) {
        if (strstr(line, "RUNNING") || strstr(line, "IDLE")) {
            open_sink = true;
            break;
        }
    }
    pclose(fp);
    return open_sink;
}

/* ── Sleep ──────────────────────────────────────────────────────────────── */

#ifndef JW_XYLEM_POWER_STATE_PATH
#define JW_XYLEM_POWER_STATE_PATH "/sys/power/state"
#endif
#ifndef JW_XYLEM_RTC_SINCE_EPOCH_PATH
#define JW_XYLEM_RTC_SINCE_EPOCH_PATH "/sys/class/rtc/rtc0/since_epoch"
#endif
#ifndef JW_XYLEM_RTC_WAKEALARM_PATH
#define JW_XYLEM_RTC_WAKEALARM_PATH "/sys/class/rtc/rtc0/wakealarm"
#endif

static jw_mlp1_xylem_wake_pending_fn s_wake_pending_cb = NULL;
static void *s_wake_pending_userdata = NULL;
static atomic_bool s_xylem_low_battery_wake = false;

static int jw__xylem_write_sysfs_str(const char *path, const char *str) {
    if (!path || !str) {
        return -1;
    }
    int fd = open(path, O_WRONLY | O_TRUNC | O_CLOEXEC);
    if (fd < 0) {
        return -1;
    }
    size_t len = strlen(str);
    ssize_t written = write(fd, str, len);
    int saved_errno = errno;
    if (close(fd) != 0 && written == (ssize_t)len) {
        saved_errno = errno;
        written = -1;
    }
    errno = saved_errno;
    return written == (ssize_t)len ? 0 : -1;
}

static bool jw__xylem_read_long_long(const char *path, long long *out) {
    if (!path || !out) {
        return false;
    }
    FILE *fp = fopen(path, "re");
    if (!fp) {
        return false;
    }
    char line[64];
    char *got = fgets(line, sizeof(line), fp);
    fclose(fp);
    if (!got || !line[0]) {
        return false;
    }
    size_t len = strlen(line);
    while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r' ||
                       line[len - 1] == ' ' || line[len - 1] == '\t')) {
        line[--len] = '\0';
    }
    if (!line[0]) {
        return false;
    }
    char *end = NULL;
    long long val = strtoll(line, &end, 10);
    if (end == line || *end != '\0') {
        return false;
    }
    *out = val;
    return true;
}

static int jw__xylem_write_mem(const char *path, int *out_errno) {
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) {
        if (out_errno) {
            *out_errno = errno;
        }
        return -1;
    }
    ssize_t written = write(fd, "mem\n", 4);
    int saved_errno = errno;
    close(fd);
    if (out_errno) {
        *out_errno = saved_errno;
    }
    return written == 4 ? 0 : -1;
}

void jw_mlp1_xylem_set_wake_pending_cb(jw_mlp1_xylem_wake_pending_fn cb,
                                       void *userdata) {
    s_wake_pending_cb = cb;
    s_wake_pending_userdata = userdata;
}

bool jw_mlp1_xylem_take_low_battery_wake(void) {
    return atomic_exchange(&s_xylem_low_battery_wake, false);
}

int jw_mlp1_xylem_suspend_loop(const jw_mlp1_xylem_suspend_paths *paths,
                               jw_mlp1_xylem_wake_pending_fn wake_pending,
                               void *userdata,
                               bool *out_low_battery) {
    if (out_low_battery) {
        *out_low_battery = false;
    }
    const char *power_state = (paths && paths->power_state_path)
        ? paths->power_state_path : JW_XYLEM_POWER_STATE_PATH;
    const char *since_epoch_path = (paths && paths->rtc_since_epoch_path)
        ? paths->rtc_since_epoch_path : JW_XYLEM_RTC_SINCE_EPOCH_PATH;
    const char *wakealarm_path = (paths && paths->rtc_wakealarm_path)
        ? paths->rtc_wakealarm_path : JW_XYLEM_RTC_WAKEALARM_PATH;
    const char *ps_dir = (paths && paths->power_supply_dir)
        ? paths->power_supply_dir : JW_POWER_SUPPLY_SYSFS_DIR;

    /* A TV's picture is turned off by another process, which `mem` would
       freeze halfway. First of all here, since a late "on" lights the panel. */
    if (!jw_xylem_display_settle_picture(JW_XYLEM_PICTURE_OFF_MS)) {
        jw_log_warn("sleep: the TV's picture isn't off yet; sleeping anyway");
    }

    char battery_dir[JW_POWER_SUPPLY_PATH_MAX] = "";
    char alarm_buf[32];
    snprintf(alarm_buf, sizeof(alarm_buf), "+%ld\n", JW_XYLEM_RTC_WAKEALARM_SECONDS);

    const char *backlight_dir = (paths && paths->backlight_dir) ? paths->backlight_dir : NULL;
    const char *second_backlight_dir =
        (backlight_dir && paths->second_backlight_dir) ? paths->second_backlight_dir : NULL;
    int target_raw = 0;
    if (backlight_dir) {
        int saved_raw = jw__xylem_backlight_read(backlight_dir, "brightness");
        target_raw = paths->restore_brightness_raw > 0
            ? paths->restore_brightness_raw : saved_raw;
        if (jw__xylem_backlight_write(backlight_dir, "bl_power", 4) != 0) {
            jw_log_warn("platform: backlight powerdown before suspend failed: %s",
                        strerror(errno));
        }
        if (jw__xylem_backlight_write(backlight_dir, "brightness", 0) != 0) {
            jw_log_warn("platform: backlight zero before suspend failed: %s",
                        strerror(errno));
        }
        if (second_backlight_dir) {
            if (jw__xylem_backlight_write(second_backlight_dir, "bl_power", 4) != 0) {
                jw_log_warn("platform: second panel's backlight off before suspend failed: %s",
                            strerror(errno));
            }
            if (jw__xylem_backlight_write(second_backlight_dir, "brightness", 0) != 0) {
                jw_log_warn("platform: second panel's backlight zero before suspend failed: %s",
                            strerror(errno));
            }
        }
    }

    int loop_rc = 0;
    bool loop_low_battery = false;

    for (;;) {
        long before_uv = 0;
        if (jw_power_supply_battery_voltage_uv_in(ps_dir, battery_dir, &before_uv)) {
            jw_log_info("sleep: battery before suspend: %ld uV (%.3f V)",
                        before_uv, (double)before_uv / 1000000.0);
        } else {
            jw_log_info("sleep: battery voltage before suspend unavailable");
        }

        long long before_epoch = -1;
        bool have_before_epoch = jw__xylem_read_long_long(since_epoch_path, &before_epoch);
        (void)jw__xylem_write_sysfs_str(wakealarm_path, "0\n");
        bool alarm_armed = have_before_epoch &&
                           jw__xylem_write_sysfs_str(wakealarm_path, alarm_buf) == 0;

        int saved_errno = 0;
        int rc;
        long long before_ms = jw__xylem_monotonic_ms();
        if (paths && paths->write_mem) {
            errno = 0;
            rc = paths->write_mem(power_state, paths->write_mem_userdata);
            saved_errno = errno ? errno : EIO;
        } else {
            rc = jw__xylem_write_mem(power_state, &saved_errno);
        }

        /* Always clear wakealarm on return, whether `mem` suspended or failed. */
        (void)jw__xylem_write_sysfs_str(wakealarm_path, "0\n");

        if (rc != 0) {
            jw_log_warn("platform: suspend to RAM failed: %s", strerror(saved_errno));
            loop_rc = -1;
            break;
        }

        long after_uv = 0;
        bool have_after_uv = jw_power_supply_battery_voltage_uv_in(ps_dir, battery_dir, &after_uv);
        if (have_after_uv) {
            jw_log_info("sleep: battery after wake: %ld uV (%.3f V)",
                        after_uv, (double)after_uv / 1000000.0);
        } else {
            jw_log_info("sleep: battery voltage after wake unavailable");
        }

        int charger = jw_power_supply_charger_online_in(ps_dir);
        if (have_after_uv && after_uv < JW_XYLEM_LOW_BATTERY_UV && charger != 1) {
            jw_log_warn("sleep: low battery on wake (%ld uV < %ld uV, charger=%d); powering off",
                        after_uv, JW_XYLEM_LOW_BATTERY_UV, charger);
            loop_low_battery = true;
            loop_rc = 0;
            break;
        }

        long long after_epoch = -1;
        bool have_after_epoch = jw__xylem_read_long_long(since_epoch_path, &after_epoch);
        bool rtc_deadline = alarm_armed && have_after_epoch &&
                            after_epoch >= before_epoch + JW_XYLEM_RTC_WAKEALARM_SECONDS -
                                           JW_XYLEM_RTC_WAKEALARM_SLACK_SECONDS;
        if (rtc_deadline) {
            long long awake_ms = jw__xylem_monotonic_ms() - before_ms;
            if (wake_pending &&
                wake_pending(userdata, awake_ms > 0 ? (uint64_t)awake_ms : 0)) {
                jw_log_info("sleep: RTC wakealarm coincided with user wake input; waking");
                loop_rc = 0;
                break;
            }
            jw_log_info("sleep: 90-minute RTC wakealarm check ok; returning to sleep");
            continue;
        }

        loop_rc = 0;
        break;
    }

    if (backlight_dir) {
        if (loop_rc == 0 && !loop_low_battery) {
            if (target_raw > 0 &&
                jw__xylem_backlight_write(backlight_dir, "brightness", target_raw) != 0) {
                jw_log_warn("platform: brightness restore after suspend failed: %s",
                            strerror(errno));
            }
            if (second_backlight_dir) {
                if (paths->second_panel_shows) {
                    if (target_raw > 0) {
                        (void)jw__xylem_backlight_write(second_backlight_dir,
                                                        "brightness", target_raw);
                    }
                    if (jw__xylem_backlight_write(second_backlight_dir, "bl_power", 0) != 0) {
                        jw_log_warn("platform: second panel's backlight on failed: %s",
                                    strerror(errno));
                    }
                } else {
                    (void)jw__xylem_backlight_write(second_backlight_dir, "bl_power", 4);
                }
            }
            if (jw_mlp1_xylem_panel_power(backlight_dir, false) != 0) {
                jw_log_warn("platform: backlight unblank after suspend failed: %s",
                            strerror(errno));
            }
            jw_xylem_display_set_picture(true);
        } else if (loop_rc != 0) {
            (void)jw__xylem_backlight_write(backlight_dir, "bl_power", 4);
            if (second_backlight_dir) {
                (void)jw__xylem_backlight_write(second_backlight_dir, "bl_power", 4);
            }
            if (target_raw > 0) {
                (void)jw__xylem_backlight_write(backlight_dir, "brightness", target_raw);
                if (second_backlight_dir && paths->second_panel_shows) {
                    (void)jw__xylem_backlight_write(second_backlight_dir,
                                                    "brightness", target_raw);
                }
            }
        } else {
            (void)jw__xylem_backlight_write(backlight_dir, "bl_power", 4);
            if (second_backlight_dir) {
                (void)jw__xylem_backlight_write(second_backlight_dir, "bl_power", 4);
            }
        }
    }

    if (out_low_battery) {
        *out_low_battery = loop_low_battery;
    }
    return loop_rc;
}

int jw_mlp1_xylem_suspend(int restore_brightness_raw) {
    atomic_store(&s_xylem_low_battery_wake, false);
    /* The LED ring's chip stays powered through suspend (a GPIO hog holds its
       enable line), so it would stay lit: put it to sleep. jawaka-ledd sees
       the resume and sets the chip up again. No chip, or a kernel driver
       holding it, leaves nothing to do. */
    int ring = JW_LEAF_LED_RING ? jw_aw20036_open() : -1;
    if (ring >= 0) {
        if (!jw_aw20036_sleep(ring)) {
            jw_log_warn("platform: LED ring sleep before suspend failed: %s",
                        strerror(errno));
        }
        close(ring);
    }
    /* Mainline keeps the panel lit through `mem` unless it is blanked first.
       jawakad has normally blanked it already (SCREEN_OFF); doing it here
       too keeps a bare SLEEP request from suspending with the panel on. */
    if (jw_mlp1_xylem_blank(true) != 0) {
        jw_log_warn("platform: backlight blank before suspend failed: %s",
                    strerror(errno));
    }
    jw__xylem_hold_speaker();
    jw_xylem_radio_suspend();
    const jw_xylem_board *board = jw_xylem_board_current();
    jw_mlp1_xylem_suspend_paths paths = {
        .backlight_dir = board->backlight,
        .second_backlight_dir = board->second_backlight,
        .restore_brightness_raw = restore_brightness_raw,
        .second_panel_shows = atomic_load(&s_second_panel_shows),
    };
    bool low_battery = false;
    int rc = jw_mlp1_xylem_suspend_loop(&paths, s_wake_pending_cb,
                                        s_wake_pending_userdata, &low_battery);
    jw__xylem_hold_speaker_awake();
    atomic_store(&s_xylem_low_battery_wake, low_battery);
    if (rc == 0 && !low_battery) {
        atomic_store(&s_screen_blanked, false);
    }
    if (!low_battery) {
        jw_xylem_radio_resume();
    }
    return rc;
}

/* ---- Cards ---------------------------------------------------------------- */

/* On mainline, mmcblk numbering varies by boot order, so locate the second
   slot's card by its SD controller path. */
#define JW_XYLEM_SECONDARY_MOUNT "/roms"
#define JW_XYLEM_SECONDARY_SLOT "/sys/bus/platform/devices/%s/mmc_host"

/* ── Launcher ready ─────────────────────────────────────────────────────── */

void jw_mlp1_xylem_launcher_ready(void) {
    const char *path = getenv("LEAF_XYLEM_READY_FILE");
    if (!path || path[0] != '/') {
        return;
    }
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    if (fd < 0) {
        jw_log_warn("launcher ready: cannot create %s: %s", path, strerror(errno));
        return;
    }
    close(fd);
    jw_log_info("launcher ready: told the OS (%s)", path);
}

/* ── USB storage mode ───────────────────────────────────────────────────── */

static const char *jw__xylem_usb_storage_mark(void) {
    const char *path = getenv("LEAF_XYLEM_USB_STORAGE_MARK");
    return path && path[0] == '/' && strlen(path) < PATH_MAX ? path : NULL;
}

/* The mark's directory, opened for an fsync; -1 when it can't be */
static int jw__xylem_usb_storage_dir(const char *mark) {
    char dir[PATH_MAX];
    snprintf(dir, sizeof(dir), "%s", mark);
    char *slash = strrchr(dir, '/');
    if (!slash) {
        return -1;
    }
    if (slash == dir) {
        slash[1] = '\0';
    } else {
        *slash = '\0';
    }
    return open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
}

bool jw_mlp1_xylem_usb_storage_available(void) {
    const char *mark = jw__xylem_usb_storage_mark();
    if (!mark) {
        return false;
    }
    int dir = jw__xylem_usb_storage_dir(mark);
    if (dir < 0) {
        return false;
    }
    close(dir);
    return true;
}

int jw_mlp1_xylem_usb_storage_request(void) {
    const char *mark = jw__xylem_usb_storage_mark();
    if (!mark) {
        jw_log_warn("usb storage: the OS names no mark (LEAF_XYLEM_USB_STORAGE_MARK)");
        return -1;
    }
    int dir = jw__xylem_usb_storage_dir(mark);
    int fd = open(mark, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0644);
    bool ok = dir >= 0 && fd >= 0;
    if (ok) {
        static const char reason[] = "menu\n";
        ok = write(fd, reason, sizeof(reason) - 1) == (ssize_t)(sizeof(reason) - 1) &&
             fsync(fd) == 0;
    }
    if (fd >= 0 && close(fd) != 0) {
        ok = false;
    }
    if (ok && fsync(dir) != 0) {
        ok = false;
    }
    if (!ok) {
        jw_log_warn("usb storage: cannot write %s: %s", mark, strerror(errno));
        (void)unlink(mark);
    } else {
        jw_log_info("usb storage: mark written (%s)", mark);
    }
    if (dir >= 0) {
        close(dir);
    }
    return ok ? 0 : -1;
}

void jw_mlp1_xylem_usb_storage_cancel(void) {
    const char *mark = jw__xylem_usb_storage_mark();
    if (!mark || unlink(mark) != 0) {
        return;
    }
    int dir = jw__xylem_usb_storage_dir(mark);
    if (dir >= 0) {
        (void)fsync(dir);
        close(dir);
    }
    jw_log_info("usb storage: mark removed (%s)", mark);
}

const char *jw_mlp1_xylem_secondary_mount(void) {
    const char *path = getenv("UMRK_SECONDARY_SDCARD_PATH");
    return path && path[0] == '/' ? path : JW_XYLEM_SECONDARY_MOUNT;
}

/* Whether the disk's sysfs folder holds a partition of it. */
static bool jw__xylem_disk_has_partitions(const char *disk_path, const char *disk) {
    char pattern[PATH_MAX];
    if (snprintf(pattern, sizeof(pattern), "%s/%sp[0-9]*", disk_path, disk) >=
        (int)sizeof(pattern)) {
        return false;
    }
    glob_t g;
    if (glob(pattern, GLOB_NOSORT, NULL, &g) != 0) {
        return false;
    }
    globfree(&g);
    return true;
}

bool jw_mlp1_xylem_slot_block(const char *slot_dir, const char *dev_dir,
                              char *out, size_t out_size) {
    bool found = false;
    char pattern[PATH_MAX];
    if (out && out_size > 0) {
        out[0] = '\0';
    }
    if (snprintf(pattern, sizeof(pattern), "%s/mmc*/mmc*:*/block/mmcblk*", slot_dir) >=
        (int)sizeof(pattern)) {
        return false;
    }
    glob_t g;
    if (glob(pattern, 0, NULL, &g) != 0) {
        return false;
    }
    for (size_t i = 0; i < g.gl_pathc && !found; i++) {
        const char *slash = strrchr(g.gl_pathv[i], '/');
        const char *disk = slash ? slash + 1 : g.gl_pathv[i];
        char path[PATH_MAX];
        if (snprintf(path, sizeof(path), "%s/%sp1", g.gl_pathv[i], disk) >=
            (int)sizeof(path)) {
            continue;
        }
        bool first = access(path, F_OK) == 0;
        /* No partitions: the whole card is one volume, as a computer can
           format it and stock mounts it. Seen in the moment before the kernel
           has read a card's partition table too, but then mounting it fails,
           since its first sector is no volume, and the card's event mounts it
           again. */
        if (!first && jw__xylem_disk_has_partitions(g.gl_pathv[i], disk)) {
            continue;
        }
        if (snprintf(path, sizeof(path), "%s/%s%s", dev_dir, disk, first ? "p1" : "") >=
                (int)sizeof(path) ||
            access(path, F_OK) != 0) {
            continue;
        }
        if (out && out_size > 0) {
            snprintf(out, out_size, "%s", path);
        }
        found = true;
    }
    globfree(&g);
    return found;
}

bool jw_mlp1_xylem_secondary_block(char *out, size_t out_size) {
    char slot[160];
    snprintf(slot, sizeof(slot), JW_XYLEM_SECONDARY_SLOT,
             jw_xylem_board_current()->secondary_mmc);
    return jw_mlp1_xylem_slot_block(slot, "/dev", out, out_size);
}

bool jw_mlp1_xylem_containing_mount(const char *path, char *device, size_t device_size) {
    if (device && device_size > 0) {
        device[0] = '\0';
    }
    if (!path || path[0] != '/') {
        return false;
    }
    FILE *fp = fopen("/proc/mounts", "r");
    if (!fp) {
        return false;
    }
    char dev[256];
    char mount[256];
    size_t best = 0;
    bool found = false;
    while (fscanf(fp, "%255s %255s %*s %*s %*d %*d\n", dev, mount) == 2) {
        size_t len = strlen(mount);
        bool holds = strcmp(mount, "/") == 0 ||
                     (strncmp(path, mount, len) == 0 &&
                      (path[len] == '\0' || path[len] == '/'));
        if (holds && (!found || len > best)) {
            best = len;
            found = true;
            if (device && device_size > 0) {
                snprintf(device, device_size, "%s", dev);
            }
        }
    }
    fclose(fp);
    return found;
}

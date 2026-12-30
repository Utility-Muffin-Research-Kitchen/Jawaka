/* Bluetooth audio on xylem against a fake pactl (its sinks and streams are
 * files, its events come through a fifo), and the routing policy in
 * device_mlp1_xylem.c on top of it. Linux only. */
#define _GNU_SOURCE
#include "internal/platform/xylem_test_util.h"

#define JW_XYLEM_BT_ADAPTER t_path("hci0")
#define JW_XYLEM_BT_ADAPTER_CHECK_MS 20
#define JW_XYLEM_BT_SETTLE_MS 300
#define JW_XYLEM_BT_RETRY_MS 300
#define JW_XYLEM_ASOUND_CARDS t_path("cards")
#define JW_XYLEM_SND_DIR t_path("snd")
#define JW_XYLEM_TV_AUDIO_FILE t_path("hdmi-audio")
#define JW_XYLEM_PULSE_SOCKET t_path("native")
#define JW_XYLEM_USB_BACK_MS 300LL
#include "internal/platform/xylem_bt_audio.c"
#include "internal/platform/device_mlp1_xylem.c"

#define BOARD "alsa_output.platform-rk817-sound.stereo-fallback"
#define BUDS  "bluez_sink.11_22_33_44_55_66.a2dp_sink"
#define USB   "leaf_usb"
#define TV    "leaf_hdmi"

#define USB_CARD " 1 [Headset        ]: USB-Audio - USB-C Headset\n"

static const char fake_pactl[] =
    "#!/bin/sh\n"
    "[ \"$1\" = subscribe ] || echo \"$*\" >> $T/log\n"
    /* Stuck as pactl is with a PulseAudio that doesn't answer: a TERM ends it
       with 0 and no output, as a real pactl's Ctrl-C handler does. */
    "[ -f $T/stuck ] && { trap 'exit 0' TERM INT; sleep 30 >/dev/null 2>&1 & wait $!; exit 0; }\n"
    "[ -f $T/down ] && exit 1\n"
    "case \"$*\" in\n"
    "subscribe) echo \"Event 'change' on server #-1\"; exec cat $T/events ;;\n"
    "'list short sinks') cat $T/sinks ;;\n"
    "'list short sink-inputs') cat $T/inputs ;;\n"
    "set-default-sink*) grep -q \"$2\" $T/sinks || exit 1; echo $2 > $T/default ;;\n"
    "get-default-sink) cat $T/default ;;\n"
    "get-sink-volume*) s=$2; [ $s = @DEFAULT_SINK@ ] && s=$(cat $T/default)\n"
    "  echo \"Volume: front-left: 1 /  $(cat $T/level.$s)% / -1.00 dB,\" ;;\n"
    "set-sink-volume*) s=$2; [ $s = @DEFAULT_SINK@ ] && s=$(cat $T/default)\n"
    "  grep -q \"$s\" $T/sinks || exit 1; echo ${3%%%} > $T/level.$s ;;\n"
    "esac\n";

/* BusyBox's timeout, as xylem has it: the command's own status, also when the
   signal ended it (coreutils' says 124, which would hide a pactl that exits 0
   on TERM). */
static const char fake_timeout[] =
    "#!/bin/sh\n"
    "sig=TERM; [ \"$1\" = -s ] && { sig=$2; shift 2; }; secs=$1; shift\n"
    "\"$@\" & c=$!\n"
    "( sleep \"$secs\"; kill -s \"$sig\" $c ) >/dev/null 2>&1 </dev/null & w=$!\n"
    "wait $c; r=$?\n"
    "kill $w 2>/dev/null\n"
    "exit $r\n";

static void sinks(const char *buds) {
    char text[512];
    snprintf(text, sizeof(text), "0\t" BOARD "\tmodule-alsa-card.c\ts16le 2ch 44100Hz\tIDLE\n%s%s",
             buds ? buds : "", buds ? "\tmodule-bluez5-device.c\ts16le 2ch 44100Hz\tIDLE\n" : "");
    t_write("sinks", text);
}

static void event(int fd, const char *text) {
    CHECK(write(fd, text, strlen(text)) == (ssize_t)strlen(text));
}

/* Ticks until cond or five seconds; the events collect in `events`. */
#define TICK_UNTIL(cond) do { \
    long long until_ = t_ms() + 5000; \
    do { events |= jw_mlp1_xylem_audio_tick(); t_nap(10); } while (!(cond) && t_ms() < until_); \
    CHECK(cond); \
} while (0)

/* A guest sink listed before the board's own, as after PulseAudio's restart. */
static void guest_sinks(const char *guest) {
    char text[512];
    snprintf(text, sizeof(text),
             "%s%s0\t" BOARD "\tmodule-alsa-card.c\ts16le 2ch 48000Hz\tIDLE\n",
             guest ? guest : "", guest ? "\tmodule-alsa-sink.c\ts16le 2ch 48000Hz\tIDLE\n" : "");
    t_write("sinks", text);
}

/* The MLP1: speaker and jack share the board's one sink, which has to be the
   default again when another output's sink was. */
static void own_sink_again(void) {
    unsigned events = 0;
    guest_sinks(NULL);
    t_write("default", BOARD "\n");
    t_write("level." BOARD, "40\n");
    t_write("log", "");
    jw_mlp1_xylem_audio_reconcile("test");
    CHECK(!t_read("log")[0]);   /* never left: PulseAudio isn't asked */

    t_write("cards", USB_CARD);
    guest_sinks("3\t" USB);
    TICK_UNTIL(jw_mlp1_xylem_audio_output() == JW_PLATFORM_AUDIO_OUTPUT_USB);
    CHECK(strcmp(t_read("default"), USB "\n") == 0 && t_has("level." USB, "40"));

    /* Chosen by hand, with the card still in: the board's sink, not the first. */
    CHECK(jw_mlp1_xylem_route_audio(JW_PLATFORM_AUDIO_OUTPUT_SPEAKER) == 0);
    CHECK(strcmp(t_read("default"), BOARD "\n") == 0);
    CHECK(jw_mlp1_xylem_route_audio(JW_PLATFORM_AUDIO_OUTPUT_USB) == 0);

    /* The card goes while PulseAudio is down: tried again until it is up. */
    t_write("down", "");
    t_write("cards", "");
    TICK_UNTIL(jw_mlp1_xylem_audio_output() == JW_PLATFORM_AUDIO_OUTPUT_SPEAKER);
    CHECK(jw_mlp1_xylem_audio_retry() == 0);
    CHECK(strcmp(t_read("default"), USB "\n") == 0);
    guest_sinks(NULL);
    CHECK(unlink(t_path("down")) == 0);
    long long until = t_ms() + 5000;
    while (!(events = jw_mlp1_xylem_audio_retry()) && t_ms() < until) {
        t_nap(50);
    }
    CHECK(events & JW_PLATFORM_AUDIO_EVENT_OUTPUT_CHANGED);
    CHECK(strcmp(t_read("default"), BOARD "\n") == 0);
    CHECK(jw_mlp1_xylem_audio_retry() == 0);

    /* PulseAudio starts again with the speaker chosen and the card in, and has
       kept the card's sink as its default: the board's, at Leaf's level. */
    t_write("native", "");
    CHECK(jw_mlp1_xylem_audio_retry() == 0);   /* the first it sees is no new one */
    t_write("cards", USB_CARD);
    guest_sinks("3\t" USB);
    TICK_UNTIL(jw_mlp1_xylem_audio_output() == JW_PLATFORM_AUDIO_OUTPUT_USB);
    CHECK(jw_mlp1_xylem_route_audio(JW_PLATFORM_AUDIO_OUTPUT_SPEAKER) == 0);
    jw_mlp1_xylem_level_set(25);
    t_write("default", USB "\n");
    t_write("native2", "");
    CHECK(rename(t_path("native2"), t_path("native")) == 0);
    CHECK(jw_mlp1_xylem_audio_retry() & JW_PLATFORM_AUDIO_EVENT_OUTPUT_CHANGED);
    CHECK(jw_mlp1_xylem_audio_output() == JW_PLATFORM_AUDIO_OUTPUT_SPEAKER);
    CHECK(strcmp(t_read("default"), BOARD "\n") == 0 && t_has("level." BOARD, "25"));
    t_write("cards", "");
    guest_sinks(NULL);
    CHECK(jw_mlp1_xylem_audio_tick() == 0 || strcmp(t_read("default"), BOARD "\n") == 0);
}

#define AMP(state) (strstr(t_read("amixer.log"), "Internal Speakers Switch " state) != NULL)

/* A sleep with the USB card in, which loses its power: the speaker is silent
   from before it until the card is back, or until it has had long enough. */
static void speaker_quiet_after_sleep(void) {
    unsigned events = 0;
    t_write("cards", USB_CARD);
    guest_sinks("3\t" USB);
    TICK_UNTIL(jw_mlp1_xylem_audio_output() == JW_PLATFORM_AUDIO_OUTPUT_USB);
    for (int back = 1; back >= 0; back--) {
        t_write("amixer.log", "");
        jw__xylem_hold_speaker();
        CHECK(AMP("off"));
        /* Longer than the wait after a wake: only the wake starts that. */
        t_nap(JW_XYLEM_USB_BACK_MS + 50);
        CHECK(!AMP("on"));
        jw__xylem_hold_speaker_awake();
        CHECK(jw_mlp1_xylem_audio_tick() == 0);   /* the card isn't gone yet */
        t_write("cards", "");
        guest_sinks(NULL);
        jw_mlp1_xylem_audio_reconcile("test");
        TICK_UNTIL(jw_mlp1_xylem_audio_output() == JW_PLATFORM_AUDIO_OUTPUT_SPEAKER);
        CHECK(strcmp(t_read("default"), BOARD "\n") == 0 && !AMP("on"));
        if (back) {
            t_write("cards", USB_CARD);
            guest_sinks("3\t" USB);
            TICK_UNTIL(jw_mlp1_xylem_audio_output() == JW_PLATFORM_AUDIO_OUTPUT_USB);
            t_nap(JW_XYLEM_USB_BACK_MS + 50);
            CHECK(jw_mlp1_xylem_audio_tick() == 0 && !AMP("on"));
        }
    }
    TICK_UNTIL(AMP("on"));
    CHECK(jw_mlp1_xylem_audio_output() == JW_PLATFORM_AUDIO_OUTPUT_SPEAKER);

    /* Without it: a sleep on the speaker leaves the speaker alone. */
    t_write("amixer.log", "");
    jw__xylem_hold_speaker();
    jw__xylem_hold_speaker_awake();
    CHECK(jw_mlp1_xylem_audio_tick() == 0 && !AMP("off"));
}

#define OUTPUT(o) (jw_mlp1_xylem_audio_output() == JW_PLATFORM_AUDIO_OUTPUT_##o)
#define DEFAULT_IS(sink) (strcmp(t_read("default"), sink "\n") == 0)
#define LEVEL_IS(sink, level) (strcmp(t_read("level." sink), level "\n") == 0)

/* A TV: after the headphones, USB-C and Bluetooth, before the speaker, with a
   level of its own. */
static void tv(int feed, int untold) {
    unsigned events = 0;
    jw_mlp1_xylem_levels(40, -1);
    guest_sinks(NULL);
    t_write("default", BOARD "\n");
    t_write("level." BOARD, "40\n");
    t_write("level." TV, "55\n");
    t_write("jack", "off\n");
    t_write("hdmi-audio", "off\n");
    jw_mlp1_xylem_audio_reconcile("test");
    CHECK(OUTPUT(SPEAKER));

    /* It comes: full the first time, set before the sound moves. */
    t_write("log", "");
    guest_sinks("3\t" TV);
    t_write("hdmi-audio", TV "\n");
    TICK_UNTIL(OUTPUT(HDMI));
    CHECK(events == JW_PLATFORM_AUDIO_EVENT_OUTPUT_CHANGED);
    CHECK(DEFAULT_IS(TV) && LEVEL_IS(TV, "100") && LEVEL_IS(BOARD, "40"));
    const char *log = t_read("log");
    CHECK(strstr(log, "set-sink-volume " TV) < strstr(log, "set-default-sink " TV));
    CHECK(jw_mlp1_xylem_audio_outputs() & JW_PLATFORM_AUDIO_OUTPUT_BIT(JW_PLATFORM_AUDIO_OUTPUT_HDMI));

    /* Turned down there: headphones play at the others' level, and the TV
       still has its own when they are out again. */
    jw_mlp1_xylem_level_set(70);
    t_write("level." TV, "70\n");
    t_write("level." BOARD, "90\n");
    t_write("jack", "on\n");
    jw_mlp1_xylem_audio_reconcile("test");
    CHECK(OUTPUT(HEADSET) && DEFAULT_IS(BOARD) && LEVEL_IS(BOARD, "40") && LEVEL_IS(TV, "70"));
    jw_mlp1_xylem_level_set(30);
    t_write("level." BOARD, "30\n");
    t_write("jack", "off\n");
    t_write("level." TV, "100\n");   /* a new sink */
    jw_mlp1_xylem_audio_reconcile("test");
    CHECK(OUTPUT(HDMI) && DEFAULT_IS(TV) && LEVEL_IS(TV, "70"));

    /* It goes, and its sink with it: PulseAudio took the board's by itself, at
       whatever that last had. */
    events = 0;
    guest_sinks(NULL);
    t_write("default", BOARD "\n");
    t_write("level." BOARD, "90\n");
    t_write("hdmi-audio", "off\n");
    TICK_UNTIL(OUTPUT(SPEAKER));
    CHECK(events == JW_PLATFORM_AUDIO_EVENT_OUTPUT_CHANGED);
    CHECK(t_has("log", "set-sink-volume " BOARD " 30%") && LEVEL_IS(BOARD, "30"));

    /* It comes with a headphone in: nothing moves, coming or going. */
    t_write("jack", "on\n");
    jw_mlp1_xylem_audio_reconcile("test");
    t_write("log", "");
    events = 0;
    guest_sinks("4\t" TV);
    t_write("hdmi-audio", TV "\n");
    for (int i = 0; i < 5; i++) {
        events |= jw_mlp1_xylem_audio_tick();
    }
    t_write("hdmi-audio", "off\n");
    for (int i = 0; i < 5; i++) {
        events |= jw_mlp1_xylem_audio_tick();
    }
    CHECK(events == 0 && OUTPUT(HEADSET) && !t_read("log")[0]);
    t_write("jack", "off\n");
    t_write("hdmi-audio", TV "\n");
    TICK_UNTIL(OUTPUT(HDMI));

    /* A USB card and a headset come first; the TV is next when they go. */
    t_write("sinks", "0\t" BOARD "\t-\n4\t" TV "\t-\n5\t" USB "\t-\n");
    t_write("cards", USB_CARD);
    TICK_UNTIL(OUTPUT(USB));
    CHECK(DEFAULT_IS(USB) && LEVEL_IS(USB, "30"));
    t_write("cards", "");
    TICK_UNTIL(OUTPUT(HDMI));
    CHECK(DEFAULT_IS(TV) && LEVEL_IS(TV, "70"));
    t_write("hci0", "");
    t_nap(50);
    TICK_UNTIL(jw_xylem_bt_audio_fd() >= 0);
    t_write("sinks", "0\t" BOARD "\t-\n4\t" TV "\t-\n6\t" BUDS "\t-\n");
    event(feed, "Event 'new' on sink #6\n");
    TICK_UNTIL(OUTPUT(BLUETOOTH));
    CHECK(DEFAULT_IS(BUDS));
    guest_sinks("4\t" TV);
    event(feed, "Event 'remove' on sink #6\n");
    TICK_UNTIL(OUTPUT(HDMI));
    CHECK(DEFAULT_IS(TV) && LEVEL_IS(TV, "70"));
    CHECK(unlink(t_path("hci0")) == 0);
    t_nap(50);
    TICK_UNTIL(jw_xylem_bt_audio_fd() == -1);

    /* The TV chosen by hand with headphones in, and then a headset connects,
       which PulseAudio makes the default by itself: still the TV, and the
       streams go to no other sink on the way. */
    t_write("jack", "on\n");
    jw_mlp1_xylem_audio_reconcile("test");
    CHECK(OUTPUT(HEADSET) && DEFAULT_IS(BOARD));
    CHECK(jw_mlp1_xylem_route_audio(JW_PLATFORM_AUDIO_OUTPUT_HDMI) == 0);
    t_write("hci0", "");
    t_nap(50);
    TICK_UNTIL(jw_xylem_bt_audio_fd() >= 0);
    t_write("sinks", "0\t" BOARD "\t-\n4\t" TV "\t-\n7\t" BUDS "\t-\n");
    t_write("default", BUDS "\n");
    t_write("log", "");
    events = 0;
    event(feed, "Event 'new' on sink #7\n");
    TICK_UNTIL(events & JW_PLATFORM_AUDIO_EVENT_BLUETOOTH_CONNECTED);
    CHECK(OUTPUT(HDMI) && DEFAULT_IS(TV) && LEVEL_IS(TV, "70"));
    CHECK(!t_has("log", "set-default-sink " BOARD) && !t_has("log", "move-sink-input 7 " BOARD));
    guest_sinks("4\t" TV);
    event(feed, "Event 'remove' on sink #7\n");
    CHECK(unlink(t_path("hci0")) == 0);
    t_nap(50);
    TICK_UNTIL(jw_xylem_bt_audio_fd() == -1);
    t_write("jack", "off\n");
    jw_mlp1_xylem_audio_reconcile("test");

    /* A jawakad that starts with a game on the TV: it routes before it knows
       the stored levels, and leaves the TV's alone until then. */
    s_xylem_route = JW_PLATFORM_AUDIO_OUTPUT_UNKNOWN;
    s_xylem_own_sink_left = false;
    s_xylem_level = s_xylem_tv_level = untold;
    t_write("level." TV, "30\n");
    t_write("log", "");
    jw_mlp1_xylem_init();
    CHECK(OUTPUT(HDMI) && LEVEL_IS(TV, "30") && !t_has("log", "set-sink-volume"));
    jw_mlp1_xylem_levels(25, 60);
    jw_mlp1_xylem_audio_reconcile("test");
    CHECK(OUTPUT(HDMI) && LEVEL_IS(TV, "60"));
    CHECK(jw_mlp1_xylem_route_audio(JW_PLATFORM_AUDIO_OUTPUT_SPEAKER) == 0);
    CHECK(DEFAULT_IS(BOARD) && LEVEL_IS(BOARD, "25"));
}

int main(void) {
    t_init();
    int untold = s_xylem_tv_level;   /* what a jawakad starts with */
    signal(SIGPIPE, SIG_IGN);
    setenv("LEAF_XYLEM_RADIO", "/nonexistent/xylem-radio", 1);
    t_script("bin/pactl", fake_pactl);
    t_script("bin/timeout", fake_timeout);
    t_script("bin/amixer", "#!/bin/sh\necho \"$*\" >> $T/amixer.log\n"
                           "case \"$*\" in *Jack*) echo \"  : values=$(cat $T/jack)\" ;; esac\n");
    t_write("jack", "off\n");
    CHECK(mkdir(t_path("snd"), 0755) == 0);
    t_write("snd/pcmC1D0p", "");   /* the USB card's playback device */
    t_write("inputs", "7\t0\t12\tprotocol-native.c\ts16le 2ch 48000Hz\n"
                      "9\t0\t13\tprotocol-native.c\ts16le 2ch 48000Hz\n");
    sinks(NULL);
    CHECK(mkfifo(t_path("events"), 0600) == 0);
    int feed = open(t_path("events"), O_RDWR | O_CLOEXEC);
    CHECK(feed >= 0);
    unsigned events = 0;

    /* No adapter: no child, no pactl. */
    jw_mlp1_xylem_init();
    for (int i = 0; i < 5; i++) {
        events |= jw_mlp1_xylem_audio_tick();
        t_nap(30);
    }
    CHECK(events == 0 && jw_xylem_bt_audio_fd() == -1);
    CHECK(access(t_path("log"), F_OK) != 0);
    CHECK(jw_mlp1_xylem_audio_output() == JW_PLATFORM_AUDIO_OUTPUT_SPEAKER);

    /* An adapter, no headset. Streams coming and going cost no listing. */
    t_write("hci0", "");
    TICK_UNTIL(jw_xylem_bt_audio_fd() >= 0);
    t_nap(400);
    TICK_UNTIL(s_settle_ms == 0);
    t_write("log", "");
    event(feed, "Event 'new' on sink-input #7\nEvent 'change' on sink #0\n"
                "Event 'remove' on sink-input #7\nEvent 'new' on client #3\n");
    for (int i = 0; i < 20; i++) {
        events |= jw_mlp1_xylem_audio_tick();
        t_nap(10);
    }
    CHECK(events == 0 && !t_read("log")[0]);
    CHECK((jw_mlp1_xylem_audio_outputs() &
           JW_PLATFORM_AUDIO_OUTPUT_BIT(JW_PLATFORM_AUDIO_OUTPUT_BLUETOOTH)) == 0);
    CHECK(jw_mlp1_xylem_route_audio(JW_PLATFORM_AUDIO_OUTPUT_BLUETOOTH) == -1);

    /* A headset connects (the event split over two reads): it takes over from
       the speaker, default sink first, then both streams. */
    sinks("1\t" BUDS);
    event(feed, "Event 'new' on si");
    events |= jw_mlp1_xylem_audio_tick();
    event(feed, "nk #1\n");
    TICK_UNTIL(jw_mlp1_xylem_audio_output() == JW_PLATFORM_AUDIO_OUTPUT_BLUETOOTH);
    CHECK(events & JW_PLATFORM_AUDIO_EVENT_BLUETOOTH_CONNECTED);
    CHECK(events & JW_PLATFORM_AUDIO_EVENT_OUTPUT_CHANGED);
    CHECK(strcmp(t_read("log"), "list short sinks\nset-default-sink " BUDS "\n"
                                "list short sink-inputs\nmove-sink-input 7 " BUDS "\n"
                                "move-sink-input 9 " BUDS "\n") == 0);
    CHECK(jw_mlp1_xylem_audio_outputs() &
          JW_PLATFORM_AUDIO_OUTPUT_BIT(JW_PLATFORM_AUDIO_OUTPUT_BLUETOOTH));

    /* Chosen by hand: the speaker, with the headset still there. */
    CHECK(jw_mlp1_xylem_route_audio(JW_PLATFORM_AUDIO_OUTPUT_SPEAKER) == 0);
    CHECK(t_has("default", BOARD));
    CHECK(t_has("log", "move-sink-input 7 " BOARD));
    /* A reconcile (a game starting, a wake) goes back to the policy's choice. */
    jw_mlp1_xylem_audio_reconcile("test");
    CHECK(jw_mlp1_xylem_audio_output() == JW_PLATFORM_AUDIO_OUTPUT_BLUETOOTH);
    CHECK(t_has("default", BUDS));

    /* It goes: the speaker plays, and is the default PulseAudio keeps. */
    events = 0;
    sinks(NULL);
    event(feed, "Event 'remove' on sink #1\n");
    TICK_UNTIL(jw_mlp1_xylem_audio_output() == JW_PLATFORM_AUDIO_OUTPUT_SPEAKER);
    CHECK(events & JW_PLATFORM_AUDIO_EVENT_BLUETOOTH_DISCONNECTED);
    CHECK(t_has("default", BOARD));

    /* Wired headphones win: the headset is there to choose, and not taken. */
    t_write("jack", "on\n");
    jw_mlp1_xylem_audio_reconcile("test");
    CHECK(jw_mlp1_xylem_audio_output() == JW_PLATFORM_AUDIO_OUTPUT_HEADSET);
    events = 0;
    sinks("2\t" BUDS);
    t_write("default", BUDS "\n");   /* PulseAudio took it by itself */
    event(feed, "Event 'new' on sink #2\n");
    TICK_UNTIL(events & JW_PLATFORM_AUDIO_EVENT_BLUETOOTH_CONNECTED);
    CHECK(jw_mlp1_xylem_audio_output() == JW_PLATFORM_AUDIO_OUTPUT_HEADSET);
    CHECK(t_has("default", BOARD));
    t_write("jack", "off\n");
    jw_mlp1_xylem_audio_reconcile("test");
    CHECK(jw_mlp1_xylem_audio_output() == JW_PLATFORM_AUDIO_OUTPUT_BLUETOOTH);

    /* PulseAudio restarts: the headset goes with it and comes back. */
    events = 0;
    t_write("down", "");
    CHECK(kill(s_sub_pid, SIGKILL) == 0);
    TICK_UNTIL(jw_mlp1_xylem_audio_output() == JW_PLATFORM_AUDIO_OUTPUT_SPEAKER);
    CHECK(events & JW_PLATFORM_AUDIO_EVENT_BLUETOOTH_DISCONNECTED);
    CHECK(unlink(t_path("down")) == 0);
    events = 0;
    TICK_UNTIL(jw_mlp1_xylem_audio_output() == JW_PLATFORM_AUDIO_OUTPUT_BLUETOOTH);
    CHECK(events & JW_PLATFORM_AUDIO_EVENT_BLUETOOTH_CONNECTED);

    /* A PulseAudio that does not answer holds the loop for a bounded time. */
    t_write("stuck", "");
    long long started = t_ms();
    CHECK(jw_xylem_bt_audio_route() == -1);
    CHECK(t_ms() - started < 2500);
    CHECK(unlink(t_path("stuck")) == 0);

    /* The adapter goes: the child ends with it. */
    CHECK(unlink(t_path("hci0")) == 0);
    sinks(NULL);
    TICK_UNTIL(jw_xylem_bt_audio_fd() == -1);
    CHECK(jw_mlp1_xylem_audio_output() == JW_PLATFORM_AUDIO_OUTPUT_SPEAKER);

    /* A stuck PulseAudio bounds the shell pactl calls too (route and sink probe). */
    t_write("stuck", "");
    started = t_ms();
    CHECK(jw__xylem_route_sink(BOARD, -1) == -1);
    CHECK(t_ms() - started < 10000);
    started = t_ms();
    CHECK(!jw_mlp1_xylem_sink_open());
    CHECK(t_ms() - started < 10000);
    CHECK(unlink(t_path("stuck")) == 0);
    t_write("default", "");
    CHECK(jw__xylem_route_sink(BOARD, -1) == 0);
    CHECK(t_has("default", BOARD));
    CHECK(jw_mlp1_xylem_sink_open());

    own_sink_again();
    speaker_quiet_after_sleep();
    tv(feed, untold);

    jw_mlp1_xylem_shutdown();
    printf("xylem-bt-audio-test: ok\n");
    return 0;
}

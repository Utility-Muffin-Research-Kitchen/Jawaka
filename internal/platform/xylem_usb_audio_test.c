/* The RG DS Plus's sinks on xylem against a fake pactl: a USB sound card with
 * something to play on takes the sound and one without doesn't, and a
 * PulseAudio that starts again gets its route and level back. Linux only. */
#define _GNU_SOURCE
#include "internal/platform/xylem_test_util.h"

#include <sys/socket.h>
#include <sys/un.h>

#define JW_XYLEM_BT_ADAPTER t_path("hci0")
#define JW_XYLEM_ASOUND_CARDS t_path("cards")
#define JW_XYLEM_SND_DIR t_path("snd")
#define JW_XYLEM_TV_AUDIO_FILE t_path("hdmi-audio")
#define JW_XYLEM_PULSE_SOCKET t_path("native")
#define JW_XYLEM_ROUTE_RETRY_MS 100LL
#include "internal/platform/device_mlp1_xylem.c"

#define OWN_CARDS \
    " 0 [rk817hp        ]: simple-card - rk817_hp\n" \
    "                      rk817_hp\n" \
    " 1 [aw88166        ]: aw88166 - aw88166\n" \
    "                      aw88166\n"
#define USB_CARD(n, name) \
    " " n " [" name "]: USB-Audio - " name "\n" \
    "                      Somebody " name " at usb-fd880000.usb-1, full speed\n"
#define USB_BIT JW_PLATFORM_AUDIO_OUTPUT_BIT(JW_PLATFORM_AUDIO_OUTPUT_USB)

/* Each sink's level is a file, sinks/NAME; the default's name another. */
static const char fake_pactl[] =
    "#!/bin/sh\n"
    "echo \"$*\" >> $T/log\n"
    "[ -f $T/down ] && exit 1\n"
    "s=$2; [ \"$s\" = @DEFAULT_SINK@ ] && s=$(cat $T/default)\n"
    "case \"$1\" in\n"
    "get-default-sink) cat $T/default ;;\n"
    "set-default-sink) [ -f $T/sinks/$2 ] || exit 1; echo $2 > $T/default ;;\n"
    "get-sink-volume) echo \"Volume: front-left: 1 / $(cat $T/sinks/$s)% / 0 dB\" ;;\n"
    "set-sink-volume) [ -f $T/sinks/$s ] || exit 1; echo ${3%\\%} > $T/sinks/$s ;;\n"
    "list) n=0; [ \"$3\" = sinks ] || exit 0\n"
    "  for f in $T/sinks/*; do echo \"$n\t${f##*/}\tmodule-alsa-sink.c\tx\tIDLE\"; n=$((n + 1)); done ;;\n"
    "esac\n";

/* What a PulseAudio starts with (the OS's xylem.pa), then its socket. */
static void pulse_starts(void) {
    CHECK(system("rm -rf $T/sinks $T/native; mkdir $T/sinks; "
                 "echo 38 > $T/sinks/leaf_speaker; echo 38 > $T/sinks/leaf_headphones; "
                 "echo leaf_speaker > $T/default") == 0);
    struct sockaddr_un at = { .sun_family = AF_UNIX };
    snprintf(at.sun_path, sizeof(at.sun_path), "%s", t_path("native"));
    static int fd = -1;
    if (fd >= 0) {
        close(fd);
    }
    fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    CHECK(fd >= 0 && bind(fd, (struct sockaddr *)&at, sizeof(at)) == 0);
}

/* The platform's tick (device_mlp1.c), for ms. */
static unsigned tick(int ms) {
    unsigned events = 0;
    for (long long until = t_ms() + ms; t_ms() < until; t_nap(10)) {
        events |= jw_mlp1_xylem_audio_retry();
        events |= jw_mlp1_xylem_audio_tick();
    }
    return events;
}

/* What Leaf's volume keys do (jw__mlp1_set_volume_percent). */
static void level(int percent) {
    char cmd[96];
    snprintf(cmd, sizeof(cmd), "pactl set-sink-volume @DEFAULT_SINK@ %d%%", percent);
    jw_mlp1_xylem_level_set(percent);
    jw_mlp1_xylem_volume_refused(jw__xylem_shell(cmd) == 0 ? -1 : percent);
}

#define PLAYS_ON(sink) (strcmp(t_read("default"), sink "\n") == 0)

int main(void) {
    t_init();
    CHECK(jw_xylem_board_current()->speaker_sink != NULL);
    setenv("LEAF_XYLEM_RADIO", "/nonexistent/xylem-radio", 1);
    t_script("bin/pactl", fake_pactl);
    t_script("bin/timeout", "#!/bin/sh\nshift 3; exec \"$@\"\n");
    t_script("bin/amixer", "#!/bin/sh\necho \"  : values=$(cat $T/jack)\"\n");
    t_write("jack", "off\n");
    t_write("cards", OWN_CARDS);
    CHECK(mkdir(t_path("snd"), 0755) == 0);
    t_write("snd/pcmC0D0p", "");
    t_write("snd/pcmC1D0p", "");
    pulse_starts();

    /* No USB card: the speaker, and no pactl from the ticks after. */
    jw_mlp1_xylem_init();
    CHECK(jw_mlp1_xylem_audio_output() == JW_PLATFORM_AUDIO_OUTPUT_SPEAKER);
    level(70);
    t_write("log", "");
    CHECK(tick(300) == 0 && !t_read("log")[0]);

    /* A microphone: an ALSA card with only a capture device. */
    t_write("snd/pcmC2D0c", "");
    t_write("cards", OWN_CARDS USB_CARD("2", "Microphone     "));
    CHECK(tick(300) == 0 && !t_read("log")[0]);
    CHECK(!(jw_mlp1_xylem_audio_outputs() & USB_BIT));
    CHECK(PLAYS_ON("leaf_speaker"));

    /* A headset beside it, card 10: the OS makes leaf_usb, the sound goes
       there at the speaker's level. */
    t_write("sinks/leaf_usb", "100\n");
    t_write("snd/pcmC10D0p", "");
    t_write("cards", OWN_CARDS USB_CARD("2", "Microphone     ")
                     "10 [Headset        ]: USB-Audio - Headset\n");
    CHECK(tick(100) & JW_PLATFORM_AUDIO_EVENT_OUTPUT_CHANGED);
    CHECK(jw_mlp1_xylem_audio_output() == JW_PLATFORM_AUDIO_OUTPUT_USB);
    CHECK(jw_mlp1_xylem_audio_outputs() & USB_BIT);
    CHECK(PLAYS_ON("leaf_usb"));
    CHECK(strcmp(t_read("sinks/leaf_usb"), "70\n") == 0);

    /* Out, and the speaker turned down. It comes back after its card, and
       PulseAudio makes it the default before Leaf looks: at Leaf's level. */
    t_write("cards", OWN_CARDS USB_CARD("2", "Microphone     "));
    CHECK(unlink(t_path("snd/pcmC10D0p")) == 0 && unlink(t_path("sinks/leaf_usb")) == 0);
    t_write("default", "leaf_speaker\n");
    t_write("log", "");
    CHECK(tick(100) & JW_PLATFORM_AUDIO_EVENT_OUTPUT_CHANGED);
    CHECK(strstr(t_read("log"), "set-default-sink leaf_speaker") != NULL);
    level(20);
    t_write("snd/pcmC10D0p", "");
    t_write("cards", OWN_CARDS USB_CARD("2", "Microphone     ")
                     "10 [Headset        ]: USB-Audio - Headset\n");
    (void)tick(30);
    t_write("sinks/leaf_usb", "100\n");
    t_write("default", "leaf_usb\n");
    CHECK(tick(250) & JW_PLATFORM_AUDIO_EVENT_OUTPUT_CHANGED);
    CHECK(PLAYS_ON("leaf_usb"));
    CHECK(strcmp(t_read("sinks/leaf_usb"), "20\n") == 0);

    /* PulseAudio starts again, and leaf_usb comes a moment after it: back to
       the headset, at the level Leaf has. */
    level(55);
    pulse_starts();
    CHECK(tick(150) == 0);
    CHECK(PLAYS_ON("leaf_speaker"));
    t_write("sinks/leaf_usb", "100\n");
    CHECK(tick(250) & JW_PLATFORM_AUDIO_EVENT_OUTPUT_CHANGED);
    CHECK(PLAYS_ON("leaf_usb"));
    CHECK(strcmp(t_read("sinks/leaf_usb"), "55\n") == 0);
    t_write("log", "");
    CHECK(tick(300) == 0 && !t_read("log")[0]);

    /* The speaker chosen by hand, with the headset in: still the speaker. */
    CHECK(jw_mlp1_xylem_route_audio(JW_PLATFORM_AUDIO_OUTPUT_SPEAKER) == 0);
    pulse_starts();
    t_write("sinks/leaf_usb", "100\n");
    CHECK(tick(250) & JW_PLATFORM_AUDIO_EVENT_OUTPUT_CHANGED);
    CHECK(jw_mlp1_xylem_audio_output() == JW_PLATFORM_AUDIO_OUTPUT_SPEAKER);
    CHECK(PLAYS_ON("leaf_speaker"));
    CHECK(strcmp(t_read("sinks/leaf_speaker"), "55\n") == 0);

    /* Turned down on the headset, which then goes, its sink first: PulseAudio
       is on the speaker before Leaf looks, and the speaker plays no louder. */
    jw_mlp1_xylem_audio_reconcile("test");
    CHECK(PLAYS_ON("leaf_usb"));
    level(30);
    t_write("cards", OWN_CARDS USB_CARD("2", "Microphone     "));
    CHECK(unlink(t_path("snd/pcmC10D0p")) == 0 && unlink(t_path("sinks/leaf_usb")) == 0);
    t_write("default", "leaf_speaker\n");
    CHECK(tick(100) & JW_PLATFORM_AUDIO_EVENT_OUTPUT_CHANGED);
    CHECK(PLAYS_ON("leaf_speaker"));
    CHECK(strcmp(t_read("sinks/leaf_speaker"), "30\n") == 0);

    /* It comes back, and goes with the old PulseAudio: the speaker. */
    t_write("sinks/leaf_usb", "100\n");
    t_write("snd/pcmC10D0p", "");
    t_write("cards", OWN_CARDS "10 [Headset        ]: USB-Audio - Headset\n");
    CHECK(tick(100) & JW_PLATFORM_AUDIO_EVENT_OUTPUT_CHANGED);
    CHECK(PLAYS_ON("leaf_usb"));
    level(55);
    CHECK(unlink(t_path("snd/pcmC10D0p")) == 0);
    t_write("cards", OWN_CARDS);
    pulse_starts();
    (void)tick(250);
    CHECK(jw_mlp1_xylem_audio_output() == JW_PLATFORM_AUDIO_OUTPUT_SPEAKER);
    CHECK(PLAYS_ON("leaf_speaker"));

    /* A wired headset has the same PulseAudio to come back from. */
    t_write("jack", "on\n");
    jw_mlp1_xylem_audio_reconcile("test");
    CHECK(PLAYS_ON("leaf_headphones"));
    pulse_starts();
    CHECK(tick(250) & JW_PLATFORM_AUDIO_EVENT_OUTPUT_CHANGED);
    CHECK(PLAYS_ON("leaf_headphones"));
    CHECK(strcmp(t_read("sinks/leaf_headphones"), "55\n") == 0);

    /* A level set while PulseAudio is down: the one that starts gets it. */
    t_write("down", "");
    level(20);
    CHECK(unlink(t_path("down")) == 0);
    pulse_starts();
    (void)tick(250);
    CHECK(strcmp(t_read("sinks/leaf_headphones"), "20\n") == 0);

    /* A TV, with its own level: a PulseAudio that starts again gets it back,
       also when leaf_hdmi comes a moment later. */
    t_write("jack", "off\n");
    jw_mlp1_xylem_audio_reconcile("test");
    t_write("sinks/leaf_hdmi", "55\n");
    t_write("hdmi-audio", "leaf_hdmi\n");
    CHECK(tick(100) & JW_PLATFORM_AUDIO_EVENT_OUTPUT_CHANGED);
    CHECK(PLAYS_ON("leaf_hdmi"));
    level(80);
    pulse_starts();
    (void)tick(150);
    CHECK(PLAYS_ON("leaf_speaker"));
    t_write("sinks/leaf_hdmi", "100\n");
    (void)tick(250);
    CHECK(PLAYS_ON("leaf_hdmi"));
    CHECK(strcmp(t_read("sinks/leaf_hdmi"), "80\n") == 0);

    /* The TV's level refused by a PulseAudio that doesn't answer, and the TV
       gone when it does again: the speaker keeps the others' level. */
    t_write("down", "");
    level(65);
    t_write("hdmi-audio", "off\n");
    (void)tick(50);
    CHECK(unlink(t_path("down")) == 0 && unlink(t_path("sinks/leaf_hdmi")) == 0);
    t_write("default", "leaf_speaker\n");
    t_write("sinks/leaf_speaker", "38\n");
    CHECK(tick(250) & JW_PLATFORM_AUDIO_EVENT_OUTPUT_CHANGED);
    CHECK(PLAYS_ON("leaf_speaker"));
    CHECK(strcmp(t_read("sinks/leaf_speaker"), "20\n") == 0);

    /* USB-C headphones pulled out with a TV on: the TV keeps its own level. */
    t_write("sinks/leaf_hdmi", "100\n");
    t_write("hdmi-audio", "leaf_hdmi\n");
    CHECK(tick(100) & JW_PLATFORM_AUDIO_EVENT_OUTPUT_CHANGED);
    CHECK(PLAYS_ON("leaf_hdmi") && strcmp(t_read("sinks/leaf_hdmi"), "65\n") == 0);
    t_write("sinks/leaf_usb", "100\n");
    t_write("snd/pcmC10D0p", "");
    t_write("cards", OWN_CARDS "10 [Headset        ]: USB-Audio - Headset\n");
    CHECK(tick(100) & JW_PLATFORM_AUDIO_EVENT_OUTPUT_CHANGED);
    CHECK(PLAYS_ON("leaf_usb") && strcmp(t_read("sinks/leaf_usb"), "20\n") == 0);
    t_write("cards", OWN_CARDS);
    CHECK(unlink(t_path("snd/pcmC10D0p")) == 0 && unlink(t_path("sinks/leaf_usb")) == 0);
    t_write("default", "leaf_hdmi\n");
    CHECK(tick(100) & JW_PLATFORM_AUDIO_EVENT_OUTPUT_CHANGED);
    CHECK(PLAYS_ON("leaf_hdmi") && strcmp(t_read("sinks/leaf_hdmi"), "65\n") == 0);

    jw_mlp1_xylem_shutdown();
    printf("xylem-usb-audio-test: ok\n");
    return 0;
}

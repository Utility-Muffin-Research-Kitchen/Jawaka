/* The touchscreen watched for activity, taps and swipes (xylem_touch_watch.c),
   with a FIFO standing in for the device. A FIFO has no axes to ask for, so
   the watch takes the panel's own 1024x768. */
#include "internal/platform/xylem_touch_watch.h"
#include "internal/platform/xylem_test_util.h"

#include <fcntl.h>
#include <linux/input.h>

static int s_writer = -1;

static long long s_clock_ms;   /* the time the events carry */

static void send(unsigned short type, unsigned short code, int value) {
    struct input_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.input_event_sec = s_clock_ms / 1000;
    ev.input_event_usec = (s_clock_ms % 1000) * 1000;
    ev.type = type;
    ev.code = code;
    ev.value = value;
    CHECK(write(s_writer, &ev, sizeof(ev)) == (ssize_t)sizeof(ev));
}

/* One finger down at (x, y). */
static void finger_down(int x, int y) {
    send(EV_ABS, ABS_MT_SLOT, 0);
    send(EV_ABS, ABS_MT_TRACKING_ID, 11);
    send(EV_ABS, ABS_MT_POSITION_X, x);
    send(EV_ABS, ABS_MT_POSITION_Y, y);
    send(EV_KEY, BTN_TOUCH, 1);
    send(EV_ABS, ABS_X, x);
    send(EV_ABS, ABS_Y, y);
    send(EV_SYN, SYN_REPORT, 0);
}

static void finger_to(int x, int y) {
    send(EV_ABS, ABS_MT_POSITION_X, x);
    send(EV_ABS, ABS_MT_POSITION_Y, y);
    send(EV_ABS, ABS_X, x);
    send(EV_ABS, ABS_Y, y);
    send(EV_SYN, SYN_REPORT, 0);
}

static void finger_up(void) {
    send(EV_ABS, ABS_MT_TRACKING_ID, -1);
    send(EV_KEY, BTN_TOUCH, 0);
    send(EV_SYN, SYN_REPORT, 0);
}

int main(void) {
    t_init();
    jw_xylem_touch_watch watch;
    jw_xylem_touch_watch_init(&watch);
    CHECK(jw_xylem_touch_watch_fd(&watch) == -1);

    /* No touchscreen yet: nothing, and not asked again before its time. */
    setenv("JAWAKA_XYLEM_TOUCH_NODE", t_path("touch"), 1);
    CHECK(!jw_xylem_touch_watch_tick(&watch, 1000));
    CHECK(jw_xylem_touch_watch_fd(&watch) == -1);
    CHECK(mkfifo(t_path("touch"), 0600) == 0);
    CHECK(!jw_xylem_touch_watch_tick(&watch, 2000));
    CHECK(jw_xylem_touch_watch_fd(&watch) == -1);

    /* Found at the next look; an untouched screen is no activity. */
    CHECK(!jw_xylem_touch_watch_tick(&watch, 7000));
    CHECK(jw_xylem_touch_watch_fd(&watch) >= 0);
    s_writer = open(t_path("touch"), O_WRONLY | O_NONBLOCK);
    CHECK(s_writer >= 0);
    CHECK(!jw_xylem_touch_watch_tick(&watch, 7100));

    /* A finger lands: activity, and for as long as it stays, however still.
       It began once. */
    CHECK(!jw_xylem_touch_watch_began(&watch));
    send(EV_ABS, ABS_MT_TRACKING_ID, 7);
    send(EV_ABS, ABS_MT_POSITION_X, 512);
    send(EV_KEY, BTN_TOUCH, 1);
    send(EV_SYN, SYN_REPORT, 0);
    CHECK(jw_xylem_touch_watch_tick(&watch, 7200));
    CHECK(jw_xylem_touch_watch_began(&watch));
    CHECK(!jw_xylem_touch_watch_began(&watch));
    CHECK(jw_xylem_touch_watch_tick(&watch, 7300));
    CHECK(jw_xylem_touch_watch_tick(&watch, 60000));

    /* It moves, then lifts: the lift is the last of it. */
    send(EV_ABS, ABS_MT_POSITION_X, 600);
    send(EV_SYN, SYN_REPORT, 0);
    CHECK(jw_xylem_touch_watch_tick(&watch, 60100));
    send(EV_ABS, ABS_MT_TRACKING_ID, -1);
    send(EV_KEY, BTN_TOUCH, 0);
    send(EV_SYN, SYN_REPORT, 0);
    CHECK(jw_xylem_touch_watch_tick(&watch, 60200));
    CHECK(!jw_xylem_touch_watch_tick(&watch, 60300));
    CHECK(!jw_xylem_touch_watch_take_tap(&watch, NULL, NULL));

    /* A tap: one finger, down and up at once where it landed. Where, in
       thousandths of the panel, and only once. */
    int tap_x = -1, tap_y = -1;
    s_clock_ms = 100000;
    finger_down(256, 384);
    s_clock_ms += 120;
    finger_up();
    CHECK(jw_xylem_touch_watch_tick(&watch, 60310));
    CHECK(jw_xylem_touch_watch_began(&watch));
    CHECK(jw_xylem_touch_watch_take_tap(&watch, &tap_x, &tap_y));
    CHECK(tap_x == 250 && tap_y == 500);
    CHECK(!jw_xylem_touch_watch_take_tap(&watch, &tap_x, &tap_y));
    CHECK(!jw_xylem_touch_watch_tick(&watch, 60320));

    /* A finger that trembles is still a tap, and it is where it landed. */
    s_clock_ms += 1000;
    finger_down(1023, 0);
    s_clock_ms += 40;
    finger_to(1010, 9);
    s_clock_ms += 40;
    finger_up();
    CHECK(jw_xylem_touch_watch_tick(&watch, 60330));
    CHECK(jw_xylem_touch_watch_take_tap(&watch, &tap_x, &tap_y));
    CHECK(tap_x == 1000 && tap_y == 0);

    /* A press held, a drag and two fingers are not. */
    s_clock_ms += 1000;
    finger_down(256, 384);
    s_clock_ms += 700;
    finger_up();
    CHECK(jw_xylem_touch_watch_tick(&watch, 60340));
    CHECK(!jw_xylem_touch_watch_take_tap(&watch, NULL, NULL));

    s_clock_ms += 1000;
    finger_down(256, 384);
    s_clock_ms += 50;
    finger_to(400, 384);
    s_clock_ms += 50;
    finger_to(256, 384);
    s_clock_ms += 50;
    finger_up();
    CHECK(jw_xylem_touch_watch_tick(&watch, 60350));
    CHECK(!jw_xylem_touch_watch_take_tap(&watch, NULL, NULL));
    /* There and back again: a swipe that came to nothing. */
    int right = -1, down = -1;
    CHECK(!jw_xylem_touch_watch_take_swipe(&watch, &right, &down));
    CHECK(right == 0 && down == 0);

    s_clock_ms += 1000;
    finger_down(256, 384);
    s_clock_ms += 30;
    send(EV_ABS, ABS_MT_SLOT, 1);
    send(EV_ABS, ABS_MT_TRACKING_ID, 12);
    send(EV_ABS, ABS_MT_POSITION_X, 700);
    send(EV_ABS, ABS_MT_POSITION_Y, 300);
    send(EV_SYN, SYN_REPORT, 0);
    s_clock_ms += 30;
    send(EV_ABS, ABS_MT_TRACKING_ID, -1);
    send(EV_ABS, ABS_MT_SLOT, 0);
    finger_up();
    CHECK(jw_xylem_touch_watch_tick(&watch, 60360));
    CHECK(!jw_xylem_touch_watch_take_tap(&watch, NULL, NULL));
    (void)jw_xylem_touch_watch_began(&watch);

    /* A swipe: one finger that leaves where it landed. Down the panel, a
       quarter of its height: said in thousandths, and only once. A tap's
       worth of the way is part of it. */
    s_clock_ms += 1000;
    finger_down(500, 100);
    s_clock_ms += 30;
    finger_to(503, 110);
    CHECK(jw_xylem_touch_watch_tick(&watch, 60361));
    CHECK(!jw_xylem_touch_watch_take_swipe(&watch, &right, &down));   /* a tap still */
    s_clock_ms += 30;
    finger_to(505, 292);
    CHECK(jw_xylem_touch_watch_tick(&watch, 60362));
    CHECK(jw_xylem_touch_watch_take_swipe(&watch, &right, &down));
    CHECK(right == 0 && down >= 249 && down <= 251);
    int gone = down;
    CHECK(!jw_xylem_touch_watch_take_swipe(&watch, &right, &down));
    /* It goes on while the finger is down, and keeps to the way it set
       out however far the finger wanders across. */
    s_clock_ms += 30;
    finger_to(900, 484);
    CHECK(jw_xylem_touch_watch_tick(&watch, 60363));
    CHECK(jw_xylem_touch_watch_take_swipe(&watch, &right, &down));
    CHECK(right == 0 && down >= 249 && down <= 252);
    gone += down;
    CHECK(gone >= 499 && gone <= 501);   /* nothing lost between two askings */
    /* Back up, past where it began; what it did before it was lifted still
       counts, and no tap comes of it. */
    s_clock_ms += 30;
    finger_to(900, 23);
    s_clock_ms += 30;
    finger_up();
    CHECK(jw_xylem_touch_watch_tick(&watch, 60364));
    CHECK(jw_xylem_touch_watch_take_swipe(&watch, &right, &down));
    CHECK(right == 0 && down >= -602 && down <= -598);
    CHECK(!jw_xylem_touch_watch_take_swipe(&watch, &right, &down));
    CHECK(!jw_xylem_touch_watch_take_tap(&watch, NULL, NULL));

    /* Across, to the left, all of it before anyone looks. */
    s_clock_ms += 1000;
    finger_down(800, 300);
    s_clock_ms += 30;
    finger_to(595, 330);
    s_clock_ms += 30;
    finger_up();
    CHECK(jw_xylem_touch_watch_tick(&watch, 60365));
    CHECK(jw_xylem_touch_watch_take_swipe(&watch, &right, &down));
    CHECK(down == 0 && right >= -201 && right <= -199);

    /* A second finger ends a swipe where it is. */
    s_clock_ms += 1000;
    finger_down(200, 200);
    s_clock_ms += 30;
    finger_to(200, 354);
    CHECK(jw_xylem_touch_watch_tick(&watch, 60366));
    CHECK(jw_xylem_touch_watch_take_swipe(&watch, &right, &down));
    CHECK(right == 0 && down >= 199 && down <= 201);
    send(EV_ABS, ABS_MT_SLOT, 1);
    send(EV_ABS, ABS_MT_TRACKING_ID, 12);
    send(EV_ABS, ABS_MT_POSITION_X, 700);
    send(EV_ABS, ABS_MT_POSITION_Y, 300);
    send(EV_SYN, SYN_REPORT, 0);
    s_clock_ms += 30;
    send(EV_ABS, ABS_X, 200);
    send(EV_ABS, ABS_Y, 700);
    send(EV_SYN, SYN_REPORT, 0);
    send(EV_ABS, ABS_MT_TRACKING_ID, -1);
    send(EV_ABS, ABS_MT_SLOT, 0);
    finger_up();
    CHECK(jw_xylem_touch_watch_tick(&watch, 60367));
    CHECK(!jw_xylem_touch_watch_take_swipe(&watch, &right, &down));
    (void)jw_xylem_touch_watch_began(&watch);

    /* Events were lost while a finger was down: the device is asked, and a
       stand-in that can't answer counts as no finger rather than one held
       for good. */
    send(EV_KEY, BTN_TOUCH, 1);
    send(EV_SYN, SYN_DROPPED, 0);
    CHECK(jw_xylem_touch_watch_tick(&watch, 60400));
    CHECK(!jw_xylem_touch_watch_tick(&watch, 60500));
    CHECK(!jw_xylem_touch_watch_take_tap(&watch, NULL, NULL));

    /* The device goes while a finger is down: no touch is left behind. */
    send(EV_KEY, BTN_TOUCH, 1);
    CHECK(jw_xylem_touch_watch_tick(&watch, 60600));
    jw_xylem_touch_watch_shutdown(&watch);
    CHECK(jw_xylem_touch_watch_fd(&watch) == -1);
    CHECK(!watch.touching);

    close(s_writer);
    printf("xylem-touch-watch-test: ok\n");
    return 0;
}

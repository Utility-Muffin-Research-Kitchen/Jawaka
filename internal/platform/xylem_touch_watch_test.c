/* The touchscreen watched for activity (xylem_touch_watch.c), with a FIFO
   standing in for the device. */
#include "internal/platform/xylem_touch_watch.h"
#include "internal/platform/xylem_test_util.h"

#include <fcntl.h>
#include <linux/input.h>

static int s_writer = -1;

static void send(unsigned short type, unsigned short code, int value) {
    struct input_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.code = code;
    ev.value = value;
    CHECK(write(s_writer, &ev, sizeof(ev)) == (ssize_t)sizeof(ev));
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

    /* A finger lands: activity, and for as long as it stays, however still. */
    send(EV_ABS, ABS_MT_TRACKING_ID, 7);
    send(EV_ABS, ABS_MT_POSITION_X, 512);
    send(EV_KEY, BTN_TOUCH, 1);
    send(EV_SYN, SYN_REPORT, 0);
    CHECK(jw_xylem_touch_watch_tick(&watch, 7200));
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

    /* Events were lost while a finger was down: the device is asked, and a
       stand-in that can't answer counts as no finger rather than one held
       for good. */
    send(EV_KEY, BTN_TOUCH, 1);
    send(EV_SYN, SYN_DROPPED, 0);
    CHECK(jw_xylem_touch_watch_tick(&watch, 60400));
    CHECK(!jw_xylem_touch_watch_tick(&watch, 60500));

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

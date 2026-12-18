/* The lid switch watched for closing and opening (xylem_lid_watch.c), with
   a FIFO standing in for the device. A FIFO can't say how the lid is, so
   the watch begins with it open. */
#include "internal/platform/xylem_lid_watch.h"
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

static void lid(int shut) {
    send(EV_SW, SW_LID, shut);
    send(EV_SYN, SYN_REPORT, 0);
}

int main(void) {
    t_init();
    jw_xylem_lid_watch watch;
    jw_xylem_lid_watch_init(&watch);
    CHECK(jw_xylem_lid_watch_fd(&watch) == -1);

    /* No switch yet: nothing, and not asked again before its time. */
    setenv("JAWAKA_XYLEM_LID_NODE", t_path("lid"), 1);
    jw_xylem_lid_watch_tick(&watch, 1000);
    CHECK(jw_xylem_lid_watch_fd(&watch) == -1);
    CHECK(mkfifo(t_path("lid"), 0600) == 0);
    s_writer = open(t_path("lid"), O_RDWR | O_NONBLOCK);
    CHECK(s_writer >= 0);
    jw_xylem_lid_watch_tick(&watch, 2000);
    CHECK(jw_xylem_lid_watch_fd(&watch) == -1);
    jw_xylem_lid_watch_tick(&watch, 6000);
    CHECK(jw_xylem_lid_watch_fd(&watch) >= 0);
    CHECK(!jw_xylem_lid_watch_take_closed(&watch) && !jw_xylem_lid_watch_take_opened(&watch));

    /* The lid closes: said once. */
    lid(1);
    jw_xylem_lid_watch_tick(&watch, 6010);
    CHECK(jw_xylem_lid_watch_take_closed(&watch));
    CHECK(!jw_xylem_lid_watch_take_closed(&watch));
    CHECK(!jw_xylem_lid_watch_take_opened(&watch));
    /* Said again by the switch while it is shut: no second closing. */
    lid(1);
    jw_xylem_lid_watch_tick(&watch, 6020);
    CHECK(!jw_xylem_lid_watch_take_closed(&watch));

    /* It opens: said once. */
    lid(0);
    jw_xylem_lid_watch_tick(&watch, 6030);
    CHECK(jw_xylem_lid_watch_take_opened(&watch));
    CHECK(!jw_xylem_lid_watch_take_opened(&watch));
    CHECK(!jw_xylem_lid_watch_take_closed(&watch));

    /* Shut and opened again before anyone looked: neither. */
    lid(1);
    lid(0);
    jw_xylem_lid_watch_tick(&watch, 6040);
    CHECK(!jw_xylem_lid_watch_take_closed(&watch) && !jw_xylem_lid_watch_take_opened(&watch));
    /* Shut, opened and shut again before anyone looked: one closing. */
    lid(1);
    jw_xylem_lid_watch_tick(&watch, 6050);
    lid(0);
    lid(1);
    jw_xylem_lid_watch_tick(&watch, 6060);
    CHECK(jw_xylem_lid_watch_take_closed(&watch));
    CHECK(!jw_xylem_lid_watch_take_opened(&watch));

    /* Other switches and keys on the same device are not the lid. */
    send(EV_SW, SW_HEADPHONE_INSERT, 1);
    send(EV_KEY, KEY_POWER, 1);
    send(EV_SYN, SYN_REPORT, 0);
    jw_xylem_lid_watch_tick(&watch, 6070);
    CHECK(!jw_xylem_lid_watch_take_closed(&watch) && !jw_xylem_lid_watch_take_opened(&watch));

    /* Events were lost: the device is asked, and a stand-in that can't
       answer counts as open. */
    send(EV_SYN, SYN_DROPPED, 0);
    jw_xylem_lid_watch_tick(&watch, 6080);
    CHECK(jw_xylem_lid_watch_take_opened(&watch));

    /* The device goes with a closing nobody asked about: nothing is left. */
    lid(1);
    jw_xylem_lid_watch_tick(&watch, 6090);
    jw_xylem_lid_watch_shutdown(&watch);
    CHECK(jw_xylem_lid_watch_fd(&watch) == -1);
    CHECK(!jw_xylem_lid_watch_take_closed(&watch));

    close(s_writer);
    printf("xylem-lid-watch-test: ok\n");
    return 0;
}

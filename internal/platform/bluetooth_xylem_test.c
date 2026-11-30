/* bluetooth_mlp1.c's xylem side: the radio through the OS's script, and no
 * bluetoothctl while the adapter is down (it would wait for bluetoothd). Linux
 * only; the kernel's HCI socket is not there in a container, so an adapter in
 * the fake sysfs reads as up. */
#include "internal/platform/xylem_test_util.h"

#define JW_BT_SYSFS_DIR "/tmp/xylem-test-bt-sysfs"
#include "internal/platform/bluetooth_mlp1.c"

char *jw_state_dir(void) {
    return NULL;
}

static void adapter(bool there) {
    if (there) {
        CHECK(mkdir(JW_BT_SYSFS_DIR, 0755) == 0 || errno == EEXIST);
        CHECK(mkdir(JW_BT_SYSFS_DIR "/hci0", 0755) == 0);
    } else {
        (void)rmdir(JW_BT_SYSFS_DIR "/hci0");
        (void)rmdir(JW_BT_SYSFS_DIR);
    }
}

static jw_bt_operation_status ended(bool *on) {
    long long until = t_ms() + 5000;
    for (;;) {
        jw_bt_operation_status op = jw_bt_radio_poll(on);
        if (op != JW_BT_OP_RUNNING || t_ms() > until) {
            return op;
        }
        t_nap(10);
    }
}

int main(void) {
    t_init();
    adapter(false);
    setenv("LEAF_XYLEM_RADIO", t_path("xylem-radio"), 1);
    t_script("bin/bluetoothctl",
             "#!/bin/sh\necho \"$*\" >> $T/ctl.log\n"
             "case \"$*\" in\n"
             "show) printf 'Controller AA:BB:CC:DD:EE:FF (public)\\n\\tName: Leaf\\n"
             "\\tPowered: yes\\n\\tPairable: yes\\n' ;;\n"
             "'devices Paired') echo 'Device 11:22:33:44:55:66 Buds' ;;\n"
             "'devices Connected') echo 'Device 11:22:33:44:55:66 Buds' ;;\n"
             "devices) echo 'Device 11:22:33:44:55:66 Buds'\n"
             "  echo 'Device 11:22:33:44:55:67 8BitDo Pro' ;;\n"
             "esac\n");

    /* No script. */
    CHECK(!jw_bt_available() && !jw_bt_radio_is_on());
    CHECK(jw_bt_set_radio(true) == -1);

    t_write("bluetooth", "off\n");
    t_script("xylem-radio",
             "#!/bin/sh\necho \"$*\" >> $T/radio.log\n"
             "case $2 in status) cat $T/bluetooth;;\n"
             "*) sleep 0.4; [ -f $T/fail ] && exit 1; echo $2 > $T/bluetooth;; esac\n");

    /* Off: available, and bluetoothctl is left alone. */
    jw_bt_status_t st;
    jw_bt_device_t paired[4], nearby[4];
    int paired_count = 9, nearby_count = 9;
    bool powered = true, connected = true;
    CHECK(jw_bt_available());
    CHECK(jw_bt_kernel_state(&powered, &connected) == 0 && !powered && !connected);
    CHECK(!jw_bt_radio_is_on() && jw_bt_any_connected() == 0);
    CHECK(jw_bt_status(&st) == 0 && st.available && !st.powered);
    CHECK(jw_bt_list_summaries(paired, 4, &paired_count, nearby, 4, &nearby_count) == -1);
    CHECK(paired_count == 0 && nearby_count == 0);
    CHECK(jw_bt_sync_stock_saved_list() == 0);
    CHECK(access(t_path("ctl.log"), F_OK) != 0);

    /* On: started at once, reported once, pairable when done. */
    bool on = false;
    CHECK(jw_bt_radio_poll(&on) == JW_BT_OP_IDLE);
    long long started = t_ms();
    CHECK(jw_bt_set_radio(true) == 0 && t_ms() - started < 200);
    CHECK(jw_bt_radio_poll(&on) == JW_BT_OP_RUNNING && on);
    jw_bt_cancel_operation();
    adapter(true);
    CHECK(ended(&on) == JW_BT_OP_OK && on);
    CHECK(t_has("ctl.log", "pairable on"));
    CHECK(t_has("bluetooth", "on"));
    CHECK(jw_bt_status(&st) == 0 && st.powered && st.pairable);
    CHECK(strcmp(st.local_name, "Leaf") == 0 && st.any_connected);
    CHECK(jw_bt_list_summaries(paired, 4, &paired_count, nearby, 4, &nearby_count) == 0);
    CHECK(paired_count == 1 && paired[0].connected && nearby_count == 1);
    CHECK(nearby[0].kind == JW_BT_DEVICE_JOYPAD);
    CHECK(!t_has("ctl.log", "info"));   /* no saved list to write */

    /* How it ended is told once, failure too. */
    t_write("fail", "");
    CHECK(jw_bt_set_radio(false) == 0);
    CHECK(ended(&on) == JW_BT_OP_FAILED && !on);
    CHECK(jw_bt_radio_poll(&on) == JW_BT_OP_IDLE);

    adapter(false);
    printf("bluetooth-xylem-test: ok\n");
    return 0;
}

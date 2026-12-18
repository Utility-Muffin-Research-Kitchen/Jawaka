/* The OS's radio script as Leaf uses it (xylem_radio.c), against a fake one. */
#include "internal/platform/power_supply_sysfs.h"
#include "internal/platform/xylem_radio.h"
#include "internal/platform/xylem_test_util.h"

static const char fake[] =
    "#!/bin/sh\n"
    "echo \"$*\" >> $T/log\n"
    "case \"$*\" in\n"
    "*status) cat $T/$1 ;;\n"
    "*on|*off) sleep $(cat $T/delay); [ -f $T/fail ] && exit 1; echo $2 > $T/$1 ;;\n"
    "suspend) sleep $(cat $T/delay) ;;\n"
    "resume) sleep 0.3; echo up > $T/resumed ;;\n"
    "esac\n";

static int s_done_on;

static void done(bool on) {
    bool pending_on = !on;
    CHECK(jw_xylem_radio_pending(JW_XYLEM_RADIO_BLUETOOTH, &pending_on));
    CHECK(pending_on == on);
    s_done_on = on ? 1 : 2;
}

static void test_power_supply_scope(void) {
    /* A controller's battery sits in the same directory as the unit's. */
    CHECK(mkdir(JW_POWER_SUPPLY_SYSFS_DIR, 0755) == 0);
    const char *files[][2] = {
        { "ps-controller-battery-aa/type", "Battery\n" },
        { "ps-controller-battery-aa/scope", "Device\n" },
        { "ps-controller-battery-aa/capacity", "5\n" },
        { "rk817-battery/type", "Battery\n" },
        { "rk817-battery/capacity", "77\n" },
        { "pad-dock/type", "USB\n" },
        { "pad-dock/scope", "Device\n" },
        { "pad-dock/online", "1\n" },
        { "rk817-charger/type", "USB\n" },
        { "rk817-charger/scope", "System\n" },
        { "rk817-charger/online", "0\n" },
    };
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
        char path[256];
        snprintf(path, sizeof(path), "%s/%s", JW_POWER_SUPPLY_SYSFS_DIR, files[i][0]);
        *strrchr(path, '/') = '\0';
        (void)mkdir(path, 0755);
        snprintf(path, sizeof(path), "%s/%s", JW_POWER_SUPPLY_SYSFS_DIR, files[i][0]);
        FILE *fp = fopen(path, "w");
        CHECK(fp && fputs(files[i][1], fp) >= 0 && fclose(fp) == 0);
    }
    char cache[JW_POWER_SUPPLY_PATH_MAX] = "";
    CHECK(jw_power_supply_battery_capacity(cache) == 77);
    CHECK(jw_power_supply_charger_online() == 0);
}

int main(void) {
    t_init();
    CHECK(chdir(t_dir) == 0);
    setenv("LEAF_XYLEM_RADIO", t_path("xylem-radio"), 1);

    /* An image without radios. */
    CHECK(!jw_xylem_radio_present());
    CHECK(!jw_xylem_radio_available(JW_XYLEM_RADIO_WIFI));
    CHECK(!jw_xylem_radio_is_on(JW_XYLEM_RADIO_WIFI));
    CHECK(jw_xylem_radio_set(JW_XYLEM_RADIO_WIFI, true, NULL) == -1);
    CHECK(jw_xylem_radio_run(JW_XYLEM_RADIO_WIFI, true) == -1);
    jw_xylem_radio_suspend();
    jw_xylem_radio_resume();

    t_write("delay", "0\n");
    t_write("wifi", "off\n");
    t_write("bluetooth", "none\n");
    t_script("xylem-radio", fake);

    /* Availability: known once on or off, and not asked for again. */
    CHECK(jw_xylem_radio_available(JW_XYLEM_RADIO_WIFI));
    CHECK(jw_xylem_radio_available(JW_XYLEM_RADIO_WIFI));
    CHECK(!jw_xylem_radio_is_on(JW_XYLEM_RADIO_WIFI));
    CHECK(strcmp(t_read("log"), "wifi status\n") == 0);
    CHECK(!jw_xylem_radio_available(JW_XYLEM_RADIO_BLUETOOTH));
    CHECK(strcmp(t_read("log"), "wifi status\nbluetooth status\n") == 0);

    /* A switch does not block, reads as its target while it runs, and reports
       once how it ended. */
    t_write("bluetooth", "off\n");
    t_write("delay", "0.5\n");
    long long started = t_ms();
    bool on = false;
    CHECK(jw_xylem_radio_take_result(JW_XYLEM_RADIO_BLUETOOTH, &on) == 0);
    CHECK(jw_xylem_radio_set(JW_XYLEM_RADIO_BLUETOOTH, true, done) == 0);
    CHECK(t_ms() - started < 300);
    CHECK(jw_xylem_radio_available(JW_XYLEM_RADIO_BLUETOOTH));
    CHECK(jw_xylem_radio_is_on(JW_XYLEM_RADIO_BLUETOOTH));
    CHECK(jw_xylem_radio_pending(JW_XYLEM_RADIO_BLUETOOTH, &on) && on);
    WAIT_FOR(!jw_xylem_radio_pending(JW_XYLEM_RADIO_BLUETOOTH, NULL));
    CHECK(s_done_on == 1);
    CHECK(jw_xylem_radio_take_result(JW_XYLEM_RADIO_BLUETOOTH, &on) == 1 && on);
    CHECK(jw_xylem_radio_take_result(JW_XYLEM_RADIO_BLUETOOTH, &on) == 0);
    CHECK(jw_xylem_radio_is_on(JW_XYLEM_RADIO_BLUETOOTH));

    /* Off and on again while the off runs: the last one wins, one at a time. */
    t_write("log", "");
    CHECK(jw_xylem_radio_set(JW_XYLEM_RADIO_BLUETOOTH, false, NULL) == 0);
    t_nap(100);
    CHECK(jw_xylem_radio_set(JW_XYLEM_RADIO_BLUETOOTH, true, NULL) == 0);
    WAIT_FOR(!jw_xylem_radio_pending(JW_XYLEM_RADIO_BLUETOOTH, NULL));
    CHECK(strcmp(t_read("log"), "bluetooth off\nbluetooth status\n"
                                "bluetooth on\nbluetooth status\n") == 0);
    CHECK(jw_xylem_radio_take_result(JW_XYLEM_RADIO_BLUETOOTH, &on) == 1 && on);

    /* A failed switch says so and leaves what the script reports. */
    t_write("fail", "");
    s_done_on = 0;
    CHECK(jw_xylem_radio_set(JW_XYLEM_RADIO_WIFI, true, done) == 0);
    WAIT_FOR(!jw_xylem_radio_pending(JW_XYLEM_RADIO_WIFI, NULL));
    CHECK(s_done_on == 0);
    CHECK(jw_xylem_radio_take_result(JW_XYLEM_RADIO_WIFI, &on) == -1 && on);
    CHECK(!jw_xylem_radio_is_on(JW_XYLEM_RADIO_WIFI));
    CHECK(unlink(t_path("fail")) == 0);

    /* The OS switched it: seen after the 2 s the answer is good for, without
       waiting for the script. */
    t_write("wifi", "on\n");
    t_nap(2100);
    CHECK(!jw_xylem_radio_is_on(JW_XYLEM_RADIO_WIFI));
    WAIT_FOR(jw_xylem_radio_is_on(JW_XYLEM_RADIO_WIFI));

    /* Around "mem": before waits, after does not. */
    t_write("log", "");
    started = t_ms();
    jw_xylem_radio_suspend();
    CHECK(t_ms() - started >= 450);
    started = t_ms();
    jw_xylem_radio_resume();
    CHECK(t_ms() - started < 200);
    WAIT_FOR(t_has("resumed", "up"));
    CHECK(strcmp(t_read("log"), "suspend\nresume\n") == 0);

    /* A script that hangs is given up. */
    t_write("delay", "60\n");
    started = t_ms();
    jw_xylem_radio_suspend();
    CHECK(t_ms() - started >= 7900 && t_ms() - started < 10000);

    test_power_supply_scope();
    printf("xylem-radio-test: ok\n");
    return 0;
}

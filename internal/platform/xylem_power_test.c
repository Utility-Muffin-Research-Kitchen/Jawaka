/* Power-supply voltage reading and 90-minute RTC wakealarm suspend loop tests
 * for xylem (device_mlp1_xylem.c, power_supply_sysfs.h). Linux only. */
#include "internal/platform/device_mlp1_xylem.h"
#include "internal/platform/power_supply_sysfs.h"
#include "internal/platform/xylem_test_util.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

static void write_ps_file(const char *ps_dir, const char *rel, const char *text) {
    char path[256];
    snprintf(path, sizeof(path), "%s/%s", ps_dir, rel);
    char *slash = strrchr(path, '/');
    CHECK(slash != NULL);
    *slash = '\0';
    (void)mkdir(path, 0755);
    *slash = '/';
    FILE *fp = fopen(path, "w");
    CHECK(fp != NULL);
    CHECK(fputs(text, fp) >= 0);
    CHECK(fclose(fp) == 0);
}

static void test_voltage_now_parsing(void) {
    const char *ps_dir = t_path("ps_parse");
    CHECK(mkdir(ps_dir, 0755) == 0);

    /* A device-scoped controller battery must be ignored in favour of the system gauge. */
    write_ps_file(ps_dir, "ps-controller/type", "Battery\n");
    write_ps_file(ps_dir, "ps-controller/scope", "Device\n");
    write_ps_file(ps_dir, "ps-controller/voltage_now", "3100000\n");

    char cache[JW_POWER_SUPPLY_PATH_MAX] = "";
    long uv = -1;
    CHECK(!jw_power_supply_battery_voltage_uv_in(ps_dir, cache, &uv));

    write_ps_file(ps_dir, "rk817-battery/type", "Battery\n");
    CHECK(!jw_power_supply_battery_voltage_uv_in(ps_dir, cache, &uv));

    write_ps_file(ps_dir, "rk817-battery/voltage_now", "0\n");
    CHECK(!jw_power_supply_battery_voltage_uv_in(ps_dir, cache, &uv));

    write_ps_file(ps_dir, "rk817-battery/voltage_now", "-500\n");
    CHECK(!jw_power_supply_battery_voltage_uv_in(ps_dir, cache, &uv));

    write_ps_file(ps_dir, "rk817-battery/voltage_now", "invalid\n");
    CHECK(!jw_power_supply_battery_voltage_uv_in(ps_dir, cache, &uv));

    write_ps_file(ps_dir, "rk817-battery/voltage_now", "3850000\n");
    CHECK(jw_power_supply_battery_voltage_uv_in(ps_dir, cache, &uv));
    CHECK(uv == 3850000L);
    CHECK(jw_power_supply_battery_voltage_uv_in(ps_dir, cache, NULL));
    CHECK(JW_XYLEM_LOW_BATTERY_UV == 3500000L);
    CHECK(jw_xylem_board_by_id("mlp1")->low_battery_awake_uv == 0);
    CHECK(jw_xylem_board_by_id("rgdsplus")->low_battery_awake_uv == 0);
}

typedef struct {
    int cycle;
    int max_cycles;
    long long epoch;
    long long step_per_cycle[4];
    long voltage_after[4];
    bool charger_online_after[4];
    bool wake_pending_after[4];
    bool current_wake_pending;
    bool saw_armed_5400[4];
    bool saw_cleared_0[4];
    bool skip_epoch_write;
    int fail_on_cycle;
    int fail_errno;
    const char *ps_dir;
    const char *since_epoch_path;
    const char *wakealarm_path;
    bool has_charger_supply;
} test_suspend_ctx;

static bool test_wake_pending_cb(void *userdata) {
    test_suspend_ctx *ctx = (test_suspend_ctx *)userdata;
    return ctx->current_wake_pending;
}

static int test_write_mem_cb(const char *power_state_path, void *userdata) {
    test_suspend_ctx *ctx = (test_suspend_ctx *)userdata;
    int idx = ctx->cycle++;
    CHECK(idx < 4);

    /* Verify wakealarm was armed to +5400 before entering mem. */
    char buf[64] = "";
    FILE *wfp = fopen(ctx->wakealarm_path, "r");
    if (wfp) {
        buf[fread(buf, 1, sizeof(buf) - 1, wfp)] = '\0';
        fclose(wfp);
    }
    ctx->saw_armed_5400[idx] = strcmp(buf, "+5400\n") == 0;
    ctx->saw_cleared_0[idx] = strcmp(buf, "0\n") == 0;

    if (ctx->fail_on_cycle == idx) {
        errno = ctx->fail_errno;
        return -1;
    }

    FILE *pfp = fopen(power_state_path, "w");
    CHECK(pfp != NULL);
    CHECK(fputs("mem\n", pfp) >= 0);
    CHECK(fclose(pfp) == 0);

    if (!ctx->skip_epoch_write) {
        ctx->epoch += ctx->step_per_cycle[idx];
        char epoch_str[32];
        snprintf(epoch_str, sizeof(epoch_str), "%lld\n", ctx->epoch);
        FILE *efp = fopen(ctx->since_epoch_path, "w");
        CHECK(efp != NULL);
        CHECK(fputs(epoch_str, efp) >= 0);
        CHECK(fclose(efp) == 0);
    }

    char uv_str[32];
    snprintf(uv_str, sizeof(uv_str), "%ld\n", ctx->voltage_after[idx]);
    write_ps_file(ctx->ps_dir, "rk817-battery/voltage_now", uv_str);
    if (ctx->has_charger_supply) {
        write_ps_file(ctx->ps_dir, "rk817-charger/online",
                      ctx->charger_online_after[idx] ? "1\n" : "0\n");
    }
    ctx->current_wake_pending = ctx->wake_pending_after[idx];
    return 0;
}

static void init_sysfs_dir(const char *name, bool with_charger,
                           jw_mlp1_xylem_suspend_paths *out_paths,
                           char *ps_buf, char *state_buf,
                           char *epoch_buf, char *alarm_buf) {
    const char *base = t_path(name);
    CHECK(mkdir(base, 0755) == 0);
    snprintf(ps_buf, 256, "%s/power_supply", base);
    snprintf(state_buf, 256, "%s/power_state", base);
    snprintf(epoch_buf, 256, "%s/since_epoch", base);
    snprintf(alarm_buf, 256, "%s/wakealarm", base);
    CHECK(mkdir(ps_buf, 0755) == 0);

    write_ps_file(ps_buf, "rk817-battery/type", "Battery\n");
    write_ps_file(ps_buf, "rk817-battery/voltage_now", "3800000\n");
    if (with_charger) {
        write_ps_file(ps_buf, "rk817-charger/type", "USB\n");
        write_ps_file(ps_buf, "rk817-charger/online", "0\n");
    }

    FILE *fp = fopen(state_buf, "w");
    CHECK(fp != NULL && fclose(fp) == 0);
    fp = fopen(epoch_buf, "w");
    CHECK(fp != NULL && fputs("1000000\n", fp) >= 0 && fclose(fp) == 0);
    fp = fopen(alarm_buf, "w");
    CHECK(fp != NULL && fputs("0\n", fp) >= 0 && fclose(fp) == 0);

    memset(out_paths, 0, sizeof(*out_paths));
    out_paths->power_state_path = state_buf;
    out_paths->rtc_since_epoch_path = epoch_buf;
    out_paths->rtc_wakealarm_path = alarm_buf;
    out_paths->power_supply_dir = ps_buf;
}

static char *read_file_buf(const char *path, char *buf, size_t size) {
    buf[0] = '\0';
    FILE *fp = fopen(path, "r");
    if (fp) {
        buf[fread(buf, 1, size - 1, fp)] = '\0';
        fclose(fp);
    }
    return buf;
}

static void test_user_wake_and_missing_rtc(void) {
    char ps[256], state[256], epoch[256], alarm[256], buf[64];
    jw_mlp1_xylem_suspend_paths paths;
    init_sysfs_dir("user_wake", true, &paths, ps, state, epoch, alarm);

    /* Real open/write/close on power_state: epoch didn't advance by 5400s -> user wake. */
    bool low_batt = true;
    CHECK(jw_mlp1_xylem_suspend_loop(&paths, NULL, NULL, &low_batt) == 0);
    CHECK(!low_batt);
    CHECK(strcmp(read_file_buf(state, buf, sizeof(buf)), "mem\n") == 0);
    CHECK(strcmp(read_file_buf(alarm, buf, sizeof(buf)), "0\n") == 0);

    /* Missing rtc0/wakealarm and rtc0/since_epoch: suspend proceeds without failing. */
    paths.rtc_since_epoch_path = t_path("nonexistent_epoch");
    paths.rtc_wakealarm_path = t_path("nonexistent_alarm");
    CHECK(jw_mlp1_xylem_suspend_loop(&paths, NULL, NULL, &low_batt) == 0);
    CHECK(!low_batt);
}

static void test_rtc_rearm_then_low_battery_wake(void) {
    char ps[256], state[256], epoch[256], alarm[256], buf[64];
    jw_mlp1_xylem_suspend_paths paths;
    init_sysfs_dir("rearm_low", true, &paths, ps, state, epoch, alarm);

    test_suspend_ctx ctx = {
        .epoch = 1000000,
        .step_per_cycle = { 5400, 5395 },   /* exact +5400, then -5 s slack boundary */
        .voltage_after = { 3650000L, 3499999L },
        .charger_online_after = { false, false },
        .wake_pending_after = { false, false },
        .fail_on_cycle = -1,
        .ps_dir = ps,
        .since_epoch_path = epoch,
        .wakealarm_path = alarm,
        .has_charger_supply = true,
    };
    paths.write_mem = test_write_mem_cb;
    paths.write_mem_userdata = &ctx;

    bool low_batt = false;
    CHECK(jw_mlp1_xylem_suspend_loop(&paths, test_wake_pending_cb, &ctx, &low_batt) == 0);
    CHECK(ctx.cycle == 2);
    CHECK(ctx.saw_armed_5400[0] && ctx.saw_armed_5400[1]);
    CHECK(low_batt);
    CHECK(strcmp(read_file_buf(alarm, buf, sizeof(buf)), "0\n") == 0);
}

static void test_rtc_coinciding_user_wake(void) {
    char ps[256], state[256], epoch[256], alarm[256], buf[64];
    jw_mlp1_xylem_suspend_paths paths;
    init_sysfs_dir("coincide", true, &paths, ps, state, epoch, alarm);

    test_suspend_ctx ctx = {
        .epoch = 1000000,
        .step_per_cycle = { 5400 },
        .voltage_after = { 3750000L },
        .charger_online_after = { false },
        .wake_pending_after = { true },   /* lid/power/gamepad input pending */
        .fail_on_cycle = -1,
        .ps_dir = ps,
        .since_epoch_path = epoch,
        .wakealarm_path = alarm,
        .has_charger_supply = true,
    };
    paths.write_mem = test_write_mem_cb;
    paths.write_mem_userdata = &ctx;

    bool low_batt = true;
    CHECK(jw_mlp1_xylem_suspend_loop(&paths, test_wake_pending_cb, &ctx, &low_batt) == 0);
    CHECK(ctx.cycle == 1);
    CHECK(ctx.saw_armed_5400[0]);
    CHECK(!low_batt);
    CHECK(strcmp(read_file_buf(alarm, buf, sizeof(buf)), "0\n") == 0);
}

static void test_low_battery_with_and_without_charger(void) {
    /* With charger online: < 3.50 V does NOT trigger low-battery poweroff; re-arms, then user wakes. */
    char ps[256], state[256], epoch[256], alarm[256], buf[64];
    jw_mlp1_xylem_suspend_paths paths;
    init_sysfs_dir("with_charger", true, &paths, ps, state, epoch, alarm);

    test_suspend_ctx ctx = {
        .epoch = 1000000,
        .step_per_cycle = { 5400, 10 },
        .voltage_after = { 3400000L, 3400000L },
        .charger_online_after = { true, true },
        .wake_pending_after = { false, false },
        .fail_on_cycle = -1,
        .ps_dir = ps,
        .since_epoch_path = epoch,
        .wakealarm_path = alarm,
        .has_charger_supply = true,
    };
    paths.write_mem = test_write_mem_cb;
    paths.write_mem_userdata = &ctx;

    bool low_batt = true;
    CHECK(jw_mlp1_xylem_suspend_loop(&paths, test_wake_pending_cb, &ctx, &low_batt) == 0);
    CHECK(ctx.cycle == 2);
    CHECK(!low_batt);
    CHECK(strcmp(read_file_buf(alarm, buf, sizeof(buf)), "0\n") == 0);

    /* Without any charger supply (charger_online == -1): < 3.50 V triggers low-battery poweroff. */
    init_sysfs_dir("no_charger_supply", false, &paths, ps, state, epoch, alarm);
    test_suspend_ctx ctx2 = {
        .epoch = 1000000,
        .step_per_cycle = { 5400 },
        .voltage_after = { 3450000L },
        .wake_pending_after = { false },
        .fail_on_cycle = -1,
        .ps_dir = ps,
        .since_epoch_path = epoch,
        .wakealarm_path = alarm,
        .has_charger_supply = false,
    };
    paths.write_mem = test_write_mem_cb;
    paths.write_mem_userdata = &ctx2;

    low_batt = false;
    CHECK(jw_mlp1_xylem_suspend_loop(&paths, test_wake_pending_cb, &ctx2, &low_batt) == 0);
    CHECK(ctx2.cycle == 1);
    CHECK(low_batt);
    CHECK(strcmp(read_file_buf(alarm, buf, sizeof(buf)), "0\n") == 0);
}

static void test_suspend_failure_clears_wakealarm(void) {
    char ps[256], state[256], epoch[256], alarm[256], buf[64];
    jw_mlp1_xylem_suspend_paths paths;
    init_sysfs_dir("suspend_fail", true, &paths, ps, state, epoch, alarm);

    test_suspend_ctx ctx = {
        .epoch = 1000000,
        .fail_on_cycle = 0,
        .fail_errno = EBUSY,
        .ps_dir = ps,
        .since_epoch_path = epoch,
        .wakealarm_path = alarm,
    };
    paths.write_mem = test_write_mem_cb;
    paths.write_mem_userdata = &ctx;

    bool low_batt = true;
    CHECK(jw_mlp1_xylem_suspend_loop(&paths, test_wake_pending_cb, &ctx, &low_batt) == -1);
    CHECK(ctx.cycle == 1);
    CHECK(ctx.saw_armed_5400[0]);
    CHECK(!low_batt);
    CHECK(strcmp(read_file_buf(alarm, buf, sizeof(buf)), "0\n") == 0);

    /* Real open failure (missing /sys/power/state) also clears wakealarm and returns -1. */
    paths.write_mem = NULL;
    paths.power_state_path = t_path("nonexistent_power_state");
    FILE *fp = fopen(alarm, "w");
    CHECK(fp != NULL && fputs("999\n", fp) >= 0 && fclose(fp) == 0);
    CHECK(jw_mlp1_xylem_suspend_loop(&paths, NULL, NULL, &low_batt) == -1);
    CHECK(!low_batt);
    CHECK(strcmp(read_file_buf(alarm, buf, sizeof(buf)), "0\n") == 0);
}

static void test_missing_since_epoch_never_arms_wakealarm(void) {
    char ps[256], state[256], epoch[256], alarm[256], buf[64];
    jw_mlp1_xylem_suspend_paths paths;
    init_sysfs_dir("missing_epoch", true, &paths, ps, state, epoch, alarm);

    /* Missing since_epoch: stale wakealarm is cleared ("0\n") and "+5400\n" is never written. */
    FILE *fp = fopen(alarm, "w");
    CHECK(fp != NULL && fputs("999\n", fp) >= 0 && fclose(fp) == 0);
    const char *missing_epoch = t_path("missing_epoch_file");
    paths.rtc_since_epoch_path = missing_epoch;

    test_suspend_ctx ctx = {
        .voltage_after = { 3800000L },
        .charger_online_after = { false },
        .wake_pending_after = { false },
        .skip_epoch_write = true,
        .fail_on_cycle = -1,
        .ps_dir = ps,
        .since_epoch_path = missing_epoch,
        .wakealarm_path = alarm,
        .has_charger_supply = true,
    };
    paths.write_mem = test_write_mem_cb;
    paths.write_mem_userdata = &ctx;

    bool low_batt = true;
    CHECK(jw_mlp1_xylem_suspend_loop(&paths, test_wake_pending_cb, &ctx, &low_batt) == 0);
    CHECK(!low_batt);
    CHECK(ctx.cycle == 1);
    CHECK(ctx.saw_cleared_0[0]);
    CHECK(!ctx.saw_armed_5400[0]);
    CHECK(strcmp(read_file_buf(alarm, buf, sizeof(buf)), "0\n") == 0);

    /* Unparseable since_epoch: same guarantee — cleared to "0\n", never armed with "+5400\n". */
    fp = fopen(epoch, "w");
    CHECK(fp != NULL && fputs("invalid\n", fp) >= 0 && fclose(fp) == 0);
    fp = fopen(alarm, "w");
    CHECK(fp != NULL && fputs("12345\n", fp) >= 0 && fclose(fp) == 0);
    paths.rtc_since_epoch_path = epoch;

    test_suspend_ctx ctx2 = {
        .voltage_after = { 3800000L },
        .charger_online_after = { false },
        .wake_pending_after = { false },
        .skip_epoch_write = true,
        .fail_on_cycle = -1,
        .ps_dir = ps,
        .since_epoch_path = epoch,
        .wakealarm_path = alarm,
        .has_charger_supply = true,
    };
    paths.write_mem_userdata = &ctx2;

    low_batt = true;
    CHECK(jw_mlp1_xylem_suspend_loop(&paths, test_wake_pending_cb, &ctx2, &low_batt) == 0);
    CHECK(!low_batt);
    CHECK(ctx2.cycle == 1);
    CHECK(ctx2.saw_cleared_0[0]);
    CHECK(!ctx2.saw_armed_5400[0]);
    CHECK(strcmp(read_file_buf(alarm, buf, sizeof(buf)), "0\n") == 0);
}

int main(void) {
    t_init();
    test_voltage_now_parsing();
    test_user_wake_and_missing_rtc();
    test_rtc_rearm_then_low_battery_wake();
    test_rtc_coinciding_user_wake();
    test_low_battery_with_and_without_charger();
    test_suspend_failure_clears_wakealarm();
    test_missing_since_epoch_never_arms_wakealarm();
    printf("xylem-power-test: ok\n");
    return 0;
}

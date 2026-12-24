/* Power-supply voltage reading and 90-minute RTC wakealarm suspend loop tests
 * for xylem (device_mlp1_xylem.c, power_supply_sysfs.h). Linux only. */
#include "internal/platform/device_mlp1_xylem.h"
#include "internal/platform/power_supply_sysfs.h"
#include "internal/platform/xylem_display.h"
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

static void test_voltage_parsing(void) {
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

    /* voltage_now-only cases: invalid/<=0 fail when voltage_avg is absent. */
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

    /* voltage_now is preferred over voltage_avg when both are > 0. */
    write_ps_file(ps_dir, "rk817-battery/voltage_avg", "3720000\n");
    uv = -1;
    CHECK(jw_power_supply_battery_voltage_uv_in(ps_dir, cache, &uv));
    CHECK(uv == 3850000L);

    /* Falls back to voltage_avg when voltage_now is 0, negative, or invalid. */
    write_ps_file(ps_dir, "rk817-battery/voltage_now", "0\n");
    uv = -1;
    CHECK(jw_power_supply_battery_voltage_uv_in(ps_dir, cache, &uv));
    CHECK(uv == 3720000L);

    write_ps_file(ps_dir, "rk817-battery/voltage_now", "-500\n");
    uv = -1;
    CHECK(jw_power_supply_battery_voltage_uv_in(ps_dir, cache, &uv));
    CHECK(uv == 3720000L);

    write_ps_file(ps_dir, "rk817-battery/voltage_now", "invalid\n");
    uv = -1;
    CHECK(jw_power_supply_battery_voltage_uv_in(ps_dir, cache, &uv));
    CHECK(uv == 3720000L);

    /* Returns false when both voltage_now and voltage_avg are <= 0 or invalid. */
    write_ps_file(ps_dir, "rk817-battery/voltage_avg", "0\n");
    CHECK(!jw_power_supply_battery_voltage_uv_in(ps_dir, cache, &uv));
    write_ps_file(ps_dir, "rk817-battery/voltage_avg", "-100\n");
    CHECK(!jw_power_supply_battery_voltage_uv_in(ps_dir, cache, &uv));
    write_ps_file(ps_dir, "rk817-battery/voltage_avg", "bad\n");
    CHECK(!jw_power_supply_battery_voltage_uv_in(ps_dir, cache, &uv));

    /* voltage_avg-only supply (mainline rk817-battery has no voltage_now). */
    const char *ps_avg_dir = t_path("ps_parse_avg_only");
    CHECK(mkdir(ps_avg_dir, 0755) == 0);
    write_ps_file(ps_avg_dir, "rk817-battery/type", "Battery\n");
    write_ps_file(ps_avg_dir, "rk817-battery/voltage_avg", "3690000\n");
    char avg_cache[JW_POWER_SUPPLY_PATH_MAX] = "";
    uv = -1;
    CHECK(jw_power_supply_battery_voltage_uv_in(ps_avg_dir, avg_cache, &uv));
    CHECK(uv == 3690000L);

    CHECK(JW_XYLEM_LOW_BATTERY_UV == 3500000L);
    CHECK(jw_xylem_board_by_id("mlp1")->low_battery_awake_uv == 3500000L);
    CHECK(jw_xylem_board_by_id("rgdsplus")->low_battery_awake_uv == 3350000L);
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
    long mem_takes_ms;
    uint64_t since_ms[4];
    int since_count;
    bool saw_armed_5400[4];
    bool saw_cleared_0[4];
    bool saw_zero_brightness[4];
    bool saw_second_zero_brightness[4];
    bool skip_epoch_write;
    int fail_on_cycle;
    int fail_errno;
    const char *ps_dir;
    const char *voltage_attr;
    const char *since_epoch_path;
    const char *wakealarm_path;
    const char *backlight_dir;
    const char *second_backlight_dir;
    bool simulate_drm_resume;
    bool drm_resume_before_fail;
    bool has_charger_supply;
} test_suspend_ctx;

static char *read_file_buf(const char *path, char *buf, size_t size);

static void write_text_file(const char *path, const char *text) {
    FILE *fp = fopen(path, "w");
    CHECK(fp != NULL);
    CHECK(fputs(text, fp) >= 0);
    CHECK(fclose(fp) == 0);
}

static bool test_wake_pending_cb(void *userdata, uint64_t since_ms) {
    test_suspend_ctx *ctx = (test_suspend_ctx *)userdata;
    if (ctx->since_count < 4) {
        ctx->since_ms[ctx->since_count++] = since_ms;
    }
    return ctx->current_wake_pending;
}

static void write_bl_attr(const char *dir, const char *attr, const char *text) {
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", dir, attr);
    write_text_file(path, text);
}

static bool bl_attr_eq(const char *dir, const char *attr, const char *expected) {
    char path[512];
    char buf[64];
    snprintf(path, sizeof(path), "%s/%s", dir, attr);
    return strcmp(read_file_buf(path, buf, sizeof(buf)), expected) == 0;
}

static void simulate_drm_resume_for(const test_suspend_ctx *ctx) {
    if (ctx->backlight_dir) {
        write_bl_attr(ctx->backlight_dir, "bl_power", "0\n");
    }
    if (ctx->second_backlight_dir) {
        write_bl_attr(ctx->second_backlight_dir, "bl_power", "0\n");
    }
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

    if (ctx->backlight_dir) {
        ctx->saw_zero_brightness[idx] = bl_attr_eq(ctx->backlight_dir, "brightness", "0\n");
    }
    if (ctx->second_backlight_dir) {
        ctx->saw_second_zero_brightness[idx] =
            bl_attr_eq(ctx->second_backlight_dir, "brightness", "0\n");
    }

    if (ctx->fail_on_cycle == idx) {
        if (ctx->simulate_drm_resume && ctx->drm_resume_before_fail) {
            simulate_drm_resume_for(ctx);
        }
        errno = ctx->fail_errno;
        return -1;
    }

    FILE *pfp = fopen(power_state_path, "w");
    CHECK(pfp != NULL);
    CHECK(fputs("mem\n", pfp) >= 0);
    CHECK(fclose(pfp) == 0);

    if (ctx->simulate_drm_resume) {
        simulate_drm_resume_for(ctx);
    }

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
    char uv_rel[64];
    snprintf(uv_str, sizeof(uv_str), "%ld\n", ctx->voltage_after[idx]);
    snprintf(uv_rel, sizeof(uv_rel), "rk817-battery/%s",
             ctx->voltage_attr ? ctx->voltage_attr : "voltage_now");
    write_ps_file(ctx->ps_dir, uv_rel, uv_str);
    if (ctx->has_charger_supply) {
        write_ps_file(ctx->ps_dir, "rk817-charger/online",
                      ctx->charger_online_after[idx] ? "1\n" : "0\n");
    }
    ctx->current_wake_pending = ctx->wake_pending_after[idx];
    if (ctx->mem_takes_ms > 0) {
        struct timespec ts = { 0, ctx->mem_takes_ms * 1000000L };
        nanosleep(&ts, NULL);
    }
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

static long long test_now_ms(void) {
    struct timespec ts;
    CHECK(clock_gettime(CLOCK_MONOTONIC, &ts) == 0);
    return (long long)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000L;
}

/* Each check is told the time since its own `mem`, not since the sleep began:
   from the second check on, the first one's wake would fall inside the latter. */
static void test_each_check_counts_from_its_own_mem(void) {
    char ps[256], state[256], epoch[256], alarm[256];
    jw_mlp1_xylem_suspend_paths paths;
    init_sysfs_dir("since", true, &paths, ps, state, epoch, alarm);

    test_suspend_ctx ctx = {
        .epoch = 1000000,
        .step_per_cycle = { 5400, 5400, 5400, 300 },
        .voltage_after = { 3900000L, 3890000L, 3880000L, 3870000L },
        .charger_online_after = { false, false, false, false },
        .wake_pending_after = { false, false, false, false },
        .mem_takes_ms = 30,
        .fail_on_cycle = -1,
        .ps_dir = ps,
        .since_epoch_path = epoch,
        .wakealarm_path = alarm,
        .has_charger_supply = true,
    };
    paths.write_mem = test_write_mem_cb;
    paths.write_mem_userdata = &ctx;

    bool low_batt = true;
    long long start = test_now_ms();
    CHECK(jw_mlp1_xylem_suspend_loop(&paths, test_wake_pending_cb, &ctx, &low_batt) == 0);
    long long total = test_now_ms() - start;
    CHECK(ctx.cycle == 4 && !low_batt);   /* three checks, then a press woke it */
    CHECK(ctx.since_count == 3);
    long long sum = 0;
    for (int i = 0; i < 3; i++) {
        CHECK(ctx.since_ms[i] >= 29);
        sum += (long long)ctx.since_ms[i];
    }
    CHECK(sum <= total + 3);   /* they don't overlap; 3 for the rounding */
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

static void init_backlight_dir(const char *name, const char *subdir,
                               const char *brightness, const char *bl_power,
                               char *out_dir, size_t out_size) {
    snprintf(out_dir, out_size, "%s/%s", t_path(name), subdir);
    CHECK(mkdir(out_dir, 0755) == 0);
    write_bl_attr(out_dir, "brightness", brightness);
    write_bl_attr(out_dir, "bl_power", bl_power);
}

static void test_rtc_rearm_voltage_avg_only(void) {
    char ps[256], state[256], epoch[256], alarm[256], buf[64];
    jw_mlp1_xylem_suspend_paths paths;
    init_sysfs_dir("rearm_avg_only", true, &paths, ps, state, epoch, alarm);

    /* Mainline rk817-battery exposes voltage_avg only (no voltage_now). */
    char vnow_path[512];
    snprintf(vnow_path, sizeof(vnow_path), "%s/rk817-battery/voltage_now", ps);
    CHECK(remove(vnow_path) == 0);
    write_ps_file(ps, "rk817-battery/voltage_avg", "3800000\n");

    test_suspend_ctx ctx = {
        .epoch = 1000000,
        .step_per_cycle = { 5400, 5400 },
        .voltage_after = { 3650000L, 3499999L },
        .charger_online_after = { false, false },
        .wake_pending_after = { false, false },
        .fail_on_cycle = -1,
        .ps_dir = ps,
        .voltage_attr = "voltage_avg",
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

static void test_backlight_two_cycle_and_second_panel(void) {
    char ps[256], state[256], epoch[256], alarm[256];
    char bl1[256], bl0[256];
    jw_mlp1_xylem_suspend_paths paths;
    init_sysfs_dir("bl_two_cycle", true, &paths, ps, state, epoch, alarm);
    init_backlight_dir("bl_two_cycle", "backlight1", "1200\n", "0\n", bl1, sizeof(bl1));
    init_backlight_dir("bl_two_cycle", "backlight0", "1200\n", "0\n", bl0, sizeof(bl0));

    test_suspend_ctx ctx = {
        .epoch = 1000000,
        .step_per_cycle = { 5400, 120 },
        .voltage_after = { 3750000L, 3750000L },
        .charger_online_after = { false, false },
        .wake_pending_after = { false, false },
        .fail_on_cycle = -1,
        .ps_dir = ps,
        .since_epoch_path = epoch,
        .wakealarm_path = alarm,
        .backlight_dir = bl1,
        .second_backlight_dir = bl0,
        .simulate_drm_resume = true,
        .has_charger_supply = true,
    };
    paths.write_mem = test_write_mem_cb;
    paths.write_mem_userdata = &ctx;
    paths.backlight_dir = bl1;
    paths.second_backlight_dir = bl0;
    paths.restore_brightness_raw = 900;
    paths.second_panel_shows = true;

    bool low_batt = true;
    CHECK(jw_mlp1_xylem_suspend_loop(&paths, test_wake_pending_cb, &ctx, &low_batt) == 0);
    CHECK(!low_batt);
    CHECK(ctx.cycle == 2);
    CHECK(ctx.saw_zero_brightness[0] && ctx.saw_zero_brightness[1]);
    CHECK(ctx.saw_second_zero_brightness[0] && ctx.saw_second_zero_brightness[1]);

    CHECK(bl_attr_eq(bl1, "brightness", "900\n"));
    CHECK(bl_attr_eq(bl1, "bl_power", "0\n"));
    CHECK(bl_attr_eq(bl0, "brightness", "900\n"));
    CHECK(bl_attr_eq(bl0, "bl_power", "0\n"));

    /* Normal wake with second_panel_shows = false keeps secondary dark despite DRM resume. */
    init_sysfs_dir("bl_second_off", true, &paths, ps, state, epoch, alarm);
    init_backlight_dir("bl_second_off", "backlight1", "1200\n", "0\n", bl1, sizeof(bl1));
    init_backlight_dir("bl_second_off", "backlight0", "1200\n", "4\n", bl0, sizeof(bl0));

    test_suspend_ctx ctx2 = {
        .epoch = 1000000,
        .step_per_cycle = { 60 },
        .voltage_after = { 3750000L },
        .charger_online_after = { false },
        .wake_pending_after = { false },
        .fail_on_cycle = -1,
        .ps_dir = ps,
        .since_epoch_path = epoch,
        .wakealarm_path = alarm,
        .backlight_dir = bl1,
        .second_backlight_dir = bl0,
        .simulate_drm_resume = true,
        .has_charger_supply = true,
    };
    paths.write_mem = test_write_mem_cb;
    paths.write_mem_userdata = &ctx2;
    paths.backlight_dir = bl1;
    paths.second_backlight_dir = bl0;
    paths.restore_brightness_raw = 850;
    paths.second_panel_shows = false;

    low_batt = true;
    CHECK(jw_mlp1_xylem_suspend_loop(&paths, test_wake_pending_cb, &ctx2, &low_batt) == 0);
    CHECK(!low_batt);
    CHECK(ctx2.cycle == 1);
    CHECK(ctx2.saw_zero_brightness[0]);
    CHECK(ctx2.saw_second_zero_brightness[0]);

    CHECK(bl_attr_eq(bl1, "brightness", "850\n"));
    CHECK(bl_attr_eq(bl1, "bl_power", "0\n"));
    CHECK(bl_attr_eq(bl0, "brightness", "0\n"));
    CHECK(bl_attr_eq(bl0, "bl_power", "4\n"));
}

static void test_backlight_saved_fallback_low_batt_and_fail(void) {
    char ps[256], state[256], epoch[256], alarm[256];
    char bl1[256], bl0[256];
    jw_mlp1_xylem_suspend_paths paths;

    /* Normal wake with restore_brightness_raw <= 0 falls back to pre-suspend brightness. */
    init_sysfs_dir("bl_saved", true, &paths, ps, state, epoch, alarm);
    init_backlight_dir("bl_saved", "backlight1", "640\n", "0\n", bl1, sizeof(bl1));
    init_backlight_dir("bl_saved", "backlight0", "640\n", "0\n", bl0, sizeof(bl0));

    test_suspend_ctx ctx = {
        .epoch = 1000000,
        .step_per_cycle = { 60 },
        .voltage_after = { 3750000L },
        .charger_online_after = { false },
        .wake_pending_after = { false },
        .fail_on_cycle = -1,
        .ps_dir = ps,
        .since_epoch_path = epoch,
        .wakealarm_path = alarm,
        .backlight_dir = bl1,
        .second_backlight_dir = bl0,
        .simulate_drm_resume = true,
        .has_charger_supply = true,
    };
    paths.write_mem = test_write_mem_cb;
    paths.write_mem_userdata = &ctx;
    paths.backlight_dir = bl1;
    paths.second_backlight_dir = bl0;
    paths.restore_brightness_raw = -1;
    paths.second_panel_shows = true;

    bool low_batt = true;
    CHECK(jw_mlp1_xylem_suspend_loop(&paths, test_wake_pending_cb, &ctx, &low_batt) == 0);
    CHECK(!low_batt);
    CHECK(bl_attr_eq(bl1, "brightness", "640\n"));
    CHECK(bl_attr_eq(bl1, "bl_power", "0\n"));
    CHECK(bl_attr_eq(bl0, "brightness", "640\n"));
    CHECK(bl_attr_eq(bl0, "bl_power", "0\n"));

    /* Low-battery wake keeps both backlights dark (brightness == 0, bl_power == 4). */
    init_sysfs_dir("bl_low_batt", true, &paths, ps, state, epoch, alarm);
    init_backlight_dir("bl_low_batt", "backlight1", "1000\n", "0\n", bl1, sizeof(bl1));
    init_backlight_dir("bl_low_batt", "backlight0", "1000\n", "0\n", bl0, sizeof(bl0));

    test_suspend_ctx ctx_low = {
        .epoch = 1000000,
        .step_per_cycle = { 5400 },
        .voltage_after = { 3400000L },
        .charger_online_after = { false },
        .wake_pending_after = { false },
        .fail_on_cycle = -1,
        .ps_dir = ps,
        .since_epoch_path = epoch,
        .wakealarm_path = alarm,
        .backlight_dir = bl1,
        .second_backlight_dir = bl0,
        .simulate_drm_resume = true,
        .has_charger_supply = true,
    };
    paths.write_mem = test_write_mem_cb;
    paths.write_mem_userdata = &ctx_low;
    paths.backlight_dir = bl1;
    paths.second_backlight_dir = bl0;
    paths.restore_brightness_raw = 1000;
    paths.second_panel_shows = true;

    low_batt = false;
    CHECK(jw_mlp1_xylem_suspend_loop(&paths, test_wake_pending_cb, &ctx_low, &low_batt) == 0);
    CHECK(low_batt);
    CHECK(bl_attr_eq(bl1, "brightness", "0\n"));
    CHECK(bl_attr_eq(bl1, "bl_power", "4\n"));
    CHECK(bl_attr_eq(bl0, "brightness", "0\n"));
    CHECK(bl_attr_eq(bl0, "bl_power", "4\n"));

    /* Failed suspend (even after DRM resume cleared bl_power): bl_power == 4 and
       brightness == target_raw restored so subsequent SCREEN_ON lights cleanly. */
    init_sysfs_dir("bl_fail_on", true, &paths, ps, state, epoch, alarm);
    init_backlight_dir("bl_fail_on", "backlight1", "700\n", "0\n", bl1, sizeof(bl1));
    init_backlight_dir("bl_fail_on", "backlight0", "700\n", "0\n", bl0, sizeof(bl0));

    test_suspend_ctx ctx_fail = {
        .epoch = 1000000,
        .fail_on_cycle = 0,
        .fail_errno = EBUSY,
        .ps_dir = ps,
        .since_epoch_path = epoch,
        .wakealarm_path = alarm,
        .backlight_dir = bl1,
        .second_backlight_dir = bl0,
        .simulate_drm_resume = true,
        .drm_resume_before_fail = true,
        .has_charger_supply = true,
    };
    paths.write_mem = test_write_mem_cb;
    paths.write_mem_userdata = &ctx_fail;
    paths.backlight_dir = bl1;
    paths.second_backlight_dir = bl0;
    paths.restore_brightness_raw = 750;
    paths.second_panel_shows = true;

    low_batt = true;
    CHECK(jw_mlp1_xylem_suspend_loop(&paths, test_wake_pending_cb, &ctx_fail, &low_batt) == -1);
    CHECK(!low_batt);
    CHECK(ctx_fail.saw_zero_brightness[0]);
    CHECK(ctx_fail.saw_second_zero_brightness[0]);
    CHECK(bl_attr_eq(bl1, "bl_power", "4\n"));
    CHECK(bl_attr_eq(bl1, "brightness", "750\n"));
    CHECK(bl_attr_eq(bl0, "bl_power", "4\n"));
    CHECK(bl_attr_eq(bl0, "brightness", "750\n"));

    /* Failed suspend with second_panel_shows = false leaves secondary brightness at 0. */
    init_sysfs_dir("bl_fail_off", true, &paths, ps, state, epoch, alarm);
    init_backlight_dir("bl_fail_off", "backlight1", "700\n", "0\n", bl1, sizeof(bl1));
    init_backlight_dir("bl_fail_off", "backlight0", "700\n", "0\n", bl0, sizeof(bl0));

    test_suspend_ctx ctx_fail_off = {
        .epoch = 1000000,
        .fail_on_cycle = 0,
        .fail_errno = EBUSY,
        .ps_dir = ps,
        .since_epoch_path = epoch,
        .wakealarm_path = alarm,
        .backlight_dir = bl1,
        .second_backlight_dir = bl0,
        .simulate_drm_resume = true,
        .drm_resume_before_fail = true,
        .has_charger_supply = true,
    };
    paths.write_mem = test_write_mem_cb;
    paths.write_mem_userdata = &ctx_fail_off;
    paths.backlight_dir = bl1;
    paths.second_backlight_dir = bl0;
    paths.restore_brightness_raw = 750;
    paths.second_panel_shows = false;

    low_batt = true;
    CHECK(jw_mlp1_xylem_suspend_loop(&paths, test_wake_pending_cb, &ctx_fail_off, &low_batt) == -1);
    CHECK(!low_batt);
    CHECK(bl_attr_eq(bl1, "bl_power", "4\n"));
    CHECK(bl_attr_eq(bl1, "brightness", "750\n"));
    CHECK(bl_attr_eq(bl0, "bl_power", "4\n"));
    CHECK(bl_attr_eq(bl0, "brightness", "0\n"));
}

static void test_awake_voltage_cutoff(void) {
    bool invalid = true;
    CHECK(jw_power_supply_parse_awake_uv(NULL, 3350000L, &invalid) == 3350000L && !invalid);
    CHECK(jw_power_supply_parse_awake_uv("", 3500000L, &invalid) == 3500000L && !invalid);
    CHECK(jw_power_supply_parse_awake_uv("0", 3350000L, &invalid) == 0L && !invalid);
    CHECK(jw_power_supply_parse_awake_uv("3350000", 0L, &invalid) == 3350000L && !invalid);
    CHECK(jw_power_supply_parse_awake_uv("4500000", 3350000L, &invalid) == 4500000L && !invalid);
    CHECK(jw_power_supply_parse_awake_uv("-1", 3350000L, &invalid) == 3350000L && invalid);
    CHECK(jw_power_supply_parse_awake_uv("bad", 3500000L, &invalid) == 3500000L && invalid);
    CHECK(jw_power_supply_parse_awake_uv("9999999", 3350000L, &invalid) == 3350000L && invalid);

    /* 3 consecutive low samples trigger on sample 3; recovery resets the count. */
    int samples = 0;
    CHECK(!jw_power_supply_awake_voltage_step(&samples, 3350000L, true, 0, true, 3349999L));
    CHECK(samples == 1);
    CHECK(!jw_power_supply_awake_voltage_step(&samples, 3350000L, true, 0, true, 3340000L));
    CHECK(samples == 2);
    CHECK(!jw_power_supply_awake_voltage_step(&samples, 3350000L, true, 0, true, 3350000L));
    CHECK(samples == 0);

    CHECK(!jw_power_supply_awake_voltage_step(&samples, 3350000L, true, 0, true, 3340000L));
    CHECK(!jw_power_supply_awake_voltage_step(&samples, 3350000L, true, 0, true, 3330000L));
    CHECK(jw_power_supply_awake_voltage_step(&samples, 3350000L, true, 0, true, 3320000L));
    CHECK(samples == 3);

    /* Charger online, non-discharging status, missing voltage, or disabled threshold resets. */
    CHECK(!jw_power_supply_awake_voltage_step(&samples, 3350000L, true, 1, true, 3100000L));
    CHECK(samples == 0);

    samples = 2;
    CHECK(!jw_power_supply_awake_voltage_step(&samples, 3350000L, false, 0, true, 3100000L));
    CHECK(samples == 0);

    samples = 2;
    CHECK(!jw_power_supply_awake_voltage_step(&samples, 3350000L, true, 0, false, 0));
    CHECK(samples == 0);

    samples = 2;
    CHECK(!jw_power_supply_awake_voltage_step(&samples, 0L, true, 0, true, 3100000L));
    CHECK(samples == 0);

    /* Missing charger supply (charger == -1) while discharging still triggers after 3 samples. */
    CHECK(!jw_power_supply_awake_voltage_step(&samples, 3500000L, true, -1, true, 3490000L));
    CHECK(!jw_power_supply_awake_voltage_step(&samples, 3500000L, true, -1, true, 3490000L));
    CHECK(jw_power_supply_awake_voltage_step(&samples, 3500000L, true, -1, true, 3490000L));
}

/* The OS's display script, with an HDMI port. */
static const char fake_display[] =
    "#!/bin/sh\n"
    "case \"$1\" in\n"
    "info) echo hdmi=tv; echo hdmi-picture=on ;;\n"
    "hdmi-picture) sleep 0.2; echo $2 >> $T/picture ;;\n"
    "*) exit 2 ;;\n"
    "esac\n";

static int test_picture_mem_cb(const char *power_state_path, void *userdata) {
    CHECK(strcmp(t_read("picture"), "off\n") == 0);
    return test_write_mem_cb(power_state_path, userdata);
}

/* A TV's picture goes off and on with the screen. A sleep starts with it off,
   keeps it so through a battery check, and turns it on only when the screen is
   lit: not after a failed `mem` or on a low battery. */
static void test_tv_picture_with_the_screen(void) {
    /* No panel here: only the TV's part can succeed. */
    CHECK(jw_xylem_display_settle_picture(5000));
    t_write("picture", "");
    (void)jw_mlp1_xylem_blank(true);
    CHECK(jw_xylem_display_settle_picture(5000));
    CHECK(strcmp(t_read("picture"), "off\n") == 0);
    (void)jw_mlp1_xylem_blank(false);
    CHECK(jw_xylem_display_settle_picture(5000));
    CHECK(strcmp(t_read("picture"), "off\non\n") == 0);

    static const struct { const char *name; long voltage; int fail, rc; const char *after; } cases[] = {
        { "tv_sleep", 3750000L, -1, 0, "off\non\n" },
        { "tv_sleep_fail", 3750000L, 1, -1, "off\n" },
        { "tv_sleep_low", 3300000L, -1, 0, "off\n" },
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        char ps[256], state[256], epoch[256], alarm[256], bl[256];
        jw_mlp1_xylem_suspend_paths paths;
        init_sysfs_dir(cases[i].name, true, &paths, ps, state, epoch, alarm);
        init_backlight_dir(cases[i].name, "backlight", "40\n", "0\n", bl, sizeof(bl));
        test_suspend_ctx ctx = {
            .epoch = 1000000,
            .step_per_cycle = { 5400, 120 },
            .voltage_after = { 3750000L, cases[i].voltage },
            .fail_on_cycle = cases[i].fail,
            .fail_errno = EBUSY,
            .ps_dir = ps,
            .since_epoch_path = epoch,
            .wakealarm_path = alarm,
            .backlight_dir = bl,
            .has_charger_supply = true,
        };
        paths.write_mem = test_picture_mem_cb;
        paths.write_mem_userdata = &ctx;
        paths.backlight_dir = bl;
        paths.restore_brightness_raw = 30;
        t_write("picture", "");
        (void)jw_mlp1_xylem_blank(true);
        CHECK(jw_mlp1_xylem_suspend_loop(&paths, test_wake_pending_cb, &ctx, NULL) == cases[i].rc);
        CHECK(ctx.cycle == 2);
        CHECK(jw_xylem_display_settle_picture(5000));
        CHECK(strcmp(t_read("picture"), cases[i].after) == 0);
    }
}

/* While a TV has the picture alone the panel stays dark, at a wake and when
   the screen is lit; its brightness is put back all the same, for when the TV
   goes. */
static void test_backlight_with_a_tv(void) {
    static const struct { const char *active; bool dark; } cases[] = {
        { "tv 1280x720@60\n", true },
        { "both 1280x720@60\n", false },
        { "off\n", false },
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        char ps[256], state[256], epoch[256], alarm[256], bl[256], name[32];
        jw_mlp1_xylem_suspend_paths paths;
        snprintf(name, sizeof(name), "bl_tv_%d", (int)i);
        init_sysfs_dir(name, true, &paths, ps, state, epoch, alarm);
        init_backlight_dir(name, "backlight", "40\n", "0\n", bl, sizeof(bl));
        t_write("hdmi-active", cases[i].active);

        test_suspend_ctx ctx = {
            .epoch = 1000000,
            .step_per_cycle = { 120 },
            .voltage_after = { 3750000L },
            .fail_on_cycle = -1,
            .ps_dir = ps,
            .since_epoch_path = epoch,
            .wakealarm_path = alarm,
            .backlight_dir = bl,
            .simulate_drm_resume = true,
            .has_charger_supply = true,
        };
        paths.write_mem = test_write_mem_cb;
        paths.write_mem_userdata = &ctx;
        paths.backlight_dir = bl;
        paths.restore_brightness_raw = 30;
        CHECK(jw_mlp1_xylem_suspend_loop(&paths, test_wake_pending_cb, &ctx, NULL) == 0);
        CHECK(bl_attr_eq(bl, "brightness", "30\n"));
        CHECK(bl_attr_eq(bl, "bl_power", cases[i].dark ? "4\n" : "0\n"));

        /* Lighting the screen, and the TV going after it. */
        CHECK(jw_mlp1_xylem_panel_power(bl, false) == 0);
        CHECK(bl_attr_eq(bl, "bl_power", cases[i].dark ? "4\n" : "0\n"));
        CHECK(unlink(t_path("hdmi-active")) == 0);
        CHECK(jw_mlp1_xylem_panel_power(bl, false) == 0);
        CHECK(bl_attr_eq(bl, "bl_power", "0\n"));
        CHECK(bl_attr_eq(bl, "brightness", "30\n"));
        CHECK(jw_mlp1_xylem_panel_power(bl, true) == 0);
        CHECK(bl_attr_eq(bl, "bl_power", "4\n"));
    }
}

int main(void) {
    t_init();
    setenv("LEAF_XYLEM_DISPLAY_HDMI_ACTIVE", t_path("hdmi-active"), 1);
    setenv("LEAF_XYLEM_DISPLAY", t_path("xylem-display"), 1);
    t_script("xylem-display", fake_display);
    test_voltage_parsing();
    test_awake_voltage_cutoff();
    test_user_wake_and_missing_rtc();
    test_rtc_rearm_then_low_battery_wake();
    test_rtc_rearm_voltage_avg_only();
    test_each_check_counts_from_its_own_mem();
    test_rtc_coinciding_user_wake();
    test_low_battery_with_and_without_charger();
    test_suspend_failure_clears_wakealarm();
    test_missing_since_epoch_never_arms_wakealarm();
    test_backlight_two_cycle_and_second_panel();
    test_backlight_saved_fallback_low_batt_and_fail();
    test_backlight_with_a_tv();
    test_tv_picture_with_the_screen();
    printf("xylem-power-test: ok\n");
    return 0;
}

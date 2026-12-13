/* Power supplies found by type, for kernels that do not use stock LoongOS's
 * fixed names.
 *
 * Stock's vendor kernel names its supplies battery, ac and usb. Mainline names
 * them after the driver (rk817-battery, rk817-charger on the MLP1) and may add
 * more (a USB-C port controller registers its own), so xylem looks them up by
 * the POWER_SUPPLY_TYPE each one reports in its `type` attribute: "Battery"
 * for the gauge, "USB" or "Mains" for a charger input. A supply whose `scope`
 * is "Device" belongs to something attached (a Bluetooth controller registers
 * its own battery) and never counts.
 *
 * Header-only and plain libc, so jawaka-ledd (one translation unit) can use it
 * as well as jawakad. Every function here is a few sysfs reads; nothing caches
 * across calls except the battery directory a caller hands in. */
#ifndef JW_POWER_SUPPLY_SYSFS_H
#define JW_POWER_SUPPLY_SYSFS_H

#include <dirent.h>
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef JW_POWER_SUPPLY_SYSFS_DIR
#define JW_POWER_SUPPLY_SYSFS_DIR "/sys/class/power_supply"
#endif

#define JW_POWER_SUPPLY_PATH_MAX 256
#ifndef JW_XYLEM_LOW_BATTERY_UV
#define JW_XYLEM_LOW_BATTERY_UV  3500000L
#endif
#define JW_LOW_BATTERY_AWAKE_UV_SAMPLES 3

/* <dir>/<attr> as one line without its trailing whitespace. 0 on success. */
static inline int jw_power_supply_read_line(const char *dir, const char *attr,
                                            char *out, size_t out_size) {
    if (!dir || !dir[0] || !attr || !out || out_size == 0) {
        return -1;
    }
    out[0] = '\0';
    char path[JW_POWER_SUPPLY_PATH_MAX + 64];
    int n = snprintf(path, sizeof(path), "%s/%s", dir, attr);
    if (n < 0 || (size_t)n >= sizeof(path)) {
        return -1;
    }
    FILE *fp = fopen(path, "r");
    if (!fp) {
        return -1;
    }
    char *got = fgets(out, (int)out_size, fp);
    fclose(fp);
    if (!got) {
        out[0] = '\0';
        return -1;
    }
    size_t len = strlen(out);
    while (len > 0 && (out[len - 1] == '\n' || out[len - 1] == '\r' ||
                       out[len - 1] == ' ' || out[len - 1] == '\t')) {
        out[--len] = '\0';
    }
    return 0;
}

/* <dir>/<attr> as a whole decimal number. false when missing or not a number. */
static inline bool jw_power_supply_read_long(const char *dir, const char *attr,
                                             long *out) {
    char line[64];
    if (jw_power_supply_read_line(dir, attr, line, sizeof(line)) != 0 || !line[0]) {
        return false;
    }
    char *end = NULL;
    long value = strtol(line, &end, 10);
    if (end == line || *end != '\0') {
        return false;
    }
    if (out) {
        *out = value;
    }
    return true;
}

static inline bool jw_power_supply_type_is(const char *dir, const char *type) {
    char line[32];
    if (jw_power_supply_read_line(dir, "type", line, sizeof(line)) != 0 ||
        strcmp(line, type) != 0) {
        return false;
    }
    return jw_power_supply_read_line(dir, "scope", line, sizeof(line)) != 0 ||
           strcmp(line, "Device") != 0;
}

static inline bool jw_power_supply_is_charger(const char *dir) {
    return jw_power_supply_type_is(dir, "USB") || jw_power_supply_type_is(dir, "Mains");
}

/* The first supply whose type is `type` inside `sysfs_dir`, as its directory. */
static inline bool jw_power_supply_find_in(const char *sysfs_dir, const char *type,
                                           char *out, size_t out_size) {
    if (!sysfs_dir || !sysfs_dir[0] || !type || !out || out_size == 0) {
        return false;
    }
    out[0] = '\0';
    DIR *dir = opendir(sysfs_dir);
    if (!dir) {
        return false;
    }
    bool found = false;
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        if (entry->d_name[0] == '.') {
            continue;
        }
        char path[JW_POWER_SUPPLY_PATH_MAX];
        int n = snprintf(path, sizeof(path), "%s/%s", sysfs_dir, entry->d_name);
        if (n < 0 || (size_t)n >= sizeof(path) || (size_t)n >= out_size) {
            continue;
        }
        if (jw_power_supply_type_is(path, type)) {
            memcpy(out, path, (size_t)n + 1);
            found = true;
            break;
        }
    }
    closedir(dir);
    return found;
}

/* The first supply whose type is `type`, as its sysfs directory. */
static inline bool jw_power_supply_find(const char *type, char *out, size_t out_size) {
    return jw_power_supply_find_in(JW_POWER_SUPPLY_SYSFS_DIR, type, out, out_size);
}

/* The battery's directory inside `sysfs_dir`, cached in `cache`. */
static inline const char *jw_power_supply_battery_dir_in(const char *sysfs_dir,
                                                           char *cache) {
    if (!cache || !sysfs_dir || !sysfs_dir[0]) {
        return NULL;
    }
    size_t prefix_len = strlen(sysfs_dir);
    if (cache[0] &&
        strncmp(cache, sysfs_dir, prefix_len) == 0 &&
        cache[prefix_len] == '/' &&
        jw_power_supply_type_is(cache, "Battery")) {
        return cache;
    }
    return jw_power_supply_find_in(sysfs_dir, "Battery", cache,
                                   JW_POWER_SUPPLY_PATH_MAX) ? cache : NULL;
}

/* The battery's directory, looked up once into `cache` (a caller-owned buffer
   of JW_POWER_SUPPLY_PATH_MAX bytes, "" until found) and again whenever it
   stops answering, so a gauge that probes after the caller started is found. */
static inline const char *jw_power_supply_battery_dir(char *cache) {
    return jw_power_supply_battery_dir_in(JW_POWER_SUPPLY_SYSFS_DIR, cache);
}

/* Battery voltage in microvolts inside `sysfs_dir`, or false when absent or
   <= 0. Reads `voltage_now` first and falls back to `voltage_avg` when
   `voltage_now` is missing, unparseable, or <= 0 (mainline rk817-battery
   exposes `voltage_avg` only). */
static inline bool jw_power_supply_battery_voltage_uv_in(const char *sysfs_dir,
                                                           char *cache,
                                                           long *out_uv) {
    long uv = 0;
    const char *dir = jw_power_supply_battery_dir_in(sysfs_dir, cache);
    if (!dir) {
        return false;
    }
    if ((!jw_power_supply_read_long(dir, "voltage_now", &uv) || uv <= 0) &&
        (!jw_power_supply_read_long(dir, "voltage_avg", &uv) || uv <= 0)) {
        return false;
    }
    if (out_uv) {
        *out_uv = uv;
    }
    return true;
}

/* Battery voltage in microvolts, or false when absent or <= 0 (reads
   `voltage_now` with fallback to `voltage_avg`). */
static inline bool jw_power_supply_battery_voltage_uv(char *cache, long *out_uv) {
    return jw_power_supply_battery_voltage_uv_in(JW_POWER_SUPPLY_SYSFS_DIR,
                                                   cache, out_uv);
}

/* Charge in percent, 0-100, or -1 when unknown. */
static inline int jw_power_supply_battery_capacity(char *cache) {
    long value = -1;
    const char *dir = jw_power_supply_battery_dir(cache);
    if (!dir || !jw_power_supply_read_long(dir, "capacity", &value) ||
        value < 0 || value > 100) {
        return -1;
    }
    return (int)value;
}

/* The battery's POWER_SUPPLY_STATUS ("Charging", "Discharging", "Not charging",
   "Full", "Unknown"). 0 on success. */
static inline int jw_power_supply_battery_status(char *cache, char *out, size_t out_size) {
    const char *dir = jw_power_supply_battery_dir(cache);
    if (!dir) {
        if (out && out_size) {
            out[0] = '\0';
        }
        return -1;
    }
    return jw_power_supply_read_line(dir, "status", out, out_size);
}

/* Is any charger input online inside `sysfs_dir`? 1 yes, 0 no, -1 when no
   charger supply exists. Every USB and Mains supply counts: a USB-C port
   controller registers its own beside the PMIC's charger, and either may be
   the one that says online. */
static inline int jw_power_supply_charger_online_in(const char *sysfs_dir) {
    if (!sysfs_dir || !sysfs_dir[0]) {
        return -1;
    }
    DIR *dir = opendir(sysfs_dir);
    if (!dir) {
        return -1;
    }
    int result = -1;
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        if (entry->d_name[0] == '.') {
            continue;
        }
        char path[JW_POWER_SUPPLY_PATH_MAX];
        int n = snprintf(path, sizeof(path), "%s/%s", sysfs_dir, entry->d_name);
        if (n < 0 || (size_t)n >= sizeof(path) || !jw_power_supply_is_charger(path)) {
            continue;
        }
        long online = 0;
        if (!jw_power_supply_read_long(path, "online", &online)) {
            continue;
        }
        if (online > 0) {
            result = 1;
            break;
        }
        result = 0;
    }
    closedir(dir);
    return result;
}

static inline int jw_power_supply_charger_online(void) {
    return jw_power_supply_charger_online_in(JW_POWER_SUPPLY_SYSFS_DIR);
}

/* Parse an awake low-voltage cutoff override (microvolts, 0 disables, max 6 V).
   Returns `fallback_uv` when `env_val` is NULL/empty or invalid; sets
   `*out_invalid` true only when a non-empty string fails validation. */
static inline long jw_power_supply_parse_awake_uv(const char *env_val,
                                                  long fallback_uv,
                                                  bool *out_invalid) {
    if (out_invalid) {
        *out_invalid = false;
    }
    if (!env_val || !env_val[0]) {
        return fallback_uv;
    }
    char *end = NULL;
    errno = 0;
    long parsed = strtol(env_val, &end, 10);
    if (errno == ERANGE || end == env_val || *end != '\0' ||
        parsed < 0 || parsed > 6000000L) {
        if (out_invalid) {
            *out_invalid = true;
        }
        return fallback_uv;
    }
    return parsed;
}

/* Advance the awake low-voltage confirmation counter (`*samples`). Resets
   and returns false unless `threshold_uv > 0`, off-charger (`charger != 1`),
   `discharging`, and `have_voltage && voltage_uv < threshold_uv`. Returns true
   once JW_LOW_BATTERY_AWAKE_UV_SAMPLES consecutive low samples are seen. */
static inline bool jw_power_supply_awake_voltage_step(int *samples,
                                                      long threshold_uv,
                                                      bool discharging,
                                                      int charger,
                                                      bool have_voltage,
                                                      long voltage_uv) {
    if (!samples) {
        return false;
    }
    if (threshold_uv <= 0 || charger == 1 || !discharging ||
        !have_voltage || voltage_uv >= threshold_uv) {
        *samples = 0;
        return false;
    }
    return ++(*samples) >= JW_LOW_BATTERY_AWAKE_UV_SAMPLES;
}

#endif /* JW_POWER_SUPPLY_SYSFS_H */

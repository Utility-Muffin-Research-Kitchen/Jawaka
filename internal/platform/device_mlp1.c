#include "cJSON.h"
#include "internal/i18n/i18n.h"
#include "internal/platform/device_backend.h"
#include "internal/platform/bluetooth.h"
#include "internal/core/log.h"
#include "internal/storage/health.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdint.h>
#include <drm/drm.h>
#include <linux/fs.h>
#include <drm/drm_mode.h>
#include <linux/netlink.h>
#include <linux/input.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <dirent.h>
#include <signal.h>
#include <sqlite3.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "internal/platform/power_request.h"
#include "internal/platform/game_display.h"
#include "internal/platform/perf_policy.h"
#include "internal/power/power_hard_cut.h"
/* The parts stock's vendor services did (device_mlp1_xylem.h). */
#include "internal/platform/device_mlp1_xylem.h"
#include "internal/platform/wifi.h"
#include "internal/storage/boot_sector.h"
#include "internal/platform/xylem_bt_audio.h"
#include "internal/platform/xylem_display.h"
#include "internal/platform/xylem_radio.h"
#include <sys/mount.h>
#include <linux/i2c-dev.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* MLP1 backlight. The panel's low end is narrow and marginal: raw <= 55 flickers,
   and raw 56-58 is only faintly lit on a cool bench unit - it reads as FULLY BLACK
   once the device warms up, the room is bright, or the on-screen content is dark
   (LED forward voltage and the driver's minimum-on threshold drift with temp), so
   it is NOT a usable minimum. Above ~135 there is no visible change. (The original
   61 floor was conservative but reliably lit at its raw-65 minimum.)

   We map the 0-100% OSD range onto RAW_MIN..135. RAW_MIN is 56, and with the 5%
   minimum clamp the dimmest the user can select is raw 60 - reliably lit with
   headroom above the marginal 56-58 zone, yet still dimmer than the original
   raw-65 floor for night use. Percents below 5% (raw 56-59) are clamped away. */
/* On xylem the range follows the device tree's brightness table, which the
   backlight's max_brightness names (xylem_board.c). */

#define JW_MLP1_BACKLIGHT_BRIGHTNESS jw_mlp1_xylem_backlight("brightness")
#define JW_MLP1_BACKLIGHT_ACTUAL jw_mlp1_xylem_backlight("actual_brightness")
#define JW_MLP1_BACKLIGHT_MAX jw_mlp1_xylem_backlight("max_brightness")

#define JW_MLP1_CPUFREQ_POLICY "/sys/devices/system/cpu/cpufreq/policy0"
#define JW_MLP1_SCHEDUTIL_RATE_LIMIT_US 50000
#define JW_MLP1_GPU_DEVFREQ "/sys/devices/platform/fde60000.gpu/devfreq/fde60000.gpu"
#define JW_MLP1_DMC_DEVFREQ "/sys/devices/platform/dmc/devfreq/dmc"
#define JW_MLP1_SOC_TEMP "/sys/class/thermal/thermal_zone0/temp"

#define JW_MLP1_PACTL_GET_VOLUME "pactl get-sink-volume @DEFAULT_SINK@ 2>/dev/null"
#define JW_MLP1_PACTL_SET_VOLUME "pactl set-sink-volume @DEFAULT_SINK@ %d%% 2>/dev/null"
/* Suspend/resume the PulseAudio sink around a system suspend. Suspending the sink
   closes the ALSA device, which powers the codec output stage down through the
   driver's DAPM sequence (pop-free, unlike an amixer Playback Path switch) - the
   same quiescing that happens when audio idles, which is why an idle sleep never
   hisses. Resuming re-opens the device so a game/music stream continues (a raw
   `echo mem` otherwise leaves the sink and its ALSA device stale = silent). */
#define JW_MLP1_PA_SUSPEND_SINK "pactl suspend-sink @DEFAULT_SINK@ 1 >/dev/null 2>&1"
#define JW_MLP1_PA_RESUME_SINK  "pactl suspend-sink @DEFAULT_SINK@ 0 >/dev/null 2>&1"
#define JW_MLP1_SECONDARY_SOURCE_ID "secondary_sd"
#define JW_MLP1_SECONDARY_LABEL "Secondary SD"
#define JW_MLP1_LAUNCHER_SOURCE_ID "launcher_sd"
#define JW_MLP1_LAUNCHER_LABEL "Launcher SD"
#define JW_MLP1_FSCK_FAT "/usr/sbin/fsck.fat"
#define JW_MLP1_FSCK_EXFAT "/usr/sbin/fsck.exfat"
#define JW_MLP1_STORAGE_DEBOUNCE_MS 750

/* Run a shell command via /bin/sh -c (for commands with arguments/pipes). */
static int jw__exec_shell(const char *cmd) {
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
        _exit(127);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    return WIFEXITED(status) && WEXITSTATUS(status) == 0 ? 0 : -1;
}

typedef struct {
    int uevent_fd;
    int last_present;
    int last_mounted;
    bool pending_storage_event;
    long long debounce_until_ms;
    /* Brightness Leaf last applied, which a resume puts back. The platform
       layer never sees the settings DB -- it is handed a percent over IPC --
       so what it wrote itself is the only record of user intent. */
    int last_applied_raw;
    bool resume_mount_repair_pending;
    long long resume_mount_repair_at_ms;
    /* The second slot's card was taken out (a remove uevent) since the last
       storage tick, so a mount of it is of a device that's gone. */
    bool secondary_removed;
} jw_mlp1_platform_data;

static jw_platform_audio_output jw__mlp1_get_audio_output(void);
static unsigned jw__mlp1_get_audio_available_outputs(void);
static bool jw__mlp1_test_sound_active(void);
static void jw__mlp1_get_audio_volumes(int out[JW_PLATFORM_AUDIO_OUTPUT_COUNT]);
static int jw__mlp1_set_audio_output(jw_platform_audio_output output,
                                     jw_platform_result *out);
static int jw__mlp1_get_bluealsa_volume_percent(void);
static int jw__mlp1_set_bluealsa_volume_percent(int percent);
static unsigned jw__mlp1_audio_tick(jw_platform_context *ctx);
static void jw__mlp1_audio_reconcile(jw_platform_context *ctx, const char *reason);

/* HDMI output mode (0 off / 1 4:3 / 2 stretch); -1: none is set on xylem. */
enum { JW_MLP1_HDMI_OFF = 0, JW_MLP1_HDMI_4_3 = 1, JW_MLP1_HDMI_STRETCH = 2 };
static int s_mlp1_hdmi_mode = -1;


static long long jw__monotonic_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0;
    }
    return (long long)ts.tv_sec * 1000LL + (long long)(ts.tv_nsec / 1000000L);
}

static bool jw__mlp1_source_is_secondary(const char *source_id) {
    return !source_id || !source_id[0] ||
           strcmp(source_id, JW_MLP1_SECONDARY_SOURCE_ID) == 0;
}

static void jw__mlp1_secondary_mount(const jw_platform_context *ctx,
                                     char *out, size_t out_size) {
    /* xylem: the second slot has one mount point; nothing swaps. */
    (void)ctx;
    snprintf(out, out_size, "%s", jw_mlp1_xylem_secondary_mount());
}

static bool jw__mlp1_mount_lookup(const char *wanted_mount,
                                  char *device, size_t device_size) {
    FILE *fp = fopen("/proc/mounts", "r");
    if (!fp) {
        return false;
    }

    char dev[256];
    char mount[256];
    char type[64];
    bool active = false;
    while (fscanf(fp, "%255s %255s %63s %*s %*d %*d\n",
                  dev, mount, type) == 3) {
        if (strcmp(mount, wanted_mount) == 0) {
            if (device && device_size > 0) {
                snprintf(device, device_size, "%s", dev);
            }
            active = true;
            break;
        }
    }
    fclose(fp);
    return active;
}

static bool jw__mlp1_mount_has_option(const char *wanted_mount,
                                      const char *wanted_option) {
    FILE *fp = fopen("/proc/mounts", "r");
    if (!fp) {
        return false;
    }

    char dev[256];
    char mount[256];
    char type[64];
    char options[512];
    bool found = false;
    while (fscanf(fp, "%255s %255s %63s %511s %*d %*d\n",
                  dev, mount, type, options) == 4) {
        if (strcmp(mount, wanted_mount) != 0) {
            continue;
        }
        char *save = NULL;
        for (char *option = strtok_r(options, ",", &save);
             option;
             option = strtok_r(NULL, ",", &save)) {
            if (strcmp(option, wanted_option) == 0) {
                found = true;
                break;
            }
        }
        break;
    }
    fclose(fp);
    return found;
}

/* Resume can leave this process' cwd on a detached instance of the launcher
   card. Invoking `mount` through a shell from that cwd is unreliable (the MLP1
   shell emits getcwd failures and, on the observed firmware path, the remount
   never takes effect). Execute the rootfs mount binary directly from `/` and
   keep the wait bounded so a damaged card cannot wedge the daemon on wake. */
static int jw__mlp1_remount_exec_bounded(const char *mount, bool keep_read_only) {
    /* A card the kernel flipped read-only after a filesystem error, or one
       held for repair, must never come back writable through an exec repair. */
    char *const argv[] = {
        (char *)"mount",
        (char *)"-o",
        keep_read_only
            ? (char *)"remount,ro,exec,nosuid,nodev,noatime,nodiratime"
            : (char *)"remount,rw,exec,nosuid,nodev,noatime,nodiratime",
        (char *)mount,
        NULL,
    };
    pid_t pid = fork();
    if (pid < 0) {
        return -1;
    }
    if (pid == 0) {
        if (chdir("/") != 0) {
            _exit(126);
        }
        int null_fd = open("/dev/null", O_WRONLY | O_CLOEXEC);
        if (null_fd >= 0) {
            (void)dup2(null_fd, STDOUT_FILENO);
            (void)dup2(null_fd, STDERR_FILENO);
            close(null_fd);
        }
        execv("/bin/mount", argv);
        _exit(127);
    }

    int status = 0;
    for (int attempt = 0; attempt < 10; attempt++) {
        pid_t waited = waitpid(pid, &status, WNOHANG);
        if (waited == pid) {
            return WIFEXITED(status) && WEXITSTATUS(status) == 0 ? 0 : -1;
        }
        if (waited < 0 && errno != EINTR) {
            return -1;
        }
        usleep(50000);
    }

    (void)kill(pid, SIGKILL);
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
        /* retry */
    }
    return -1;
}

/* Repair hold recorded on internal storage for the card behind device. */
static bool jw__mlp1_device_repair_held(const char *device) {
    jw_storage_probe_env env;
    jw_storage_probe_env_default(&env);
    char uuid[JW_STORAGE_UUID_MAX];
    return device && device[0] &&
           jw_storage_device_uuid(&env, device, uuid, sizeof(uuid)) &&
           jw_storage_repair_hold_for_uuid(&env, uuid, NULL, 0) !=
               JW_STORAGE_REPAIR_NONE;
}

static int jw__mlp1_remount_exec(const char *mount) {
    char device[256] = "";
    /* xylem: only the second slot's card. Its only caller here is the
       secondary mount; stock's resume repair of the launcher card does not
       run on xylem. */
    if (!mount || strcmp(mount, jw_mlp1_xylem_secondary_mount()) != 0 ||
        !jw__mlp1_mount_lookup(mount, device, sizeof(device))) {
        return -1;
    }

    if (!jw__mlp1_mount_has_option(mount, "noexec")) {
        return 0;
    }
    bool keep_read_only = jw__mlp1_mount_has_option(mount, "ro") ||
                          jw__mlp1_device_repair_held(device);
    if (jw__mlp1_remount_exec_bounded(mount, keep_read_only) != 0) {
        return -1;
    }
    return jw__mlp1_mount_has_option(mount, "noexec") ? -1 : 0;
}

static bool jw__mlp1_secondary_device(const jw_platform_context *ctx,
                                      char *out, size_t out_size) {
    char secondary_mount[PATH_MAX];
    char primary_device[PATH_MAX] = {0};
    jw__mlp1_secondary_mount(ctx, secondary_mount, sizeof(secondary_mount));
    if (jw__mlp1_mount_lookup(secondary_mount, out, out_size)) {
        return true;
    }
    /* xylem: the card in the second slot, found by its controller, and never
       the one the launcher root is on. */
    if (ctx && ctx->sdcard_root[0]) {
        (void)jw_mlp1_xylem_containing_mount(ctx->sdcard_root, primary_device,
                                             sizeof(primary_device));
    }
    if (jw_mlp1_xylem_secondary_block(out, out_size) &&
        strcmp(out, primary_device) != 0) {
        return true;
    }
    if (out && out_size > 0) {
        out[0] = '\0';
    }
    return false;
}

static bool jw__mlp1_block_present(const jw_platform_context *ctx) {
    char device[PATH_MAX];
    return jw__mlp1_secondary_device(ctx, device, sizeof(device));
}

static bool jw__mlp1_mount_is_active(const jw_platform_context *ctx) {
    char mount[PATH_MAX];
    jw__mlp1_secondary_mount(ctx, mount, sizeof(mount));
    return jw__mlp1_mount_lookup(mount, NULL, 0);
}

static bool jw__mlp1_storage_busy(const jw_platform_context *ctx) {
    char mount[PATH_MAX];
    char command[PATH_MAX + 128];
    jw__mlp1_secondary_mount(ctx, mount, sizeof(mount));
    if (!jw__mlp1_mount_lookup(mount, NULL, 0)) {
        return false;
    }

    if (access("/usr/bin/fuser", X_OK) == 0 ||
        access("/bin/fuser", X_OK) == 0 ||
        access("/sbin/fuser", X_OK) == 0) {
        snprintf(command, sizeof(command), "fuser -m %s >/dev/null 2>&1", mount);
        return jw__exec_shell(command) == 0;
    }

    if (access("/usr/bin/lsof", X_OK) == 0 ||
        access("/bin/lsof", X_OK) == 0 ||
        access("/sbin/lsof", X_OK) == 0) {
        snprintf(command, sizeof(command),
                 "lsof +f -- %s 2>/dev/null | "
                 "awk 'NR > 1 { found = 1 } END { exit found ? 0 : 1 }'",
                 mount);
        return jw__exec_shell(command) == 0;
    }

    return false;
}

/* An exFAT volume on device, by its boot sector (boot_sector.h). */
static bool jw__mlp1_device_is_exfat(const char *device) {
    unsigned char sector[512];
    int fd = open(device, O_RDONLY | O_CLOEXEC);
    ssize_t got = fd >= 0 ? pread(fd, sector, sizeof(sector), 0) : -1;
    if (fd >= 0) {
        close(fd);
    }
    return got == (ssize_t)sizeof(sector) && jw_storage_boot_sector_is_exfat(sector);
}

/* xylem has no automounter to unmount a card taken out, as stock's does: its
   mount stays, on a device that's gone, and the next card put in gets the
   same name (mmcblk2p1), so it reads as mounted and is never mounted itself.
   Detached lazily: the card is gone, and nothing can be written back to it. */
static void jw__mlp1_drop_removed_secondary(jw_platform_context *ctx) {
    char mount[PATH_MAX];
    jw__mlp1_secondary_mount(ctx, mount, sizeof(mount));
    if (!jw__mlp1_mount_lookup(mount, NULL, 0)) {
        return;
    }
    if (umount2(mount, MNT_DETACH) == 0) {
        jw_log_info("storage hotplug: the second card was taken out; detached %s", mount);
    } else {
        jw_log_warn("storage hotplug: couldn't detach %s after its card was taken out: %s",
                    mount, strerror(errno));
    }
}

static int jw__mlp1_mount_secondary_if_needed(jw_platform_context *ctx) {
    char mount[PATH_MAX];
    char device[PATH_MAX];
    char command[PATH_MAX * 2 + 256];
    jw__mlp1_secondary_mount(ctx, mount, sizeof(mount));
    if (!jw__mlp1_secondary_device(ctx, device, sizeof(device))) {
        return -1;
    }

    mkdir(mount, 0755);

    if (jw__mlp1_mount_lookup(mount, NULL, 0)) {
        return jw__mlp1_remount_exec(mount);
    }
    if (jw__mlp1_device_repair_held(device)) {
        /* The boot repair runner owns this card until it is verified. */
        jw_log_warn("storage hotplug: %s is held for repair; not mounting", device);
        return -1;
    }

    /* xylem: a card a computer formatted exFAT, as most cards over 32 GB
       come, as well as FAT. The OS's boot mount (/etc/init.d/storage) takes
       both; this is a card put in after boot. The FAT mount's options below,
       less the ones exFAT doesn't have (short names). */
    if (jw__mlp1_device_is_exfat(device)) {
        snprintf(command, sizeof(command),
                 "mount -t exfat -o rw,exec,nosuid,nodev,noatime,nodiratime,"
                 "fmask=0022,dmask=0022,iocharset=utf8,errors=remount-ro "
                 "%s %s >/dev/null 2>&1", device, mount);
        return jw__exec_shell(command);
    }
    snprintf(command, sizeof(command),
             "mount -t vfat -o rw,exec,nosuid,nodev,noatime,nodiratime,"
             "fmask=0022,dmask=0022,iocharset=utf8,shortname=mixed,"
             "errors=remount-ro %s %s >/dev/null 2>&1", device, mount);
    return jw__exec_shell(command);
}

/* Defined further down; needed here so init can seed the brightness. */
static int jw__read_int_file(const char *path);

static int jw__mlp1_open_uevent_socket(void) {
    /* SOCK_CLOEXEC: this daemon forks and execs -- RetroArch, the conversion
       pass, every helper script -- and without it each one inherits a live
       netlink socket it has no idea about, still bound to the uevent group and
       still queueing hotplug messages against the kernel's buffer. */
    int fd = socket(AF_NETLINK, SOCK_DGRAM | SOCK_CLOEXEC, NETLINK_KOBJECT_UEVENT);
    if (fd < 0) {
        return -1;
    }

    struct sockaddr_nl addr;
    memset(&addr, 0, sizeof(addr));
    addr.nl_family = AF_NETLINK;
    addr.nl_groups = 1;

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }

    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) {
        fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }
    return fd;
}

static int jw__mlp1_init(jw_platform_context *ctx) {
    jw_mlp1_platform_data *data = (jw_mlp1_platform_data *)calloc(1, sizeof(*data));
    if (!data) {
        return -1;
    }

    data->last_applied_raw = jw__read_int_file(JW_MLP1_BACKLIGHT_ACTUAL);
    data->uevent_fd = jw__mlp1_open_uevent_socket();
    if (data->uevent_fd < 0) {
        jw_log_warn("storage hotplug: uevent socket unavailable: %s", strerror(errno));
    }

    if (jw__mlp1_block_present(ctx)) {
        if (jw__mlp1_mount_secondary_if_needed(ctx) == 0) {
            jw_log_info("storage hotplug: secondary SD mounted/remounted");
        } else {
            jw_log_warn("storage hotplug: secondary SD mount/remount failed");
        }
    }

    data->last_present = jw__mlp1_block_present(ctx) ? 1 : 0;
    data->last_mounted = jw__mlp1_mount_is_active(ctx) ? 1 : 0;
    ctx->backend_data = data;
    jw_mlp1_xylem_init();
    ctx->capabilities.wifi = jw_xylem_radio_present();
    ctx->capabilities.bluetooth = jw_xylem_radio_present();
    /* The panel's rates are the OS's (xylem_display.h). */
    ctx->capabilities.refresh_rate = jw_xylem_display_offered();
    /* One screen or two is the OS's too, and asked only on a board with a
       second panel: a board with one never pays for the question. */
    ctx->capabilities.two_screens = jw_xylem_board_current()->second_backlight != NULL &&
                                    jw_xylem_display_screens_offered();
    return 0;
}

static void jw__mlp1_bt_monitor_stop(void);

static void jw__mlp1_shutdown(jw_platform_context *ctx) {
    jw_mlp1_xylem_shutdown();
    jw__mlp1_bt_monitor_stop();
    jw_mlp1_platform_data *data = ctx ? (jw_mlp1_platform_data *)ctx->backend_data : NULL;
    if (data) {
        if (data->uevent_fd >= 0) {
            close(data->uevent_fd);
        }
        free(data);
    }
    if (ctx) {
        ctx->backend_data = NULL;
    }
}

static int jw__read_int_file(const char *path) {
    FILE *fp = fopen(path, "r");
    if (!fp) {
        return -1;
    }

    int value = -1;
    if (fscanf(fp, "%d", &value) != 1) {
        value = -1;
    }
    fclose(fp);
    return value;
}

static int jw__write_int_file(const char *path, int value) {
    FILE *fp = fopen(path, "w");
    if (!fp) {
        return -1;
    }

    int rc = fprintf(fp, "%d\n", value) > 0 ? 0 : -1;
    if (fclose(fp) != 0) {
        rc = -1;
    }
    return rc;
}

static int jw__write_text_file(const char *path, const char *value) {
    FILE *fp = fopen(path, "w");
    if (!fp) {
        return -1;
    }

    int rc = fputs(value ? value : "", fp) >= 0 ? 0 : -1;
    if (fclose(fp) != 0) {
        rc = -1;
    }
    return rc;
}

static void jw__trim_line(char *s) {
    if (!s) {
        return;
    }
    size_t len = strlen(s);
    while (len > 0 &&
           (s[len - 1] == '\n' || s[len - 1] == '\r' ||
            s[len - 1] == ' ' || s[len - 1] == '\t')) {
        s[--len] = '\0';
    }
    char *start = s;
    while (*start == ' ' || *start == '\t') {
        start++;
    }
    if (start != s) {
        memmove(s, start, strlen(start) + 1);
    }
}

static int jw__read_line_file(const char *path, char *out, size_t out_size) {
    if (!out || out_size == 0) {
        return -1;
    }
    out[0] = '\0';
    FILE *fp = fopen(path, "r");
    if (!fp) {
        return -1;
    }
    if (!fgets(out, (int)out_size, fp)) {
        fclose(fp);
        return -1;
    }
    fclose(fp);
    jw__trim_line(out);
    return 0;
}

static int jw__join_sysfs_path(char *out, size_t out_size,
                               const char *base, const char *leaf) {
    if (!out || out_size == 0 || !base || !leaf) {
        return -1;
    }
    int n = snprintf(out, out_size, "%s/%s", base, leaf);
    return (n > 0 && n < (int)out_size) ? 0 : -1;
}

static bool jw__token_list_has(const char *list, const char *token) {
    if (!list || !token || !token[0]) {
        return false;
    }
    size_t token_len = strlen(token);
    const char *p = list;
    while (*p) {
        while (*p && isspace((unsigned char)*p)) {
            p++;
        }
        const char *start = p;
        while (*p && !isspace((unsigned char)*p)) {
            p++;
        }
        size_t len = (size_t)(p - start);
        if (len == token_len && strncmp(start, token, token_len) == 0) {
            return true;
        }
    }
    return false;
}

static bool jw__freq_list_has(const char *list, int freq) {
    char token[32];
    snprintf(token, sizeof(token), "%d", freq);
    return jw__token_list_has(list, token);
}

static void jw__mlp1_perf_domain_status(jw_platform_perf_domain domain,
                                        const char *base,
                                        jw_platform_perf_domain_status *out) {
    if (!out) {
        return;
    }

    const char *name = "CPU";
    const char *governor_leaf = "scaling_governor";
    const char *cur_leaf = "scaling_cur_freq";
    const char *set_leaf = "scaling_setspeed";
    const char *min_leaf = "scaling_min_freq";
    const char *available_freq_leaf = "scaling_available_frequencies";
    const char *available_governor_leaf = "scaling_available_governors";
    if (domain == JW_PLATFORM_PERF_DOMAIN_GPU) {
        name = "GPU";
        governor_leaf = "governor";
        cur_leaf = "cur_freq";
        set_leaf = "userspace/set_freq";
        min_leaf = "min_freq";
        available_freq_leaf = "available_frequencies";
        available_governor_leaf = "available_governors";
    } else if (domain == JW_PLATFORM_PERF_DOMAIN_DMC) {
        name = "DMC";
        governor_leaf = "governor";
        cur_leaf = "cur_freq";
        set_leaf = "userspace/set_freq";
        min_leaf = "min_freq";
        available_freq_leaf = "available_frequencies";
        available_governor_leaf = "available_governors";
    }

    memset(out, 0, sizeof(*out));
    snprintf(out->name, sizeof(out->name), "%s", name);
    out->current_freq = -1;
    out->set_freq = -1;
    out->min_freq = -1;

    char path[PATH_MAX];
    if (!base || jw__join_sysfs_path(path, sizeof(path), base, governor_leaf) != 0 ||
        access(path, R_OK) != 0) {
        return;
    }

    out->supported = true;
    (void)jw__read_line_file(path, out->governor, sizeof(out->governor));
    if (jw__join_sysfs_path(path, sizeof(path), base, cur_leaf) == 0) {
        out->current_freq = jw__read_int_file(path);
    }
    if (jw__join_sysfs_path(path, sizeof(path), base, set_leaf) == 0) {
        out->set_freq = jw__read_int_file(path);
    }
    if (jw__join_sysfs_path(path, sizeof(path), base, min_leaf) == 0) {
        out->min_freq = jw__read_int_file(path);
    }
    if (jw__join_sysfs_path(path, sizeof(path), base, available_governor_leaf) == 0) {
        (void)jw__read_line_file(path, out->available_governors,
                                 sizeof(out->available_governors));
    }
    if (jw__join_sysfs_path(path, sizeof(path), base, available_freq_leaf) == 0) {
        (void)jw__read_line_file(path, out->available_frequencies,
                                 sizeof(out->available_frequencies));
    }
}

static const char *jw__mlp1_perf_base(jw_platform_perf_domain domain) {
    switch (domain) {
        case JW_PLATFORM_PERF_DOMAIN_GPU: return JW_MLP1_GPU_DEVFREQ;
        case JW_PLATFORM_PERF_DOMAIN_DMC: return JW_MLP1_DMC_DEVFREQ;
        case JW_PLATFORM_PERF_DOMAIN_CPU:
        default: return JW_MLP1_CPUFREQ_POLICY;
    }
}

static void jw__mlp1_get_performance_status(jw_platform_context *ctx,
                                            jw_platform_perf_status *out) {
    (void)ctx;
    if (!out) {
        return;
    }
    memset(out, 0, sizeof(*out));
    out->soc_temp_c = -1;
    for (int i = 0; i < JW_PLATFORM_PERF_DOMAIN_COUNT; i++) {
        jw__mlp1_perf_domain_status((jw_platform_perf_domain)i,
                                    jw__mlp1_perf_base((jw_platform_perf_domain)i),
                                    &out->domains[i]);
    }

    int temp = jw__read_int_file(JW_MLP1_SOC_TEMP);
    if (temp >= 1000) {
        out->soc_temp_c = temp / 1000;
    } else if (temp >= 0) {
        out->soc_temp_c = temp;
    }

    out->supported = out->domains[JW_PLATFORM_PERF_DOMAIN_CPU].supported &&
                     out->domains[JW_PLATFORM_PERF_DOMAIN_GPU].supported
                     ;
    snprintf(out->message, sizeof(out->message), "%s",
             out->supported ? "performance ready" : "performance partially unavailable");
}

/* schedutil's default 10 ms rate limit lets it step the CPU clock up to 100
   times a second, and on this board every step is a VDD write to the tcs4525
   regulator over the i2c bus it shares with the rk817 PMIC and codec. At idle
   that measured 45-67 steps/s with the sugov:0 kthread near 4% CPU; 50 ms
   brings it under 20/s. The tunable lives in the governor's directory, which
   the kernel recreates at its default whenever schedutil is selected again,
   so it is written after every governor write, not once at boot. */
static void jw__mlp1_tune_schedutil(const char *base) {
    char path[PATH_MAX];
    if (jw__join_sysfs_path(path, sizeof(path), base,
                            "schedutil/rate_limit_us") != 0 ||
        access(path, W_OK) != 0) {
        return;
    }
    if (jw__write_int_file(path, JW_MLP1_SCHEDUTIL_RATE_LIMIT_US) != 0) {
        jw_log_warn("performance: schedutil rate limit write failed: %s",
                    strerror(errno));
    }
}

static int jw__mlp1_apply_perf_domain(jw_platform_perf_domain domain,
                                      const jw_platform_perf_domain_request *request,
                                      char *message,
                                      size_t message_size) {
    if (!request || !request->governor[0]) {
        return 0;
    }

    const char *base = jw__mlp1_perf_base(domain);
    jw_platform_perf_domain_status status;
    jw__mlp1_perf_domain_status(domain, base, &status);
    if (!status.supported) {
        snprintf(message, message_size, "%s performance unavailable", status.name);
        return -1;
    }
    if (!jw__token_list_has(status.available_governors, request->governor)) {
        snprintf(message, message_size, "%s governor unsupported: %s",
                 status.name, request->governor);
        return -1;
    }
    if (request->frequency >= 0) {
        if (strcmp(request->governor, "userspace") != 0) {
            snprintf(message, message_size, "%s fixed frequency requires userspace governor",
                     status.name);
            return -1;
        }
        if (!jw__freq_list_has(status.available_frequencies, request->frequency)) {
            snprintf(message, message_size, "%s frequency unsupported: %d",
                     status.name, request->frequency);
            return -1;
        }
    }

    char path[PATH_MAX];
    char value[JW_PLATFORM_PERF_VALUE_MAX + 4];
    const char *governor_leaf = (domain == JW_PLATFORM_PERF_DOMAIN_CPU)
                              ? "scaling_governor"
                              : "governor";
    if (jw__join_sysfs_path(path, sizeof(path), base, governor_leaf) != 0) {
        snprintf(message, message_size, "%s governor path invalid", status.name);
        return -1;
    }
    snprintf(value, sizeof(value), "%s\n", request->governor);
    if (jw__write_text_file(path, value) != 0) {
        snprintf(message, message_size, "%s governor write failed: %s",
                 status.name, strerror(errno));
        return -1;
    }
    if (domain == JW_PLATFORM_PERF_DOMAIN_CPU &&
        strcmp(request->governor, "schedutil") == 0) {
        jw__mlp1_tune_schedutil(base);
    }

    if (request->frequency >= 0) {
        const char *set_leaf = (domain == JW_PLATFORM_PERF_DOMAIN_CPU)
                             ? "scaling_setspeed"
                             : "userspace/set_freq";
        if (jw__join_sysfs_path(path, sizeof(path), base, set_leaf) != 0) {
            snprintf(message, message_size, "%s frequency path invalid", status.name);
            return -1;
        }
        if (jw__write_int_file(path, request->frequency) != 0) {
            snprintf(message, message_size, "%s frequency write failed: %s",
                     status.name, strerror(errno));
            return -1;
        }
    }

    return 0;
}

static void jw__mlp1_apply_performance(jw_platform_context *ctx,
                                       const jw_platform_perf_request *request,
                                       jw_platform_result *out) {
    (void)ctx;
    char message[JW_PLATFORM_MAX_MESSAGE];
    for (int i = 0; i < JW_PLATFORM_PERF_DOMAIN_COUNT; i++) {
        /* Mainline has no driver for the RK356x memory controller: the memory
           clock stays as the boot loader left it, and a profile is the CPU
           and the GPU. */
        if (i == JW_PLATFORM_PERF_DOMAIN_DMC &&
            access(JW_MLP1_DMC_DEVFREQ, F_OK) != 0) {
            continue;
        }
        message[0] = '\0';
        if (jw__mlp1_apply_perf_domain((jw_platform_perf_domain)i,
                                       &request->domains[i],
                                       message, sizeof(message)) != 0) {
            jw_platform_result_set(out, JW_PLATFORM_RESULT_FAILED,
                                   message[0] ? message : "performance apply failed");
            return;
        }
    }
    jw_platform_result_set(out, JW_PLATFORM_RESULT_OK, "performance applied");
}

/* The input boost's write (jw_platform_set_cpu_floor). The profiles never
   touch scaling_min_freq, and jawakad lets the boost go before it applies
   anything but the launcher's, so battery saver's userspace clock and sleep's
   powersave are never clamped to it. Nothing is written when the floor is
   already there. */
static void jw__mlp1_set_cpu_floor(jw_platform_context *ctx, int khz,
                                   jw_platform_result *out) {
    (void)ctx;
    const char *base = JW_MLP1_CPUFREQ_POLICY;
    char path[PATH_MAX];
    int target = -1;
    if (khz <= 0) {
        if (jw__join_sysfs_path(path, sizeof(path), base, "cpuinfo_min_freq") == 0) {
            target = jw__read_int_file(path);
        }
    } else {
        char available[JW_PLATFORM_PERF_LIST_MAX];
        available[0] = '\0';
        if (jw__join_sysfs_path(path, sizeof(path), base,
                                "scaling_available_frequencies") == 0) {
            (void)jw__read_line_file(path, available, sizeof(available));
        }
        target = jw_platform_perf_pick_floor(available, khz);
        if (target <= 0) {
            target = khz;   /* no table to pick from: the kernel rounds */
        }
    }
    if (target <= 0 ||
        jw__join_sysfs_path(path, sizeof(path), base, "scaling_min_freq") != 0) {
        jw_platform_result_set(out, JW_PLATFORM_RESULT_UNAVAILABLE, "CPU floor unavailable");
        return;
    }
    if (jw__read_int_file(path) == target) {
        jw_platform_result_set(out, JW_PLATFORM_RESULT_OK, "CPU floor unchanged");
        return;
    }
    if (jw__write_int_file(path, target) != 0) {
        char message[JW_PLATFORM_MAX_MESSAGE];
        snprintf(message, sizeof(message), "CPU floor write failed: %s", strerror(errno));
        jw_platform_result_set(out, JW_PLATFORM_RESULT_FAILED, message);
        return;
    }
    jw_platform_result_set(out, JW_PLATFORM_RESULT_OK, "CPU floor set");
}

/* Map raw backlight value (56-135; on xylem the table's range) to 0-100% for
   the user-facing OSD. */
static int jw__brightness_raw_to_percent(int raw, int max_raw) {
    return jw_xylem_backlight_raw_to_percent(
        jw_xylem_board_backlight_range(NULL, max_raw), raw);
}

/* Map 0-100% OSD value to the usable raw range (56-135; on xylem the table's). */
static int jw__brightness_percent_to_raw(int percent, int max_raw) {
    return jw_xylem_backlight_percent_to_raw(
        jw_xylem_board_backlight_range(NULL, max_raw), percent);
}

static int jw__mlp1_get_brightness_percent(void) {
    int max_raw = jw__read_int_file(JW_MLP1_BACKLIGHT_MAX);
    int raw = jw__read_int_file(JW_MLP1_BACKLIGHT_ACTUAL);
    if (raw < 0) {
        raw = jw__read_int_file(JW_MLP1_BACKLIGHT_BRIGHTNESS);
    }
    return jw__brightness_raw_to_percent(raw, max_raw);
}

static int jw__parse_percent_from_stream(FILE *fp) {
    if (!fp) {
        return -1;
    }

    char line[256];
    int percent = -1;
    while (fgets(line, sizeof(line), fp)) {
        char *cursor = line;
        while ((cursor = strchr(cursor, '[')) != NULL) {
            int val = 0;
            if (sscanf(cursor, "[%d%%]", &val) == 1 && val >= 0 && val <= 150) {
                percent = val > 100 ? 100 : val;
                break;
            }
            cursor++;
        }
        if (percent >= 0) {
            break;
        }
    }
    return percent;
}

/* The volume percent last read or set on the current output. The launcher's
   status poll asks every 5 s, and a fresh read is three popens (Playback Path,
   default sink, sink volume). jawakad makes every volume change itself, so its
   own sets keep this right; a route change drops it, and it is re-read at
   least once a minute in case something else moved the sink. */
#define JW_MLP1_VOLUME_CACHE_MS 60000
static int s_mlp1_volume_cache = -1;
static long long s_mlp1_volume_cache_ms = 0;

static void jw__mlp1_volume_cache_set(int percent) {
    s_mlp1_volume_cache = percent;
    s_mlp1_volume_cache_ms = jw__monotonic_ms();
}

static int jw__mlp1_read_volume_percent(void);

static int jw__mlp1_get_volume_percent(void) {
    if (s_mlp1_volume_cache >= 0 &&
        jw__monotonic_ms() - s_mlp1_volume_cache_ms < JW_MLP1_VOLUME_CACHE_MS) {
        return s_mlp1_volume_cache;
    }
    int percent = jw__mlp1_read_volume_percent();
    if (percent >= 0) {
        jw__mlp1_volume_cache_set(percent);
    }
    return percent;
}

static int jw__mlp1_read_volume_percent(void) {
    jw_platform_audio_output output = jw__mlp1_get_audio_output();
    output = JW_PLATFORM_AUDIO_OUTPUT_SPEAKER;   /* every output is the default sink */
    if (output == JW_PLATFORM_AUDIO_OUTPUT_BLUETOOTH) {
        int bt_percent = jw__mlp1_get_bluealsa_volume_percent();
        if (bt_percent >= 0) {
            return bt_percent;
        }
        int volumes[JW_PLATFORM_AUDIO_OUTPUT_COUNT];
        jw__mlp1_get_audio_volumes(volumes);
        return volumes[JW_PLATFORM_AUDIO_OUTPUT_BLUETOOTH];
    }

    FILE *fp = popen(JW_MLP1_PACTL_GET_VOLUME, "r");
    if (!fp) {
        return -1;
    }

    char line[256];
    int percent = -1;
    while (fgets(line, sizeof(line), fp)) {
        /* pactl output: "Volume: front-left: 41943 /  64% / -11.63 dB, ..." */
        char *slash = strstr(line, "/");
        while (slash) {
            int val = 0;
            if (sscanf(slash + 1, " %d%%", &val) == 1 && val >= 0 && val <= 150) {
                percent = val > 100 ? 100 : val;
                break;
            }
            slash = strstr(slash + 1, "/");
        }
        if (percent >= 0) break;
    }
    pclose(fp);
    return percent;
}

static int jw__mlp1_set_volume_percent(int percent) {
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;

    /* The sink volume alone: no numid=16 DAC floor (no such control on the
       mainline codec) and no loong.db mirror. Leaf's database keeps the level. */
    char xylem_cmd[128];
    snprintf(xylem_cmd, sizeof(xylem_cmd), JW_MLP1_PACTL_SET_VOLUME, percent);
    if (jw__exec_shell(xylem_cmd) != 0) {
        jw_mlp1_xylem_volume_refused(percent);
        return -1;
    }
    jw_mlp1_xylem_volume_refused(-1);
    jw__mlp1_volume_cache_set(percent);
    return 0;
}



/* ── The display mode, from the DRM core ─────────────────────────────────
   The kernel uapi headers (<drm/drm.h>) provide the ioctl structs, so there is
   no libdrm header/link dependency in the cross build. */
#define JW_MLP1_DRM_CARD "/dev/dri/card0"

/* Find the CRTC that has a valid mode and copy its state (the core GETCRTC ioctl)
   to *out. MLP1 exposes a single CRTC that DSI and HDMI share. Returns 0, or -1
   when none has a valid mode. */
static int jw__mlp1_drm_active_crtc(int fd, struct drm_mode_crtc *out) {
    struct drm_mode_card_res res;
    memset(&res, 0, sizeof(res));
    if (ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res) != 0 || res.count_crtcs == 0) {
        return -1;
    }
    uint32_t n = res.count_crtcs;
    uint32_t *ids = calloc(n, sizeof(*ids));
    if (!ids) {
        return -1;
    }
    memset(&res, 0, sizeof(res));
    res.crtc_id_ptr = (uint64_t)(uintptr_t)ids;
    res.count_crtcs = n;
    int rc = -1;
    if (ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res) == 0) {
        uint32_t got = res.count_crtcs < n ? res.count_crtcs : n;
        for (uint32_t i = 0; i < got; i++) {
            struct drm_mode_crtc c;
            memset(&c, 0, sizeof(c));
            c.crtc_id = ids[i];
            if (ioctl(fd, DRM_IOCTL_MODE_GETCRTC, &c) != 0) {
                continue;
            }
            if (c.mode_valid) {
                *out = c;
                rc = 0;
                break;
            }
        }
    }
    free(ids);
    return rc;
}

/* Current mode of the active output, from the DRM core. This deliberately does not
   read /sys/kernel/debug/dri/0/summary: on this vendor kernel the summary dump
   (vop2_crtc_debugfs_dump) dereferences NULL when it runs during a CRTC state
   change, which oopsed the kernel and left the display dead until a hard reset
   (the daemon read it every second). */
static int jw__mlp1_get_display_mode(jw_platform_context *ctx, int *width, int *height,
                                     int *hz) {
    (void)ctx;
    int fd = open(JW_MLP1_DRM_CARD, O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        return -1;
    }
    struct drm_mode_crtc c;
    int rc = jw__mlp1_drm_active_crtc(fd, &c);
    close(fd);
    if (rc != 0) {
        return -1;
    }
    if (width) *width = (int)c.mode.hdisplay;
    if (height) *height = (int)c.mode.vdisplay;
    if (hz) *hz = (int)c.mode.vrefresh;
    return 0;
}


static void jw__mlp1_get_audio_volumes(int out[JW_PLATFORM_AUDIO_OUTPUT_COUNT]) {
    if (!out) {
        return;
    }
    for (int i = 0; i < JW_PLATFORM_AUDIO_OUTPUT_COUNT; i++) {
        out[i] = -1;
    }
    /* No SOUND_PARAM in loong.db: no stored per-output levels. PulseAudio
       keeps each sink's. */
}

/* Escape a string for safe inclusion inside single quotes in a shell command:
   each ' becomes '\''. Everything else (spaces, UTF-8, apostrophes from device
   names like "Eric's AirPods Pro") is passed through literally. */
static void jw__mlp1_shell_squote(const char *in, char *out, size_t out_size) {
    size_t o = 0;
    if (!out || out_size == 0) {
        return;
    }
    for (const char *p = in ? in : ""; *p && o + 4 < out_size; p++) {
        if (*p == '\'') {
            out[o++] = '\''; out[o++] = '\\'; out[o++] = '\''; out[o++] = '\'';
        } else {
            out[o++] = *p;
        }
    }
    out[o] = '\0';
}

/* BlueALSA presence without polling. A long-lived dbus-monitor child prints
   whenever org.bluealsa signals (PCMAdded/PCMRemoved) or the service starts or
   stops. Its stdout sits in jawakad's poll set, and the control name cached
   below is probed again with amixer only after it has said something. Before,
   the audio tick forked amixer every 1.5 s, and each probe also cost
   dbus-daemon a new connection and a GetManagedObjects. Without dbus-monitor
   (or while it restarts) every call probes, as before. */
#define JW_MLP1_BT_MONITOR "/usr/bin/dbus-monitor"
static pid_t s_mlp1_bt_monitor_pid = -1;
static int s_mlp1_bt_monitor_fd = -1;
static long long s_mlp1_bt_monitor_retry_ms = 0;
/* Probes until then: dbus-monitor needs a moment to subscribe, and a PCM that
   appears in that window would otherwise never be seen. */
static long long s_mlp1_bt_cache_trust_ms = 0;
static bool s_mlp1_bt_cache_valid = false;
static char s_mlp1_bt_cache_ctl[128];

static void jw__mlp1_bt_monitor_stop(void) {
    if (s_mlp1_bt_monitor_fd >= 0) {
        close(s_mlp1_bt_monitor_fd);
        s_mlp1_bt_monitor_fd = -1;
    }
    if (s_mlp1_bt_monitor_pid > 0) {
        kill(s_mlp1_bt_monitor_pid, SIGKILL);
        (void)waitpid(s_mlp1_bt_monitor_pid, NULL, 0);
        s_mlp1_bt_monitor_pid = -1;
    }
    s_mlp1_bt_cache_valid = false;
}

static void jw__mlp1_bt_monitor_start(void) {
    long long now = jw__monotonic_ms();
    if (s_mlp1_bt_monitor_pid > 0 || now < s_mlp1_bt_monitor_retry_ms) {
        return;
    }
    s_mlp1_bt_monitor_retry_ms = now + 5000;
    if (access(JW_MLP1_BT_MONITOR, X_OK) != 0) {
        return;
    }
    int fds[2];
    if (pipe(fds) != 0) {
        return;
    }
    pid_t pid = fork();
    if (pid < 0) {
        close(fds[0]);
        close(fds[1]);
        return;
    }
    if (pid == 0) {
        (void)prctl(PR_SET_PDEATHSIG, SIGTERM);
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDERR_FILENO);
        }
        dup2(fds[1], STDOUT_FILENO);
        close(fds[0]);
        close(fds[1]);
        execl(JW_MLP1_BT_MONITOR, "dbus-monitor", "--system",
              "type='signal',sender='org.bluealsa'",
              "type='signal',interface='org.freedesktop.DBus',"
              "member='NameOwnerChanged',arg0='org.bluealsa'",
              (char *)NULL);
        _exit(127);
    }
    close(fds[1]);
    (void)fcntl(fds[0], F_SETFD, FD_CLOEXEC);
    int flags = fcntl(fds[0], F_GETFL);
    if (flags >= 0) {
        (void)fcntl(fds[0], F_SETFL, flags | O_NONBLOCK);
    }
    s_mlp1_bt_monitor_pid = pid;
    s_mlp1_bt_monitor_fd = fds[0];
    s_mlp1_bt_cache_valid = false;
    s_mlp1_bt_cache_trust_ms = now + 2000;
}

/* Any output means "look again"; end of file means the monitor died, and the
   next start attempt replaces it. */
static void jw__mlp1_bt_monitor_drain(void) {
    if (s_mlp1_bt_monitor_fd < 0) {
        return;
    }
    char buf[1024];
    for (;;) {
        ssize_t n = read(s_mlp1_bt_monitor_fd, buf, sizeof(buf));
        if (n > 0) {
            s_mlp1_bt_cache_valid = false;
            continue;
        }
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            return;
        }
        jw_log_warn("audio: bluealsa monitor exited; probing until it restarts");
        jw__mlp1_bt_monitor_stop();
        return;
    }
}

/* Pick the BlueALSA mixer control to drive: prefer the A2DP (music) profile over
   SCO (call audio). Returns the raw control name; callers must shell-escape it
   with jw__mlp1_shell_squote since device names contain spaces/apostrophes. */
static bool jw__mlp1_bluealsa_control(char *out, size_t out_size) {
    if (!out || out_size == 0) {
        return false;
    }
    out[0] = '\0';
    jw__mlp1_bt_monitor_start();
    jw__mlp1_bt_monitor_drain();
    bool trusted = s_mlp1_bt_monitor_fd >= 0 &&
                   jw__monotonic_ms() >= s_mlp1_bt_cache_trust_ms;
    if (trusted && s_mlp1_bt_cache_valid) {
        snprintf(out, out_size, "%s", s_mlp1_bt_cache_ctl);
        return out[0] != '\0';
    }
    FILE *fp = popen("amixer -D bluealsa scontrols 2>/dev/null", "r");
    if (!fp) {
        return false;
    }
    char line[256];
    char first[128] = { 0 };
    bool have_a2dp = false;
    while (fgets(line, sizeof(line), fp)) {
        char ctl[128];
        if (sscanf(line, "Simple mixer control '%127[^']'", ctl) != 1) {
            continue;
        }
        if (!first[0]) {
            snprintf(first, sizeof(first), "%s", ctl);
        }
        if (strstr(ctl, "A2DP") || strstr(ctl, "a2dp")) {
            snprintf(out, out_size, "%s", ctl);
            have_a2dp = true;
            break;
        }
    }
    pclose(fp);
    if (!have_a2dp && first[0]) {
        snprintf(out, out_size, "%s", first);
    }
    snprintf(s_mlp1_bt_cache_ctl, sizeof(s_mlp1_bt_cache_ctl), "%s", out);
    s_mlp1_bt_cache_valid = trusted;
    return out[0] != '\0';
}

static int jw__mlp1_get_bluealsa_volume_percent(void) {
    char ctl[128];
    if (!jw__mlp1_bluealsa_control(ctl, sizeof(ctl))) {
        return -1;
    }
    char esc[256], cmd[320];
    jw__mlp1_shell_squote(ctl, esc, sizeof(esc));
    snprintf(cmd, sizeof(cmd), "amixer -D bluealsa sget '%s' 2>/dev/null", esc);
    FILE *fp = popen(cmd, "r");
    if (!fp) {
        return -1;
    }
    int percent = jw__parse_percent_from_stream(fp);
    pclose(fp);
    return percent;
}

static int jw__mlp1_set_bluealsa_volume_percent(int percent) {
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;
    char ctl[128];
    if (!jw__mlp1_bluealsa_control(ctl, sizeof(ctl))) {
        return -1;
    }
    char esc[256], cmd[320];
    jw__mlp1_shell_squote(ctl, esc, sizeof(esc));
    snprintf(cmd, sizeof(cmd),
             "amixer -D bluealsa sset '%s' %d%% >/dev/null 2>&1",
             esc, percent);
    return jw__exec_shell(cmd);
}

static unsigned jw__mlp1_get_audio_available_outputs(void) {
    return jw_mlp1_xylem_audio_outputs();
}

static jw_platform_audio_output jw__mlp1_get_audio_output(void) {
    return jw_mlp1_xylem_audio_output();
}

static int jw__mlp1_apply_stored_audio_volume(jw_platform_audio_output output) {
    int volumes[JW_PLATFORM_AUDIO_OUTPUT_COUNT];
    jw__mlp1_get_audio_volumes(volumes);
    int percent = (output >= 0 && output < JW_PLATFORM_AUDIO_OUTPUT_COUNT)
                    ? volumes[output]
                    : -1;
    if (percent < 0) {
        return 0;
    }
    if (output == JW_PLATFORM_AUDIO_OUTPUT_BLUETOOTH) {
        (void)jw__mlp1_set_bluealsa_volume_percent(percent);
        return 0;
    }
    return jw__mlp1_set_volume_percent(percent);
}

static int jw__mlp1_set_audio_output(jw_platform_audio_output output,
                                     jw_platform_result *out) {
    if (output < 0 || output >= JW_PLATFORM_AUDIO_OUTPUT_COUNT) {
        jw_platform_result_set(out, JW_PLATFORM_RESULT_INVALID,
                               "audio output invalid");
        return -1;
    }

    /* Each output keeps its own level; the one cached belongs to the old route. */
    s_mlp1_volume_cache = -1;

    unsigned available = jw__mlp1_get_audio_available_outputs();
    if ((available & JW_PLATFORM_AUDIO_OUTPUT_BIT(output)) == 0) {
        char message[JW_PLATFORM_MAX_MESSAGE];
        snprintf(message, sizeof(message), "%s output unavailable",
                 jw_platform_audio_output_label(output));
        jw_platform_result_set(out, JW_PLATFORM_RESULT_UNAVAILABLE, message);
        return -1;
    }

    int rc = -1;
    /* Mux on HP for both, the speaker switch picks; no Playback Path numid,
       no DAC floor, no other sink to point PulseAudio at. */
    rc = jw_mlp1_xylem_route_audio(output);

    if (rc != 0) {
        jw_platform_result_set(out, JW_PLATFORM_RESULT_FAILED,
                               JW_UI("audio output route failed"));
        return -1;
    }

    (void)jw__mlp1_apply_stored_audio_volume(output);
    char message[JW_PLATFORM_MAX_MESSAGE];
    snprintf(message, sizeof(message), "audio output: %s",
             jw_platform_audio_output_label(output));
    jw_platform_result_set_value(out, JW_PLATFORM_RESULT_OK, message, (int)output);
    return 0;
}

/* The headphone jack's input device (event3, "rk817-codec Headphones"). The fd
   is opened once by name and sits in jawakad's poll set, so a plug or unplug
   wakes the daemon; the state is kept from its EV_SW events rather than asked
   for with an ioctl on every pass. -2 = not yet probed, -1 = no device. */

/* Re-route audio when the headphone jack changes. On this hardware the rk817
   mutes its DAC (numid=16 -> 0) on jack insert and nothing restores it in Leaf
   (no stock daemon owns the jack), so audio stays silent until a manual volume
   nudge. Re-applying the matching output runs ENSURE_DAC_FLOOR (un-mute) and sets
   the path — doing automatically what the volume press did by hand. Acts only on
   an edge; the steady-state cost is one cheap ioctl per tick. */
static void jw__mlp1_audio_reconcile(jw_platform_context *ctx, const char *reason) {
    (void)ctx;
    /* No speaker gate, playback-node watch, HDMI sink or DAC floor. */
    s_mlp1_volume_cache = -1;
    jw_mlp1_xylem_audio_reconcile(reason);
}

/* Set by the SLEEP action when it suspended a playing sink; the sink is
   resumed by jw__mlp1_wake_audio once the daemon has put the CPU, GPU and
   DMC back on their wake profile. Resuming it inside the action ran the
   refill of a 2 s buffer at 408 MHz CPU / 324 MHz DMC (~375 ms of one
   realtime thread, past PulseAudio's old 200 ms RLIMIT_RTTIME). */
static bool s_mlp1_sink_resume_pending = false;

static void jw__mlp1_wake_audio(jw_platform_context *ctx) {
    (void)ctx;
    /* No spk_ctl gate to raise and no playback node to watch. */
    if (s_mlp1_sink_resume_pending) {
        s_mlp1_sink_resume_pending = false;
        (void)jw__exec_shell(JW_MLP1_PA_RESUME_SINK);
    }
}

static unsigned jw__mlp1_audio_tick(jw_platform_context *ctx) {
    unsigned events = 0;

    /* A caller that performed SLEEP without jw_platform_wake_audio(). */
    jw__mlp1_wake_audio(ctx);

    /* Reap the test-clip player if it finished on its own (keeps it from
       lingering as a zombie and keeps the play/stop state accurate). */
    (void)jw__mlp1_test_sound_active();
    events |= jw_mlp1_xylem_audio_retry();

    /* The jack and Bluetooth edges: no speaker gate or USB-C audio yet. */
    events |= jw_mlp1_xylem_audio_tick();
    if (events & JW_PLATFORM_AUDIO_EVENT_OUTPUT_CHANGED) {
        s_mlp1_volume_cache = -1;
    }
    return events;
}

static void jw__mlp1_get_status(jw_platform_context *ctx, jw_platform_status *out) {
    if (!out) {
        return;
    }
    /* Supplies by type (rk817-battery, rk817-charger). The refresh rate the
       OS started Weston at, where it offers a choice. No ADB, boot splash,
       colour-temperature or HDMI state: all unknown. */
    jw_mlp1_xylem_get_power_status(out);
    if (ctx && ctx->capabilities.refresh_rate) {
        out->refresh_rate_hz = jw_xylem_display_rate();
    }
    if (ctx && ctx->capabilities.two_screens) {
        out->screens = jw_xylem_display_screens();
    }
    out->brightness_percent = jw__mlp1_get_brightness_percent();
    out->volume_percent = jw__mlp1_get_volume_percent();
    if (jw_xylem_radio_present()) {
        bool bt_connected = false;
        out->wifi_strength = jw_wifi_strength_now();
        out->wifi_connected = out->wifi_strength > 0 ? 1 : 0;
        if (jw_bt_kernel_state(NULL, &bt_connected) == 0) {
            out->bluetooth_connected = bt_connected ? 1 : 0;
        }
    }
}

static void jw__mlp1_get_audio_status(jw_platform_context *ctx, jw_platform_status *out) {
    (void)ctx;
    if (!out) {
        return;
    }
    out->volume_percent = jw__mlp1_get_volume_percent();
    out->audio_output = jw__mlp1_get_audio_output();
    out->audio_available_outputs = jw__mlp1_get_audio_available_outputs();
    jw__mlp1_get_audio_volumes(out->audio_volume_percent);
    if (out->audio_output >= 0 && out->audio_output < JW_PLATFORM_AUDIO_OUTPUT_COUNT &&
        out->volume_percent >= 0) {
        out->audio_volume_percent[out->audio_output] = out->volume_percent;
    }
    out->audio_test_playing = jw__mlp1_test_sound_active() ? 1 : 0;
}

static void jw__mlp1_frontend_ready(jw_platform_context *ctx, const char *role,
                                    jw_platform_result *out) {
    /* No loong_transition boot screen to dismiss, and no libloong_sdk. The
       OS is told instead, the first time the launcher is up. */
    if (strcmp(role, "launcher") == 0) {
        if (!ctx->home_ready_sent) {
            jw_mlp1_xylem_launcher_ready();
        }
        ctx->home_ready_sent = true;
    }
    jw_platform_result_set(out, JW_PLATFORM_RESULT_OK, "frontend ready noted");
}

/* The test-clip player, tracked so it can be stopped (and reaped). -1 = idle. */
static pid_t g_test_sound_pid = -1;

/* True while the test clip is still playing; reaps the player if it has finished
   so it never lingers as a zombie. Cheap (one WNOHANG waitpid). */
static bool jw__mlp1_test_sound_active(void) {
    if (g_test_sound_pid <= 0) {
        return false;
    }
    if (waitpid(g_test_sound_pid, NULL, WNOHANG) == 0) {
        return true;            /* still running */
    }
    g_test_sound_pid = -1;      /* exited (or already gone) */
    return false;
}

/* Toggle the bundled "Leaf" test clip on whatever the current audio output is,
   so the user (and we) can verify sound on this device. A second press stops it.
   Speaker/headset/HDMI play through PulseAudio (paplay -> the default sink the
   codec is routed to); Bluetooth goes straight to the BlueALSA A2DP pcm (it is
   not a Pulse sink), via the `plug` wrapper so the clip's rate/format/channels
   are converted to the A2DP link. The player is a tracked child so a second tap
   can SIGTERM it; the daemon never blocks on playback. */
static void jw__mlp1_play_test_sound(jw_platform_result *out) {
    if (jw__mlp1_test_sound_active()) {
        kill(g_test_sound_pid, SIGTERM);
        waitpid(g_test_sound_pid, NULL, 0);
        g_test_sound_pid = -1;
        jw_log_info("audio: test sound stopped");
        jw_platform_result_set(out, JW_PLATFORM_RESULT_OK, "test sound stopped");
        return;
    }

    const char *base = getenv("UMRK_LAUNCHER_PATH");
    char wav[PATH_MAX];
    if (base && base[0]) {
        snprintf(wav, sizeof(wav), "%s/res/sounds/leaf-test.wav", base);
    } else {
        snprintf(wav, sizeof(wav),
                 "/mnt/sdcard/.system/leaf/platforms/" JW_LEAF_DEVICE_ID
                 "/launcher/res/sounds/leaf-test.wav");
    }
    if (access(wav, R_OK) != 0) {
        jw_platform_result_set(out, JW_PLATFORM_RESULT_FAILED, "test sound file missing");
        return;
    }

    bool bt = false;   /* a headset is a PulseAudio sink there */
    pid_t pid = fork();
    if (pid < 0) {
        jw_platform_result_set(out, JW_PLATFORM_RESULT_FAILED, "test sound spawn failed");
        return;
    }
    if (pid == 0) {
        /* Silence the player's chatter; exec it directly (no shell) so this pid
           IS the player and SIGTERM stops it. */
        int devnull = open("/dev/null", O_WRONLY | O_CLOEXEC);
        if (devnull >= 0) {
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
        }
        if (bt) {
            execlp("aplay", "aplay", "-q", "-D", "plug:bluealsa", wav, (char *)NULL);
        } else {
            execlp("paplay", "paplay", wav, (char *)NULL);
        }
        _exit(127);
    }
    g_test_sound_pid = pid;
    jw_log_info("audio: playing test sound (%s) pid=%d", bt ? "bluealsa" : "pulse", (int)pid);
    jw_platform_result_set(out, JW_PLATFORM_RESULT_OK, "playing test sound");
}

/* True once jw__mlp1_sleep_audio has quiesced audio for the coming SLEEP. */
static bool s_mlp1_sleep_audio_done = false;

/* Suspend a playing sink while the daemon's clocks are still up: a refill
   that the sleep profile's drop to 408 MHz catches mid-way ran 344 ms on
   PulseAudio's realtime thread (measured), past the old 200 ms limit. */
static void jw__mlp1_sleep_audio(jw_platform_context *ctx) {
    (void)ctx;
    /* Any sink with its device open, idle too: whether PulseAudio closes an
       idle device on its own depends on the image's module-suspend-on-idle,
       and nothing else here would close it before `mem`. */
    bool open_sink = jw_mlp1_xylem_sink_open();
    if (open_sink) {
        (void)jw__exec_shell(JW_MLP1_PA_SUSPEND_SINK);
        usleep(200000);
    }
    s_mlp1_sink_resume_pending = open_sink;
    s_mlp1_sleep_audio_done = true;
}

static void jw__mlp1_perform_action(jw_platform_context *ctx, jw_platform_action action,
                                    int value, jw_platform_result *out) {
    /* ADB, the boot splash, stock's auto-sleep, colour temperature and HDMI
       output: device_mlp1_xylem.c has why each is refused. */
    if (jw_mlp1_xylem_action_unsupported(action)) {
        jw_platform_result_unsupported(action, ctx ? ctx->platform_id : JW_LEAF_DEVICE_ID, out);
        return;
    }
    if (action == JW_PLATFORM_ACTION_PLAY_TEST_SOUND) {
        jw__mlp1_play_test_sound(out);
        return;
    }

    if (action == JW_PLATFORM_ACTION_POWEROFF) {
        jw_log_info("platform: poweroff requested");
        if (jw_power_request_publish("poweroff") != 0) {
            jw_platform_result_set(out, JW_PLATFORM_RESULT_FAILED, "safe power handoff unavailable");
            return;
        }
        jw_platform_result_set(out, JW_PLATFORM_RESULT_OK, "powering off");
        return;
    }

    if (action == JW_PLATFORM_ACTION_REBOOT) {
        jw_log_info("platform: reboot requested");
        if (jw_power_request_publish("reboot") != 0) {
            jw_platform_result_set(out, JW_PLATFORM_RESULT_FAILED, "safe power handoff unavailable");
            return;
        }
        jw_platform_result_set(out, JW_PLATFORM_RESULT_OK, "rebooting");
        return;
    }

    if (action == JW_PLATFORM_ACTION_SLEEP) {
        jw_log_info("platform: sleep -> real suspend-to-RAM");
        /* Sink suspended (normally done already, before the sleep profile),
           backlight blanked, `mem`, backlight and brightness back; the sink
           resumes in jw__mlp1_wake_audio. None of stock's noexec remount
           repair, headphone-amp registers, DAC floor or spk_ctl. */
        if (!s_mlp1_sleep_audio_done) {
            jw__mlp1_sleep_audio(ctx);
        }
        s_mlp1_sleep_audio_done = false;
        jw_mlp1_platform_data *xylem_data =
            ctx ? (jw_mlp1_platform_data *)ctx->backend_data : NULL;
        int xylem_rc = jw_mlp1_xylem_suspend(xylem_data ? xylem_data->last_applied_raw : -1);
        jw_platform_result_set(out,
                               xylem_rc == 0 ? JW_PLATFORM_RESULT_OK : JW_PLATFORM_RESULT_FAILED,
                               xylem_rc == 0 ? "suspended" : "sleep failed");
        return;
    }

    if (action == JW_PLATFORM_ACTION_SCREEN_OFF ||
        action == JW_PLATFORM_ACTION_SCREEN_ON) {
        int blank = (action == JW_PLATFORM_ACTION_SCREEN_OFF) ? 4 : 0;
        if (jw_mlp1_xylem_blank(blank != 0) != 0) {
            jw_platform_result_set(out, JW_PLATFORM_RESULT_FAILED,
                                   "backlight blank write failed");
            return;
        }
        jw_platform_result_set(out, JW_PLATFORM_RESULT_OK,
                               blank ? "screen off" : "screen on");
        return;
    }

    if (action == JW_PLATFORM_ACTION_SET_VOLUME) {
        int percent = value;
        if (percent < 0) percent = 0;
        if (percent > 100) percent = 100;
        if (jw__mlp1_set_volume_percent(percent) != 0) {
            jw_platform_result_set(out, JW_PLATFORM_RESULT_FAILED,
                                   "volume set failed");
            return;
        }
        char message[JW_PLATFORM_MAX_MESSAGE];
        snprintf(message, sizeof(message), "volume set to %d%%", percent);
        jw_platform_result_set_value(out, JW_PLATFORM_RESULT_OK, message, percent);
        return;
    }

    if (action == JW_PLATFORM_ACTION_SET_AUDIO_OUTPUT) {
        (void)jw__mlp1_set_audio_output((jw_platform_audio_output)value, out);
        return;
    }

    /* The radios are switched on a thread; OK means started. */
    if (action == JW_PLATFORM_ACTION_WIFI_ON || action == JW_PLATFORM_ACTION_WIFI_OFF) {
        bool on = (action == JW_PLATFORM_ACTION_WIFI_ON);
        if (jw_wifi_set_radio(on) != 0) {
            jw_platform_result_set(out, JW_PLATFORM_RESULT_FAILED,
                                   on ? "wifi enable failed" : "wifi disable failed");
            return;
        }
        jw_platform_result_set(out, JW_PLATFORM_RESULT_OK,
                               on ? "wifi enabled" : "wifi disabled");
        return;
    }
    if (action == JW_PLATFORM_ACTION_BLUETOOTH_ON ||
        action == JW_PLATFORM_ACTION_BLUETOOTH_OFF) {
        bool on = (action == JW_PLATFORM_ACTION_BLUETOOTH_ON);
        if (jw_bt_set_radio(on) != 0) {
            jw_platform_result_set(out, JW_PLATFORM_RESULT_FAILED,
                                   on ? "bluetooth enable failed"
                                      : "bluetooth disable failed");
            return;
        }
        jw_platform_result_set(out, JW_PLATFORM_RESULT_OK,
                               on ? "bluetooth enabled" : "bluetooth disabled");
        return;
    }

    if (action == JW_PLATFORM_ACTION_SET_SCREENS) {
        if (!ctx || !ctx->capabilities.two_screens) {
            jw_platform_result_unsupported(action, ctx ? ctx->platform_id : JW_LEAF_DEVICE_ID,
                                           out);
            return;
        }
        if (value != 1 && value != 2) {
            jw_platform_result_set(out, JW_PLATFORM_RESULT_INVALID, "screens is 1 or 2");
            return;
        }
        if (jw_xylem_display_set_screens(value) != 0) {
            jw_platform_result_set(out, JW_PLATFORM_RESULT_FAILED,
                                   JW_UI("screens change failed"));
            return;
        }
        jw_log_info("display: screens -> %d", value);
        jw_platform_result_set(out, JW_PLATFORM_RESULT_OK,
                               value == 2 ? JW_UI("switching to both screens")
                                          : JW_UI("switching to one screen"));
        return;
    }

    if (action == JW_PLATFORM_ACTION_SET_REFRESH_RATE) {
        /* Only a rate the OS offers: it knows the panel's modes, and the
           kernel takes any mode it is given. */
        if (!jw_xylem_display_offered()) {
            jw_platform_result_unsupported(action, ctx ? ctx->platform_id : JW_LEAF_DEVICE_ID,
                                           out);
            return;
        }
        if (jw_xylem_display_set(value) != 0) {
            jw_platform_result_set(out, JW_PLATFORM_RESULT_FAILED,
                                   "refresh rate change failed");
            return;
        }
        jw_log_info("display: refresh rate -> %d Hz", value);
        char msg[32];
        snprintf(msg, sizeof(msg), "switching to %d Hz", value);
        jw_platform_result_set(out, JW_PLATFORM_RESULT_OK, msg);
        return;
    }

    if (action != JW_PLATFORM_ACTION_SET_BRIGHTNESS) {
        jw_platform_result_unsupported(action, ctx ? ctx->platform_id : JW_LEAF_DEVICE_ID, out);
        return;
    }

    int percent = jw_platform_clamp_brightness_percent(value);
    int max_raw = jw__read_int_file(JW_MLP1_BACKLIGHT_MAX);
    int raw = jw__brightness_percent_to_raw(percent, max_raw);
    if (raw < 0) {
        jw_platform_result_set(out, JW_PLATFORM_RESULT_UNAVAILABLE,
                               "backlight max brightness unavailable");
        return;
    }
    if (jw__write_int_file(JW_MLP1_BACKLIGHT_BRIGHTNESS, raw) != 0) {
        jw_platform_result_set(out, JW_PLATFORM_RESULT_FAILED,
                               "backlight brightness write failed");
        return;
    }
    jw_mlp1_xylem_second_panel_level(raw);
    {
        jw_mlp1_platform_data *data =
            ctx ? (jw_mlp1_platform_data *)ctx->backend_data : NULL;
        if (data) {
            data->last_applied_raw = raw;
        }
    }

    char message[JW_PLATFORM_MAX_MESSAGE];
    snprintf(message, sizeof(message), "brightness set to %d%%", percent);
    jw_platform_result_set_value(out, JW_PLATFORM_RESULT_OK, message, percent);
}

static bool jw__mlp1_storage_tick(jw_platform_context *ctx) {
    jw_mlp1_platform_data *data = ctx ? (jw_mlp1_platform_data *)ctx->backend_data : NULL;
    if (!data) {
        return false;
    }

    bool changed = false;
    if (data->resume_mount_repair_pending &&
        jw__monotonic_ms() >= data->resume_mount_repair_at_ms) {
        data->resume_mount_repair_pending = false;
        int active_rc = jw__mlp1_remount_exec(ctx->sdcard_root);
        int secondary_rc = jw__mlp1_block_present(ctx)
                               ? jw__mlp1_mount_secondary_if_needed(ctx)
                               : 0;
        if (active_rc != 0 || secondary_rc != 0) {
            jw_log_warn("platform: delayed resume SD exec repair failed "
                        "active_rc=%d secondary_rc=%d",
                        active_rc, secondary_rc);
        } else {
            jw_log_info("platform: delayed resume SD exec repair complete");
        }
    }

    if (data->uevent_fd >= 0) {
        char buf[4096];
        while (1) {
            ssize_t n = recv(data->uevent_fd, buf, sizeof(buf) - 1, 0);
            if (n < 0) {
                if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                    jw_log_warn("storage hotplug: uevent recv failed: %s", strerror(errno));
                }
                break;
            }
            if (n == 0) {
                break;
            }
            buf[n] = '\0';
            /* Any block device on the second slot's controller, whatever the
               kernel numbered it. */
            if (strstr(buf, jw_xylem_board_current()->secondary_mmc) &&
                strstr(buf, "mmcblk")) {
                if (strncmp(buf, "remove@", 7) == 0) {
                    data->secondary_removed = true;
                }
                data->pending_storage_event = true;
                data->debounce_until_ms = jw__monotonic_ms() + JW_MLP1_STORAGE_DEBOUNCE_MS;
            }
        }
    }

    int present = jw__mlp1_block_present(ctx) ? 1 : 0;
    int mounted = jw__mlp1_mount_is_active(ctx) ? 1 : 0;

    if (data->pending_storage_event &&
        jw__monotonic_ms() >= data->debounce_until_ms) {
        data->pending_storage_event = false;
        if (data->secondary_removed) {
            data->secondary_removed = false;
            jw__mlp1_drop_removed_secondary(ctx);
        }
        if (present) {
            if (jw__mlp1_mount_secondary_if_needed(ctx) == 0) {
                jw_log_info("storage hotplug: secondary SD mounted/remounted");
            } else {
                jw_log_warn("storage hotplug: secondary SD mount/remount failed");
            }
        }
        present = jw__mlp1_block_present(ctx) ? 1 : 0;
        mounted = jw__mlp1_mount_is_active(ctx) ? 1 : 0;
        changed = true;
    }

    if (present != data->last_present || mounted != data->last_mounted) {
        changed = true;
    }

    if (changed) {
        jw_log_info("storage hotplug: secondary SD present=%d mounted=%d",
                    present, mounted);
        data->last_present = present;
        data->last_mounted = mounted;
    }
    return changed;
}

/* The hotplug netlink socket, the headphone jack, the BlueALSA monitor and
   the playback-node watch. Everything else the audio and storage ticks watch is either a timer
   (next_deadline_ms) or a periodic check that runs on whatever pass comes
   next. */
static int jw__mlp1_poll_fds(jw_platform_context *ctx, int *fds, int max) {
    jw_mlp1_platform_data *data = ctx ? (jw_mlp1_platform_data *)ctx->backend_data : NULL;
    int count = 0;
    if (data && data->uevent_fd >= 0 && count < max) {
        fds[count++] = data->uevent_fd;
    }
    /* The uevent socket, the jack and PulseAudio's sinks: no BlueALSA monitor,
       no playback-node watch. */
    int xylem_jack = jw_mlp1_xylem_jack_fd();
    if (xylem_jack >= 0 && count < max) {
        fds[count++] = xylem_jack;
    }
    int xylem_sinks = jw_xylem_bt_audio_fd();
    if (xylem_sinks >= 0 && count < max) {
        fds[count++] = xylem_sinks;
    }
    return count;
}

static void jw__mlp1_deadline_min(long long *best, long long at) {
    if (*best < 0 || at < *best) {
        *best = at;
    }
}

/* Timed work in the storage tick. The audio tick's retries are left out on
   purpose: a second of lateness is harmless and the daemon wakes at least once
   a second. */
static long long jw__mlp1_next_deadline_ms(jw_platform_context *ctx, long long now_ms) {
    jw_mlp1_platform_data *data = ctx ? (jw_mlp1_platform_data *)ctx->backend_data : NULL;
    long long best = -1;
    if (data && data->resume_mount_repair_pending) {
        jw__mlp1_deadline_min(&best, data->resume_mount_repair_at_ms);
    }
    if (data && data->pending_storage_event) {
        jw__mlp1_deadline_min(&best, data->debounce_until_ms);
    }
    return best;
}

static void jw__mlp1_get_storage_status(jw_platform_context *ctx,
                                        const char *source_id,
                                        jw_platform_storage_status *out) {
    if (!out) {
        return;
    }

    memset(out, 0, sizeof(*out));
    if (source_id && strcmp(source_id, JW_MLP1_LAUNCHER_SOURCE_ID) == 0) {
        snprintf(out->source_id, sizeof(out->source_id), "%s", source_id);
        snprintf(out->label, sizeof(out->label), "%s", JW_MLP1_LAUNCHER_LABEL);
        snprintf(out->mount_path, sizeof(out->mount_path), "%s",
                 ctx && ctx->sdcard_root[0] ? ctx->sdcard_root : "/mnt/sdcard");
        /* xylem: the launcher root may be a directory on the root
           filesystem, not a mount point of its own. */
        out->mounted = jw_mlp1_xylem_containing_mount(out->mount_path, out->device_path,
                                                      sizeof(out->device_path));
        out->present = out->mounted;
        out->busy = out->mounted;   /* Leaf runs from this card */
        out->can_unmount = false;
        snprintf(out->message, sizeof(out->message), "%s",
                 out->mounted ? "Mounted" : "Not mounted");
        return;
    }
    snprintf(out->source_id, sizeof(out->source_id), "%s",
             source_id && source_id[0] ? source_id : JW_MLP1_SECONDARY_SOURCE_ID);
    snprintf(out->label, sizeof(out->label), "%s", JW_MLP1_SECONDARY_LABEL);
    jw__mlp1_secondary_mount(ctx, out->mount_path, sizeof(out->mount_path));
    (void)jw__mlp1_secondary_device(ctx, out->device_path,
                                    sizeof(out->device_path));

    if (!jw__mlp1_source_is_secondary(source_id)) {
        snprintf(out->message, sizeof(out->message), "%s", "storage source unavailable");
        return;
    }

    out->present = jw__mlp1_block_present(ctx);
    out->mounted = jw__mlp1_mount_is_active(ctx);
    out->busy = out->mounted ? jw__mlp1_storage_busy(ctx) : false;
    out->can_unmount = out->mounted && !out->busy;
    snprintf(out->message, sizeof(out->message), "%s",
             out->busy ? "Busy" : (out->mounted ? "Mounted" : "Not mounted"));
}

static int jw__mlp1_storage_roots(jw_platform_context *ctx,
                                  jw_platform_storage_root *out, int max) {
    if (!out || max <= 0) {
        return 0;
    }
    memset(out, 0, sizeof(*out) * (size_t)max);
    snprintf(out[0].source_id, sizeof(out[0].source_id), "%s", JW_MLP1_LAUNCHER_SOURCE_ID);
    snprintf(out[0].label, sizeof(out[0].label), "%s", JW_MLP1_LAUNCHER_LABEL);
    snprintf(out[0].root, sizeof(out[0].root), "%s",
             ctx && ctx->sdcard_root[0] ? ctx->sdcard_root : "/mnt/sdcard");
    if (max < 2) {
        return 1;
    }
    snprintf(out[1].source_id, sizeof(out[1].source_id), "%s", JW_MLP1_SECONDARY_SOURCE_ID);
    snprintf(out[1].label, sizeof(out[1].label), "%s", JW_MLP1_SECONDARY_LABEL);
    jw__mlp1_secondary_mount(ctx, out[1].root, sizeof(out[1].root));
    return 2;
}

/* Reboot repair uses the stock rootfs fsck.fat through the switcher's runner.
   On stock, exFAT stays unavailable until its own fixture acceptance passes.
   On xylem, the OS's runner (JW_STORAGE_MLP1_REPAIR_TOOL) checks the games
   partition before it mounts: exFAT, xylem's own format, with fsck.exfat, and
   a card a computer reformatted FAT with fsck.fat when the image has it. */
static void jw__mlp1_storage_repair_capability(jw_platform_context *ctx,
                                               const char *fs_type,
                                               const char *uuid,
                                               bool block_write_protected,
                                               jw_platform_storage_repair_capability *out) {
    (void)ctx;
    const char *reason = NULL;
    bool exfat = fs_type && strcmp(fs_type, "exfat") == 0;
    if (!fs_type || !fs_type[0]) {
        reason = "not-mounted";
    } else if (!exfat && strcmp(fs_type, "vfat") != 0 && strcmp(fs_type, "msdos") != 0) {
        reason = "unsupported-filesystem";
    } else if (!jw_storage_uuid_valid(uuid)) {
        reason = "unknown-identity";
    } else if (block_write_protected) {
        reason = "write-protected";
    } else if (access(exfat ? JW_MLP1_FSCK_EXFAT : JW_MLP1_FSCK_FAT, X_OK) != 0) {
        reason = "tool-missing";
    } else if (!jw_power_request_available()) {
        reason = "power-handoff-missing";
    } else if (access(JW_STORAGE_MLP1_REPAIR_TOOL, X_OK) != 0) {
        reason = "repair-runner-missing";
    }
    out->supported = reason == NULL;
    snprintf(out->unavailable_reason, sizeof(out->unavailable_reason), "%s",
             reason ? reason : "");
    snprintf(out->mode, sizeof(out->mode), "%s", reason ? "" : "reboot");
}

static void jw__mlp1_safe_unmount_storage(jw_platform_context *ctx,
                                          const char *source_id,
                                          jw_platform_result *out) {
    jw_mlp1_platform_data *data = ctx ? (jw_mlp1_platform_data *)ctx->backend_data : NULL;
    if (!jw__mlp1_source_is_secondary(source_id)) {
        jw_platform_result_set(out, JW_PLATFORM_RESULT_INVALID,
                               JW_UI("only secondary SD can be unmounted"));
        return;
    }

    char mount[PATH_MAX];
    char command[PATH_MAX + 64];
    jw__mlp1_secondary_mount(ctx, mount, sizeof(mount));

    if (!jw__mlp1_mount_is_active(ctx)) {
        jw_platform_result_set(out, JW_PLATFORM_RESULT_UNAVAILABLE,
                               JW_UI("Secondary SD is not mounted"));
        return;
    }

    if (jw__mlp1_storage_busy(ctx)) {
        jw_platform_result_set(out, JW_PLATFORM_RESULT_UNAVAILABLE,
                               JW_UI("Secondary SD is busy"));
        return;
    }

    sync();
    snprintf(command, sizeof(command), "umount %s >/dev/null 2>&1", mount);
    if (jw__exec_shell(command) != 0) {
        jw_platform_result_set(out, JW_PLATFORM_RESULT_FAILED,
                               JW_UI("Secondary SD unmount failed"));
        return;
    }

    if (data) {
        data->last_present = jw__mlp1_block_present(ctx) ? 1 : 0;
        data->last_mounted = 0;
    }
    jw_platform_result_set(out, JW_PLATFORM_RESULT_OK, "Secondary SD unmounted");
}

/* ── Force-off hold (RK817 PWRON_KEY, register 0xf7) ───────────────────────
   Bits 5:4 pick how long the power button must stay down before the PMIC cuts
   power on its own: 00 = 6 s, 01 = 8 s, 10 = 10 s, 11 = 12 s. Bit 6 is the
   action (0 off, 1 restart) and bits 3:0 are unrelated; both are kept as read.

   U-Boot programs this register from the device tree on EVERY boot (measured
   2026-10-03: 0x26 written, reboot, 0x06 again), and the kernel rk808 driver
   never touches it, so the daemon re-applies the setting after each start.
   Writing it from userspace leaves the kernel's regmap cache for 0xf7 stale.
   That is harmless: no driver reads the register, so nothing acts on the old
   value; `i2cget -f -y 0 0x20 0xf7` shows the real byte, the regmap debugfs
   dump the cached one. Stock firmware is unaffected: any boot where Leaf does
   not start keeps U-Boot's 6 s.

   Plain /dev/i2c-0 read/write with I2C_SLAVE_FORCE, no i2cset subprocess. The
   force is needed because the rk808 driver already claims address 0x20, which
   is also why the codec helpers above pass -f to i2cget/i2cset. */
#define JW_MLP1_PMIC_I2C_DEV  "/dev/i2c-0"
#define JW_MLP1_PMIC_I2C_ADDR 0x20

/* One PMIC register byte (0..255) or -1. The slave address is already set on fd. */
static int jw__mlp1_pmic_reg_read(int fd, int reg) {
    unsigned char r = (unsigned char)reg;
    unsigned char v = 0;
    if (write(fd, &r, 1) != 1) return -1;
    if (read(fd, &v, 1) != 1) return -1;
    return v;
}

static int jw__mlp1_pmic_reg_write(int fd, int reg, int value) {
    unsigned char buf[2] = { (unsigned char)reg, (unsigned char)value };
    return write(fd, buf, sizeof(buf)) == (ssize_t)sizeof(buf) ? 0 : -1;
}

static void jw__mlp1_set_power_hard_cut(jw_platform_context *ctx, int seconds,
                                        jw_platform_result *out) {
    (void)ctx;
    if (!jw_power_hard_cut_valid_s(seconds)) {
        jw_platform_result_set(out, JW_PLATFORM_RESULT_INVALID,
                               "force-off hold must be 6, 8, 10 or 12 s");
        return;
    }

    int fd = open(JW_MLP1_PMIC_I2C_DEV, O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        jw_log_warn("power hard cut: open %s failed: %s; register left alone",
                    JW_MLP1_PMIC_I2C_DEV, strerror(errno));
        jw_platform_result_set(out, JW_PLATFORM_RESULT_FAILED, "pmic i2c bus unavailable");
        return;
    }
    if (ioctl(fd, I2C_SLAVE_FORCE, JW_MLP1_PMIC_I2C_ADDR) < 0) {
        jw_log_warn("power hard cut: I2C_SLAVE_FORCE 0x%02x failed: %s; register left alone",
                    JW_MLP1_PMIC_I2C_ADDR, strerror(errno));
        close(fd);
        jw_platform_result_set(out, JW_PLATFORM_RESULT_FAILED, "pmic i2c address unavailable");
        return;
    }

    int cur = jw__mlp1_pmic_reg_read(fd, JW_POWER_HARD_CUT_REG);
    if (cur < 0) {
        jw_log_warn("power hard cut: read 0x%02x failed: %s; register left alone",
                    JW_POWER_HARD_CUT_REG, strerror(errno));
        close(fd);
        jw_platform_result_set(out, JW_PLATFORM_RESULT_FAILED, "pmic register read failed");
        return;
    }

    int want = jw_power_hard_cut_apply_reg((unsigned char)cur, seconds);
    char message[JW_PLATFORM_MAX_MESSAGE];
    if (want == cur) {
        /* Already in force (a re-apply after wake, or the setting matches
           U-Boot's value): nothing to write and nothing worth a log line. */
        close(fd);
        snprintf(message, sizeof(message), "power hard cut already %d s", seconds);
        jw_platform_result_set_value(out, JW_PLATFORM_RESULT_OK, message, seconds);
        return;
    }

    if (jw__mlp1_pmic_reg_write(fd, JW_POWER_HARD_CUT_REG, want) != 0) {
        jw_log_warn("power hard cut: write 0x%02x -> 0x%02x failed: %s",
                    cur, want, strerror(errno));
        close(fd);
        jw_platform_result_set(out, JW_PLATFORM_RESULT_FAILED, "pmic register write failed");
        return;
    }
    int back = jw__mlp1_pmic_reg_read(fd, JW_POWER_HARD_CUT_REG);
    close(fd);
    if (back != want) {
        jw_log_warn("power hard cut: wrote 0x%02x, register reads back 0x%02x (was 0x%02x)",
                    want, back, cur);
        jw_platform_result_set(out, JW_PLATFORM_RESULT_FAILED, "pmic register read-back mismatch");
        return;
    }

    jw_log_info("power hard cut: 0x%02x -> 0x%02x (%d s)", cur, want, seconds);
    snprintf(message, sizeof(message), "power hard cut set to %d s", seconds);
    jw_platform_result_set_value(out, JW_PLATFORM_RESULT_OK, message, seconds);
}

static void jw__mlp1_set_led(jw_platform_context *ctx, const jw_led_config *cfg,
                             jw_platform_result *out) {
    (void)ctx;
    if (!cfg) {
        jw_platform_result_set(out, JW_PLATFORM_RESULT_INVALID, "no led config");
        return;
    }
    int brightness = cfg->brightness;
    if (brightness < 0) brightness = 0;
    if (brightness > JW_LED_BRIGHTNESS_MAX) brightness = JW_LED_BRIGHTNESS_MAX;
    int speed = cfg->speed;
    if (speed < 0) speed = 0;
    if (speed > JW_LED_SPEED_MAX) speed = JW_LED_SPEED_MAX;

    /* No loong_light, its cfg or SIGUSR1: jawakad runs jawaka-ledd for every
       mode, and ledd drives the ring's LED-class devices. */
    jw_platform_result_set(out, JW_PLATFORM_RESULT_OK,
                           "led driven by jawaka-ledd");
}

/* ── Standalone games and the display ─────────────────────────────────────
   See game_display.h. */

static void jw__mlp1_game_display_begin(jw_platform_context *ctx,
                                        jw_platform_game_display *gd) {
    /* No HDMI output support yet, so nothing to hide or put back; the game
       keeps whatever display the compositor has. */
    (void)ctx;
    gd->mode = JW_GAME_DISPLAY_PANEL;
}

static void jw__mlp1_game_display_end(jw_platform_context *ctx,
                                      jw_platform_game_display *gd,
                                      int hdmi_setting, bool compositor_stopped,
                                      jw_platform_game_display_result *out) {
    out->mode = s_mlp1_hdmi_mode;
    /* Stock restarts its Weston through init.d here; xylem's compositor is
       the session's, so there is nothing for the backend to restart. */
    (void)ctx;
    (void)gd;
    (void)hdmi_setting;
    (void)compositor_stopped;
    out->mode = JW_GAME_DISPLAY_PANEL;
}

static void jw__mlp1_game_display_recover(jw_platform_context *ctx) {
    /* begin never hides HDMI on xylem, so no earlier daemon left it hidden. */
    (void)ctx;
}

const jw_platform_backend *jw_platform_get_backend(void) {
    static const jw_platform_backend backend = {
        .platform_id = JW_LEAF_DEVICE_ID,
        .platform_name = JW_LEAF_DEVICE_NAME,
        /* What xylem has a backend for. Wi-Fi and Bluetooth depend on the
           image's radio script, the refresh rate on its display script: init
           says. ADB, the boot splash, colour temperature and HDMI output
           were stock-only (see jw_mlp1_xylem_action_unsupported). */
        .capabilities = {
            .battery = true,
            .charging = true,
            .sleep = true,
            .poweroff = true,
            .reboot = true,
            .brightness = true,
            .volume = true,
            .wifi = false,
            .bluetooth = false,
            .adb = false,
            .boot_splash = false,
            .refresh_rate = false,
            .color_temperature = false,
            .hdmi_output = false,
            .led = JW_LEAF_LED_RING,
            .performance = true,
        },
        .init = jw__mlp1_init,
        .shutdown = jw__mlp1_shutdown,
        .get_status = jw__mlp1_get_status,
        .get_audio_status = jw__mlp1_get_audio_status,
        .audio_tick = jw__mlp1_audio_tick,
        .poll_fds = jw__mlp1_poll_fds,
        .next_deadline_ms = jw__mlp1_next_deadline_ms,
        .sleep_audio = jw__mlp1_sleep_audio,
        .wake_audio = jw__mlp1_wake_audio,
        .audio_reconcile = jw__mlp1_audio_reconcile,
        .frontend_ready = jw__mlp1_frontend_ready,
        .perform_action = jw__mlp1_perform_action,
        .get_performance_status = jw__mlp1_get_performance_status,
        .apply_performance = jw__mlp1_apply_performance,
        .set_cpu_floor = jw__mlp1_set_cpu_floor,
        .storage_tick = jw__mlp1_storage_tick,
        .get_storage_status = jw__mlp1_get_storage_status,
        .storage_roots = jw__mlp1_storage_roots,
        .storage_repair_capability = jw__mlp1_storage_repair_capability,
        .safe_unmount_storage = jw__mlp1_safe_unmount_storage,
        .set_led = jw__mlp1_set_led,
        .get_display_mode = jw__mlp1_get_display_mode,
        .game_display_begin = jw__mlp1_game_display_begin,
        .game_display_end = jw__mlp1_game_display_end,
        .game_display_recover = jw__mlp1_game_display_recover,
        .set_power_hard_cut = jw__mlp1_set_power_hard_cut,
    };
    return &backend;
}

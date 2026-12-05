/* Card health as xylem builds it (-DJW_OS_XYLEM): no /dev/disk/by-uuid, so a
   card's UUID comes from its boot sector, and the recovery state lives on the
   data partition. Uses the boot-sector fixtures (fixtures/make-boot-sectors.sh);
   run from the repo root. */
#include "internal/storage/health.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef JW_OS_XYLEM
#error "build with -DJW_OS_XYLEM (make xylem-storage-tests)"
#endif

#define FIXTURES "internal/storage/fixtures"

/* xylem's storage script mounts the games partition (exFAT) and the data
   partition; the second slot's card is at /roms. As on the Green Genes MLP1. */
static const char *kMountinfo =
    "20 1 179:2 / / ro,noatime - ext4 /dev/root ro\n"
    "30 20 179:6 / /data rw,noatime - ext4 /dev/mmcblk1p6 rw\n"
    "31 20 179:7 / /mnt/sdcard rw,noatime - exfat /dev/mmcblk1p7 "
    "rw,fmask=0022,dmask=0022,iocharset=utf8,errors=remount-ro\n"
    "32 20 179:97 / /roms rw,noatime - exfat /dev/mmcblk2p1 "
    "rw,fmask=0022,dmask=0022,iocharset=utf8,errors=remount-ro\n";

/* What the kernel logs when an exFAT volume hits a broken cluster chain:
   captured on the White MLP1 (xylem's 6.19 kernel, a loop image, 2026-12-05)
   with the device renamed to LEAF's. Nothing is logged when a clean volume
   mounts. Before it, the boot card and a second card being found. */
static const char *kExfatErrorLog =
    "<6>[    0.912311] mmcblk1: mmc1:aaaa SD64G 59.5 GiB\n"
    "<6>[    0.915102]  mmcblk1: p1 p2 p3 p4 p5 p6 p7\n"
    "<6>[    1.402271] mmcblk2: mmc2:0001 SD32G 29.7 GiB\n"
    "<6>[    1.404410]  mmcblk2: p1\n"
    "<3>[  206.144570] exFAT-fs (mmcblk1p7): error, invalid access to FAT free cluster (entry 0x00000c88)\n"
    "<2>[  206.144629] exFAT-fs (mmcblk1p7): Filesystem has been set read-only\n"
    "<3>[  206.144648] exFAT-fs (mmcblk1p7): error, failed to bmap (inode : 000000000a0fce0b iblock : 0, err : -5)\n";

static char g_tmp[512];
static char g_dev[1024];

static void write_file(const char *path, const char *text) {
    FILE *fp = fopen(path, "w");
    assert(fp);
    fputs(text, fp);
    fclose(fp);
}

static void mkdir_p(const char *path) {
    char work[1024];
    snprintf(work, sizeof(work), "%s", path);
    for (char *p = work + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            mkdir(work, 0755);
            *p = '/';
        }
    }
    mkdir(work, 0755);
}

/* /dev/<name> holds the boot sector of fixture <fixture>. */
static void device(const char *name, const char *fixture) {
    char src[256];
    char dst[1024];
    unsigned char sector[512];
    snprintf(src, sizeof(src), FIXTURES "/%s.bootsector", fixture);
    FILE *in = fopen(src, "rb");
    assert(in && fread(sector, 1, sizeof(sector), in) == sizeof(sector));
    fclose(in);
    snprintf(dst, sizeof(dst), "%s/%s", g_dev, name);
    FILE *out = fopen(dst, "wb");
    assert(out && fwrite(sector, 1, sizeof(sector), out) == sizeof(sector));
    fclose(out);
}

static void remove_device(const char *name) {
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", g_dev, name);
    unlink(path);
}

static void fixture_env(jw_storage_probe_env *env, const char *mountinfo_text) {
    static char mountinfo[1024], by_uuid[1024], by_label[1024], sys_block[1024], repair[1024];
    jw_storage_probe_env_default(env);
    snprintf(mountinfo, sizeof(mountinfo), "%s/mountinfo", g_tmp);
    write_file(mountinfo, mountinfo_text);
    /* Neither link folder exists, as on xylem. */
    snprintf(by_uuid, sizeof(by_uuid), "%s/no-such/by-uuid", g_tmp);
    snprintf(by_label, sizeof(by_label), "%s/no-such/by-label", g_tmp);
    snprintf(sys_block, sizeof(sys_block), "%s/sys-dev-block", g_tmp);
    snprintf(repair, sizeof(repair), "%s/data/leaf/storage-repair", g_tmp);
    mkdir_p(sys_block);
    mkdir_p(repair);
    env->mountinfo_path = mountinfo;
    env->by_uuid_dir = by_uuid;
    env->by_label_dir = by_label;
    env->sys_dev_block = sys_block;
    env->dev_dir = g_dev;
    env->repair_dir = repair;
    env->require_mounted_roots = true;
    env->skip_statvfs = true;
    env->directory_root = NULL;
}

static void hold(const jw_storage_probe_env *env, const char *uuid, const char *text) {
    char path[1024];
    snprintf(path, sizeof(path), "%s/holds", env->repair_dir);
    mkdir_p(path);
    snprintf(path, sizeof(path), "%s/holds/%s", env->repair_dir, uuid);
    if (text) {
        write_file(path, text);
    } else {
        unlink(path);
    }
}

static void test_recovery_paths(void) {
    assert(strcmp(JW_STORAGE_MLP1_RECOVERY_ROOT, "/data/leaf") == 0);
    assert(strcmp(JW_STORAGE_MLP1_REPAIR_DIR, "/data/leaf/storage-repair") == 0);
    assert(strcmp(JW_STORAGE_MLP1_LOG_DIR, "/data/leaf/logs") == 0);
    assert(strcmp(JW_STORAGE_MLP1_REPAIR_TOOL, "/usr/sbin/leaf-storage-repair") == 0);
    /* xylem's runner never mounts a card, so its results say unmounted. */
    assert(jw_storage_repair_left_card_usable("read-write"));
    assert(jw_storage_repair_left_card_usable("unmounted"));
    assert(!jw_storage_repair_left_card_usable("read-only"));
    assert(!jw_storage_repair_left_card_usable(""));
    assert(!jw_storage_repair_left_card_usable(NULL));
}

/* Each exFAT card has its own UUID from its boot sector: the boot card's
   games partition and a second card are told apart. */
static void test_probe_identity(void) {
    jw_storage_probe_env env;
    fixture_env(&env, kMountinfo);
    device("mmcblk1p7", "exfat-leaf");
    device("mmcblk2p1", "exfat-second");

    jw_storage_health games;
    jw_storage_health second;
    jw_storage_health_probe(&env, "launcher_sd", "/mnt/sdcard", NULL, &games);
    jw_storage_health_probe(&env, "secondary_sd", "/roms", NULL, &second);
    assert(games.mounted && strcmp(games.fs_type, "exfat") == 0);
    assert(strcmp(games.device, "/dev/mmcblk1p7") == 0);
    assert(strcmp(games.uuid, "1A2B-3C4D") == 0);
    assert(second.mounted && strcmp(second.uuid, "0000-BEEF") == 0);
    assert(games.access == JW_STORAGE_ACCESS_READ_WRITE);
    assert(games.repair == JW_STORAGE_REPAIR_NONE);

    /* The repair state is keyed by that UUID. */
    hold(&env, "1A2B-3C4D", "state=pending\nrequest_id=r-10\n");
    jw_storage_health_probe(&env, "launcher_sd", "/mnt/sdcard", NULL, &games);
    assert(games.repair == JW_STORAGE_REPAIR_PENDING);
    assert(strcmp(games.repair_request_id, "r-10") == 0);
    char path[1024];
    snprintf(path, sizeof(path), "%s/last-results", env.repair_dir);
    mkdir_p(path);
    snprintf(path, sizeof(path), "%s/last-results/1A2B-3C4D", env.repair_dir);
    write_file(path, "r-10\n");
    snprintf(path, sizeof(path), "%s/results", env.repair_dir);
    mkdir_p(path);
    snprintf(path, sizeof(path), "%s/results/r-10.summary", env.repair_dir);
    write_file(path, "request_id=r-10\nuuid=1A2B-3C4D\noutcome=repaired\n"
                     "mount_state=read-write\nmode=repair\n");
    jw_storage_repair_result result;
    assert(jw_storage_repair_last_result(&env, games.uuid, &result));
    assert(strcmp(result.outcome, "repaired") == 0 && !result.acknowledged);
    assert(!jw_storage_repair_last_result(&env, second.uuid, &result));
    hold(&env, "1A2B-3C4D", NULL);

    /* A card a computer reformatted FAT32 reads the same way. */
    device("mmcblk1p7", "fat32");
    jw_storage_health_probe(&env, "launcher_sd", "/mnt/sdcard", NULL, &games);
    assert(strcmp(games.uuid, "9F00-C0DE") == 0);

    /* A boot sector that can't be read, or isn't one: no identity. */
    remove_device("mmcblk1p7");
    jw_storage_health_probe(&env, "launcher_sd", "/mnt/sdcard", NULL, &games);
    assert(games.mounted && !games.uuid[0]);
    snprintf(path, sizeof(path), "%s/mmcblk1p7", g_dev);
    write_file(path, "not a boot sector");
    jw_storage_health_probe(&env, "launcher_sd", "/mnt/sdcard", NULL, &games);
    assert(games.mounted && !games.uuid[0]);
    char uuid[JW_STORAGE_UUID_MAX] = "x";
    assert(!jw_storage_device_uuid(&env, "/dev/mmcblk1p7", uuid, sizeof(uuid)));
    assert(!jw_storage_device_uuid(&env, "mmcblk2p1", uuid, sizeof(uuid)));
    remove_device("mmcblk1p7");
    remove_device("mmcblk2p1");
}

/* Where a by-uuid link exists, it still names the card. */
static void test_link_wins(void) {
    jw_storage_probe_env env;
    fixture_env(&env, kMountinfo);
    static char by_uuid[1024];
    char path[1024];
    snprintf(by_uuid, sizeof(by_uuid), "%s/by-uuid", g_tmp);
    mkdir_p(by_uuid);
    snprintf(path, sizeof(path), "%s/5555-AAAA", by_uuid);
    unlink(path);
    assert(symlink("../../mmcblk1p7", path) == 0);
    env.by_uuid_dir = by_uuid;
    device("mmcblk1p7", "exfat-leaf");
    char uuid[JW_STORAGE_UUID_MAX];
    assert(jw_storage_device_uuid(&env, "/dev/mmcblk1p7", uuid, sizeof(uuid)));
    assert(strcmp(uuid, "5555-AAAA") == 0);
    /* No link for this one: its boot sector. */
    device("mmcblk2p1", "exfat-second");
    assert(jw_storage_device_uuid(&env, "/dev/mmcblk2p1", uuid, sizeof(uuid)));
    assert(strcmp(uuid, "0000-BEEF") == 0);
    unlink(path);
    remove_device("mmcblk1p7");
    remove_device("mmcblk2p1");
}

/* A held exFAT card that hotplug refused to mount is found by its boot
   sector, since there is no link to follow. */
static void test_unmounted_hold(void) {
    static const char *games_only =
        "20 1 179:2 / / ro,noatime - ext4 /dev/root ro\n"
        "30 20 179:6 / /data rw,noatime - ext4 /dev/mmcblk1p6 rw\n"
        "31 20 179:7 / /mnt/sdcard rw,noatime - exfat /dev/mmcblk1p7 rw\n";
    jw_storage_probe_env env;
    fixture_env(&env, games_only);
    device("mmcblk1p7", "exfat-leaf");
    device("mmcblk2p1", "exfat-second");
    char path[1024];
    snprintf(path, sizeof(path), "%s/mmcblk2", g_dev);   /* the whole disk: no volume */
    write_file(path, "");

    jw_storage_health h;
    jw_storage_health_probe(&env, "secondary_sd", "/roms", NULL, &h);
    assert(!h.mounted && !h.uuid[0]);
    assert(!jw_storage_health_probe_unmounted_hold(&env, &h) && !h.uuid[0]);

    hold(&env, "0000-BEEF", "state=failed\nrequest_id=r-11\n");
    jw_storage_health_probe(&env, "secondary_sd", "/roms", NULL, &h);
    assert(jw_storage_health_probe_unmounted_hold(&env, &h));
    assert(!h.mounted && h.repair == JW_STORAGE_REPAIR_FAILED);
    assert(strcmp(h.device, "/dev/mmcblk2p1") == 0 && strcmp(h.uuid, "0000-BEEF") == 0);
    assert(strcmp(h.fs_type, "exfat") == 0 && strcmp(h.repair_request_id, "r-11") == 0);

    /* Two volumes with one serial (a cloned card): no identity. */
    device("mmcblk3p1", "exfat-second");
    jw_storage_health_probe(&env, "secondary_sd", "/roms", NULL, &h);
    assert(!jw_storage_health_probe_unmounted_hold(&env, &h) && !h.uuid[0]);
    remove_device("mmcblk3p1");

    /* The held card being the mounted games partition: the normal probe's. */
    hold(&env, "0000-BEEF", NULL);
    hold(&env, "1A2B-3C4D", "state=failed\nrequest_id=r-12\n");
    jw_storage_health_probe(&env, "secondary_sd", "/roms", NULL, &h);
    assert(!jw_storage_health_probe_unmounted_hold(&env, &h));
    hold(&env, "1A2B-3C4D", NULL);
    remove_device("mmcblk1p7");
    remove_device("mmcblk2p1");
    unlink(path);
}

static void test_kernel_scan(void) {
    jw_storage_kernel_evidence ev;

    /* exFAT logs no mount line; its first message stands for the mount. */
    jw_storage_kernel_scan(kExfatErrorLog, "mmcblk1p7", &ev);
    assert(ev.mount_seen && ev.set_read_only && !ev.dirty_at_boot);
    assert(strcmp(ev.message, "error, invalid access to FAT free cluster (entry 0x00000c88)") == 0);
    /* Nothing about the second card. */
    jw_storage_kernel_scan(kExfatErrorLog, "mmcblk2p1", &ev);
    assert(!ev.mount_seen && !ev.set_read_only && !ev.message[0]);

    /* A card found again in a slot starts its partition's lifetime over. */
    char log[2048];
    snprintf(log, sizeof(log), "%s%s",
             "<3>[  50.1] FAT-fs (mmcblk2p1): error, fat_get_cluster: invalid cluster chain\n"
             "<2>[  50.1] FAT-fs (mmcblk2p1): Filesystem has been set read-only\n",
             "<6>[  80.2] mmc2: card 0001 removed\n"
             "<6>[  91.7] mmcblk2: mmc2:59b4 USD 14.8 GiB\n"
             "<6>[  91.7]  mmcblk2: p1\n");
    jw_storage_kernel_scan(log, "mmcblk2p1", &ev);
    assert(!ev.mount_seen && !ev.set_read_only && !ev.message[0]);
    /* The same lines before the new card are evidence for it. */
    snprintf(log, sizeof(log), "%s",
             "<6>[  91.7] mmcblk2: mmc2:59b4 USD 14.8 GiB\n"
             "<3>[  95.1] FAT-fs (mmcblk2p1): error, fat_get_cluster: invalid cluster chain\n"
             "<2>[  95.1] FAT-fs (mmcblk2p1): Filesystem has been set read-only\n");
    jw_storage_kernel_scan(log, "mmcblk2p1", &ev);
    assert(ev.mount_seen && ev.set_read_only);
    assert(strcmp(ev.message, "error, fat_get_cluster: invalid cluster chain") == 0);
    /* Another partition of the same disk is not this one. */
    jw_storage_kernel_scan(kExfatErrorLog, "mmcblk1p6", &ev);
    assert(!ev.mount_seen && !ev.message[0]);

    /* A dirty exFAT mount still counts as the mount, and as dirty. */
    jw_storage_kernel_scan(
        "<4>[ 2.0] exFAT-fs (mmcblk1p7): Volume was not properly unmounted. Some data may be corrupt. Please run fsck.\n",
        "mmcblk1p7", &ev);
    assert(ev.mount_seen && ev.dirty_at_boot && !ev.set_read_only);
}

/* LEAF read-only after that error reads as a file system error, not as an
   unknown cause. */
static void test_probe_cause(void) {
    static const char *ro_games =
        "20 1 179:2 / / ro,noatime - ext4 /dev/root ro\n"
        "30 20 179:6 / /data rw,noatime - ext4 /dev/mmcblk1p6 rw\n"
        "31 20 179:7 / /mnt/sdcard ro,noatime - exfat /dev/mmcblk1p7 "
        "ro,fmask=0022,dmask=0022,iocharset=utf8,errors=remount-ro\n";
    jw_storage_probe_env env;
    fixture_env(&env, ro_games);
    device("mmcblk1p7", "exfat-leaf");
    jw_storage_health h;
    jw_storage_health_probe(&env, "launcher_sd", "/mnt/sdcard", kExfatErrorLog, &h);
    assert(h.mounted && h.access == JW_STORAGE_ACCESS_READ_ONLY);
    assert(h.cause == JW_STORAGE_CAUSE_FILESYSTEM_ERROR);
    assert(strcmp(h.kernel_message,
                  "error, invalid access to FAT free cluster (entry 0x00000c88)") == 0);
    /* With no such lines the cause stays unknown. */
    jw_storage_health_probe(&env, "launcher_sd", "/mnt/sdcard",
                            "<6>[ 0.9] mmcblk1: mmc1:aaaa SD64G 59.5 GiB\n", &h);
    assert(h.access == JW_STORAGE_ACCESS_READ_ONLY && h.cause == JW_STORAGE_CAUSE_UNKNOWN);
    remove_device("mmcblk1p7");
}

int main(void) {
    const char *base = getenv("TMPDIR");
    snprintf(g_tmp, sizeof(g_tmp), "%s/jw-storage-xylem-XXXXXX",
             base && base[0] ? base : "/tmp");
    assert(mkdtemp(g_tmp));
    snprintf(g_dev, sizeof(g_dev), "%s/dev", g_tmp);
    mkdir_p(g_dev);

    test_recovery_paths();
    test_probe_identity();
    test_link_wins();
    test_unmounted_hold();
    test_kernel_scan();
    test_probe_cause();

    char cmd[1024];
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", g_tmp);
    (void)system(cmd);
    printf("storage-health-xylem-test: ok\n");
    return 0;
}

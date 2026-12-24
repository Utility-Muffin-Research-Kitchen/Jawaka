/* Which device is the card in the second slot (jw_mlp1_xylem_slot_block in
 * device_mlp1_xylem.c): its first partition, or the whole card when it has no
 * partitions. On a scratch folder laid out as sysfs shows a slot. Linux only. */
#include "internal/platform/device_mlp1_xylem.h"
#include "internal/platform/xylem_test_util.h"

static void folder(const char *rel) {
    char path[512];
    snprintf(path, sizeof(path), "%s", t_path(rel));
    for (char *p = path + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            (void)mkdir(path, 0755);
            *p = '/';
        }
    }
    (void)mkdir(path, 0755);
}

static bool find(const char *slot, char *out, size_t out_size) {
    char slot_dir[256];
    snprintf(slot_dir, sizeof(slot_dir), "%s", t_path(slot));
    return jw_mlp1_xylem_slot_block(slot_dir, t_path("dev"), out, out_size);
}

static void expect(const char *slot, const char *name) {
    char out[256];
    char want[256];
    CHECK(find(slot, out, sizeof(out)));
    snprintf(want, sizeof(want), "%s/%s", t_path("dev"), name);
    CHECK(strcmp(out, want) == 0);
}

static void expect_none(const char *slot) {
    char out[256] = "stale";
    CHECK(!find(slot, out, sizeof(out)));
    CHECK(out[0] == '\0');
    CHECK(!find(slot, NULL, 0));
}

int main(void) {
    t_init();
    folder("dev");
    t_write("dev/mmcblk2", "");
    t_write("dev/mmcblk2p1", "");
    t_write("dev/mmcblk2p2", "");

    /* No slot, and an empty one */
    expect_none("missing");
    folder("empty/mmc2");
    expect_none("empty");

    /* Partitions: the first */
    folder("parts/mmc2/mmc2:b368/block/mmcblk2/mmcblk2p1");
    folder("parts/mmc2/mmc2:b368/block/mmcblk2/mmcblk2p2");
    folder("parts/mmc2/mmc2:b368/block/mmcblk2/queue");
    expect("parts", "mmcblk2p1");

    /* None: the whole card. sysfs keeps other folders there ("power") that
       aren't partitions. */
    folder("whole/mmc2/mmc2:b368/block/mmcblk2/power");
    folder("whole/mmc2/mmc2:b368/block/mmcblk2/queue");
    expect("whole", "mmcblk2");

    /* Partitions, but no first one: not the whole card */
    folder("second/mmc2/mmc2:b368/block/mmcblk2/mmcblk2p2");
    expect_none("second");

    /* Two-digit disks: mmcblk1 isn't mmcblk12's partition or the reverse */
    t_write("dev/mmcblk12", "");
    folder("twelve/mmc2/mmc2:b368/block/mmcblk12/queue");
    expect("twelve", "mmcblk12");

    /* In sysfs, but no device node yet */
    folder("nonode/mmc2/mmc2:b368/block/mmcblk3/queue");
    expect_none("nonode");
    folder("nonode2/mmc2/mmc2:b368/block/mmcblk3/mmcblk3p1");
    expect_none("nonode2");

    printf("xylem-second-card-test: ok\n");
    return 0;
}

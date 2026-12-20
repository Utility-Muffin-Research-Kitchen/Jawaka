/* Handing an update to the OS, and finding out at the next start how it went.
 *
 * Downloads live in STATE/update/downloads, where neither of the OS's boot
 * scripts looks. Arming moves them to the top of the LEAF drive by rename(2),
 * on one filesystem, so each is there whole or not at all. The caller then
 * restarts the unit at once. At that start, before Leaf runs, the OS applies
 * the .xup in a trial start of its own, and leaf-install unpacks the zip.
 *
 * STATE/update/install-result.json is the receipt: written before the first
 * rename, and settled by the first Leaf that starts after the restart. */
#ifndef JW_UPDATE_STAGE_H
#define JW_UPDATE_STAGE_H

#include <stdbool.h>
#include <stddef.h>

typedef struct {
    const char *card;       /* the LEAF drive, /mnt/sdcard */
    const char *state_dir;  /* .umrk/BOARD on it */
    const char *board;      /* mlp1, rgdsplus */
    const char *request;    /* $LEAF_XYLEM_INSTALL_REQUEST; NULL or "" when the
                               OS gave none */
    const char *boot_id;    /* this start of the unit
                               (/proc/sys/kernel/random/boot_id) */
} jw_update_stage_paths;

typedef struct {
    bool leaf;
    char leaf_file[256];
    char leaf_version[64];
    long long leaf_build;
    bool leaf_request;      /* ask leaf-install for it by name */
    char leaf_from[64];     /* the version it replaces; "" when not known */

    bool os;
    char os_file[256];
    char os_version[32];
    char os_build[64];
    char os_manifest_sha256[65];
    char os_from[32];
} jw_update_staged;

typedef enum {
    JW_UPDATE_RECEIPT_NONE = 0,       /* no receipt */
    JW_UPDATE_RECEIPT_ARMED,          /* waits for the restart */
    JW_UPDATE_RECEIPT_INSTALLED,      /* everything in it is installed */
    JW_UPDATE_RECEIPT_OS_REFUSED,     /* the OS refused the update file */
    JW_UPDATE_RECEIPT_OS_ROLLED_BACK, /* it didn't come up; the old one is back */
    JW_UPDATE_RECEIPT_OS_RETRYING,    /* it isn't applied yet: the OS tries once
                                         more at the next start */
    JW_UPDATE_RECEIPT_OS_FAILED,      /* it isn't there, and nothing says why */
    JW_UPDATE_RECEIPT_LEAF_REFUSED,   /* leaf-install found the zip damaged or
                                         not for this board */
    JW_UPDATE_RECEIPT_LEAF_LEFT       /* leaf-install left the zip alone: no
                                         room, or it needs a newer xylem */
} jw_update_receipt_state;

typedef struct {
    jw_update_receipt_state state;
    jw_update_staged staged;
    bool leaf_done, os_done;          /* settled: that part is installed */
    long long armed_at;               /* seconds since 1970, 0 when not known */
} jw_update_receipt;

/* "armed", "installed", "os-refused", ...: the receipt's "state". */
const char *jw_update_receipt_state_name(jw_update_receipt_state state);

/* STATE/update/downloads and STATE/update/aside, made when missing. False when
 * the path is too long or can't be made. */
bool jw_update_downloads_dir(const jw_update_stage_paths *paths, char *out, size_t size);
bool jw_update_aside_dir(const jw_update_stage_paths *paths, char *out, size_t size);

/* Delete what is in downloads but the files named in `keep` (NULLs in it are
 * skipped): earlier downloads and cut-off ones. Never anything elsewhere. */
void jw_update_downloads_prune(const jw_update_stage_paths *paths,
                               const char *const *keep, int keep_count);

/* Put the staged files where the OS looks, in an order in which a power cut
 * at any point leaves a unit that starts and a state jw_update_settle() can
 * read. 0, or -1 with a sentence in `error` and everything back as it was. */
int jw_update_arm(const jw_update_stage_paths *paths, const jw_update_staged *staged,
                  char *error, size_t error_size);

/* Undo an arm before the restart happened: the files go back to downloads and
 * the receipt and the request go. Only for a receipt of this same start. */
int jw_update_disarm(const jw_update_stage_paths *paths);

/* What runs now, to hold against the receipt. */
typedef struct {
    char leaf_version[64];
    long long leaf_build;       /* 0 when not known */
    char os_version[32];
    char os_build[64];
    char os_result[32];         /* how the OS's history says it was done with
                                   this receipt's update file: "confirmed",
                                   "rolled-back", "gave-up", or "" */
} jw_update_now;

/* Read the receipt. False, with state NONE, when there is none or it isn't one
 * of ours. */
bool jw_update_receipt_read(const jw_update_stage_paths *paths, jw_update_receipt *out);

/* Settle an armed receipt, once when Leaf starts: compare it with what runs,
 * clear up what the OS left at the top of the card, and write the outcome into
 * the receipt. A receipt of this same start stays armed, and one already
 * settled stays as it is. Fills `out` and returns true when there is a
 * receipt. */
bool jw_update_settle(const jw_update_stage_paths *paths, const jw_update_now *now,
                      jw_update_receipt *out);

/* The installed Leaf's launcher/xylem-release: its version and build. False
 * when there is none (staged over SSH) or it has no build. */
bool jw_update_installed_leaf(const jw_update_stage_paths *paths,
                              char *version, size_t version_size, long long *build);

#endif /* JW_UPDATE_STAGE_H */

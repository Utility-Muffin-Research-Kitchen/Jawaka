/* The OS's updater, as it reports itself.
 *
 * xylem takes an update file (.xup) from the top of the LEAF drive at the next
 * start, writes it to the root slot not in use and tries that slot once
 * (XYLEM-OS-1, "The update file"). Its script answers
 *
 *   xylem-update info     five key=value lines, always, exit 0: slot (a, b or
 *                         none), chain (mainline or rkuboot), version and
 *                         build (the running system's), state (none, trial or
 *                         applying)
 *
 * and keeps a history of the files it is done with, one line each:
 *
 *   /data/xylem/update/history    ID RESULT VERSION BUILD TIME, where ID is
 *                                 the SHA-256 of the file's manifest member
 *                                 and RESULT is confirmed, rolled-back or
 *                                 gave-up
 *
 * A file in the history is never applied again. Leaf only reads both.
 *
 * $LEAF_XYLEM_UPDATE names another script, $LEAF_XYLEM_UPDATE_HISTORY another
 * history and $LEAF_XYLEM_OS_RELEASE another /etc/os-release (tests, the lab),
 * when they start with a slash. */
#ifndef JW_PLATFORM_XYLEM_UPDATE_H
#define JW_PLATFORM_XYLEM_UPDATE_H

#include <stdbool.h>
#include <stddef.h>

typedef struct {
    bool known;         /* the script answered, with a slot and a version */
    bool takes_files;   /* slot is a or b: this card can take update files */
    char slot[8];
    char chain[16];
    char version[32];   /* numbers joined by dots, or "dev" */
    char build[64];
    char state[16];     /* "none" when nothing is on trial or being written */
} jw_xylem_update_info;

/* Ask the script and fill `out`. Without a script, or when it fails or takes
 * longer than 2 s, `known` and `takes_files` are false, and version and build
 * are jw_xylem_update_running()'s, so a Leaf zip can still be checked against
 * the running system. Returns `out->known`. Blocks while the script runs. */
bool jw_xylem_update_read(jw_xylem_update_info *out);

/* The running system's version and build alone, from os-release's VERSION_ID
 * and BUILD_ID, which the script's are too; the rest of `out` stays empty. One
 * small file and no program, so it can run on every start. Beta 1's "beta1"
 * reads as 0.1 (XYLEM-OS-1, "Older names"). */
void jw_xylem_update_running(jw_xylem_update_info *out);

/* The script's answer, `text`, into `out`. Lines and keys it doesn't know are
 * skipped. Returns `out->known`. */
bool jw_xylem_update_parse(const char *text, jw_xylem_update_info *out);

/* How the OS was done with the file whose manifest has this SHA-256: copies
 * the last line's RESULT into `out` and returns true, or returns false when
 * the history has no such file (or can't be read). */
bool jw_xylem_update_history(const char *manifest_sha256, char *out, size_t size);

#endif /* JW_PLATFORM_XYLEM_UPDATE_H */

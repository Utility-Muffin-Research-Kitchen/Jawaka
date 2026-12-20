/* Which update a unit is offered: the two release manifests, the order of the
 * versions, and the choice of a Leaf and an xylem that fit each other. Logic
 * only: no network, no files, no clock.
 *
 * Leaf and the OS are released apart. A Leaf names the oldest xylem it runs
 * on (min_xylem_version), an xylem the oldest Leaf it runs with
 * (min_leaf_version). The manifests are leaf-xylem-update.json on a Leaf
 * release and xylem-update.json on an xylem release (XYLEM-OS-1, "The release
 * manifest").
 *
 * Nothing here decides anything on the unit: the OS checks the update file
 * itself, and leaf-install the zip. */
#ifndef JW_UPDATE_PLAN_H
#define JW_UPDATE_PLAN_H

#include <stdbool.h>
#include <stddef.h>

#define JW_UPDATE_PLAN_VERSION_MAX 64
#define JW_UPDATE_PLAN_NAME_MAX    256
#define JW_UPDATE_PLAN_URL_MAX     1024
#define JW_UPDATE_PLAN_SHA_MAX     65
#define JW_UPDATE_PLAN_WHY_MAX     192

/* ── Versions ─────────────────────────────────────────────────────────────── */

/* xylem's: numbers joined by dots ("0.2.1"), compared number by number, a
 * missing number counting as 0, so "0.10" is newer than "0.9" and "0.2" is
 * "0.2.0". */
bool jw_update_xylem_version_valid(const char *version);
int  jw_update_xylem_version_cmp(const char *a, const char *b);

/* Whether the running xylem is `min` or newer, as leaf-install decides it:
 * yes without a `min` and on "dev"; no when either isn't a version. */
bool jw_update_xylem_meets(const char *running, const char *min);

/* Leaf's: semver with an optional leading v ("1.0.0", "v1.0.0-beta.2",
 * "0.14.0+xylem.20261210.gabc1234"). Semver's precedence: a pre-release is
 * older than its release, its parts compare one by one (numbers as numbers,
 * below words), and everything from "+" on is ignored. */
bool jw_update_leaf_version_valid(const char *version);
int  jw_update_leaf_version_cmp(const char *a, const char *b);

/* Whether the installed Leaf is `min` or newer: yes without a `min`, and when
 * the installed version isn't known (a card staged over SSH: a developer's),
 * no when either isn't a version. */
bool jw_update_leaf_meets(const char *installed, const char *min);

/* ── The manifests ────────────────────────────────────────────────────────── */

typedef struct {
    char name[JW_UPDATE_PLAN_NAME_MAX];   /* also the release asset's name */
    char url[JW_UPDATE_PLAN_URL_MAX];     /* the caller's, from the release */
    char sha256[JW_UPDATE_PLAN_SHA_MAX];
    long long size;
} jw_update_file;

typedef struct {
    char version[JW_UPDATE_PLAN_VERSION_MAX];
    char release_id[128];
    long long build;                      /* leaf-install orders zips by it */
    char min_xylem[32];                   /* "" when it runs on any */
    long long installed_size;             /* the room leaf-install asks for */
    jw_update_file file;
    char notes_url[512];                  /* the caller's */
    char published_at[64];                /* the caller's */
} jw_update_leaf;

typedef struct {
    char version[32];
    char build[64];
    char name[64];                        /* "beta 2"; "" when it has none */
    bool beta;                            /* channel beta, or a pre-release */
    char min_leaf[JW_UPDATE_PLAN_VERSION_MAX];
    char manifest_sha256[JW_UPDATE_PLAN_SHA_MAX];
    jw_update_file file;
    bool spent;                           /* the caller's: in the unit's history */
} jw_update_os;

typedef enum {
    JW_UPDATE_MANIFEST_OK = 0,
    JW_UPDATE_MANIFEST_OTHER,    /* fine, but nothing in it for this board */
    JW_UPDATE_MANIFEST_UNKNOWN,  /* a schema, product or kind from the future */
    JW_UPDATE_MANIFEST_BAD       /* not JSON, or a field missing or wrong */
} jw_update_manifest_result;

/* One manifest's text into `out`, for this board (and boot chain). Anything
 * but OK leaves `out` zeroed and, when `why` isn't NULL, a short reason in it.
 * The url, notes and date fields stay empty. `prerelease` is GitHub's flag:
 * when it and the manifest's channel disagree, beta wins. */
jw_update_manifest_result jw_update_leaf_manifest(const char *text, const char *board,
                                                  jw_update_leaf *out,
                                                  char *why, size_t why_size);
jw_update_manifest_result jw_update_os_manifest(const char *text, const char *board,
                                                const char *chain, bool prerelease,
                                                jw_update_os *out,
                                                char *why, size_t why_size);

/* ── The choice ───────────────────────────────────────────────────────────── */

typedef struct {
    /* The installed Leaf, from its launcher/xylem-release. No build (0) when
       the card was staged over SSH: then every zip is newer to leaf-install. */
    char leaf_version[JW_UPDATE_PLAN_VERSION_MAX];
    long long leaf_build;

    /* The running system (jw_xylem_update_info). */
    char os_version[32];
    char os_build[64];
    bool os_takes_files;
    bool os_busy;        /* an update is on trial or being written */

    /* leaf-install on this OS honors min_xylem_version and takes an install
       request: it gave Leaf LEAF_XYLEM_INSTALL_REQUEST. Older ones install
       any newer zip, whatever xylem runs. */
    bool os_guard;

    bool beta;           /* the owner chose the Beta channel */
} jw_update_unit;

typedef enum {
    JW_UPDATE_NOTHING = 0,   /* nothing newer, or nothing that fits: see `why` */
    JW_UPDATE_LEAF,          /* the Leaf zip alone */
    JW_UPDATE_OS,            /* the OS's update file alone */
    JW_UPDATE_BOTH           /* both, in one restart */
} jw_update_what;

typedef enum {
    JW_UPDATE_WHY_NONE = 0,
    JW_UPDATE_WHY_CURRENT,       /* everything is up to date */
    JW_UPDATE_WHY_NO_RELEASES,   /* no release has anything for this board */
    JW_UPDATE_WHY_NEEDS_XYLEM,   /* `leaf` needs a newer xylem, and no release
                                    this unit can take brings it */
    JW_UPDATE_WHY_NEEDS_LEAF,    /* `os` needs a newer Leaf, likewise */
    JW_UPDATE_WHY_NO_SLOT,       /* it needs an OS update, and this card takes
                                    no update files: flash it again */
    JW_UPDATE_WHY_OS_BUSY,       /* it needs an OS update, and one is still on
                                    trial */
    JW_UPDATE_WHY_OLD_OS         /* a reinstall or a step back needs a newer
                                    leaf-install: update xylem first */
} jw_update_why;

typedef struct {
    jw_update_what what;
    int leaf;            /* index into leaves, -1 for none */
    int os;              /* index into oses, -1 for none */
    bool leaf_request;   /* leaf-install has to be asked for this zip by name:
                            its build isn't newer than the installed one's */
    bool leaf_later;     /* a newer Leaf waits for this OS update: check again
                            after it */
    jw_update_why why;   /* with NOTHING; leaf or os then names the release
                            that can't go on, when there is one */
} jw_update_plan;

/* The routine check: the newest Leaf and the newest xylem that fit each other,
 * never one older than what runs. */
jw_update_plan jw_update_plan_latest(const jw_update_unit *unit,
                                     const jw_update_leaf *leaves, int leaf_count,
                                     const jw_update_os *oses, int os_count);

/* Pick Update: leaves[pick], be it newer, the same or older, with an OS update
 * only when that Leaf needs one. */
jw_update_plan jw_update_plan_pick(const jw_update_unit *unit,
                                   const jw_update_leaf *leaves, int leaf_count,
                                   const jw_update_os *oses, int os_count, int pick);

/* Room the LEAF drive needs before the downloads start: the files, what
 * leaf-install asks for beside its zip, and 64 MiB. */
long long jw_update_plan_room(const jw_update_plan *plan,
                              const jw_update_leaf *leaves,
                              const jw_update_os *oses);

#endif /* JW_UPDATE_PLAN_H */

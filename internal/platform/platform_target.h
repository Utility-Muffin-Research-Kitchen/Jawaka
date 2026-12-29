#ifndef JW_PLATFORM_PLATFORM_TARGET_H
#define JW_PLATFORM_PLATFORM_TARGET_H

#include <string.h>

/* Whether what a pak's pak.json or a Pak Rat package names as its platform is
   the board Leaf runs on. Stock takes the board's own id and nothing else, so
   a package made for xylem never reaches it. xylem also takes <board>-xylem,
   which is how a package says it runs on xylem only; the folder it installs
   to is still Apps/<board>. */
#define JW_XYLEM_PLATFORM_SUFFIX "-xylem"

static inline int jw_platform_xylem_target(const char *target) {
    size_t len = strlen(target);
    size_t suffix_len = sizeof(JW_XYLEM_PLATFORM_SUFFIX) - 1;
    return len > suffix_len &&
           strcmp(target + len - suffix_len, JW_XYLEM_PLATFORM_SUFFIX) == 0;
}

static inline int jw_platform_target_matches(const char *target,
                                             const char *board) {
    size_t len = strlen(board);
    return strncmp(target, board, len) == 0 &&
           (target[len] == '\0' ||
            strcmp(target + len, JW_XYLEM_PLATFORM_SUFFIX) == 0);
}

/* Packages left out on xylem: LoongOS-only apps (Video From Hell needs the
   vendor MPP stack and stock PortMaster needs stock's runtime), emulators that
   Leaf 1.0 ships built in (Flycastrophe, DSperate, Yabadabadoo), and New Card,
   which makes a Leaf 1.0 card from 0.14 and has no use on one. Pak Rat
   neither lists nor installs them on xylem, and discovery skips copies already
   on the card; the files themselves are left alone. This is about stock's
   packages: one of the same app made for <board>-xylem is taken as any other,
   so an app can come to xylem later under the id it has. */
static inline int jw_xylem_leaves_out(const char *store_id) {
    static const char *const left_out[] = {
        "org.umrk.videofromhell",
        "org.umrk.portmaster",
        "org.helaas.flycastrophe",
        "org.umrk.dsperate",
        "org.umrk.yabadabadoo",
        "org.umrk.newcard",
    };
    if (!store_id) {
        return 0;
    }
    for (size_t i = 0; i < sizeof(left_out) / sizeof(left_out[0]); i++) {
        if (strcmp(store_id, left_out[i]) == 0) {
            return 1;
        }
    }
    return 0;
}

#endif /* JW_PLATFORM_PLATFORM_TARGET_H */

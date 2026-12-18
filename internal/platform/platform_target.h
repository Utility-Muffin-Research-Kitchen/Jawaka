#ifndef JW_PLATFORM_PLATFORM_TARGET_H
#define JW_PLATFORM_PLATFORM_TARGET_H

#include <string.h>

/* Whether what a pak's pak.json or a Pak Rat package names as its platform is
   the board Leaf runs on. Stock takes the board's own id and nothing else, so
   a package made for xylem never reaches it. xylem also takes <board>-xylem,
   which is how a package says it runs on xylem only; the folder it installs
   to is still Apps/<board>. */
#ifdef JW_OS_XYLEM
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

/* Apps made for LoongOS only: Video From Hell needs the vendor MPP stack, and
   the stock PortMaster manager needs stock's runtime. Pak Rat neither lists
   nor installs them on xylem, and the library does not show a copy already on
   the card; the files themselves are left alone. */
static inline int jw_xylem_leaves_out(const char *store_id) {
    static const char *const left_out[] = {
        "org.umrk.videofromhell",
        "org.umrk.portmaster",
    };
    for (size_t i = 0; i < sizeof(left_out) / sizeof(left_out[0]); i++) {
        if (strcmp(store_id, left_out[i]) == 0) {
            return 1;
        }
    }
    return 0;
}
#else
static inline int jw_platform_target_matches(const char *target,
                                             const char *board) {
    return strcmp(target, board) == 0;
}
#endif

#endif /* JW_PLATFORM_PLATFORM_TARGET_H */

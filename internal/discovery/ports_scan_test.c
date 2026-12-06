#include "internal/db/db.h"
#include "internal/discovery/discovery.h"

#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* A PortMaster port is Roms/PORTS/<Name>.sh plus a folder of the port's own
   files, and that folder can hold more scripts. A real scan of both cards must
   list only the top-level scripts, drop a nested row an older scan wrote, and
   still find another system's games in per-game subfolders. */

static char g_root[256];

/* g_root/rel into out; every path here fits. */
static void root_path(const char *rel, char *out, size_t out_size) {
    int n = snprintf(out, out_size, "%s/%s", g_root, rel);
    assert(n > 0 && (size_t)n < out_size);
}

static void make_dirs(const char *path) {
    char buf[PATH_MAX];
    int n = snprintf(buf, sizeof(buf), "%s", path);
    assert(n > 0 && (size_t)n < sizeof(buf));
    for (char *p = buf + 1; *p; p++) {
        if (*p != '/') continue;
        *p = '\0';
        assert(mkdir(buf, 0755) == 0 || errno == EEXIST);
        *p = '/';
    }
    assert(mkdir(buf, 0755) == 0 || errno == EEXIST);
}

/* Writes root-relative path, making its parent folders. */
static void write_file(const char *rel, const char *text, mode_t mode) {
    char path[PATH_MAX];
    root_path(rel, path, sizeof(path));
    char *slash = strrchr(path, '/');
    *slash = '\0';
    make_dirs(path);
    *slash = '/';
    FILE *f = fopen(path, "w");
    assert(f);
    assert(fputs(text, f) >= 0);
    assert(fclose(f) == 0);
    assert(chmod(path, mode) == 0);
}

static int list_system(const char *db_path, const char *system,
                       jw_game_entry *games, int max) {
    int count = 0;
    assert(jw_db_list_games_for_system(db_path, system, games, max, &count) == 0);
    return count;
}

static bool listed(const jw_game_entry *games, int count, const char *name,
                   const char *source_id, const char *rom_relpath) {
    for (int i = 0; i < count; i++) {
        if (strcmp(games[i].name, name) == 0 &&
            strcmp(games[i].source_id, source_id) == 0 &&
            strcmp(games[i].rom_relpath, rom_relpath) == 0) {
            return true;
        }
    }
    return false;
}

int main(void) {
    const char *tmp = getenv("TMPDIR");
    if (!tmp || !tmp[0]) tmp = "/tmp";
    int n = snprintf(g_root, sizeof(g_root), "%s/jawaka-ports-scan.XXXXXX", tmp);
    assert(n > 0 && (size_t)n < sizeof(g_root));
    assert(mkdtemp(g_root));

    /* PORTS and a disc system, each with a packaged path core. */
    write_file("platform/defaults/systems.json",
               "{\"platform\":\"mac\",\"systems\":["
               "{\"id\":\"PORTS\",\"patterns\":[\"PORTS\",\"ports\"],"
               "\"extensions\":[\"sh\"],\"default_core\":\"ports\"},"
               "{\"id\":\"PS\",\"patterns\":[\"PS\"],"
               "\"extensions\":[\"cue\"],\"default_core\":\"discs\"}]}",
               0644);
    write_file("platform/defaults/cores.json",
               "{\"platform\":\"mac\",\"cores\":["
               "{\"id\":\"ports\",\"type\":\"path\",\"status\":\"packaged\","
               "\"path\":\"emulators/ports/launch.sh\"},"
               "{\"id\":\"discs\",\"type\":\"path\",\"status\":\"packaged\","
               "\"path\":\"emulators/discs/launch.sh\"}]}",
               0644);
    write_file("platform/emulators/ports/launch.sh", "#!/bin/sh\n", 0755);
    write_file("platform/emulators/discs/launch.sh", "#!/bin/sh\n", 0755);

    /* Ports on both cards, each with scripts inside its own folder. */
    write_file("sd/Roms/PORTS/KOReader.sh", "#!/bin/sh\n", 0755);
    write_file("sd/Roms/PORTS/koreader/koreader/plugins/terminal.koplugin/shfm_opener.sh",
               "#!/bin/sh\n", 0755);
    write_file("sd/Roms/PORTS/koreader/koreader.sh", "#!/bin/sh\n", 0755);
    write_file("sd/Roms/PORTS/Other Port.sh", "#!/bin/sh\n", 0755);
    write_file("sd/Roms/PORTS/otherport/tools/patch.sh", "#!/bin/sh\n", 0755);
    write_file("secondary-sd/Roms/PORTS/Card Port.sh", "#!/bin/sh\n", 0755);
    write_file("secondary-sd/Roms/PORTS/cardport/run.sh", "#!/bin/sh\n", 0755);
    write_file("secondary-sd/Roms/PORTS/cardport/lib/deep/setup.sh", "#!/bin/sh\n", 0755);

    /* Another system still finds a game in its per-game folder. */
    write_file("sd/Roms/PS/Disc Game/Disc Game.cue", "FILE\n", 0644);
    write_file("secondary-sd/Roms/PS/Card Disc/Card Disc.cue", "FILE\n", 0644);

    char platform[PATH_MAX], sd[PATH_MAX], secondary[PATH_MAX], roots[PATH_MAX * 2 + 2];
    char db_path[PATH_MAX];
    root_path("platform", platform, sizeof(platform));
    root_path("sd", sd, sizeof(sd));
    root_path("secondary-sd", secondary, sizeof(secondary));
    root_path("library.db", db_path, sizeof(db_path));
    n = snprintf(roots, sizeof(roots), "%s:%s", sd, secondary);
    assert(n > 0 && (size_t)n < sizeof(roots));
    setenv("UMRK_PLATFORM_PATH", platform, 1);
    setenv("SDCARD_PATHS", roots, 1);
    unsetenv("JAWAKA_DISABLE_RETROARCH_V2");

    sqlite3 *db = NULL;
    assert(jw_db_open(db_path, &db) == 0 && db);
    assert(jw_db_apply_schema(db) == 0);

    /* The row an older scan wrote for a script inside a port's folder. The
       scan's own write path needs its per-scan tables, which the real scan
       below starts again from empty. */
    assert(jw_db_scan_begin(db) == 0);
    if (jw_db_insert_game_stable(
            db, "PORTS", "shfm_opener", "primary",
            "PORTS/koreader/koreader/plugins/terminal.koplugin/shfm_opener.sh",
            "Roms/PORTS/koreader/koreader/plugins/terminal.koplugin/shfm_opener.sh",
            NULL, NULL, NULL) != 0) {
        fprintf(stderr, "seed row: %s\n", sqlite3_errmsg(db));
        abort();
    }

    jw_scan_result result;
    assert(jw_scan_library(db, sd, &result) == 0);
    jw_db_close(db);

    jw_game_entry games[32];
    int count = list_system(db_path, "PORTS", games, 32);
    for (int i = 0; i < count; i++) {
        fprintf(stderr, "PORTS row: %s %s %s\n", games[i].source_id,
                games[i].rom_relpath, games[i].name);
    }
    assert(count == 3);
    assert(listed(games, count, "KOReader", "primary", "PORTS/KOReader.sh"));
    assert(listed(games, count, "Other Port", "primary", "PORTS/Other Port.sh"));
    assert(listed(games, count, "Card Port", "secondary_sd", "PORTS/Card Port.sh"));

    count = list_system(db_path, "PS", games, 32);
    assert(count == 2);
    assert(listed(games, count, "Disc Game", "primary", "PS/Disc Game/Disc Game.cue"));
    assert(listed(games, count, "Card Disc", "secondary_sd", "PS/Card Disc/Card Disc.cue"));

    char cmd[PATH_MAX + 16];
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", g_root);
    assert(system(cmd) == 0);
    printf("ports-scan-test: OK\n");
    return 0;
}

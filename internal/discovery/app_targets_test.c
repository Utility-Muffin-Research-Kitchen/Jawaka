/* Which paks a library scan lists, stock against xylem (built both ways):
   a <board>-xylem pak is xylem's only, and a pak xylem leaves out (the stock
   PortMaster manager, Video From Hell) is hidden there however it is known. */
#include "internal/db/db.h"
#include "internal/discovery/discovery.h"

#include <assert.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static char g_root[256];
static char g_primary[300];
static sqlite3 *g_db;

static void add_pak(const char *dir, const char *manifest, const char *marker) {
    char cmd[2048];
    snprintf(cmd, sizeof(cmd),
             "mkdir -p '%s/Apps/mlp1/%s' && printf '%%s' '%s' > '%s/Apps/mlp1/%s/pak.json'",
             g_primary, dir, manifest, g_primary, dir);
    assert(system(cmd) == 0);
    if (marker) {
        snprintf(cmd, sizeof(cmd), "printf '%%s' '%s' > '%s/Apps/mlp1/%s/.pakrat-commit'",
                 marker, g_primary, dir);
        assert(system(cmd) == 0);
    }
}

static int scalar(const char *sql) {
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(g_db, sql, -1, &stmt, NULL) != SQLITE_OK) {
        fprintf(stderr, "%s: %s\n", sql, sqlite3_errmsg(g_db));
        abort();
    }
    assert(sqlite3_step(stmt) == SQLITE_ROW);
    int value = sqlite3_column_int(stmt, 0);
    sqlite3_finalize(stmt);
    return value;
}

static int listed(const char *dir) {
    char sql[256];
    snprintf(sql, sizeof(sql),
             "SELECT COUNT(*) FROM apps WHERE pak_dir='Apps/mlp1/%s'", dir);
    return scalar(sql);
}

static int listed_on_board(const char *dir) {
    char sql[256];
    snprintf(sql, sizeof(sql),
             "SELECT COUNT(*) FROM apps WHERE pak_dir='Apps/mlp1/%s' AND platform='mlp1'",
             dir);
    return scalar(sql);
}

int main(void) {
    char temp[] = "/tmp/jw-app-targets-XXXXXX";
    assert(mkdtemp(temp));
    char resolved[PATH_MAX];
    assert(realpath(temp, resolved) && strlen(resolved) < sizeof(g_root));
    snprintf(g_root, sizeof(g_root), "%.255s", resolved);
    snprintf(g_primary, sizeof(g_primary), "%s/primary", g_root);
    char db_path[300];
    snprintf(db_path, sizeof(db_path), "%s/library.db", g_root);
    setenv("SDCARD_PATHS", g_primary, 1);
    setenv("PLATFORM", "mlp1", 1);
    setenv("JAWAKA_DISABLE_RETROARCH_V2", "1", 1);

    char cmd[700];
    snprintf(cmd, sizeof(cmd), "mkdir -p '%s/Roms'", g_primary);
    assert(system(cmd) == 0);

    add_pak("Plain.pak", "{\"name\":\"Plain\",\"platform\":\"mlp1\"}", NULL);
    add_pak("Xylem.pak", "{\"name\":\"Xylem\",\"platform\":\"mlp1-xylem\"}", NULL);
    add_pak("Other.pak", "{\"name\":\"Other\",\"platform\":\"rgdsplus-xylem\"}", NULL);
    /* Stock PortMaster 0.1.2-0.2.1: no id, plain board. */
    add_pak("PortMaster.pak", "{\"name\":\"PortMaster\",\"platform\":\"mlp1\"}", NULL);
    /* The xylem build of PortMaster carries the same name. */
    add_pak("PortMasterXylem.pak",
            "{\"name\":\"PortMaster\",\"platform\":\"mlp1-xylem\","
            "\"id\":\"org.umrk.portmaster-xylem\"}", NULL);
    add_pak("ById.pak",
            "{\"name\":\"Stock PM\",\"platform\":\"mlp1\",\"id\":\"org.umrk.portmaster\"}",
            NULL);
    add_pak("ByMarker.pak", "{\"name\":\"Video\",\"platform\":\"mlp1\"}",
            "{\"schema\":1,\"store_id\":\"org.umrk.videofromhell\"}");
    add_pak("ByRecord.pak", "{\"name\":\"Renamed\",\"platform\":\"mlp1\"}", NULL);
    add_pak("Kept.pak", "{\"name\":\"Kept\",\"platform\":\"mlp1\"}",
            "{\"schema\":1,\"store_id\":\"org.umrk.discoboy\"}");

    assert(jw_db_open(db_path, &g_db) == 0);
    assert(jw_db_apply_schema(g_db) == 0);
    assert(sqlite3_exec(g_db,
                        "INSERT INTO pakrat_installs(store_id,version,platform,source_id,"
                        "install_path,artifact_sha256,installed_at) VALUES"
                        "('org.umrk.portmaster','0.2.1','mlp1','primary',"
                        "'mlp1/ByRecord.pak','00','now');",
                        NULL, NULL, NULL) == SQLITE_OK);

    jw_scan_result result;
    assert(jw_scan_library(g_db, g_primary, &result) == 0);

    assert(listed_on_board("Plain.pak") == 1);
    assert(listed_on_board("Kept.pak") == 1);
    assert(listed("Other.pak") == 0);
#ifdef JW_OS_XYLEM
    assert(listed_on_board("Xylem.pak") == 1);
    assert(listed_on_board("PortMasterXylem.pak") == 1);
    assert(listed("PortMaster.pak") == 0);
    assert(listed("ById.pak") == 0);
    assert(listed("ByMarker.pak") == 0);
    assert(listed("ByRecord.pak") == 0);
    assert(scalar("SELECT COUNT(*) FROM apps") == 4);
#else
    assert(listed("Xylem.pak") == 0);
    assert(listed("PortMasterXylem.pak") == 0);
    assert(listed_on_board("PortMaster.pak") == 1);
    assert(listed_on_board("ById.pak") == 1);
    assert(listed_on_board("ByMarker.pak") == 1);
    assert(listed_on_board("ByRecord.pak") == 1);
    assert(scalar("SELECT COUNT(*) FROM apps") == 6);
#endif

    jw_db_close(g_db);
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", g_root);
    assert(system(cmd) == 0);
#ifdef JW_OS_XYLEM
    printf("app_targets_test (xylem): ok\n");
#else
    printf("app_targets_test (stock): ok\n");
#endif
    return 0;
}

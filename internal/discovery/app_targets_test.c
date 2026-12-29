/* Which paks a library scan lists, stock against xylem (built both ways):
   a <board>-xylem pak is xylem's only, and a pak xylem leaves out (the stock
   PortMaster manager, Video From Hell, and the Leaf 1.0 built-in emulators)
   is hidden there however it is known, both in app scan and in content
   catalog enumeration before any declared file is validated or hashed. */
#include "internal/db/db.h"
#include "internal/discovery/discovery.h"

#include "cJSON.h"

#include <assert.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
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

static void write_text_file(const char *path, const char *text) {
    FILE *fp = fopen(path, "wb");
    assert(fp);
    size_t len = strlen(text);
    assert(fwrite(text, 1, len, fp) == len);
    assert(fclose(fp) == 0);
}

static char *read_text_file(const char *path) {
    FILE *fp = fopen(path, "rb");
    assert(fp);
    assert(fseek(fp, 0, SEEK_END) == 0);
    long size = ftell(fp);
    assert(size >= 0 && fseek(fp, 0, SEEK_SET) == 0);
    char *buf = malloc((size_t)size + 1u);
    assert(buf);
    assert(fread(buf, 1, (size_t)size, fp) == (size_t)size);
    buf[size] = '\0';
    fclose(fp);
    return buf;
}

static void mkdir_p_shell(const char *path) {
    char cmd[PATH_MAX + 32];
    snprintf(cmd, sizeof(cmd), "mkdir -p '%s'", path);
    assert(system(cmd) == 0);
}

static void add_content_pak(const char *primary, const char *dir,
                            const char *manifest, const char *commit_marker,
                            const char *script_rel) {
    char pak_dir[PATH_MAX], path[PATH_MAX];
    snprintf(pak_dir, sizeof(pak_dir), "%s/Apps/mlp1/%s", primary, dir);
    mkdir_p_shell(pak_dir);
    snprintf(path, sizeof(path), "%s/pak.json", pak_dir);
    write_text_file(path, manifest);
    if (commit_marker) {
        snprintf(path, sizeof(path), "%s/.pakrat-commit", pak_dir);
        write_text_file(path, commit_marker);
    }
    if (script_rel) {
        char script_path[PATH_MAX];
        snprintf(script_path, sizeof(script_path), "%s/%s", pak_dir, script_rel);
        char parent[PATH_MAX];
        snprintf(parent, sizeof(parent), "%s", script_path);
        char *slash = strrchr(parent, '/');
        assert(slash);
        *slash = '\0';
        mkdir_p_shell(parent);
        write_text_file(script_path, "#!/bin/sh\nexit 0\n");
        assert(chmod(script_path, 0755) == 0);
    }
}

/* Content catalog enumeration skips left-out emulator paks by pak.json "id",
   by .pakrat-commit "store_id", and by folder name before manifest validation
   or effective-catalog file hashing, while unrelated content paks stay. */
static void test_left_out_content_paks(void) {
    char content_primary[PATH_MAX], platform_dir[PATH_MAX], internal_dir[PATH_MAX];
    char defaults_dir[PATH_MAX], path[PATH_MAX];
    snprintf(content_primary, sizeof(content_primary), "%s/content-primary", g_root);
    snprintf(platform_dir, sizeof(platform_dir), "%s/platform", g_root);
    snprintf(defaults_dir, sizeof(defaults_dir), "%s/defaults", platform_dir);
    snprintf(internal_dir, sizeof(internal_dir), "%s/internal", g_root);
    snprintf(path, sizeof(path), "%s/Apps/mlp1", content_primary);
    mkdir_p_shell(path);
    mkdir_p_shell(defaults_dir);
    snprintf(path, sizeof(path), "%s/info", platform_dir);
    mkdir_p_shell(path);
    mkdir_p_shell(internal_dir);

    snprintf(path, sizeof(path), "%s/release.json", internal_dir);
    write_text_file(path,
                    "{\"schema\":1,\"version\":\"1.0.0\",\"release_id\":\"app-targets-test-1\"}");
    snprintf(path, sizeof(path), "%s/cores.json", defaults_dir);
    write_text_file(
        path,
        "{\"version\":2,\"platform\":\"mlp1\",\"cores\":["
        "{\"id\":\"flycastrophe\",\"display_name\":\"Flycastrophe\","
        "\"type\":\"retroarch\",\"libretro_name\":\"Flycastrophe\","
        "\"file_name\":\"flycastrophe_libretro.so\",\"config_folder\":\"Flycastrophe\","
        "\"info_name\":\"flycastrophe_libretro.info\",\"path\":null,"
        "\"supports_menu\":true,\"supports_savestate\":true,"
        "\"supports_disk_control\":true,\"needs_swap\":false,\"status\":\"packaged\"}"
        "]}");
    snprintf(path, sizeof(path), "%s/systems.json", defaults_dir);
    write_text_file(
        path,
        "{\"version\":2,\"platform\":\"mlp1\",\"systems\":["
        "{\"id\":\"DC\",\"name\":\"Dreamcast\",\"patterns\":[\"DC\"],"
        "\"extensions\":[\"cdi\"],\"archive_extensions\":[],"
        "\"archive_inner_extensions\":[\"cdi\"],\"archive_mode\":\"pass_through\","
        "\"file_names\":[],\"ignore_file_names\":[],\"playlist_extensions\":[],"
        "\"m3u_generation\":\"none\",\"default_core\":\"flycastrophe\","
        "\"alternate_cores\":[],\"rom_root\":\"Roms/DC\","
        "\"image_root\":\"Images/DC\",\"bios_notes\":[]}"
        "]}");

    /* Left-out paks intentionally omit their declared binary on disk: if
       enumeration did not skip them before validation/hashing, refresh would
       record validation diagnostics or fail when hashing declared files. */
    /* 1. Match by pak.json "id" (renamed folder, no .pakrat-commit). */
    add_content_pak(
        content_primary, "RenamedDS.pak",
        "{\"id\":\"org.umrk.dsperate\",\"name\":\"DSperate\",\"platform\":\"mlp1\","
        "\"pak_version\":\"3.0.5\",\"provides\":{\"schema\":1,\"systems\":[],"
        "\"system_extensions\":[{\"system_id\":\"DC\",\"add_alternate_cores\":[\"left_by_id\"]}],"
        "\"cores\":[{\"id\":\"left_by_id\",\"display_name\":\"Left By Id\",\"type\":\"path\","
        "\"path\":\"scripts/missing.sh\",\"supports_menu\":false,"
        "\"supports_savestate\":false,\"supports_disk_control\":false}]}}",
        NULL, NULL);

    /* 2. Match by .pakrat-commit "store_id" (no "id" in pak.json, renamed folder). */
    add_content_pak(
        content_primary, "RenamedFly.pak",
        "{\"name\":\"Flycastrophe\",\"platform\":\"mlp1\","
        "\"pak_version\":\"1.0.0\",\"provides\":{\"schema\":1,\"systems\":[],"
        "\"system_extensions\":[{\"system_id\":\"DC\",\"add_alternate_cores\":[\"left_by_commit\"]}],"
        "\"cores\":[{\"id\":\"left_by_commit\",\"display_name\":\"Left By Commit\",\"type\":\"path\","
        "\"path\":\"scripts/missing.sh\",\"supports_menu\":false,"
        "\"supports_savestate\":false,\"supports_disk_control\":false}]}}",
        "{\"schema\":1,\"store_id\":\"org.helaas.flycastrophe\"}", NULL);

    /* 3. Match by folder name (no "id" in pak.json, no .pakrat-commit) for
       all three Leaf 1.0 built-in emulators. */
    add_content_pak(
        content_primary, "Flycastrophe.pak",
        "{\"name\":\"Flycastrophe\",\"platform\":\"mlp1\","
        "\"pak_version\":\"1.0.0\",\"provides\":{\"schema\":1,\"systems\":[],"
        "\"system_extensions\":[{\"system_id\":\"DC\",\"add_alternate_cores\":[\"left_fly_dir\"]}],"
        "\"cores\":[{\"id\":\"left_fly_dir\",\"display_name\":\"Left Fly Dir\",\"type\":\"path\","
        "\"path\":\"scripts/missing.sh\",\"supports_menu\":false,"
        "\"supports_savestate\":false,\"supports_disk_control\":false}]}}",
        NULL, NULL);
    add_content_pak(
        content_primary, "DSperate.pak",
        "{\"name\":\"DSperate\",\"platform\":\"mlp1\","
        "\"pak_version\":\"3.0.5\",\"provides\":{\"schema\":1,\"systems\":[],"
        "\"system_extensions\":[{\"system_id\":\"DC\",\"add_alternate_cores\":[\"left_ds_dir\"]}],"
        "\"cores\":[{\"id\":\"left_ds_dir\",\"display_name\":\"Left DS Dir\",\"type\":\"path\","
        "\"path\":\"scripts/missing.sh\",\"supports_menu\":false,"
        "\"supports_savestate\":false,\"supports_disk_control\":false}]}}",
        NULL, NULL);
    add_content_pak(
        content_primary, "Yabadabadoo.pak",
        "{\"name\":\"Yabadabadoo\",\"platform\":\"mlp1\","
        "\"pak_version\":\"1.0.0\",\"provides\":{\"schema\":1,\"systems\":[],"
        "\"system_extensions\":[{\"system_id\":\"DC\",\"add_alternate_cores\":[\"left_yab_dir\"]}],"
        "\"cores\":[{\"id\":\"left_yab_dir\",\"display_name\":\"Left Yab Dir\",\"type\":\"path\","
        "\"path\":\"scripts/missing.sh\",\"supports_menu\":false,"
        "\"supports_savestate\":false,\"supports_disk_control\":false}]}}",
        NULL, NULL);

    /* 4. Unrelated content pak that must stay. */
    add_content_pak(
        content_primary, "KeepCore.pak",
        "{\"id\":\"org.example.keepcore\",\"name\":\"Keep Core\",\"platform\":\"mlp1\","
        "\"pak_version\":\"1.0.0\",\"provides\":{\"schema\":1,\"systems\":[],"
        "\"system_extensions\":[{\"system_id\":\"DC\",\"add_alternate_cores\":[\"keep_core\"]}],"
        "\"cores\":[{\"id\":\"keep_core\",\"display_name\":\"Keep Core\",\"type\":\"path\","
        "\"path\":\"scripts/run.sh\",\"supports_menu\":false,"
        "\"supports_savestate\":false,\"supports_disk_control\":false}]}}",
        "{\"schema\":1,\"store_id\":\"org.example.keepcore\"}",
        "scripts/run.sh");

    setenv("SDCARD_PATHS", content_primary, 1);
    setenv("UMRK_PLATFORM_PATH", platform_dir, 1);
    setenv("UMRK_INTERNAL_DATA_PATH", internal_dir, 1);

    char generation[128] = "";
    char reason[64] = "";
    assert(jw_discovery_catalog_refresh(content_primary, false,
                                        generation, sizeof(generation),
                                        reason, sizeof(reason)) == 0);
    assert(generation[0] != '\0');

    /* Verify stamp.json hashed only KeepCore.pak and none of the left-out paks. */
    snprintf(path, sizeof(path), "%s/catalog/%s/stamp.json",
             internal_dir, generation);
    char *stamp_text = read_text_file(path);
    cJSON *stamp = cJSON_Parse(stamp_text);
    free(stamp_text);
    assert(stamp);
    const cJSON *contributors = cJSON_GetObjectItemCaseSensitive(stamp, "contributors");
    assert(cJSON_IsArray(contributors) && cJSON_GetArraySize(contributors) == 1);
    const cJSON *only = cJSON_GetArrayItem(contributors, 0);
    const cJSON *prov = cJSON_GetObjectItemCaseSensitive(only, "provider");
    assert(cJSON_IsString(prov) && strcmp(prov->valuestring, "mlp1/KeepCore.pak") == 0);
    cJSON_Delete(stamp);

    /* The merged catalog keeps the unrelated pak's core and has none of the
       left-out ones. Read as a file: the host build's board is "mac", so the
       catalog loader refuses a catalog made for mlp1. */
    snprintf(path, sizeof(path), "%s/catalog/%s/cores.json",
             internal_dir, generation);
    char *cores_text = read_text_file(path);
    assert(strstr(cores_text, "\"keep_core\"") != NULL);
    assert(strstr(cores_text, "\"left_") == NULL);
    free(cores_text);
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
    /* The same app made for xylem, as Pak Rat would install it. */
    add_pak("VideoXylem.pak",
            "{\"name\":\"Video\",\"platform\":\"mlp1-xylem\","
            "\"id\":\"org.umrk.videofromhell\"}",
            "{\"schema\":1,\"store_id\":\"org.umrk.videofromhell\"}");
    add_pak("ByRecord.pak", "{\"name\":\"Renamed\",\"platform\":\"mlp1\"}", NULL);
    add_pak("Flycastrophe.pak", "{\"name\":\"Flycastrophe\",\"platform\":\"mlp1\"}", NULL);
    add_pak("DSperate.pak", "{\"name\":\"DSperate\",\"platform\":\"mlp1\"}", NULL);
    add_pak("Yabadabadoo.pak", "{\"name\":\"Yabadabadoo\",\"platform\":\"mlp1\"}", NULL);
    /* New Card, copied by hand and as Pak Rat installed it on 0.14. */
    add_pak("NewCard.pak", "{\"name\":\"New Card\",\"platform\":\"mlp1\"}", NULL);
    add_pak("NewCardByMarker.pak", "{\"name\":\"New Card\",\"platform\":\"mlp1\"}",
            "{\"schema\":1,\"store_id\":\"org.umrk.newcard\"}");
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
    assert(listed_on_board("Xylem.pak") == 1);
    assert(listed_on_board("PortMasterXylem.pak") == 1);
    assert(listed("PortMaster.pak") == 0);
    assert(listed("ById.pak") == 0);
    assert(listed("ByMarker.pak") == 0);
    assert(listed_on_board("VideoXylem.pak") == 1);
    assert(listed("ByRecord.pak") == 0);
    assert(listed("Flycastrophe.pak") == 0);
    assert(listed("DSperate.pak") == 0);
    assert(listed("Yabadabadoo.pak") == 0);
    assert(listed("NewCard.pak") == 0);
    assert(listed("NewCardByMarker.pak") == 0);
    assert(scalar("SELECT COUNT(*) FROM apps") == 5);

    jw_db_close(g_db);

    test_left_out_content_paks();

    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", g_root);
    assert(system(cmd) == 0);
    printf("app_targets_test (xylem): ok\n");
    return 0;
}

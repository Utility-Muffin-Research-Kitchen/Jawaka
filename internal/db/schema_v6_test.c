#include "internal/db/db.h"

#include <limits.h>
#include <sqlite3.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#ifndef JW_SCHEMA_SQL_PATH
#define JW_SCHEMA_SQL_PATH "internal/db/schema.sql"
#endif

static void fail(sqlite3 *db, const char *message) {
    fprintf(stderr, "schema-v6-test: %s%s%s\n", message,
            db ? ": " : "", db ? sqlite3_errmsg(db) : "");
    exit(1);
}

static void exec_ok(sqlite3 *db, const char *sql) {
    char *error = NULL;
    if (sqlite3_exec(db, sql, NULL, NULL, &error) != SQLITE_OK) {
        fprintf(stderr, "schema-v6-test SQL: %s\n", error ? error : "unknown");
        sqlite3_free(error);
        exit(1);
    }
}

static long long scalar(sqlite3 *db, const char *sql) {
    sqlite3_stmt *stmt = NULL;
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, NULL) != SQLITE_OK ||
        sqlite3_step(stmt) != SQLITE_ROW) {
        fail(db, sql);
    }
    long long value = sqlite3_column_int64(stmt, 0);
    sqlite3_finalize(stmt);
    return value;
}

static unsigned char *read_file_bytes(const char *path, size_t *out_len) {
    FILE *fp = fopen(path, "rb");
    if (!fp) fail(NULL, path);
    if (fseek(fp, 0, SEEK_END) != 0) fail(NULL, "fseek end");
    long sz = ftell(fp);
    if (sz < 0) fail(NULL, "ftell");
    if (fseek(fp, 0, SEEK_SET) != 0) fail(NULL, "fseek set");
    size_t len = (size_t)sz;
    unsigned char *buf = malloc(len > 0 ? len : 1u);
    if (!buf) fail(NULL, "malloc");
    if (len > 0 && fread(buf, 1, len, fp) != len) fail(NULL, "fread");
    fclose(fp);
    *out_len = len;
    return buf;
}

static void write_file_bytes(const char *path, const void *data, size_t len) {
    FILE *fp = fopen(path, "wb");
    if (!fp) fail(NULL, path);
    if (len > 0 && fwrite(data, 1, len, fp) != len) fail(NULL, "fwrite");
    if (fclose(fp) != 0) fail(NULL, "fclose");
}

static bool files_match(const char *path, const unsigned char *want, size_t want_len) {
    size_t got_len = 0;
    unsigned char *got = read_file_bytes(path, &got_len);
    bool same = got_len == want_len && (want_len == 0 || memcmp(got, want, want_len) == 0);
    free(got);
    return same;
}

static void join_path(char *out, size_t out_size, const char *dir, const char *name) {
    int n = snprintf(out, out_size, "%s/%s", dir, name);
    if (n < 0 || (size_t)n >= out_size) fail(NULL, "path overflow");
}

static void append_path(char *out, size_t out_size, const char *base, const char *suffix) {
    int n = snprintf(out, out_size, "%s%s", base, suffix);
    if (n < 0 || (size_t)n >= out_size) fail(NULL, "path overflow");
}

static void format_slot(char *out, size_t out_size, const char *base, int n) {
    int len = n == 1
        ? snprintf(out, out_size, "%s.pre-1.0", base)
        : snprintf(out, out_size, "%s.pre-1.0.%d", base, n);
    if (len < 0 || (size_t)len >= out_size) fail(NULL, "slot path overflow");
}

/* Released Jawakas refuse any user_version above 6, so additive tables must
   never raise it. */
static int reject_version_change(void *context, int action, const char *name,
                                 const char *value, const char *database,
                                 const char *trigger) {
    (void)context;
    (void)database;
    (void)trigger;
    return action == SQLITE_PRAGMA && name && value && strcmp(name, "user_version") == 0
        ? SQLITE_DENY : SQLITE_OK;
}

static void create_version_db(const char *path, int version) {
    unlink(path);
    sqlite3 *db = NULL;
    if (sqlite3_open(path, &db) != SQLITE_OK) fail(db, "create_version_db open");
    char sql[128];
    snprintf(sql, sizeof(sql),
             "CREATE TABLE keep(x INTEGER); INSERT INTO keep VALUES(42); PRAGMA user_version=%d;",
             version);
    exec_ok(db, sql);
    sqlite3_close(db);
}

/* Build a version 6 database with apps and pakrat_installs, omitting at most
   one of the four required columns. */
static void create_v6_with_missing_column(const char *path, const char *omit) {
    unlink(path);
    sqlite3 *db = NULL;
    if (sqlite3_open(path, &db) != SQLITE_OK) fail(db, "v6 partial open");
    bool has_min_leaf = !omit || strcmp(omit, "apps.min_leaf_version") != 0;
    bool has_token = !omit || strcmp(omit, "pakrat_installs.commit_token") != 0;
    bool has_source = !omit || strcmp(omit, "pakrat_installs.source_id") != 0;
    bool has_kind = !omit || strcmp(omit, "pakrat_installs.kind") != 0;

    char sql[1024];
    int n = snprintf(sql, sizeof(sql),
        "PRAGMA user_version=6;"
        "CREATE TABLE apps("
        "id INTEGER PRIMARY KEY,pak_dir TEXT NOT NULL UNIQUE,"
        "name TEXT NOT NULL,icon TEXT,platform TEXT,pak_version TEXT,"
        "min_jawaka_version TEXT%s);"
        "CREATE TABLE pakrat_installs("
        "store_id TEXT PRIMARY KEY,version TEXT NOT NULL,"
        "platform TEXT NOT NULL%s,install_path TEXT NOT NULL,"
        "artifact_sha256 TEXT NOT NULL,installed_at TEXT NOT NULL%s%s);",
        has_min_leaf ? ",min_leaf_version TEXT" : "",
        has_source ? ",source_id TEXT NOT NULL DEFAULT 'primary'" : "",
        has_token ? ",commit_token TEXT" : "",
        has_kind ? ",kind TEXT NOT NULL DEFAULT 'app' CHECK(kind IN ('app','theme'))" : "");
    if (n < 0 || (size_t)n >= sizeof(sql)) fail(db, "partial sql overflow");
    exec_ok(db, sql);
    sqlite3_close(db);
}

static void check_fresh_library(void) {
    char fresh[] = "/tmp/jawaka-schema-fresh.XXXXXX";
    int fd = mkstemp(fresh);
    if (fd < 0) fail(NULL, "fresh mkstemp");
    close(fd);
    unlink(fresh);

    sqlite3 *db = NULL;
    if (jw_db_open(fresh, &db) != 0 || jw_db_apply_schema(db) != 0 ||
        scalar(db, "PRAGMA user_version") != 6 ||
        scalar(db, "SELECT COUNT(*) FROM pragma_table_info('games') "
                   "WHERE name IN ('source_id','rom_relpath','image_root_kind',"
                   "'image_relpath')") != 4 ||
        scalar(db, "SELECT COUNT(*) FROM pragma_table_info('apps') "
                   "WHERE name='min_leaf_version'") != 1) {
        fail(db, "fresh v6 schema");
    }
    if (scalar(db, "SELECT COUNT(*) FROM pragma_table_info('hidden_roms') "
                   "WHERE name IN ('source_id','rom_relpath','member') "
                   "AND \"notnull\"=1 AND pk>0") != 3) {
        fail(db, "fresh visibility schema");
    }
    if (scalar(db, "SELECT COUNT(*) FROM pragma_table_info('pakrat_installs') "
                   "WHERE name='commit_token' AND \"notnull\"=0") != 1 ||
        scalar(db, "SELECT COUNT(*) FROM pragma_table_info('pakrat_installs') "
                   "WHERE name='source_id' AND \"notnull\"=1") != 1 ||
        scalar(db, "SELECT COUNT(*) FROM pragma_table_info('pakrat_installs') "
                   "WHERE name='kind' AND \"notnull\"=1") != 1 ||
        scalar(db, "SELECT COUNT(*) FROM sqlite_master WHERE type='table' "
                   "AND name IN ('pakrat_service_metadata',"
                   "'pakrat_pending_uninstalls')") != 2) {
        fail(db, "fresh pakrat schema");
    }
    if (scalar(db, "SELECT COUNT(*) FROM sqlite_master WHERE type='table' "
                   "AND name IN ('library_relocation_ops',"
                   "'library_relocation_items','library_cards','hidden_roms')") != 4 ||
        scalar(db, "SELECT COUNT(*) FROM sqlite_master WHERE type='index' "
                   "AND name='library_cards_one_live'") != 1) {
        fail(db, "fresh additive tables");
    }

    /* library_cards enforces unique card_key and at most one live owner. */
    exec_ok(db, "INSERT INTO library_cards(card_key,is_live,last_seen) VALUES"
                "('fat:aaaa0001',1,1),('fat:aaaa0002',0,1),('fat:aaaa0003',0,1);");
    if (sqlite3_exec(db, "UPDATE library_cards SET is_live=1 WHERE card_key='fat:aaaa0002';",
                     NULL, NULL, NULL) != SQLITE_CONSTRAINT ||
        sqlite3_exec(db, "INSERT INTO library_cards(card_key,last_seen) VALUES('fat:aaaa0001',2);",
                     NULL, NULL, NULL) != SQLITE_CONSTRAINT) {
        fail(db, "library_cards constraints failed");
    }

    /* Pak Rat install_path derives kind. */
    if (jw_db_pakrat_upsert_install_db(
            db, "neon-nights", "1.0.0", "any", "primary", "Themes/neon-nights",
            "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
            NULL, NULL) != 0 ||
        jw_db_pakrat_upsert_install_db(
            db, "org.umrk.app", "1.0.0", "mlp1", "primary", "mlp1/App.pak",
            "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
            NULL, NULL) != 0 ||
        scalar(db, "SELECT COUNT(*) FROM pakrat_installs WHERE "
                   "(store_id='neon-nights' AND kind='theme') OR "
                   "(store_id='org.umrk.app' AND kind='app')") != 2) {
        fail(db, "fresh pakrat kind column");
    }

    /* Source-scoped prune retains unscanned sources and preserves game ids. */
    if (jw_db_scan_begin(db) != 0 ||
        jw_db_insert_game_stable(db, "NES", "second", "secondary_sd",
            "NES/game.zip", "/roms/Roms/NES/game.zip",
            "images", "NES/game.png", "/roms/Images/NES/game.png") != 0 ||
        jw_db_insert_game_stable(db, "NES", "primary", "primary",
            "NES/primary.zip", "Roms/NES/primary.zip", NULL, NULL, NULL) != 0 ||
        jw_db_scan_source_complete(db, "primary") != 0 ||
        jw_db_scan_prune(db) != 0) {
        fail(db, "source-scoped prune setup");
    }
    long long sec_id = scalar(db, "SELECT id FROM games WHERE source_id='secondary_sd'");
    if (scalar(db, "SELECT COUNT(*) FROM games WHERE source_id='secondary_sd'") != 1 ||
        scalar(db, "SELECT COUNT(*) FROM games WHERE source_id='primary'") != 1 ||
        jw_db_record_play_by_id(fresh, (int)sec_id, 15) != 0 ||
        scalar(db, "SELECT playtime_s FROM games WHERE id=(SELECT id FROM games WHERE source_id='secondary_sd')") != 15) {
        fail(db, "id-based play accounting");
    }
    if (jw_db_scan_begin(db) != 0 ||
        jw_db_scan_source_complete(db, "primary") != 0 ||
        jw_db_scan_prune(db) != 0 ||
        scalar(db, "SELECT COUNT(*) FROM games WHERE source_id='primary'") != 0 ||
        scalar(db, "SELECT COUNT(*) FROM games WHERE source_id='secondary_sd'") != 1) {
        fail(db, "completed source was not pruned");
    }

    jw_db_close(db);
    unlink(fresh);
}

static void check_complete_v6_no_write_and_readonly(void) {
    char dir[] = "/tmp/jawaka-schema-v6-nowrite.XXXXXX";
    if (!mkdtemp(dir)) fail(NULL, "nowrite mkdtemp");
    char path[PATH_MAX];
    join_path(path, sizeof(path), dir, "library.db");

    sqlite3 *db = NULL;
    if (jw_db_open(path, &db) != 0 || jw_db_apply_schema(db) != 0) {
        fail(db, "complete v6 create");
    }
    if (jw_db_scan_begin(db) != 0 ||
        jw_db_insert_game(db, "GB", "Visible", "Roms/GB/Visible.gb", NULL) != 0 ||
        jw_db_insert_game(db, "GB", "Hidden", "Roms/GB/Hidden.gb", NULL) != 0 ||
        jw_db_scan_prune(db) != 0) {
        fail(db, "complete v6 seed");
    }
    exec_ok(db, "INSERT INTO hidden_roms VALUES('primary','GB/Hidden.gb','');");
    jw_db_close(db);

    size_t len_before = 0;
    unsigned char *before = read_file_bytes(path, &len_before);

    /* Open and apply schema twice: file bytes must not change. */
    for (int pass = 0; pass < 2; pass++) {
        if (jw_db_open(path, &db) != 0) fail(db, "complete v6 reopen");
        sqlite3_set_authorizer(db, reject_version_change, NULL);
        if (jw_db_apply_schema(db) != 0 || scalar(db, "PRAGMA user_version") != 6) {
            fail(db, "complete v6 apply_schema");
        }
        sqlite3_set_authorizer(db, NULL, NULL);
        jw_db_close(db);
        if (!files_match(path, before, len_before)) {
            fail(NULL, "complete v6 open wrote to the file");
        }
    }

    /* Read-only complete v6 library still opens and browses. */
    if (chmod(path, 0444) != 0 || chmod(dir, 0555) != 0) fail(NULL, "chmod ro");
    if (access(path, W_OK) == 0) {
        puts("schema-v6-test: read-only checks skipped for a privileged user");
    } else {
        jw_system_entry systems[4];
        jw_game_entry games[4];
        int count = 0, hidden = 0;
        if (jw_db_list_systems(path, systems, 4, &count) != 0 || count != 1 ||
            jw_db_list_games_for_system(path, "GB", games, 4, &count) != 0 || count != 1 ||
            jw_db_is_rom_hidden(path, "primary", "GB/Hidden.gb", "", &hidden) != 0 || !hidden ||
            jw_db_set_rom_hidden(path, "primary", "GB/Visible.gb", "", 1) != JW_DB_RC_READONLY) {
            fail(NULL, "read-only complete v6 library failed to browse");
        }
    }
    if (chmod(dir, 0755) != 0 || chmod(path, 0644) != 0) fail(NULL, "chmod rw");

    /* A v6 library with required columns but missing an additive table gains
       the table without changing user_version. */
    if (jw_db_open(path, &db) != 0) fail(db, "reopen for additive check");
    exec_ok(db, "DROP TABLE hidden_roms; DROP TABLE library_cards;");
    sqlite3_set_authorizer(db, reject_version_change, NULL);
    if (jw_db_apply_schema(db) != 0 ||
        scalar(db, "PRAGMA user_version") != 6 ||
        scalar(db, "SELECT COUNT(*) FROM main.sqlite_master WHERE type='table' "
                   "AND name IN ('hidden_roms','library_cards')") != 2) {
        fail(db, "additive tables were not added at v6");
    }
    sqlite3_set_authorizer(db, NULL, NULL);
    jw_db_close(db);

    free(before);
    unlink(path);
    rmdir(dir);
}

static void check_refused_versions_untouched(void) {
    static const int refused[] = { 1, 2, 3, 4, 5, 7, 8 };
    char dir[] = "/tmp/jawaka-schema-refused.XXXXXX";
    if (!mkdtemp(dir)) fail(NULL, "refused mkdtemp");
    char path[PATH_MAX];
    join_path(path, sizeof(path), dir, "library.db");

    for (size_t i = 0; i < sizeof(refused) / sizeof(refused[0]); i++) {
        create_version_db(path, refused[i]);
        size_t len_before = 0;
        unsigned char *before = read_file_bytes(path, &len_before);

        sqlite3 *db = NULL;
        if (jw_db_open(path, &db) != 0) fail(db, "refused version open");
        if (jw_db_apply_schema(db) != -1) fail(db, "non-0/non-6 version was accepted");
        jw_db_close(db);

        if (!files_match(path, before, len_before)) {
            fail(NULL, "refused version file was modified");
        }
        free(before);
        unlink(path);
    }
    rmdir(dir);
}

static void check_set_aside_old_cases(void) {
    char dir[] = "/tmp/jawaka-schema-old.XXXXXX";
    if (!mkdtemp(dir)) fail(NULL, "old cases mkdtemp");
    char path[PATH_MAX];
    char moved[PATH_MAX];
    char want[PATH_MAX];
    join_path(path, sizeof(path), dir, "library.db");
    format_slot(want, sizeof(want), path, 1);

    /* Old: user_version 1..5. */
    for (int v = 1; v <= 5; v++) {
        create_version_db(path, v);
        size_t len = 0;
        unsigned char *bytes = read_file_bytes(path, &len);
        if (!jw_db_is_old(path)) fail(NULL, "v1..5 not detected as old");
        if (jw_db_set_aside_old(path, moved, sizeof(moved)) != 1 ||
            strcmp(moved, want) != 0 ||
            access(path, F_OK) == 0 ||
            !files_match(want, bytes, len)) {
            fail(NULL, "v1..5 set_aside failed");
        }
        free(bytes);
        unlink(want);
    }

    /* Old: user_version 6 missing any of the four required columns. */
    static const char *const missing_cols[] = {
        "apps.min_leaf_version",
        "pakrat_installs.commit_token",
        "pakrat_installs.source_id",
        "pakrat_installs.kind",
    };
    for (size_t i = 0; i < sizeof(missing_cols) / sizeof(missing_cols[0]); i++) {
        create_v6_with_missing_column(path, missing_cols[i]);
        size_t len = 0;
        unsigned char *bytes = read_file_bytes(path, &len);
        if (!jw_db_is_old(path)) fail(NULL, missing_cols[i]);
        if (jw_db_set_aside_old(path, moved, sizeof(moved)) != 1 ||
            strcmp(moved, want) != 0 ||
            access(path, F_OK) == 0 ||
            !files_match(want, bytes, len)) {
            fail(NULL, "partial v6 set_aside failed");
        }
        free(bytes);
        unlink(want);
    }

    /* Not old: missing file (must not be created). */
    unlink(path);
    snprintf(moved, sizeof(moved), "stale");
    if (jw_db_is_old(path) ||
        jw_db_set_aside_old(path, moved, sizeof(moved)) != 0 ||
        moved[0] != '\0' ||
        access(path, F_OK) == 0) {
        fail(NULL, "missing file treated as old or created");
    }

    /* Not old: empty file. */
    write_file_bytes(path, "", 0);
    if (jw_db_is_old(path) ||
        jw_db_set_aside_old(path, moved, sizeof(moved)) != 0 ||
        moved[0] != '\0' ||
        access(path, F_OK) != 0 ||
        access(want, F_OK) == 0) {
        fail(NULL, "empty file treated as old");
    }
    unlink(path);

    /* Not old: version 0, version 7, version 8. */
    static const int not_old_versions[] = { 0, 7, 8 };
    for (size_t i = 0; i < sizeof(not_old_versions) / sizeof(not_old_versions[0]); i++) {
        create_version_db(path, not_old_versions[i]);
        size_t len = 0;
        unsigned char *bytes = read_file_bytes(path, &len);
        if (jw_db_is_old(path) ||
            jw_db_set_aside_old(path, moved, sizeof(moved)) != 0 ||
            moved[0] != '\0' ||
            access(want, F_OK) == 0 ||
            !files_match(path, bytes, len)) {
            fail(NULL, "version 0/7+ treated as old");
        }
        free(bytes);
        unlink(path);
    }

    /* Not old: complete version 6. */
    create_v6_with_missing_column(path, NULL);
    {
        size_t len = 0;
        unsigned char *bytes = read_file_bytes(path, &len);
        if (jw_db_is_old(path) ||
            jw_db_set_aside_old(path, moved, sizeof(moved)) != 0 ||
            moved[0] != '\0' ||
            access(want, F_OK) == 0 ||
            !files_match(path, bytes, len)) {
            fail(NULL, "complete v6 treated as old");
        }
        free(bytes);
        unlink(path);
    }

    /* Not old: file that is not a database. */
    {
        const char *text = "this is not an sqlite database\n";
        write_file_bytes(path, text, strlen(text));
        if (jw_db_is_old(path) ||
            jw_db_set_aside_old(path, moved, sizeof(moved)) != 0 ||
            moved[0] != '\0' ||
            access(want, F_OK) == 0 ||
            !files_match(path, (const unsigned char *)text, strlen(text))) {
            fail(NULL, "non-database file treated as old");
        }
        unlink(path);
    }

    /* Not old: busy database. */
    {
        create_version_db(path, 5);
        sqlite3 *holder = NULL;
        if (sqlite3_open(path, &holder) != SQLITE_OK) fail(holder, "busy open");
        exec_ok(holder, "PRAGMA locking_mode=EXCLUSIVE; BEGIN EXCLUSIVE; UPDATE keep SET x=99;");
        if (jw_db_is_old(path) ||
            jw_db_set_aside_old(path, moved, sizeof(moved)) != 0 ||
            moved[0] != '\0' ||
            access(want, F_OK) == 0) {
            fail(holder, "busy database treated as old");
        }
        exec_ok(holder, "ROLLBACK;");
        sqlite3_close(holder);
        unlink(path);
    }

    /* Not old: unreadable file. */
    {
        create_version_db(path, 5);
        if (chmod(path, 0000) != 0) fail(NULL, "chmod 0000");
        if (access(path, R_OK) == 0) {
            puts("schema-v6-test: unreadable-file check skipped for a privileged user");
        } else if (jw_db_is_old(path) ||
                   jw_db_set_aside_old(path, moved, sizeof(moved)) != 0 ||
                   moved[0] != '\0' ||
                   access(want, F_OK) == 0) {
            fail(NULL, "unreadable file treated as old");
        }
        if (chmod(path, 0644) != 0) fail(NULL, "chmod 0644");
        unlink(path);
    }

    rmdir(dir);
}

static void check_name_counter_and_buffer(void) {
    char dir[] = "/tmp/jawaka-schema-counter.XXXXXX";
    if (!mkdtemp(dir)) fail(NULL, "counter mkdtemp");
    char path[PATH_MAX];
    char moved[PATH_MAX];
    char slot[PATH_MAX];
    join_path(path, sizeof(path), dir, "library.db");

    /* First three renames: .pre-1.0, .pre-1.0.2, .pre-1.0.3. */
    for (int n = 1; n <= 3; n++) {
        create_version_db(path, n);
        size_t len = 0;
        unsigned char *bytes = read_file_bytes(path, &len);
        format_slot(slot, sizeof(slot), path, n);

        /* NULL moved_to works on slot 3. */
        int rc = (n == 3)
            ? jw_db_set_aside_old(path, NULL, 0)
            : jw_db_set_aside_old(path, moved, sizeof(moved));
        if (rc != 1 || (n != 3 && strcmp(moved, slot) != 0) ||
            access(path, F_OK) == 0 || !files_match(slot, bytes, len)) {
            fail(NULL, "counter rename failed");
        }
        free(bytes);
    }

    /* Undersized moved_to buffer fails without renaming. */
    create_version_db(path, 5);
    char tiny[8];
    if (jw_db_set_aside_old(path, tiny, sizeof(tiny)) != -1 ||
        tiny[0] != '\0' || access(path, F_OK) != 0) {
        fail(NULL, "undersized moved_to did not refuse before rename");
    }

    /* Fill .pre-1.0.4 .. .pre-1.0.99; next rename fails without replacing any. */
    for (int n = 4; n <= 99; n++) {
        format_slot(slot, sizeof(slot), path, n);
        write_file_bytes(slot, "keep", 4);
    }
    size_t orig_len = 0;
    unsigned char *orig = read_file_bytes(path, &orig_len);
    if (jw_db_set_aside_old(path, moved, sizeof(moved)) != -1 ||
        moved[0] != '\0' ||
        !files_match(path, orig, orig_len)) {
        fail(NULL, "exhausted counter did not fail cleanly");
    }
    for (int n = 4; n <= 99; n++) {
        format_slot(slot, sizeof(slot), path, n);
        if (!files_match(slot, (const unsigned char *)"keep", 4)) {
            fail(NULL, "exhausted counter overwrote an existing file");
        }
        unlink(slot);
    }
    free(orig);
    unlink(path);
    for (int n = 1; n <= 3; n++) {
        format_slot(slot, sizeof(slot), path, n);
        unlink(slot);
    }
    rmdir(dir);
}

static void check_sidecars_and_unwritable_dir(void) {
    char dir[] = "/tmp/jawaka-schema-sidecars.XXXXXX";
    if (!mkdtemp(dir)) fail(NULL, "sidecars mkdtemp");
    char path[PATH_MAX];
    char moved[PATH_MAX];
    char src_j[PATH_MAX], src_w[PATH_MAX], src_s[PATH_MAX];
    char dst_base[PATH_MAX], dst_j[PATH_MAX], dst_w[PATH_MAX], dst_s[PATH_MAX];
    join_path(path, sizeof(path), dir, "library.db");
    append_path(src_j, sizeof(src_j), path, "-journal");
    append_path(src_w, sizeof(src_w), path, "-wal");
    append_path(src_s, sizeof(src_s), path, "-shm");

    /* Case 1: PERSIST journal (real SQLite -journal) plus a -wal. SQLite makes
       a -shm of its own when it reads a library that has a -wal, so only the
       -shm's move is checked here, not its bytes. */
    {
        sqlite3 *db = NULL;
        if (sqlite3_open(path, &db) != SQLITE_OK) fail(db, "persist open");
        exec_ok(db, "PRAGMA journal_mode=PERSIST; CREATE TABLE t(x); INSERT INTO t VALUES(1); PRAGMA user_version=5;");
        sqlite3_close(db);
        write_file_bytes(src_w, "wal-bytes", 9);
        write_file_bytes(src_s, "shm-bytes", 9);
        if (access(src_j, F_OK) != 0) fail(NULL, "expected persisted -journal");

        size_t db_len = 0, j_len = 0;
        unsigned char *db_bytes = read_file_bytes(path, &db_len);
        unsigned char *j_bytes = read_file_bytes(src_j, &j_len);

        format_slot(dst_base, sizeof(dst_base), path, 1);
        append_path(dst_j, sizeof(dst_j), dst_base, "-journal");
        append_path(dst_w, sizeof(dst_w), dst_base, "-wal");
        append_path(dst_s, sizeof(dst_s), dst_base, "-shm");

        if (jw_db_set_aside_old(path, moved, sizeof(moved)) != 1 ||
            strcmp(moved, dst_base) != 0 ||
            access(path, F_OK) == 0 || access(src_j, F_OK) == 0 ||
            access(src_w, F_OK) == 0 || access(src_s, F_OK) == 0 ||
            !files_match(dst_base, db_bytes, db_len) ||
            !files_match(dst_j, j_bytes, j_len) ||
            !files_match(dst_w, (const unsigned char *)"wal-bytes", 9) ||
            access(dst_s, F_OK) != 0) {
            fail(NULL, "sidecars did not move with the library");
        }
        free(db_bytes);
        free(j_bytes);
        unlink(dst_base);
        unlink(dst_j);
        unlink(dst_w);
        unlink(dst_s);
    }

    /* Case 2: real WAL database with persistent -wal and -shm, plus a pre-existing
       .pre-1.0-wal blocking slot 1 so slot 2 is chosen without overwriting it. */
    {
        sqlite3 *db = NULL;
        if (sqlite3_open(path, &db) != SQLITE_OK) fail(db, "wal open");
        exec_ok(db, "PRAGMA journal_mode=WAL; CREATE TABLE t(x); INSERT INTO t VALUES(2); PRAGMA user_version=4;");
        int persist = 1;
        if (sqlite3_file_control(db, "main", SQLITE_FCNTL_PERSIST_WAL, &persist) != SQLITE_OK) {
            fail(db, "SQLITE_FCNTL_PERSIST_WAL");
        }
        sqlite3_close(db);
        if (access(src_w, F_OK) != 0 || access(src_s, F_OK) != 0) {
            fail(NULL, "expected persisted -wal and -shm");
        }

        char blocker_wal[PATH_MAX];
        format_slot(dst_base, sizeof(dst_base), path, 1);
        append_path(blocker_wal, sizeof(blocker_wal), dst_base, "-wal");
        write_file_bytes(blocker_wal, "existing-wal", 12);

        format_slot(dst_base, sizeof(dst_base), path, 2);
        append_path(dst_w, sizeof(dst_w), dst_base, "-wal");
        append_path(dst_s, sizeof(dst_s), dst_base, "-shm");

        if (jw_db_set_aside_old(path, moved, sizeof(moved)) != 1 ||
            strcmp(moved, dst_base) != 0 ||
            access(path, F_OK) == 0 || access(src_w, F_OK) == 0 || access(src_s, F_OK) == 0 ||
            access(dst_base, F_OK) != 0 || access(dst_w, F_OK) != 0 || access(dst_s, F_OK) != 0 ||
            !files_match(blocker_wal, (const unsigned char *)"existing-wal", 12)) {
            fail(NULL, "WAL sidecar move or blocker avoidance failed");
        }
        unlink(blocker_wal);
        unlink(dst_base);
        unlink(dst_w);
        unlink(dst_s);
    }

    /* Case 3: unwritable folder. */
    {
        create_version_db(path, 5);
        write_file_bytes(src_w, "wal-ro", 6);
        write_file_bytes(src_s, "shm-ro", 6);
        if (chmod(dir, 0555) != 0) fail(NULL, "chmod dir 0555");
        if (access(dir, W_OK) == 0) {
            puts("schema-v6-test: unwritable-folder check skipped for a privileged user");
        } else {
            format_slot(dst_base, sizeof(dst_base), path, 1);
            if (!jw_db_is_old(path)) fail(NULL, "unwritable folder: old library not detected");
            if (jw_db_set_aside_old(path, moved, sizeof(moved)) != -1 ||
                moved[0] != '\0' ||
                access(path, F_OK) != 0 ||
                access(src_w, F_OK) != 0 ||
                access(src_s, F_OK) != 0 ||
                access(dst_base, F_OK) == 0) {
                fail(NULL, "unwritable folder: failed rename did not leave files intact");
            }
        }
        if (chmod(dir, 0755) != 0) fail(NULL, "chmod dir 0755");
        unlink(path);
        unlink(src_w);
        unlink(src_s);
    }

    rmdir(dir);
}

static bool text_eq_nullable(const unsigned char *a, const unsigned char *b) {
    if (!a && !b) return true;
    if (!a || !b) return false;
    return strcmp((const char *)a, (const char *)b) == 0;
}

static void compare_table_info(sqlite3 *code_db, sqlite3 *sql_db, const char *table) {
    char sql[256];
    int n = snprintf(sql, sizeof(sql), "PRAGMA table_info(\"%s\");", table);
    if (n < 0 || (size_t)n >= sizeof(sql)) fail(NULL, "table_info sql overflow");

    sqlite3_stmt *a = NULL, *b = NULL;
    if (sqlite3_prepare_v2(code_db, sql, -1, &a, NULL) != SQLITE_OK ||
        sqlite3_prepare_v2(sql_db, sql, -1, &b, NULL) != SQLITE_OK) {
        fail(code_db, "prepare table_info");
    }
    int cols = 0;
    for (;;) {
        int ra = sqlite3_step(a);
        int rb = sqlite3_step(b);
        if (ra != rb) {
            fprintf(stderr, "schema-v6-test: table %s column count differs\n", table);
            exit(1);
        }
        if (ra == SQLITE_DONE) break;
        if (ra != SQLITE_ROW) fail(code_db, "step table_info");
        if (sqlite3_column_int(a, 0) != sqlite3_column_int(b, 0) ||
            !text_eq_nullable(sqlite3_column_text(a, 1), sqlite3_column_text(b, 1)) ||
            !text_eq_nullable(sqlite3_column_text(a, 2), sqlite3_column_text(b, 2)) ||
            sqlite3_column_int(a, 3) != sqlite3_column_int(b, 3) ||
            !text_eq_nullable(sqlite3_column_text(a, 4), sqlite3_column_text(b, 4)) ||
            sqlite3_column_int(a, 5) != sqlite3_column_int(b, 5)) {
            fprintf(stderr, "schema-v6-test: table %s column %d differs between code and schema.sql\n",
                    table, cols);
            exit(1);
        }
        cols++;
    }
    sqlite3_finalize(a);
    sqlite3_finalize(b);
    if (cols == 0) {
        fprintf(stderr, "schema-v6-test: table %s had no columns\n", table);
        exit(1);
    }
}

static void compare_master_names(sqlite3 *code_db, sqlite3 *sql_db, const char *sql,
                                 const char *label, bool check_columns) {
    sqlite3_stmt *a = NULL, *b = NULL;
    if (sqlite3_prepare_v2(code_db, sql, -1, &a, NULL) != SQLITE_OK ||
        sqlite3_prepare_v2(sql_db, sql, -1, &b, NULL) != SQLITE_OK) {
        fail(code_db, label);
    }
    int count = 0;
    for (;;) {
        int ra = sqlite3_step(a);
        int rb = sqlite3_step(b);
        if (ra != rb) {
            fprintf(stderr, "schema-v6-test: %s count differs between code and schema.sql\n", label);
            exit(1);
        }
        if (ra == SQLITE_DONE) break;
        if (ra != SQLITE_ROW) fail(code_db, label);
        const unsigned char *na = sqlite3_column_text(a, 0);
        const unsigned char *nb = sqlite3_column_text(b, 0);
        if (!text_eq_nullable(na, nb) || !na) {
            fprintf(stderr, "schema-v6-test: %s mismatch: code=%s schema.sql=%s\n",
                    label, na ? (const char *)na : "(null)", nb ? (const char *)nb : "(null)");
            exit(1);
        }
        if (check_columns) {
            compare_table_info(code_db, sql_db, (const char *)na);
        }
        count++;
    }
    sqlite3_finalize(a);
    sqlite3_finalize(b);
    if (count == 0) {
        fprintf(stderr, "schema-v6-test: %s was empty\n", label);
        exit(1);
    }
}

static void check_schema_sql_parity(void) {
    size_t sql_len = 0;
    unsigned char *raw = read_file_bytes(JW_SCHEMA_SQL_PATH, &sql_len);
    char *schema_sql = malloc(sql_len + 1u);
    if (!schema_sql) fail(NULL, "schema.sql malloc");
    memcpy(schema_sql, raw, sql_len);
    schema_sql[sql_len] = '\0';
    free(raw);

    sqlite3 *code_db = NULL;
    sqlite3 *sql_db = NULL;
    if (jw_db_open(":memory:", &code_db) != 0 || jw_db_apply_schema(code_db) != 0) {
        fail(code_db, "code schema db");
    }
    if (sqlite3_open(":memory:", &sql_db) != SQLITE_OK) {
        fail(sql_db, "sql schema db");
    }
    exec_ok(sql_db, schema_sql);
    free(schema_sql);

    if (scalar(code_db, "PRAGMA user_version") != 6 ||
        scalar(sql_db, "PRAGMA user_version") != 6) {
        fail(NULL, "user_version mismatch between code and schema.sql");
    }

    compare_master_names(
        code_db, sql_db,
        "SELECT name FROM sqlite_master WHERE type='table' ORDER BY name;",
        "tables", true);
    compare_master_names(
        code_db, sql_db,
        "SELECT name FROM sqlite_master WHERE type='index' AND sql IS NOT NULL ORDER BY name;",
        "indexes", false);
    compare_master_names(
        code_db, sql_db,
        "SELECT name FROM sqlite_master WHERE type='trigger' ORDER BY name;",
        "triggers", false);

    jw_db_close(code_db);
    sqlite3_close(sql_db);
}

int main(void) {
    check_fresh_library();
    check_complete_v6_no_write_and_readonly();
    check_refused_versions_untouched();
    check_set_aside_old_cases();
    check_name_counter_and_buffer();
    check_sidecars_and_unwritable_dir();
    check_schema_sql_parity();
    puts("PASS schema-v6-test");
    return 0;
}

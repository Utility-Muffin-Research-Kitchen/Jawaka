#include "internal/db/db.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int failures;

static void expect(int ok, const char *what) {
    if (!ok) {
        fprintf(stderr, "rumble-settings-test: %s\n", what);
        failures++;
    }
}

/* A fresh database file per case, so no case sees another's keys. */
static void fresh_db(char *path, size_t size) {
    snprintf(path, size, "/tmp/jawaka-rumble-settings.XXXXXX");
    int fd = mkstemp(path);
    if (fd < 0) {
        perror("mkstemp");
        exit(1);
    }
    close(fd);
    unlink(path);
}

static void set(const char *db, const char *key, const char *value) {
    if (jw_db_set_setting(db, key, value) != 0) {
        fprintf(stderr, "rumble-settings-test: could not set %s\n", key);
        exit(1);
    }
}

static int has_key(const char *db, const char *key) {
    /* A missing key reads as an empty string, not as an error. */
    char v[16] = "";
    return jw_db_get_setting(db, key, v, sizeof(v)) == 0 && v[0];
}

static unsigned char *read_all(const char *path, size_t *out_len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    long sz = ftell(f);
    if (sz < 0 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return NULL;
    }
    unsigned char *buf = malloc((size_t)sz + 1u);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    if (sz > 0 && fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        free(buf);
        fclose(f);
        return NULL;
    }
    fclose(f);
    *out_len = (size_t)sz;
    return buf;
}

static void check(const char *db, int ui, int game, int strength, const char *name) {
    jw_rumble_settings rs;
    char what[160];
    snprintf(what, sizeof(what), "%s: load failed", name);
    expect(jw_db_load_rumble_settings(db, &rs) == 0, what);
    snprintf(what, sizeof(what), "%s: ui %d, want %d", name, rs.ui, ui);
    expect(rs.ui == ui, what);
    snprintf(what, sizeof(what), "%s: game %d, want %d", name, rs.game, game);
    expect(rs.game == game, what);
    snprintf(what, sizeof(what), "%s: strength %d, want %d", name, rs.strength, strength);
    expect(rs.strength == strength, what);
}

int main(void) {
    char db[64];

    expect(sqlite3_config(SQLITE_CONFIG_URI, 1) == SQLITE_OK, "enable URI mode");

    /* A new card: UI rumble off, game rumble on, default strength, no write on load. */
    fresh_db(db, sizeof(db));
    set(db, "theme_name", "default");
    size_t before_len = 0, after_len = 0;
    unsigned char *before = read_all(db, &before_len);
    expect(before != NULL && before_len > 0, "fresh: read db before load");
    check(db, 0, 1, JW_RUMBLE_DEFAULT_STRENGTH, "fresh");
    unsigned char *after = read_all(db, &after_len);
    expect(after != NULL && before_len == after_len &&
           memcmp(before, after, before_len) == 0,
           "fresh: load did not write to database");
    free(before);
    free(after);
    expect(!has_key(db, "rumble_ui") && !has_key(db, "rumble_game") &&
           !has_key(db, "rumble_strength"),
           "fresh: load did not store default keys");

    /* Read-only database without rumble keys still loads defaults. */
    char readonly[128];
    snprintf(readonly, sizeof(readonly), "file:%s?mode=ro", db);
    check(readonly, 0, 1, JW_RUMBLE_DEFAULT_STRENGTH, "readonly defaults");
    unlink(db);

    /* Explicit keys are read as stored. */
    fresh_db(db, sizeof(db));
    set(db, "rumble_ui", "1");
    set(db, "rumble_game", "0");
    set(db, "rumble_strength", "40");
    check(db, 1, 0, 40, "explicit keys");
    unlink(db);

    /* Partial keys fall back to defaults for missing ones. */
    fresh_db(db, sizeof(db));
    set(db, "rumble_ui", "1");
    check(db, 1, 1, JW_RUMBLE_DEFAULT_STRENGTH, "only ui key");
    unlink(db);

    fresh_db(db, sizeof(db));
    set(db, "rumble_game", "0");
    check(db, 0, 0, JW_RUMBLE_DEFAULT_STRENGTH, "only game key");
    unlink(db);

    /* Unused old keys are ignored and not rewritten. */
    fresh_db(db, sizeof(db));
    set(db, "rumble_enabled", "0");
    set(db, "rumble_nav", "1");
    check(db, 0, 1, JW_RUMBLE_DEFAULT_STRENGTH, "unused old keys ignored");
    expect(!has_key(db, "rumble_ui") && !has_key(db, "rumble_game"),
           "unused old keys: load did not write new keys");
    unlink(db);

    /* Strength is clamped to 0-100. */
    fresh_db(db, sizeof(db));
    set(db, "rumble_strength", "150");
    check(db, 0, 1, 100, "strength above range");
    set(db, "rumble_strength", "-5");
    check(db, 0, 1, 0, "strength below range");
    unlink(db);

    if (failures) return 1;
    puts("PASS rumble-settings-test: defaults, no-write load, readonly, "
         "explicit and partial keys, unused keys ignored, strength clamp");
    return 0;
}

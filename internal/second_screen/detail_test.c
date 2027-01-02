/* What the launcher reads ahead for the second screen (detail.c), against a
   library of its own. Any host. */
#include "internal/second_screen/detail.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static void nap(int ms) {
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}

static jw_second_detail_key game_key(int id) {
    jw_second_detail_key key = { .game_id = id };
    return key;
}

static jw_second_detail_key system_key(const char *code) {
    jw_second_detail_key key = { .game_id = 0 };
    snprintf(key.system, sizeof(key.system), "%s", code);
    return key;
}

/* Until it has been read, and not only once more. */
static jw_second_detail wait_read(jw_second_detail_key key) {
    jw_second_detail detail;
    for (int i = 0; i < 500 && jw_second_detail_pending(&key); i++) nap(10);
    assert(!jw_second_detail_pending(&key) && jw_second_detail_get(&key, &detail));
    return detail;
}

static int game_id(const char *path, const char *rom) {
    jw_game_entry game;
    assert(jw_db_get_game_by_rom_path(path, rom, &game) == 0);
    return game.id;
}

static void tell(const char *path, const char *rom, const char *genre) {
    jw_game_meta meta;
    memset(&meta, 0, sizeof(meta));
    snprintf(meta.genre, sizeof(meta.genre), "%s", genre);
    assert(jw_db_set_game_meta(path, rom, &meta) == 0);
}

int main(void) {
    char path[] = "/tmp/jawaka-second-detail.XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    close(fd);
    unlink(path);

    const char *const roms[] = { "Roms/GBA/One.gba", "Roms/GBA/Two.gba", "Roms/FC/Three.nes" };
    sqlite3 *db = NULL;
    assert(jw_db_open(path, &db) == 0 && jw_db_apply_schema(db) == 0);
    assert(jw_db_scan_begin(db) == 0);
    assert(jw_db_insert_game(db, "GBA", "One", roms[0], NULL) == 0);
    assert(jw_db_insert_game(db, "GBA", "Two", roms[1], NULL) == 0);
    assert(jw_db_insert_game(db, "FC", "Three", roms[2], NULL) == 0);
    jw_db_close(db);
    tell(path, roms[0], "Puzzle");
    tell(path, roms[1], "Racing");
    jw_second_detail_key one = game_key(game_id(path, roms[0]));
    jw_second_detail_key two = game_key(game_id(path, roms[1]));
    jw_second_detail_key three = game_key(game_id(path, roms[2]));
    jw_second_detail_key gba = system_key("GBA"), fc = system_key("FC");

    /* Not started: nothing is wanted, read or waited for. */
    jw_second_detail detail;
    jw_second_detail_want(&one, 1, 1);
    assert(!jw_second_detail_get(&one, &detail) && !jw_second_detail_pending(&one));
    assert(!jw_second_detail_start(NULL) && !jw_second_detail_start(""));

    /* What is wanted is read, whether highlighted or only near it. */
    assert(jw_second_detail_start(path));
    jw_second_detail_want((jw_second_detail_key[]){ one, two, gba }, 3, 1);
    assert(strcmp(wait_read(one).meta.genre, "Puzzle") == 0);
    assert(strcmp(wait_read(two).meta.genre, "Racing") == 0);
    assert(wait_read(gba).stats.game_count == 2);
    assert(!jw_second_detail_get(&three, &detail) && !jw_second_detail_pending(&three));

    /* The highlight moves on: what is still wanted is still known, at once,
       and the rest is forgotten. */
    jw_second_detail_want((jw_second_detail_key[]){ two, three, fc }, 3, 1);
    assert(jw_second_detail_get(&two, &detail) && !jw_second_detail_pending(&two));
    assert(strcmp(detail.meta.genre, "Racing") == 0);
    assert(!jw_second_detail_get(&one, &detail) && !jw_second_detail_get(&gba, &detail));
    /* Nothing is known of this one, and that is an answer too. */
    assert(wait_read(three).meta.genre[0] == '\0');
    assert(wait_read(fc).stats.game_count == 1);

    /* The library changed, and nothing says so yet: the answer stands. Then
       it does: the older answer until the newer one is read. */
    tell(path, roms[1], "Sports");
    jw_second_detail_want((jw_second_detail_key[]){ two, three, fc }, 3, 1);
    assert(!jw_second_detail_pending(&two));
    assert(strcmp(wait_read(two).meta.genre, "Racing") == 0);
    jw_second_detail_want((jw_second_detail_key[]){ two, three, fc }, 3, 2);
    assert(jw_second_detail_get(&two, &detail));
    assert(strcmp(wait_read(two).meta.genre, "Sports") == 0);

    /* The same one twice is read once, and then the thread rests. */
    jw_second_detail_want((jw_second_detail_key[]){ one, three, one, fc, fc }, 5, 2);
    assert(strcmp(wait_read(one).meta.genre, "Puzzle") == 0);
    assert(wait_read(fc).stats.game_count == 1);
    nap(50);
    clock_t used = clock();
    nap(400);
    assert(clock() - used < CLOCKS_PER_SEC / 10);

    /* More than is kept: the most urgent ones. Nothing: nothing. */
    jw_second_detail_key many[JW_SECOND_DETAIL_WANTED + 1];
    for (int i = 0; i < JW_SECOND_DETAIL_WANTED; i++) many[i] = game_key(1000 + i);
    many[0] = one;
    many[JW_SECOND_DETAIL_WANTED] = two;
    jw_second_detail_want(many, JW_SECOND_DETAIL_WANTED + 1, 2);
    assert(strcmp(wait_read(one).meta.genre, "Puzzle") == 0);
    assert(!jw_second_detail_get(&two, &detail));
    jw_second_detail_want(NULL, 0, 2);
    assert(!jw_second_detail_get(&one, &detail) && !jw_second_detail_pending(&one));

    jw_second_detail_stop();
    assert(!jw_second_detail_get(&one, &detail));

    unlink(path);
    char extra[sizeof(path) + 8];
    snprintf(extra, sizeof(extra), "%s-wal", path);
    unlink(extra);
    snprintf(extra, sizeof(extra), "%s-shm", path);
    unlink(extra);
    puts("PASS second-screen-detail-test");
    return 0;
}

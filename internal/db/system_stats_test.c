/* One system's share of the library (jw_db_read_system_stats, OS=xylem): what
   the second screen says of a system. */
#include "internal/db/db.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int game_id(const char *path, const char *rom) {
    jw_game_entry game;
    assert(jw_db_get_game_by_rom_path(path, rom, &game) == 0);
    return game.id;
}

int main(void) {
    char path[] = "/tmp/jawaka-system-stats.XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    close(fd);
    unlink(path);

    const char *fusion = "Roms/GBA/Metroid Fusion (USA).gba";
    const char *wars = "Roms/GBA/Advance Wars.gba";
    const char *sun = "Roms/GBA/Golden Sun.gba";
    const char *tetris = "Roms/FC/Tetris.nes";
    sqlite3 *db = NULL;
    assert(jw_db_open(path, &db) == 0 && jw_db_apply_schema(db) == 0);
    assert(jw_db_scan_begin(db) == 0);
    assert(jw_db_insert_game(db, "GBA", "Metroid Fusion (USA)", fusion, NULL) == 0);
    assert(jw_db_insert_game(db, "GBA", "Advance Wars", wars, NULL) == 0);
    assert(jw_db_insert_game(db, "GBA", "Golden Sun", sun, NULL) == 0);
    assert(jw_db_insert_game(db, "FC", "Tetris", tetris, NULL) == 0);
    jw_db_close(db);

    /* Nothing played yet: the games are counted, and no game is named. */
    jw_system_stats stats;
    assert(jw_db_read_system_stats(path, "GBA", &stats) == 0);
    assert(stats.game_count == 3 && stats.games_played == 0 && stats.playtime_s == 0);
    assert(stats.favorite_count == 0);
    assert(stats.most_played.name[0] == '\0' && stats.last_played.name[0] == '\0');

    assert(jw_db_record_play_by_id(path, game_id(path, fusion), 600) == 0);
    assert(jw_db_record_play_by_id(path, game_id(path, wars), 120) == 0);
    assert(jw_db_record_play_by_id(path, game_id(path, tetris), 900) == 0);
    assert(jw_db_set_favorite(path, "game", game_id(path, sun), 1) == 0);

    /* Its own games only: another system's longer play is not its most played. */
    assert(jw_db_read_system_stats(path, "GBA", &stats) == 0);
    assert(stats.game_count == 3 && stats.games_played == 2 && stats.playtime_s == 720);
    assert(stats.favorite_count == 1);
    assert(strcmp(stats.most_played.name, "Metroid Fusion (USA)") == 0);
    assert(stats.most_played.playtime_s == 600);
    assert(stats.last_played.name[0] != '\0' && stats.last_played.last_played > 0);

    assert(jw_db_read_system_stats(path, "FC", &stats) == 0);
    assert(stats.game_count == 1 && stats.games_played == 1 && stats.playtime_s == 900);
    assert(stats.favorite_count == 0 && strcmp(stats.most_played.name, "Tetris") == 0);

    /* A system the library doesn't have, and no system at all. */
    assert(jw_db_read_system_stats(path, "PS", &stats) == 0);
    assert(stats.game_count == 0 && stats.most_played.name[0] == '\0');
    assert(jw_db_read_system_stats(path, "", &stats) != 0);

    unlink(path);
    printf("system-stats-test: ok\n");
    return 0;
}

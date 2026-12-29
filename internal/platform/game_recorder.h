#ifndef JW_GAME_RECORDER_H
#define JW_GAME_RECORDER_H

#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

/* Game recording: jawakad's side of leaf-recorder, a program of its own that
   Leaf stages (https://github.com/Utility-Muffin-Research-Kitchen/leaf-recorder).
   It records what the screen shows and the game plays, so it works the same for
   every kind of game, into a .mkv that survives a crash. Afterwards, with no
   game running, it makes the .mp4 of it.

   Two things live here: one recording, and the pass that makes the .mp4 files.
   Neither blocks, except jw_game_recorder_wait() and, for 2 s at most,
   jw_recording_finisher_abandon(). All of it belongs to the
   daemon's main thread: Linux sends the parent-death signal when the thread
   that forked ends, not the process. */

/* What became of a recording. */
typedef enum {
    JW_RECORDING_SAVED = 0,
    JW_RECORDING_CARD_FULL,     /* it ended by itself; what it has is saved */
    JW_RECORDING_NO_ROOM,       /* the card was too full to start */
    JW_RECORDING_NO_ENCODER,    /* this system has no driver for the encoder */
    JW_RECORDING_FAILED,        /* broke off; the file has what came before */
    JW_RECORDING_NOT_STARTED,   /* broke before the first picture */
    JW_RECORDING_CANCELLED,     /* stopped before the first picture: no file */
} jw_recording_result;

typedef enum {
    JW_RECORDER_NOTHING = 0,
    JW_RECORDER_STARTED,        /* the first picture is in the file */
    JW_RECORDER_ENDED,          /* the program is gone; see `result` */
} jw_recorder_event;

typedef struct {
    pid_t pid;                  /* 0: no recording */
    int fd;                     /* what it says, while pid > 0 */
    bool started;
    bool stopping;
    bool paused;
    long long kill_at_ms;       /* when a stop has taken too long; 0: never */
    char said[32];              /* the word after "finished" */
    char line[PATH_MAX + 32];
    size_t line_len;
    char path[PATH_MAX];
    jw_recording_result result; /* after JW_RECORDER_ENDED */
} jw_game_recorder;

/* <dir>/<game>-YYYYmmdd-HHMMSS.mkv, or with -2, -3... when that is taken.
   `game` is a name that is safe on FAT32. False when it doesn't fit. */
bool jw_game_recorder_name(char *out, size_t size, const char *dir,
                           const char *game, const char *when);

/* Starts recording `game` (its process, and all it starts) into `path`.
   0, or -1 with errno set. */
int jw_game_recorder_start(jw_game_recorder *r, const char *program,
                           pid_t game, const char *path);
bool jw_game_recorder_active(const jw_game_recorder *r);
/* Works from the moment it is started. A repeat does nothing. */
void jw_game_recorder_pause(jw_game_recorder *r, bool pause);
/* Asks it to end; after grace_ms the next poll kills it. grace_ms 0 waits for
   ever. A second call can only bring that moment closer. */
void jw_game_recorder_stop(jw_game_recorder *r, long long now_ms, int grace_ms);
/* Call it whenever its fd is readable, after a SIGCHLD and at the deadline,
   until it returns JW_RECORDER_NOTHING. */
jw_recorder_event jw_game_recorder_poll(jw_game_recorder *r, long long now_ms);
/* The moment jw_game_recorder_poll() has to be called again, or -1. */
long long jw_game_recorder_deadline_ms(const jw_game_recorder *r);
/* After jw_game_recorder_stop(): waits until it has ended, at most wait_ms.
   True when it has; the next poll then tells how. */
bool jw_game_recorder_wait(const jw_game_recorder *r, int wait_ms);

/* The .mp4 files: one pass over the folder, one file at a time. */
typedef struct {
    bool wanted;                /* a pass is under way or due */
    bool held;                  /* a game runs: stand still */
    bool split;
    bool delete_source;
    pid_t pid;                  /* 0: between two files */
    char program[PATH_MAX];
    char dir[PATH_MAX];
    char last[NAME_MAX + 1];    /* go on after this one */
    char current[NAME_MAX + 1]; /* the one `pid` works on */
} jw_recording_finisher;

/* The recording after `last` in name order that has no .mp4 yet. False at the
   end. Recordings that have one are left alone, whatever the settings are now. */
bool jw_recording_next(const char *dir, const char *last, char *out, size_t size);

/* Begins a pass from the first file; one under way finishes its file first.
   A recording whose .mp4 wouldn't fit on the card, with room to spare for
   saves, is left for the next pass. */
void jw_recording_finisher_begin(jw_recording_finisher *f, const char *program,
                                 const char *dir, bool split, bool delete_source);
/* Stands still while a game runs, and goes on where it was. */
void jw_recording_finisher_hold(jw_recording_finisher *f, bool hold);
/* Ends the pass at once. Nothing is lost: the next one makes that .mp4 anew. */
void jw_recording_finisher_abandon(jw_recording_finisher *f);
/* Reaps and goes on to the next file. Call it on every pass of the loop that
   follows a SIGCHLD, a begin or a hold; it does nothing when nothing is due. */
void jw_recording_finisher_tick(jw_recording_finisher *f);

#endif /* JW_GAME_RECORDER_H */

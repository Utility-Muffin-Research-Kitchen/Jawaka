#ifndef JW_SECOND_SCREEN_HOLDERS_H
#define JW_SECOND_SCREEN_HOLDERS_H

/* Who has the second screen, by asking jawakad for it: three messages on its
   socket, from a pak, an emulator or a launch script.

     {"type":"second-screen-acquire","reason":"SDLReader"}
         -> {"type":"second-screen-acquired"}
         -> {"type":"error","code":"busy","message":"..."}
     {"type":"second-screen-release"}
         -> {"type":"ok","action":"second-screen-release"}
     {"type":"second-screen-status"}
         -> {"type":"second-screen-status","screens":2,
             "holders":[{"pid":812,"reason":"SDLReader","front":true,
                         "has_it":true,"age_ms":5400}]}

   A program asks when it has something for the second panel and gives it back
   when it hasn't; until then the panel is Leaf's, or dark. Any answer but
   second-screen-acquired, an older Leaf's "unknown type" too, means: use one
   screen. The codes: one-screen (the display runs on one, or the board has
   one), busy, full, not-yours, invalid.

   The holder is a process, known by the socket's peer credentials, so there is
   nothing to keep and nothing to hand on. It holds at most once: asking again
   is fine, and so is giving back what it hasn't got. When it ends, however it
   ends, so does its hold. A launch script asks for the program it is about to
   exec by naming its own process ("pid"), which may be the asker's or one it
   descends from.

   The program in front (the game or app Leaf runs) goes before a companion,
   one that lives on beside what is in front, like a browser left open down
   there:

     - the one in front gets the panel though a companion has it. The companion
       keeps its place and has the panel again when the other gives it back;
     - a companion is refused (busy) while the program in front, or another
       companion, has the panel.

   This says who may, and lights the panel. Which window goes there is the
   OS's to do, by the window's app id: "two-screens" for a program with a
   window on each, "two-screens-bottom" for a companion.

   One loop owns this; it takes no locks. */

#include <stdbool.h>
#include <sys/types.h>

#include "cJSON.h"

#define JW_SECOND_HOLDERS_MAX 8

typedef struct {
    pid_t pid;                  /* 0: a free place */
    unsigned long long start;   /* when it started, against a pid used again; 0 unknown */
    pid_t front_child;          /* the foreground child it belonged to as it asked; 0 none */
    long long since_ms;
    char  reason[64];
} jw_second_holder;

typedef struct {
    jw_second_holder holders[JW_SECOND_HOLDERS_MAX];
} jw_second_holders;

/* What jawakad knows as somebody asks. */
typedef struct {
    bool  two;                  /* the running display uses both panels */
    pid_t front_child;          /* the game or app in front; 0 for the launcher or nothing */
    bool  front_has_it;         /* that one has the panel without asking (second_screen.h) */
    long long now_ms;
} jw_second_ask;

typedef enum {
    JW_SECOND_OK = 0,
    JW_SECOND_INVALID,
    JW_SECOND_ONE_SCREEN,
    JW_SECOND_BUSY,
    JW_SECOND_FULL,
    JW_SECOND_NOT_YOURS,
} jw_second_result;

jw_second_result jw_second_holders_acquire(jw_second_holders *holders,
                                           const jw_second_ask *ask, pid_t pid,
                                           const char *reason);

/* Whether there was one to give back. */
bool jw_second_holders_release(jw_second_holders *holders, pid_t pid);

/* Forgets the holders whose process has ended. Returns how many. */
int jw_second_holders_reap(jw_second_holders *holders);

int jw_second_holders_count(const jw_second_holders *holders);

/* The answer to one of the three messages from process `peer`; the caller's
   to delete. `result` and `pid` (whose hold it was about) are for the log. */
cJSON *jw_second_holders_answer(jw_second_holders *holders, const jw_second_ask *ask,
                                pid_t peer, const cJSON *request,
                                jw_second_result *result, pid_t *pid);

/* A result as the answer's "code". */
const char *jw_second_result_code(jw_second_result result);

#endif /* JW_SECOND_SCREEN_HOLDERS_H */

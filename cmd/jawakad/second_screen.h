#ifndef JW_DAEMON_SECOND_SCREEN_H
#define JW_DAEMON_SECOND_SCREEN_H

/* jawakad's side of a second screen (OS=xylem), on a board with two panels
   while the display runs on both (the RG DS Plus;
   umrk-workspace/plans/xylem/two-screens/switch.md).

   Each screen has its job and nothing swaps them. The launcher and every
   program with one window are on the first. The second is:

     - the game's, while a program made for two screens runs (a Nintendo DS
       game in a standalone emulator);
     - Leaf's own while the launcher is up: a passive window drawn by
       jawaka-second-screen, from the scene the launcher sends
       (internal/second_screen/scene.h);
     - dark for everything else, a game with one window above all.

   jawakad owns both halves of that: it starts jawaka-second-screen with the
   launcher and stops it with it, passes the launcher's scenes on, and drives
   the second panel's backlight, since a panel with nothing drawn on it is
   only a lit rectangle. In the launcher the panel also goes dark once nobody
   has touched the device for a while, and lights again at the next press.

   The program is told when the panel goes dark and when it lights again
   ({"type":"panel","lit":false}), so it draws nothing nobody can see: a long
   description scrolls by itself, and shouldn't for a dark panel.

   The launcher acts on a tap on its scene (scene.h, "action"), and asks here
   first: jawakad knows whether the panel was lit under the finger. A tap on
   a dark panel lights it and does nothing more.

   Another program may have the second screen for itself, beside the
   launcher and beside a game with one window: a browser that is left open
   down there. It says so with a claim: a file, second-screen-claim in the
   runtime directory, holding its process's number. For as long as that
   process lives, the panel stays lit with the screen, jawaka-second-screen
   doesn't run (its window would lie over the other program's), and a touch
   there is that program's alone: the launcher is told the panel wasn't its
   own. The claim ends with the process, or with the file. (A trial, 2026-12-09:
   whether a file is how a program says this is still to be settled.)

   While the display runs on one screen none of this happens: no program, no
   scene, and the second panel as it always was.

   The decisions are here, apart from the daemon, so a host test can ask them. */

#include <errno.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/types.h>

#include "cmd/jawakad/osd_respawn.h"

/* In the launcher, the second screen goes dark after this long with no input.
   Long enough to read what it shows; short enough that a unit left on the
   launcher doesn't light two panels for nobody. */
#define JW_SECOND_SCREEN_IDLE_MS 60000u

/* A scene the program didn't take is offered again this often, and after
   this many refusals in a row the program is ended and started again. */
#define JW_SECOND_SCREEN_RESEND_MS    250LL
#define JW_SECOND_SCREEN_SEND_TRIES   20

/* The claim's file in the runtime directory, and how often it is looked at. */
#define JW_SECOND_SCREEN_CLAIM_FILE "second-screen-claim"
#define JW_SECOND_SCREEN_CLAIM_LOOK_MS 250LL

typedef enum {
    JW_SECOND_FG_OTHER = 0,      /* a game or an app with one window, or nothing */
    JW_SECOND_FG_LAUNCHER,
    JW_SECOND_FG_TWO_SCREENS,    /* a program that draws on both */
} jw_second_foreground;

typedef struct {
    bool  offered;             /* a second panel the OS can run the display on */
    bool  two;                 /* the running display uses both */
    long long next_look_ms;    /* when to ask how many it uses again */

    pid_t pid;                 /* jawaka-second-screen; -1 when none runs */
    int   ready_fd;            /* its readiness pipe; -1 when none, or read */
    bool  ready;
    bool  stopping;            /* told to end; not yet reaped */
    long long spawned_ms;
    jw_osd_respawn respawn;    /* its restarts wait as the OSD's do */

    char *request;             /* the launcher's last scene as a "show" request; NULL before one */
    bool  scene_shows;         /* that scene draws something */
    bool  scene_sent;          /* the program has it */
    int   send_failures;
    long long next_send_ms;

    pid_t seen_child;          /* the foreground child all this was last decided for */
    int   lit;                 /* the second panel's backlight as last written: 1, 0, or -1 not yet */
    bool  touch_lit;           /* it was lit, on the launcher's scene, when the last contact began */
    bool  claimed;             /* another program has the panel (the claim file) */
    long long next_claim_ms;   /* when to look at the claim again */
    int   lit_told;            /* what the program was last told of the light: 1, 0, or -1 nothing */
} jw_second_screen;

/* Whether the claim at `path` holds: the file names a process that lives. */
static inline bool jw_second_screen_claim_holds(const char *path) {
    FILE *file = path ? fopen(path, "r") : NULL;
    if (!file) {
        return false;
    }
    long pid = 0;
    bool read = fscanf(file, "%ld", &pid) == 1;
    fclose(file);
    if (!read || pid <= 1) {
        return false;
    }
    return kill((pid_t)pid, 0) == 0 || errno == EPERM;
}

/* Whether jawaka-second-screen should be running. `claimed`: another program
   has the panel. */
static inline bool jw_second_screen_wants_program(bool two, jw_second_foreground fg,
                                                  bool claimed, bool shutting_down) {
    return two && fg == JW_SECOND_FG_LAUNCHER && !claimed && !shutting_down;
}

/* Whether the second panel should be lit, the screen not being blanked (the
   platform keeps it dark with the screen by itself). `showing`: the program
   has a scene that draws something. */
static inline bool jw_second_screen_wants_light(bool two, jw_second_foreground fg,
                                                bool claimed, bool showing,
                                                uint64_t idle_ms) {
    if (!two) {
        return false;
    }
    if (claimed) {
        /* The other program's, whatever is in front and however long since
           a button: it may be used by touch alone. */
        return true;
    }
    switch (fg) {
        case JW_SECOND_FG_TWO_SCREENS:
            return true;
        case JW_SECOND_FG_LAUNCHER:
            return showing && idle_ms < JW_SECOND_SCREEN_IDLE_MS;
        default:
            return false;
    }
}

#endif /* JW_DAEMON_SECOND_SCREEN_H */

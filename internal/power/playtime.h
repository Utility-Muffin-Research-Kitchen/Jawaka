#ifndef JW_PLAYTIME_H
#define JW_PLAYTIME_H

#include <stdbool.h>

/* A game's playtime counts only the time it was on screen (Leaf#114).

   Two kinds of "asleep" leave a game open:
   - Sleep (suspend to RAM). The caller's clock is CLOCK_MONOTONIC, which
     stands still while the kernel is suspended, so this needs nothing here.
   - Screen-off standby. The game keeps running with the screen dark: a power
     tap or auto-sleep while charging, sleep held off by an app, and the
     grace before auto-sleep suspends. Monotonic time runs on, so jawakad
     keeps a running total of screen-off time and each session subtracts
     what was added to it while the session ran.

   Every time is monotonic milliseconds from the caller; nothing here reads a
   clock, so the tests can feed any sequence. */

typedef struct {
    long long total_ms;  /* screen-off time of earlier dark spells */
    long long since_ms;  /* when the current dark spell began */
    bool dark;
} jw_playtime_dark;

typedef struct {
    bool started;
    long long started_ms;
    long long dark_at_start_ms;  /* jw_playtime_dark_ms() at the start */
} jw_playtime_session;

/* The screen went off or came back. Turning it off while it is off, or on
   while it is on, changes nothing, so a spell keeps its first start. */
void jw_playtime_screen(jw_playtime_dark *dark, bool on, long long now_ms);

/* Screen-off time so far, the current spell included. */
long long jw_playtime_dark_ms(const jw_playtime_dark *dark, long long now_ms);

void jw_playtime_session_start(jw_playtime_session *session,
                               const jw_playtime_dark *dark, long long now_ms);

/* Screen-off time during the session, and the session's playtime: the time
   since its start less that. A session never started, or a clock that went
   backwards, gives 0. */
long long jw_playtime_session_dark_ms(const jw_playtime_session *session,
                                      const jw_playtime_dark *dark,
                                      long long now_ms);
long jw_playtime_session_seconds(const jw_playtime_session *session,
                                 const jw_playtime_dark *dark, long long now_ms);

#endif

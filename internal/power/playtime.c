#include "playtime.h"

#include <stddef.h>

void jw_playtime_screen(jw_playtime_dark *dark, bool on, long long now_ms) {
    if (!dark) {
        return;
    }
    if (!on) {
        if (!dark->dark) {
            dark->dark = true;
            dark->since_ms = now_ms;
        }
        return;
    }
    if (dark->dark) {
        if (now_ms > dark->since_ms) {
            dark->total_ms += now_ms - dark->since_ms;
        }
        dark->dark = false;
        dark->since_ms = 0;
    }
}

long long jw_playtime_dark_ms(const jw_playtime_dark *dark, long long now_ms) {
    if (!dark) {
        return 0;
    }
    long long total = dark->total_ms;
    if (dark->dark && now_ms > dark->since_ms) {
        total += now_ms - dark->since_ms;
    }
    return total;
}

void jw_playtime_session_start(jw_playtime_session *session,
                               const jw_playtime_dark *dark, long long now_ms) {
    if (!session) {
        return;
    }
    session->started = true;
    session->started_ms = now_ms;
    session->dark_at_start_ms = jw_playtime_dark_ms(dark, now_ms);
}

long long jw_playtime_session_dark_ms(const jw_playtime_session *session,
                                      const jw_playtime_dark *dark,
                                      long long now_ms) {
    if (!session || !session->started) {
        return 0;
    }
    long long dark_ms = jw_playtime_dark_ms(dark, now_ms) - session->dark_at_start_ms;
    return dark_ms > 0 ? dark_ms : 0;
}

long jw_playtime_session_seconds(const jw_playtime_session *session,
                                 const jw_playtime_dark *dark, long long now_ms) {
    if (!session || !session->started || now_ms <= session->started_ms) {
        return 0;
    }
    long long awake_ms = (now_ms - session->started_ms) -
                         jw_playtime_session_dark_ms(session, dark, now_ms);
    return awake_ms > 0 ? (long)(awake_ms / 1000) : 0;
}

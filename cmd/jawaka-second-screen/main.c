/* jawaka-second-screen: what Leaf shows on a second screen, on xylem
 * on a board with two panels while the display runs on both.
 * The scenes and the requests are in internal/second_screen/scene.h.
 *
 * jawakad starts it beside the launcher and sends it the launcher's scenes
 * without waiting for an answer: jawakad's loop is the one that forwards the
 * D-pad. So a client that has closed before its request is read is the usual
 * case, an answer nobody reads is not an error, and a list that scrolls sends
 * scenes faster than box art decodes: every waiting request is taken before a
 * picture is drawn, only the newest scene is drawn, and the art is decoded on
 * a thread of its own (art.h) while the loop goes on answering.
 *
 * The launcher is on the other screen, and the two should change together:
 * a scene is drawn and shown as soon as it is taken, and nothing in it waits
 * for its art. Art that isn't decoded yet fades in when it is; the launcher
 * names what the highlight may come to next (scene.h, "next_art"), and that
 * is decoded ahead, so it mostly is.
 *
 * A picture fades into the next (fade.h), a frame each time the compositor
 * has shown the last one, and the loop is back to waiting when the fade is
 * over. The fade starts one frame in: the first one it draws already shows
 * the new picture. Only when a list scrolls is there no fade: something else
 * that comes before the last had its fade's time is shown at once, or the
 * screen would be a mix of names nobody can read.
 *
 * A game's synopsis that is too long for its place scrolls
 * there once its picture has come to rest: the views say where it is at a
 * given moment (render.h), and the loop shows that part of the picture, a
 * frame at a time while it moves and nothing while it rests.
 *
 * The program draws and nothing else. It opens no input device, and the
 * panel's backlight is jawakad's, which says when it turns it off and on
 * ({"type":"panel","lit":false}): in the dark nothing moves and nothing
 * fades, and a scene that arrives is drawn once, to be there when the light
 * returns. */
#include "cmd/jawaka-second-screen/art.h"
#include "cmd/jawaka-second-screen/fade.h"
#include "cmd/jawaka-second-screen/render.h"
#include "cmd/jawaka-second-screen/window.h"

#include "cJSON.h"
#include "internal/core/log.h"
#include "internal/ipc/ipc.h"
#include "internal/platform/paths.h"
#include "internal/second_screen/scene.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

/* Exit status when the display connection is gone, as the OSD's: jawakad
   starts the program again once the compositor is back. */
#define JW_SECOND_EXIT_DISPLAY_LOST 3

/* jawakad's own listener keeps 8 waiting; a scrolling list can send more
   than that between two passes of this loop. */
#define JW_SECOND_BACKLOG 32
/* A request arrives whole or not at all; never wait long for the rest of
   one. */
#define JW_SECOND_READ_TIMEOUT_MS 250
/* With a clock on screen: look at the time at least this often, so a clock
   that was set (the network's time arriving) shows soon. */
#define JW_SECOND_CLOCK_CHECK_MS 10000
/* A fade's first frame is as far along as if it had begun this long ago:
   one frame of the display. A frame that still is the old picture to the bit
   would be one more for nothing. */
#define JW_SECOND_FADE_LEAD_MS 16
/* A list that scrolls: something the highlight left sooner than this was
   passed by, and what comes after it is shown without a fade. Longer than a
   held direction stays on a row (83 ms), shorter than between two quick
   presses. */
#define JW_SECOND_PASSED_MS 180
/* A fade's frames are no closer together than the display's own, whatever
   the compositor says. One that takes longer than JW_SECOND_FRAME_SLOW_MS to
   blend leaves too little of that time for everything else: the next one
   then waits for two of the display's frames. */
#define JW_SECOND_FRAME_MS 15
#define JW_SECOND_FRAME_SLOW_MS 8
#define JW_SECOND_FRAME_HALF_RATE_MS 33
/* A synopsis moves less than a pixel in a frame: every other frame of the
   display is as smooth to the eye, for half the work. */
#define JW_SECOND_SCROLL_FRAME_MS 30

static volatile sig_atomic_t g_stop;
/* A signal between the g_stop check and poll() would otherwise wait for the
   next request; the handler writes here to end the wait. */
static int s_wake_pipe[2] = { -1, -1 };
/* The art thread writes here when a picture is ready. */
static int s_art_pipe[2] = { -1, -1 };

static void jw__handle_signal(int signo) {
    (void)signo;
    g_stop = 1;
    if (s_wake_pipe[1] >= 0) {
        int saved = errno;
        ssize_t n = write(s_wake_pipe[1], "s", 1);
        (void)n;
        errno = saved;
    }
}

static void jw__pipe_setup(int fds[2]) {
    if (pipe(fds) != 0) {
        fds[0] = fds[1] = -1;
        return;
    }
    for (int i = 0; i < 2; i++) {
        fcntl(fds[i], F_SETFD, FD_CLOEXEC);
        fcntl(fds[i], F_SETFL, fcntl(fds[i], F_GETFL) | O_NONBLOCK);
    }
}

static void jw__pipe_drain(int fd) {
    char bytes[64];
    while (fd >= 0 && read(fd, bytes, sizeof(bytes)) > 0) {
    }
}

static uint64_t jw__now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

/* From now to just past the next minute on the wall clock, so the clock on
   screen turns with the launcher's. */
static int jw__ms_to_next_minute(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0) return 1000;
    long into_ms = (long)(ts.tv_sec % 60) * 1000L + ts.tv_nsec / 1000000L;
    return (int)(60000L - into_ms) + 20;
}

/* Best effort: the client has usually gone already, and that is fine. */
static void jw__reply(jw_ipc_client *client, bool ok, const char *detail) {
    cJSON *root = cJSON_CreateObject();
    if (!root) return;
    cJSON_AddStringToObject(root, "type", ok ? "ok" : "error");
    cJSON_AddStringToObject(root, ok ? "action" : "message", detail ? detail : "");
    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!json) return;
    (void)jw_ipc_client_send(client, json, strlen(json));
    cJSON_free(json);
}

typedef struct {
    jw_second_scene scene;   /* the newest one asked for */
    bool changed;            /* since the last picture */
    bool next_changed;       /* other art is expected next (scene.h, "next_art") */
    unsigned long shows;     /* show requests taken */
    bool lit;                /* the panel's backlight is on, as far as anyone said */
    bool lit_changed;        /* and that is news to the loop */
} jw_second_wanted;

static void jw__handle_message(jw_ipc_client *client, const char *body,
                               jw_second_wanted *wanted) {
    cJSON *root = cJSON_Parse(body);
    if (!root) {
        jw__reply(client, false, "invalid json");
        return;
    }
    const cJSON *type = cJSON_GetObjectItemCaseSensitive(root, "type");
    if (!cJSON_IsString(type) || !type->valuestring) {
        jw__reply(client, false, "missing type");
    } else if (strcmp(type->valuestring, "show") == 0) {
        jw_second_scene scene;
        if (jw_second_scene_from_json(cJSON_GetObjectItemCaseSensitive(root, "scene"), &scene)) {
            /* Taken, not yet drawn: the answer never waits for a picture. */
            if (!jw_second_scene_equal(&scene, &wanted->scene)) wanted->changed = true;
            if (!jw_second_scene_next_equal(&scene, &wanted->scene)) wanted->next_changed = true;
            wanted->scene = scene;
            /* The clock in the zone the launcher's is in: Settings can change
               it while both run, and this program read TZ once, at its start. */
            if (scene.view == JW_SECOND_VIEW_STATUS && scene.timezone[0]) {
                const char *zone = getenv("TZ");
                if (!zone || strcmp(zone, scene.timezone) != 0) {
                    setenv("TZ", scene.timezone, 1);
                    tzset();
                }
            }
            wanted->shows++;
            jw__reply(client, true, "show");
        } else {
            jw__reply(client, false, "invalid scene");
        }
    } else if (strcmp(type->valuestring, "panel") == 0) {
        const cJSON *lit = cJSON_GetObjectItemCaseSensitive(root, "lit");
        if (cJSON_IsBool(lit)) {
            if (wanted->lit != cJSON_IsTrue(lit)) {
                wanted->lit = cJSON_IsTrue(lit);
                wanted->lit_changed = true;
            }
            jw__reply(client, true, "panel");
        } else {
            jw__reply(client, false, "invalid panel");
        }
    } else if (strcmp(type->valuestring, "shutdown") == 0) {
        g_stop = 1;
        jw__reply(client, true, "shutdown");
    } else {
        jw__reply(client, false, "unknown type");
    }
    cJSON_Delete(root);
}

/* Every request that is waiting, in the order they came, so that the last
   scene is the one left. Returns how many were taken. */
static int jw__take_requests(jw_ipc_server *server, jw_second_wanted *wanted) {
    int taken = 0;
    for (;;) {
        jw_ipc_client *client = NULL;
        int rc = jw_ipc_server_accept(server, &client, 0);
        if (rc != 0) {
            if (rc < 0) jw_log_warn("second screen: accept failed");
            break;
        }
        (void)jw_ipc_client_set_nonblocking(client, false, JW_SECOND_READ_TIMEOUT_MS);
        char *body = NULL;
        size_t len = 0;
        if (jw_ipc_client_recv(client, &body, &len) == 0 && body) {
            jw__handle_message(client, body, wanted);
        }
        free(body);
        jw_ipc_client_close(client);
        taken++;
    }
    return taken;
}

/* Readiness is one byte on the pipe jawakad passed down, written once the
   socket listens and the window's first picture is committed. */
static void jw__announce_ready(void) {
    const char *value = getenv("JAWAKA_SECOND_SCREEN_READY_FD");
    if (!value || !value[0]) return;
    char *end = NULL;
    long fd = strtol(value, &end, 10);
    unsetenv("JAWAKA_SECOND_SCREEN_READY_FD");
    if (!end || *end != '\0' || fd < 3 || fd > 65535) return;
    ssize_t n;
    do {
        n = write((int)fd, "R", 1);
    } while (n < 0 && errno == EINTR);
    close((int)fd);
}

/* Test hook, unset in normal use: each time the screen has come to show a
   scene's picture, a line about it goes to the file
   $JAWAKA_SECOND_SCREEN_TEST_STATE names. `frames` counts everything shown,
   a fade's frames too. */
static void jw__test_state(const jw_second_scene *scene, int w, int h, unsigned long pictures,
                           unsigned long frames, unsigned long shows, bool art_pending) {
    const char *path = getenv("JAWAKA_SECOND_SCREEN_TEST_STATE");
    if (!path || !path[0]) return;
    char tmp[PATH_MAX];
    if (snprintf(tmp, sizeof(tmp), "%s.new", path) >= (int)sizeof(tmp)) return;
    FILE *fp = fopen(tmp, "w");
    if (!fp) return;
    fprintf(fp, "view=%s size=%dx%d pictures=%lu frames=%lu shows=%lu art_pending=%d title=%s\n",
            jw_second_view_name(scene->view), w, h, pictures, frames, shows,
            art_pending ? 1 : 0, scene->title);
    if (fclose(fp) == 0) (void)rename(tmp, path);
}

/* A fade's last frame now, whatever the time: the screen shows the picture
   it was fading to. */
static void jw__fade_finish(jw_second_fade *fade, unsigned long *frames) {
    uint32_t *pixels = jw_second_window_begin(fade->w, fade->h);
    if (!pixels) {
        jw_second_fade_end(fade);
        return;
    }
    (void)jw_second_fade_frame(fade, jw_second_fade_ends_ms(fade), pixels);
    if (jw_second_window_commit() == 0) (*frames)++;
}

int main(void) {
    uint64_t started_ms = jw__now_ms();
    jw__pipe_setup(s_wake_pipe);
    jw__pipe_setup(s_art_pipe);
    signal(SIGINT, jw__handle_signal);
    signal(SIGTERM, jw__handle_signal);
    /* An answer to a client that has gone must fail, not end the program. */
    signal(SIGPIPE, SIG_IGN);

    char socket_path[PATH_MAX];
    char *runtime_dir = jw_runtime_dir();
    bool have_path = jw_second_screen_socket_path(runtime_dir, socket_path, sizeof(socket_path));
    free(runtime_dir);
    if (!have_path) {
        jw_log_error("second screen: could not resolve socket path");
        return 1;
    }

    if (jw_second_window_init() != 0) {
        jw_log_error("second screen: no window");
        return 1;
    }

    jw_ipc_server *server = NULL;
    if (jw_ipc_server_listen(socket_path, &server) != 0) {
        jw_log_error("second screen: could not bind socket: %s", socket_path);
        jw_second_window_shutdown();
        return 1;
    }
    (void)listen(jw_ipc_server_fd(server), JW_SECOND_BACKLOG);

    if (s_art_pipe[1] < 0 || jw_second_art_async_start(s_art_pipe[1]) != 0) {
        /* Still works: a picture then waits for its art. */
        jw_log_warn("second screen: no art thread; art is decoded in the loop");
    }

    jw_second_wanted wanted;
    jw_second_scene_init(&wanted.scene);
    wanted.changed = true;   /* the first picture: dark */
    wanted.next_changed = false;
    wanted.shows = 0;
    wanted.lit = true;       /* until jawakad says otherwise */
    wanted.lit_changed = false;
    jw_second_scene shown;   /* the scene the screen shows, or is fading to */
    jw_second_scene_init(&shown);
    bool shown_art_pending = false;
    jw_second_fade fade = { 0 };
    bool art_awaited = false;      /* the last picture drawn left its art out */
    uint64_t subject_since_ms = 0; /* when what it is about last changed */
    uint64_t frame_not_before_ms = 0;
    /* The synopsis's clock: it runs while the picture is at rest on screen,
       from 0 for each new game. */
    uint64_t rest_since_ms = 0;       /* 0: no picture at rest */
    uint64_t scroll_before_ms = 0;    /* run before that */
    unsigned long resting = 0;        /* names the picture at rest, for the window */
    time_t shown_minute = 0;
    unsigned long pictures = 0, frames = 0;
    bool announced = false;
    int exit_code = 0;

    while (!g_stop) {
        jw_second_window_tick();
        if (jw_second_window_lost()) {
            jw_log_warn("second screen: exiting for a fresh start on the new compositor");
            exit_code = JW_SECOND_EXIT_DISPLAY_LOST;
            break;
        }
        if (jw_second_window_closed()) {
            jw_log_info("second screen: the compositor closed the window");
            break;
        }
        (void)jw__take_requests(server, &wanted);
        if (g_stop) break;

        /* What makes the picture on screen out of date: another scene, another
           size, art that has arrived, another minute under a clock. */
        uint64_t now_ms = jw__now_ms();
        if (wanted.lit_changed) {
            wanted.lit_changed = false;
            /* Off: a fade ends on its picture here and now. On: the clock
               may have turned meanwhile. Either way the picture is drawn
               once more, with the synopsis at its top, where its round
               starts again when there is light to read by. */
            if (!wanted.lit && fade.active) {
                jw__fade_finish(&fade, &frames);
                pictures++;
                resting++;
                jw__test_state(&shown, fade.w, fade.h, pictures, frames, wanted.shows,
                               shown_art_pending);
            }
            rest_since_ms = 0;
            scroll_before_ms = 0;
            wanted.changed = true;
        }
        bool resized = jw_second_window_resized() || !fade.to;
        bool redraw = wanted.changed || resized;
        if (s_art_pipe[0] >= 0) {
            struct pollfd art = { .fd = s_art_pipe[0], .events = POLLIN };
            if (poll(&art, 1, 0) > 0) {
                jw__pipe_drain(s_art_pipe[0]);
                redraw = redraw || art_awaited;
            }
        }
        time_t now = time(NULL);
        bool clock_on = wanted.scene.view == JW_SECOND_VIEW_STATUS && wanted.scene.clock != 0;
        if (clock_on && wanted.lit && now / 60 != shown_minute) redraw = true;

        if (redraw) {
            int w = 0, h = 0;
            jw_second_window_size(&w, &h);
            if ((w != fade.w || h != fade.h) && jw_second_fade_resize(&fade, w, h) != 0) {
                jw_log_error("second screen: no memory for %dx%d pictures", w, h);
                exit_code = 1;
                break;
            }
            wanted.changed = false;
            /* The same game drawn again (a line of it changed, its art came)
               keeps its synopsis where it has scrolled to; another one
               starts at the top. */
            uint64_t scroll_ms = scroll_before_ms + (rest_since_ms ? now_ms - rest_since_ms : 0);
            if (shown.view != JW_SECOND_VIEW_GAME || wanted.scene.view != JW_SECOND_VIEW_GAME ||
                strcmp(shown.title, wanted.scene.title) != 0 ||
                strcmp(shown.synopsis, wanted.scene.synopsis) != 0) {
                scroll_ms = 0;
            }
            if (jw_second_screen_render_at(&wanted.scene, now, scroll_ms,
                                           jw_second_fade_next(&fade), w, h) != 0) {
                jw_log_warn("second screen: no font; the %s view is blank",
                            jw_second_view_name(wanted.scene.view));
            }
            art_awaited = jw_second_screen_render_art_pending();
            bool passed = false;
            if (!jw_second_scene_same_subject(&shown, &wanted.scene)) {
                passed = subject_since_ms && now_ms - subject_since_ms < JW_SECOND_PASSED_MS;
                subject_since_ms = now_ms;
            }
            scroll_before_ms = scroll_ms;
            rest_since_ms = 0;
            shown = wanted.scene;
            shown_art_pending = art_awaited;
            shown_minute = now / 60;
            if (resized) {
                /* Nothing of this size to fade from. */
                jw_second_fade_cut(&fade);
                if (jw_second_window_show(fade.to, w, h) == 0) frames++;
                pictures++;
                rest_since_ms = wanted.lit ? now_ms : 0;
                resting++;
                jw__test_state(&shown, w, h, pictures, frames, wanted.shows,
                               shown_art_pending);
            } else if (!jw_second_fade_begin(&fade, jw__now_ms() - JW_SECOND_FADE_LEAD_MS) &&
                       !fade.active) {
                /* The same picture as before: said, not drawn. */
                rest_since_ms = wanted.lit ? now_ms : 0;
                jw__test_state(&shown, w, h, pictures, frames, wanted.shows,
                               shown_art_pending);
            } else if (!wanted.lit || passed) {
                /* Nobody to fade for in the dark, and no time for it here. */
                jw__fade_finish(&fade, &frames);
                pictures++;
                resting++;
                if (wanted.lit) rest_since_ms = now_ms;
                jw__test_state(&shown, w, h, pictures, frames, wanted.shows,
                               shown_art_pending);
            }
            if (!announced) {
                announced = true;
                jw__announce_ready();
                jw_log_info("second screen: listening on %s, window %dx%d, ready_ms=%llu",
                            socket_path, w, h,
                            (unsigned long long)(jw__now_ms() - started_ms));
            }
            /* Requests came in while this drew: take them before sleeping. */
            continue;
        }

        /* The picture is on its way: now the art that may be asked for next. */
        if (wanted.next_changed) {
            wanted.next_changed = false;
            jw_second_art_expect((const char (*)[JW_SECOND_SCENE_PATH_MAX])wanted.scene.next_art,
                                 wanted.scene.next_art_count);
        }

        /* A fade's next frame: when the compositor has shown the last one,
           and at the fade's end whether it has or not, so that the screen
           ends on the picture. */
        if (fade.active) {
            bool over = now_ms >= jw_second_fade_ends_ms(&fade);
            if (over || (jw_second_window_frame_ready() && now_ms >= frame_not_before_ms)) {
                uint32_t *pixels = jw_second_window_begin(fade.w, fade.h);
                if (pixels) {
                    (void)jw_second_fade_frame(&fade, now_ms, pixels);
                    if (jw_second_window_commit() == 0) frames++;
                } else {
                    /* No window of this size to draw in: another size is on
                       its way, and a picture for it. */
                    jw_second_fade_end(&fade);
                }
                uint64_t took_ms = jw__now_ms() - now_ms;
                frame_not_before_ms = now_ms + (took_ms > JW_SECOND_FRAME_SLOW_MS
                                                    ? JW_SECOND_FRAME_HALF_RATE_MS
                                                    : JW_SECOND_FRAME_MS);
                if (!fade.active) {
                    pictures++;
                    resting++;
                    rest_since_ms = jw__now_ms();
                    jw__test_state(&shown, fade.w, fade.h, pictures, frames, wanted.shows,
                                   shown_art_pending);
                }
                continue;
            }
        }

        /* The picture is at rest: its synopsis, if it has more than fits,
           moves on by a frame when the compositor has shown the last one.
           Only that part of the picture is drawn and sent. */
        int scroll_wait = -1;
        if (!fade.active && rest_since_ms && wanted.lit) {
            uint64_t scroll_ms = scroll_before_ms + (now_ms - rest_since_ms);
            scroll_wait = jw_second_screen_scroll_wait(scroll_ms);
            if (scroll_wait == 0 && jw_second_window_frame_ready() &&
                now_ms >= frame_not_before_ms) {
                jw_second_screen_area area;
                if (jw_second_screen_render_scroll(scroll_ms, fade.to, fade.w, fade.h, &area) &&
                    jw_second_window_show_area(fade.to, fade.w, fade.h, resting, area.x, area.y,
                                               area.w, area.h) == 0) {
                    frames++;
                }
                frame_not_before_ms = now_ms + JW_SECOND_SCROLL_FRAME_MS;
                continue;
            }
        }

        struct pollfd fds[4];
        nfds_t count = 0;
        fds[count++] = (struct pollfd){ .fd = jw_ipc_server_fd(server), .events = POLLIN };
        int window_fd = jw_second_window_event_fd();
        if (window_fd >= 0) fds[count++] = (struct pollfd){ .fd = window_fd, .events = POLLIN };
        if (s_wake_pipe[0] >= 0) {
            fds[count++] = (struct pollfd){ .fd = s_wake_pipe[0], .events = POLLIN };
        }
        if (s_art_pipe[0] >= 0) {
            fds[count++] = (struct pollfd){ .fd = s_art_pipe[0], .events = POLLIN };
        }
        /* Until the minute turns under a clock; else until something happens. */
        int timeout = -1;
        if (clock_on) {
            timeout = jw__ms_to_next_minute();
            if (timeout > JW_SECOND_CLOCK_CHECK_MS) timeout = JW_SECOND_CLOCK_CHECK_MS;
        }
        /* In a fade: until its end, or until a frame held back may go. The
           compositor's word that the last frame was shown arrives on the
           window's descriptor. */
        bool wakes = false;
        uint64_t wake_ms = 0;
        if (fade.active) {
            wakes = true;
            wake_ms = jw_second_fade_ends_ms(&fade);
            if (jw_second_window_frame_ready() && frame_not_before_ms < wake_ms) {
                wake_ms = frame_not_before_ms;
            }
        }
        /* A synopsis at rest moves again when its pause is over; one that
           moves, when the next frame may go (the compositor's word that the
           last one was shown comes in on the window's descriptor). */
        if (scroll_wait >= 0) {
            uint64_t scroll_wake_ms = now_ms + (uint64_t)scroll_wait;
            if (scroll_wait == 0) {
                scroll_wake_ms = jw_second_window_frame_ready() ? frame_not_before_ms : 0;
            }
            if (scroll_wake_ms && (!wakes || scroll_wake_ms < wake_ms)) {
                wakes = true;
                wake_ms = scroll_wake_ms;
            }
        }
        if (wakes) {
            uint64_t at_ms = jw__now_ms();
            int until = wake_ms > at_ms ? (int)(wake_ms - at_ms) : 0;
            if (timeout < 0 || until < timeout) timeout = until;
        }
        if (s_wake_pipe[0] < 0 && (timeout < 0 || timeout > 1000)) {
            timeout = 1000;   /* no pipe: a missed signal waits at most a second */
        }
        if (poll(fds, count, timeout) < 0 && errno != EINTR) {
            jw_log_warn("second screen: poll failed: %s", strerror(errno));
            usleep(50000);
        }
    }

    jw_ipc_server_close(server);
    jw_second_screen_render_shutdown();
    jw_second_window_shutdown();
    jw_second_fade_free(&fade);
    for (int i = 0; i < 2; i++) {
        if (s_wake_pipe[i] >= 0) close(s_wake_pipe[i]);
        if (s_art_pipe[i] >= 0) close(s_art_pipe[i]);
    }
    return exit_code;
}

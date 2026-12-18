/* The board's touchscreen, watched for activity and for taps; see
   xylem_touch_watch.h. */
#include "internal/platform/xylem_touch_watch.h"

#include "internal/core/log.h"
#include "internal/platform/xylem_board.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

/* The touchscreen's driver may load after jawakad starts, and a device that
   failed is unlikely to be back at once. */
#define JW_XYLEM_TOUCH_RESCAN_MS 5000u

/* A tap: one finger, down for no longer than this, and no further from where
   it landed than this share of the panel's longer side. Anything else is a
   press, a drag or a hand resting, and is nobody's to act on. */
#define JW_XYLEM_TAP_MAX_MS        400
#define JW_XYLEM_TAP_MAX_PERMILLE  30

static const char *jw__touch_name(void) {
    const char *name = getenv("JAWAKA_XYLEM_TOUCH_NAME");
    if (name && name[0]) {
        return name;
    }
    const char *node = getenv("JAWAKA_XYLEM_TOUCH_NODE");
    return node && node[0] == '/' ? node : jw_xylem_board_current()->touch_name;
}

static bool jw__touch_key_down(int fd) {
    unsigned char keys[KEY_MAX / 8 + 1];
    memset(keys, 0, sizeof(keys));
    if (ioctl(fd, EVIOCGKEY(sizeof(keys)), keys) < 0) {
        return false;
    }
    return (keys[BTN_TOUCH / 8] >> (BTN_TOUCH % 8)) & 1;
}

/* An axis's range as the device declares it; the panel's own size in pixels
   when it doesn't say (a stand-in in a test). */
static void jw__touch_range(int fd, unsigned code, int fallback_max, int *min, int *max) {
    struct input_absinfo info;
    memset(&info, 0, sizeof(info));
    if (ioctl(fd, EVIOCGABS(code), &info) == 0 && info.maximum > info.minimum) {
        *min = info.minimum;
        *max = info.maximum;
    } else {
        *min = 0;
        *max = fallback_max;
    }
}

static int jw__touch_open(const char *name) {
    const char *node = getenv("JAWAKA_XYLEM_TOUCH_NODE");
    if (node && node[0] == '/') {
        return open(node, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    }
    for (int i = 0; i < 32; i++) {
        char path[64];
        snprintf(path, sizeof(path), "/dev/input/event%d", i);
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) {
            continue;
        }
        char got[128];
        memset(got, 0, sizeof(got));
        if (ioctl(fd, EVIOCGNAME(sizeof(got) - 1), got) >= 0 && strcmp(got, name) == 0) {
            /* Never grabbed: its touches are the game's. */
            jw_log_info("touch: watching %s (%s)", path, name);
            return fd;
        }
        close(fd);
    }
    return -1;
}

static void jw__touch_forget_contact(jw_xylem_touch_watch *watch) {
    watch->touching = false;
    watch->contact_placed = false;
    watch->contact_moved = false;
    watch->contact_many = false;
    watch->contact_dead = false;
    watch->swipe_axis = 0;
}

static void jw__touch_close(jw_xylem_touch_watch *watch) {
    if (watch->fd >= 0) {
        close(watch->fd);
    }
    watch->fd = -1;
    /* A release that was never read must not hold the unit awake, nor count
       as a tap later. */
    jw__touch_forget_contact(watch);
    watch->began = false;
    watch->tapped = false;
    watch->swiped_axis = 0;
    watch->swiped = 0;
}

static long long jw__touch_event_ms(const struct input_event *ev) {
    return (long long)ev->input_event_sec * 1000LL + (long long)ev->input_event_usec / 1000LL;
}

static int jw__touch_permille(int value, int min, int max) {
    if (max <= min) {
        return 0;
    }
    long scaled = ((long)value - min) * 1000L / ((long)max - min);
    return scaled < 0 ? 0 : scaled > 1000 ? 1000 : (int)scaled;
}

/* A frame of events is complete: place a new contact where it is, or see how
   far a placed one has gone. */
static void jw__touch_frame(jw_xylem_touch_watch *watch) {
    if (!watch->touching || !watch->have_x || !watch->have_y) {
        return;
    }
    if (!watch->contact_placed) {
        watch->contact_placed = true;
        watch->start_x = watch->x;
        watch->start_y = watch->y;
        return;
    }
    int span_x = watch->max_x - watch->min_x, span_y = watch->max_y - watch->min_y;
    int limit = (span_x > span_y ? span_x : span_y) * JW_XYLEM_TAP_MAX_PERMILLE / 1000;
    int dx = watch->x - watch->start_x, dy = watch->y - watch->start_y;
    if (dx > limit || dx < -limit || dy > limit || dy < -limit) {
        watch->contact_moved = true;
    }
    if (!watch->contact_moved || watch->contact_many || watch->contact_dead) {
        return;
    }
    /* A swipe: along the axis it has gone further on as it sets out, and
       counted from where it landed, so none of the way is lost. */
    if (!watch->swipe_axis) {
        watch->swipe_axis = (dx < 0 ? -dx : dx) >= (dy < 0 ? -dy : dy) ? 'x' : 'y';
        watch->swipe_from = watch->swipe_axis == 'x' ? watch->start_x : watch->start_y;
        if (watch->swiped_axis != watch->swipe_axis) {
            watch->swiped_axis = watch->swipe_axis;
            watch->swiped = 0;
        }
    }
    int at = watch->swipe_axis == 'x' ? watch->x : watch->y;
    watch->swiped += (long)(at - watch->swipe_from) * 1000L;
    watch->swipe_from = at;
}

static void jw__touch_event(jw_xylem_touch_watch *watch, const struct input_event *ev) {
    if (ev->type == EV_ABS) {
        switch (ev->code) {
            case ABS_X:
            case ABS_MT_POSITION_X:
                if (!watch->contact_many || ev->code == ABS_X) {
                    watch->x = ev->value;
                    watch->have_x = true;
                }
                break;
            case ABS_Y:
            case ABS_MT_POSITION_Y:
                if (!watch->contact_many || ev->code == ABS_Y) {
                    watch->y = ev->value;
                    watch->have_y = true;
                }
                break;
            case ABS_MT_SLOT:
                /* A second finger: whatever this is, it isn't a tap. */
                if (ev->value > 0) {
                    watch->contact_many = true;
                }
                break;
            default:
                break;
        }
    } else if (ev->type == EV_KEY && ev->code == BTN_TOUCH) {
        if (ev->value != 0 && !watch->touching) {
            jw__touch_forget_contact(watch);
            watch->touching = true;
            watch->down_ms = jw__touch_event_ms(ev);
            watch->began = true;
        } else if (ev->value == 0 && watch->touching) {
            long long held = jw__touch_event_ms(ev) - watch->down_ms;
            if (watch->contact_placed && !watch->contact_moved && !watch->contact_many &&
                held >= 0 && held <= JW_XYLEM_TAP_MAX_MS) {
                watch->tapped = true;
                watch->tap_x = jw__touch_permille(watch->start_x, watch->min_x, watch->max_x);
                watch->tap_y = jw__touch_permille(watch->start_y, watch->min_y, watch->max_y);
            }
            jw__touch_forget_contact(watch);
        }
    } else if (ev->type == EV_SYN && ev->code == SYN_REPORT) {
        jw__touch_frame(watch);
    }
}

void jw_xylem_touch_watch_init(jw_xylem_touch_watch *watch) {
    if (!watch) {
        return;
    }
    memset(watch, 0, sizeof(*watch));
    watch->fd = -1;
}

int jw_xylem_touch_watch_fd(const jw_xylem_touch_watch *watch) {
    return watch ? watch->fd : -1;
}

bool jw_xylem_touch_watch_tick(jw_xylem_touch_watch *watch, uint64_t now_ms) {
    if (!watch) {
        return false;
    }
    if (watch->fd < 0) {
        const char *name = jw__touch_name();
        if (!name || now_ms < watch->next_scan_ms) {
            return false;
        }
        watch->next_scan_ms = now_ms + JW_XYLEM_TOUCH_RESCAN_MS;
        watch->fd = jw__touch_open(name);
        if (watch->fd < 0) {
            return false;
        }
        jw__touch_range(watch->fd, ABS_X, 1023, &watch->min_x, &watch->max_x);
        jw__touch_range(watch->fd, ABS_Y, 767, &watch->min_y, &watch->max_y);
        watch->have_x = watch->have_y = false;
        /* Opened under a finger: the press itself is already past, and what
           is left of it is no tap. */
        jw__touch_forget_contact(watch);
        if (jw__touch_key_down(watch->fd)) {
            watch->touching = true;
            watch->contact_moved = true;
            watch->contact_dead = true;
        }
    }

    bool touched = false;
    for (;;) {
        struct input_event events[32];
        ssize_t got = read(watch->fd, events, sizeof(events));
        if (got < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (errno != EAGAIN && errno != EWOULDBLOCK) {
                jw_log_warn("touch: lost the touchscreen: %s", strerror(errno));
                jw__touch_close(watch);
            }
            break;
        }
        if (got == 0) {
            break;
        }
        size_t count = (size_t)got / sizeof(events[0]);
        for (size_t i = 0; i < count; i++) {
            const struct input_event *ev = &events[i];
            if (ev->type == EV_SYN && ev->code == SYN_DROPPED) {
                /* Events were lost, a release maybe among them: ask, and
                   whatever contact this was is no tap any more. */
                bool down = jw__touch_key_down(watch->fd);
                jw__touch_forget_contact(watch);
                watch->touching = down;
                watch->contact_moved = true;
                watch->contact_dead = true;
                touched = true;
                continue;
            }
            if (ev->type == EV_ABS || (ev->type == EV_KEY && ev->code == BTN_TOUCH)) {
                touched = true;
            }
            jw__touch_event(watch, ev);
        }
    }
    return touched || watch->touching;
}

bool jw_xylem_touch_watch_began(jw_xylem_touch_watch *watch) {
    if (!watch || !watch->began) {
        return false;
    }
    watch->began = false;
    return true;
}

bool jw_xylem_touch_watch_take_tap(jw_xylem_touch_watch *watch, int *x_permille,
                                   int *y_permille) {
    if (!watch || !watch->tapped) {
        return false;
    }
    watch->tapped = false;
    if (x_permille) {
        *x_permille = watch->tap_x;
    }
    if (y_permille) {
        *y_permille = watch->tap_y;
    }
    return true;
}

bool jw_xylem_touch_watch_take_swipe(jw_xylem_touch_watch *watch, int *right_permille,
                                     int *down_permille) {
    if (right_permille) {
        *right_permille = 0;
    }
    if (down_permille) {
        *down_permille = 0;
    }
    if (!watch || !watch->swiped_axis || watch->swiped == 0) {
        return false;
    }
    bool across = watch->swiped_axis == 'x';
    long span = across ? (long)watch->max_x - watch->min_x : (long)watch->max_y - watch->min_y;
    if (span <= 0) {
        watch->swiped = 0;
        return false;
    }
    /* Whole thousandths only; what is short of one waits for the next call. */
    long permille = watch->swiped / span;
    if (permille == 0) {
        return false;
    }
    watch->swiped -= permille * span;
    if (across && right_permille) {
        *right_permille = (int)permille;
    } else if (!across && down_permille) {
        *down_permille = (int)permille;
    }
    return true;
}

void jw_xylem_touch_watch_shutdown(jw_xylem_touch_watch *watch) {
    if (watch) {
        jw__touch_close(watch);
    }
}

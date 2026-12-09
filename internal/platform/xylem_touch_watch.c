/* The board's touchscreen, watched for activity; see xylem_touch_watch.h. */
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

static void jw__touch_close(jw_xylem_touch_watch *watch) {
    if (watch->fd >= 0) {
        close(watch->fd);
    }
    watch->fd = -1;
    /* A release that was never read must not hold the unit awake. */
    watch->touching = false;
}

void jw_xylem_touch_watch_init(jw_xylem_touch_watch *watch) {
    if (!watch) {
        return;
    }
    watch->fd = -1;
    watch->touching = false;
    watch->next_scan_ms = 0;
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
        /* Opened under a finger: the press itself is already past. */
        watch->touching = jw__touch_key_down(watch->fd);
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
            if (ev->type == EV_KEY && ev->code == BTN_TOUCH) {
                watch->touching = ev->value != 0;
                touched = true;
            } else if (ev->type == EV_ABS) {
                touched = true;
            } else if (ev->type == EV_SYN && ev->code == SYN_DROPPED) {
                /* Events were lost, a release maybe among them: ask. */
                watch->touching = jw__touch_key_down(watch->fd);
                touched = true;
            }
        }
    }
    return touched || watch->touching;
}

void jw_xylem_touch_watch_shutdown(jw_xylem_touch_watch *watch) {
    if (watch) {
        jw__touch_close(watch);
    }
}

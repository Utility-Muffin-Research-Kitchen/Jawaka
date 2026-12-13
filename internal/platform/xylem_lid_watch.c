/* The lid switch, watched; see xylem_lid_watch.h. */
#include "internal/platform/xylem_lid_watch.h"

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

#define JW_XYLEM_LID_RESCAN_MS 5000u

static const char *jw__lid_name(void) {
    const char *name = getenv("JAWAKA_XYLEM_LID_NAME");
    if (name && name[0]) {
        return name;
    }
    const char *node = getenv("JAWAKA_XYLEM_LID_NODE");
    return node && node[0] == '/' ? node : jw_xylem_board_current()->lid_name;
}

static int jw__lid_open(const char *name) {
    const char *node = getenv("JAWAKA_XYLEM_LID_NODE");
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
            jw_log_info("lid: watching %s (%s)", path, name);
            return fd;
        }
        close(fd);
    }
    return -1;
}

/* The lid as the device has it now; open when it can't say (a stand-in in a
   test). */
static bool jw__lid_shut_now(int fd) {
    unsigned char switches[SW_MAX / 8 + 1];
    memset(switches, 0, sizeof(switches));
    if (ioctl(fd, EVIOCGSW(sizeof(switches)), switches) < 0) {
        return false;
    }
    return (switches[SW_LID / 8] >> (SW_LID % 8)) & 1;
}

/* The lid is `shut` now: a change is kept for whoever asks, and undoes the
   opposite one that nobody had asked about yet. */
static void jw__lid_is(jw_xylem_lid_watch *watch, bool shut) {
    if (shut == watch->shut) {
        return;
    }
    watch->shut = shut;
    if (shut) {
        if (watch->opened) {
            watch->opened = false;
        } else {
            watch->closed = true;
        }
    } else if (watch->closed) {
        watch->closed = false;
    } else {
        watch->opened = true;
    }
}

static void jw__lid_close(jw_xylem_lid_watch *watch) {
    if (watch->fd >= 0) {
        close(watch->fd);
    }
    watch->fd = -1;
    watch->closed = false;
    watch->opened = false;
}

void jw_xylem_lid_watch_init(jw_xylem_lid_watch *watch) {
    if (!watch) {
        return;
    }
    memset(watch, 0, sizeof(*watch));
    watch->fd = -1;
}

int jw_xylem_lid_watch_fd(const jw_xylem_lid_watch *watch) {
    return watch ? watch->fd : -1;
}

void jw_xylem_lid_watch_tick(jw_xylem_lid_watch *watch, uint64_t now_ms) {
    if (!watch) {
        return;
    }
    if (watch->fd < 0) {
        const char *name = jw__lid_name();
        if (!name || now_ms < watch->next_scan_ms) {
            return;
        }
        watch->next_scan_ms = now_ms + JW_XYLEM_LID_RESCAN_MS;
        watch->fd = jw__lid_open(name);
        if (watch->fd < 0) {
            return;
        }
        /* As it is found: no change, whichever way it is. */
        watch->shut = jw__lid_shut_now(watch->fd);
        watch->closed = false;
        watch->opened = false;
    }

    for (;;) {
        struct input_event events[16];
        ssize_t got = read(watch->fd, events, sizeof(events));
        if (got < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (errno != EAGAIN && errno != EWOULDBLOCK) {
                jw_log_warn("lid: lost the lid switch: %s", strerror(errno));
                jw__lid_close(watch);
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
                /* Events were lost: ask how it is. */
                jw__lid_is(watch, jw__lid_shut_now(watch->fd));
            } else if (ev->type == EV_SW && ev->code == SW_LID) {
                jw__lid_is(watch, ev->value != 0);
            }
        }
    }
}

bool jw_xylem_lid_watch_take_closed(jw_xylem_lid_watch *watch) {
    if (!watch || !watch->closed) {
        return false;
    }
    watch->closed = false;
    return true;
}

bool jw_xylem_lid_watch_take_opened(jw_xylem_lid_watch *watch) {
    if (!watch || !watch->opened) {
        return false;
    }
    watch->opened = false;
    return true;
}

bool jw_xylem_lid_watch_opened(const jw_xylem_lid_watch *watch) {
    return watch && watch->opened;
}

void jw_xylem_lid_watch_shutdown(jw_xylem_lid_watch *watch) {
    if (watch) {
        jw__lid_close(watch);
    }
}

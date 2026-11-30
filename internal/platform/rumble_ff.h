/* A rumble motor that the kernel offers as an input device with FF_RUMBLE
 * (mainline's pwm-vibrator), driven as one level that holds until it changes.
 *
 * Header-only; Linux only. */
#ifndef JW_PLATFORM_RUMBLE_FF_H
#define JW_PLATFORM_RUMBLE_FF_H

#include <fcntl.h>
#include <linux/input.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

/* The device by this evdev name, if it can rumble; -1 otherwise. Closing it
   stops the motor: the kernel drops the effects of a closed file. */
static inline int jw_rumble_ff_open(const char *name) {
    for (int i = 0; name && i < 32; i++) {
        char path[64];
        snprintf(path, sizeof(path), "/dev/input/event%d", i);
        int fd = open(path, O_RDWR | O_CLOEXEC);
        if (fd < 0) {
            continue;
        }
        char got[128] = {0};
        unsigned long ff[(FF_MAX + 8 * sizeof(unsigned long)) / (8 * sizeof(unsigned long))] = {0};
        const unsigned bits = 8 * sizeof(unsigned long);
        if (ioctl(fd, EVIOCGNAME(sizeof(got) - 1), got) >= 0 && strcmp(got, name) == 0 &&
            ioctl(fd, EVIOCGBIT(EV_FF, sizeof(ff)), ff) >= 0 &&
            (ff[FF_RUMBLE / bits] >> (FF_RUMBLE % bits)) & 1UL) {
            return fd;
        }
        close(fd);
    }
    return -1;
}

/* Run the motor at `magnitude` until the next call; 0 stops it. `effect` is
   the caller's, -1 before the first call. */
static inline bool jw_rumble_ff_set(int fd, int16_t *effect, uint16_t magnitude) {
    if (magnitude == 0 && *effect < 0) {
        return true;
    }
    if (magnitude > 0) {
        struct ff_effect e;
        memset(&e, 0, sizeof(e));
        e.type = FF_RUMBLE;
        e.id = *effect;
        e.u.rumble.strong_magnitude = magnitude;
        if (ioctl(fd, EVIOCSFF, &e) < 0) {
            return false;
        }
        *effect = e.id;
    }
    struct input_event play;
    memset(&play, 0, sizeof(play));
    play.type = EV_FF;
    play.code = (uint16_t)*effect;
    play.value = magnitude > 0 ? 1 : 0;
    return write(fd, &play, sizeof(play)) == (ssize_t)sizeof(play);
}

#endif /* JW_PLATFORM_RUMBLE_FF_H */

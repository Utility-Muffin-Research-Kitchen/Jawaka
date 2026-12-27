/* The Leaf device backend's xylem side.
 *
 * xylem is a mainline-kernel Buildroot OS. device_mlp1.c owns backlight,
 * performance, the PMIC hold time, and storage; this module owns power-supply
 * reads, audio routing, suspend, card lookup, launcher readiness, and USB
 * storage mode. Per-board definitions live in xylem_board.h.
 *
 * Mainline interfaces used here:
 *   - rk817-battery and rk817-charger (type USB), found by type;
 *   - the headphone jack as an input device, and speakers and headphones
 *     either on one card switched in its mixer (mlp1) or on a card and a
 *     PulseAudio sink each (rgdsplus);
 *   - PulseAudio through the default client config (pactl);
 *   - deep suspend with wake by the power key, which leaves the panel lit
 *     unless the backlight is blanked first.
 *
 * Only built for a board. */
#ifndef JW_PLATFORM_DEVICE_MLP1_XYLEM_H
#define JW_PLATFORM_DEVICE_MLP1_XYLEM_H

#include <stdbool.h>
#include <stddef.h>

#include "internal/platform/device.h"
#include "internal/platform/xylem_board.h"

/* Backend init and shutdown: the codec routing, and the jack device. */
void jw_mlp1_xylem_init(void);
void jw_mlp1_xylem_shutdown(void);

/* Battery percent and charger state, from the supplies found by type. Leaves
   a field alone when it cannot be read. */
void jw_mlp1_xylem_get_power_status(jw_platform_status *out);

/* A file of the panel's backlight ("brightness", "actual_brightness", ...).
   Good until this thread's next call. */
const char *jw_mlp1_xylem_backlight(const char *attr);
/* Blank the screen, or light it again. A second panel goes dark with it, and
   is lit again only while something shows there (below). While a TV has the
   picture alone the panel stays dark whatever is asked: the OS has turned it
   off, and it is lit once the TV is gone. The TV's own picture goes off and on
   with the screen, a moment later (xylem_display.h). 0 on success. */
int  jw_mlp1_xylem_blank(bool blank);
/* The same for the panel whose backlight is `backlight_dir`: its bl_power and
   nothing else. */
int  jw_mlp1_xylem_panel_power(const char *backlight_dir, bool blank);
/* A TV may come or go at any time, and the OS turns the panel off and on with
   it. Put the backlight where the screen's blanking and the TV have it, at a
   change and whenever a panel that should be dark is lit: a wake may have lit
   it just before the TV took over, and the OS lights a panel Leaf had blanked.
   Reads two small files at most; call it from jawakad's loop. */
void jw_mlp1_xylem_follow_tv(void);
/* A board with a second panel, while the display runs on both: whether
   something shows on the second one now. It is lit while that is so and the
   screen isn't blanked, at the first panel's level, and dark otherwise. Writes
   the backlight each time, so call it again after the display has restarted
   (a panel the display turns on comes up lit). Nothing on a board with one
   panel. */
void jw_mlp1_xylem_second_panel(bool shows);
/* The first panel's new raw level, for the second one while it is lit. */
void jw_mlp1_xylem_second_panel_level(int raw);

/* Actions that are not implemented on xylem (auto-sleep); the backend answers
   UNSUPPORTED. */
bool jw_mlp1_xylem_action_unsupported(jw_platform_action action);

/* Audio: speaker and wired headphones on the rk817, and a USB sound card, a
   Bluetooth headset (xylem_bt_audio.h) and a TV as PulseAudio sinks. */
jw_platform_audio_output jw_mlp1_xylem_audio_output(void);
unsigned jw_mlp1_xylem_audio_outputs(void);
/* Route to an output that is there. 0 on success, -1 otherwise. */
int  jw_mlp1_xylem_route_audio(jw_platform_audio_output output);
/* The headphone jack's input device, for the daemon's poll set; -1 if none. */
int  jw_mlp1_xylem_jack_fd(void);
/* Follow a jack edge, or a Bluetooth headset coming or going; returns
   JW_PLATFORM_AUDIO_EVENT_* bits. */
unsigned jw_mlp1_xylem_audio_tick(void);
/* Try again what PulseAudio refused because it wasn't up yet, or lost by
   starting again, where a route is a sink: the route, and the level last asked
   for.
   Returns JW_PLATFORM_AUDIO_EVENT_* bits. */
unsigned jw_mlp1_xylem_audio_retry(void);
/* A level PulseAudio refused, for then; -1 once one is taken. */
void jw_mlp1_xylem_volume_refused(int percent);
/* The stored levels: a TV's own and the one the other outputs share; -1 where
   none is. They come into force when the route next changes. */
void jw_mlp1_xylem_levels(int shared, int tv);
/* A level was chosen for the output that plays. */
void jw_mlp1_xylem_level_set(int percent);
/* Re-read the jack and put the route back where it belongs. */
void jw_mlp1_xylem_audio_reconcile(const char *reason);
/* True when the default PulseAudio sink has its device open (RUNNING or
   IDLE), so suspending it around a system sleep closes the device. */
bool jw_mlp1_xylem_sink_open(void);

/* Cards. The launcher root (SDCARD_PATH) may be a directory on the root
   filesystem rather than a card of its own. The second slot's card has one
   mount point, $UMRK_SECONDARY_SDCARD_PATH, else /roms. */
const char *jw_mlp1_xylem_secondary_mount(void);
/* The volume of the card in the second slot, found by its SD controller: its
   first partition (/dev/mmcblkNp1), or the whole card (/dev/mmcblkN) when it
   has no partitions; false when the slot is empty. */
bool jw_mlp1_xylem_secondary_block(char *out, size_t out_size);
/* The same for the slot at `slot_dir` (its controller's mmc_host folder), with
   device nodes in `dev_dir`: for the test. */
bool jw_mlp1_xylem_slot_block(const char *slot_dir, const char *dev_dir,
                              char *out, size_t out_size);
/* The device of the mount holding `path` (the longest mount point that is
   `path` or one of its parents); false when /proc/mounts can't be read. */
bool jw_mlp1_xylem_containing_mount(const char *path, char *device, size_t device_size);

/* The launcher is up (its first frame on screen, input open): tell the OS by
   creating the file named in $LEAF_XYLEM_READY_FILE, when it names one. The
   OS's boot hook waits for it to count the boot as good. Once per jawakad;
   a failure is logged and changes nothing else. */
void jw_mlp1_xylem_launcher_ready(void);

/* USB storage mode ("Connect to a computer"). The OS reads a one-shot mark at
   its next boot and, instead of starting Leaf, shares the games partition and
   the second card with a computer over the cable; that boot removes the mark,
   so the one after is normal. The OS names the mark's path in
   $LEAF_XYLEM_USB_STORAGE_MARK (Green Genes: /data/xylem/usb-storage) and
   leaves it unset when it has no such mode.
   _available: the OS names a mark whose directory exists.
   _request: create the mark, flushed to the card; 0 on success.
   _cancel: remove it again (the restart was refused). */
bool jw_mlp1_xylem_usb_storage_available(void);
int  jw_mlp1_xylem_usb_storage_request(void);
void jw_mlp1_xylem_usb_storage_cancel(void);

/* Suspend to RAM: blank the backlight, have the OS put the radios away, write
   `mem`, unblank and put `restore_brightness_raw` back (when > 0); the radios
   come back on a thread. Blocks until resume. 0 when the kernel suspended and
   resumed. The caller suspends and resumes the PulseAudio sink around it. */
int  jw_mlp1_xylem_suspend(int restore_brightness_raw);

/* Period (90 minutes) and slack for the asleep RTC battery-check wakealarm. */
#ifndef JW_XYLEM_RTC_WAKEALARM_SECONDS
#define JW_XYLEM_RTC_WAKEALARM_SECONDS       5400L
#endif
#ifndef JW_XYLEM_RTC_WAKEALARM_SLACK_SECONDS
#define JW_XYLEM_RTC_WAKEALARM_SLACK_SECONDS 5L
#endif

/* Predicate checked after an RTC wakealarm wake before re-entering `mem`.
   Return true when user wake input (lid opened, power key, or a button) came
   since then, so the device wakes instead of going back to sleep. `since_ms` is
   the time awake since just before this `mem`, sleep not included: a press from
   before it, or from an earlier round of the loop, is not a reason to wake. */
typedef bool (*jw_mlp1_xylem_wake_pending_fn)(void *userdata, uint64_t since_ms);

/* Overridable paths for testing the suspend + 90-minute RTC wakealarm loop
   without hardware or root. NULL fields use the real sysfs paths. Optional
   backlight fields manage panel blanking/brightness across suspend cycles. */
typedef struct {
    const char *power_state_path;
    const char *rtc_since_epoch_path;
    const char *rtc_wakealarm_path;
    const char *power_supply_dir;
    int (*write_mem)(const char *path, void *userdata);
    void *write_mem_userdata;
    const char *backlight_dir;
    const char *second_backlight_dir;
    int restore_brightness_raw;
    bool second_panel_shows;
} jw_mlp1_xylem_suspend_paths;

/* Set or clear the wake-input predicate consulted by jw_mlp1_xylem_suspend(). */
void jw_mlp1_xylem_set_wake_pending_cb(jw_mlp1_xylem_wake_pending_fn cb,
                                       void *userdata);

/* Run the suspend + 90-minute RTC wakealarm loop. Sets `*out_low_battery` to
   true when a wake measures battery < 3.50 V off-charger. Returns 0 when the
   kernel suspended and exited cleanly, or -1 when suspend failed. */
int  jw_mlp1_xylem_suspend_loop(const jw_mlp1_xylem_suspend_paths *paths,
                                jw_mlp1_xylem_wake_pending_fn wake_pending,
                                void *userdata,
                                bool *out_low_battery);

/* True once when the last jw_mlp1_xylem_suspend() exited because a wake
   measured battery voltage < 3.50 V while not on a charger. */
bool jw_mlp1_xylem_take_low_battery_wake(void);

#endif /* JW_PLATFORM_DEVICE_MLP1_XYLEM_H */

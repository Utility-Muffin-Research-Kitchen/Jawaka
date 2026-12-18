/* Wi-Fi and Bluetooth radios on xylem (OS=xylem, -DJW_OS_XYLEM).
 *
 * The OS owns the radios. Its one script, /usr/sbin/xylem-radio, finds the
 * chip, loads the modules, runs wpa_supplicant and bluetoothd, and remembers
 * what the user chose:
 *
 *   xylem-radio wifi|bluetooth on|off|status      status: on, off or none
 *   xylem-radio suspend | resume                  around "mem"
 *
 * Leaf only runs it, the same on every board. No script means an image without
 * radios. Contract: umrk-workspace/plans/xylem/ds-plus-and-radios.md.
 *
 * $LEAF_XYLEM_RADIO names another script (tests, the lab). */
#ifndef JW_PLATFORM_XYLEM_RADIO_H
#define JW_PLATFORM_XYLEM_RADIO_H

#include <stdbool.h>

typedef enum {
    JW_XYLEM_RADIO_WIFI = 0,
    JW_XYLEM_RADIO_BLUETOOTH,
    JW_XYLEM_RADIO_COUNT,
} jw_xylem_radio;

typedef enum {
    JW_XYLEM_RADIO_UNKNOWN = -1,   /* the script did not answer */
    JW_XYLEM_RADIO_OFF = 0,
    JW_XYLEM_RADIO_ON,
    JW_XYLEM_RADIO_NONE,           /* the board has no such radio */
} jw_xylem_radio_state;

/* The script is there. One access(2); safe on any thread at any rate. */
bool jw_xylem_radio_present(void);

/* The board has this radio. Runs the script the first time, and again, on a
 * thread, while the answer is "none" (every 30 s) or missing (every 5 s). A
 * radio once seen stays. */
bool jw_xylem_radio_available(jw_xylem_radio radio);

/* Is the radio on. While a switch is under way, what it is switching to.
 * Otherwise the script's last answer, refreshed on a thread when it is older
 * than 2 s, so only the first call ever waits for the script. */
bool jw_xylem_radio_is_on(jw_xylem_radio radio);

/* Switch the radio on a thread (on can take 10 s). The last call wins when
 * they overlap. `done` (may be NULL) runs on that thread after a successful
 * switch, before the switch counts as finished. 0 when started. */
int  jw_xylem_radio_set(jw_xylem_radio radio, bool on, void (*done)(bool on));

/* A switch started here is under way; *on is what it is switching to. */
bool jw_xylem_radio_pending(jw_xylem_radio radio, bool *on);

/* How the last switch started here ended: 1 done, -1 failed, 0 nothing to
 * report. Reports it once; *on is what it switched to. */
int  jw_xylem_radio_take_result(jw_xylem_radio radio, bool *on);

/* Switch the radio and wait, at most 30 s. No threads and no locks, so it is
 * safe in a forked child. 0 on success. */
int  jw_xylem_radio_run(jw_xylem_radio radio, bool on);

/* Before "mem": wait for the OS to put the radios away, at most 8 s. After it:
 * bring them back on a thread. Both do nothing without the script. */
void jw_xylem_radio_suspend(void);
void jw_xylem_radio_resume(void);

#endif /* JW_PLATFORM_XYLEM_RADIO_H */

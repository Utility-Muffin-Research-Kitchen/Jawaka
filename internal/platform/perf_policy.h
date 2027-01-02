#ifndef JW_PLATFORM_PERF_POLICY_H
#define JW_PLATFORM_PERF_POLICY_H

#include "internal/platform/device.h"

/* The AUTO game profile for a system: which profile the device picks when
 * nothing has overridden it.
 *
 * `system` is the launch's system id (or, when metadata is unavailable, the
 * ROM folder name the compatibility scanner stored). NULL or empty means no
 * preference, which resolves to the balanced profile.
 *
 * `refresh_hz` is the live display rate, -1 when unknown. Above 60 Hz every
 * game resolves to performance: each frame gets one refresh of time instead of
 * two, and balanced's governors do not always ramp in time. */
jw_platform_perf_profile jw_platform_perf_auto_profile_for_system(const char *system,
                                                                  int refresh_hz);

/* The profile a game actually runs with, once the session, game, system and
 * global settings have all had their say. `requested` is their resolved answer,
 * AUTO when none of them chose one.
 *
 * The rule is keyed on the system rather than the core, because every emulator
 * choice a system offers runs the same content on the same hardware.
 *
 * Dreamcast-family games always run in performance. DC, NAOMI and ATOMISWAVE
 * each offer the standalone Flycast plus the Flycast libretro choices, and the
 * device is expected to hold full speed for all of them; that is a contract
 * for the Dreamcast family, not a default the player can override per session,
 * game, system or global setting. The forced value therefore wins over an
 * explicit request for another profile.
 *
 * Every other system keeps the player's choice: a Balanced, Battery Saver,
 * Performance or Custom override is honored, and AUTO falls back to
 * jw_platform_perf_auto_profile_for_system(), which also applies the refresh
 * rule. The refresh rule is a default, not a contract: it never overrides an
 * explicit choice.
 *
 * The frontend and sleep profiles describe the idle device, not a running
 * game, and the daemon applies them with no system at all. A NULL or empty
 * system therefore keeps whatever was requested, so a Dreamcast game cannot
 * drag the idle device into performance after it exits. */
jw_platform_perf_profile jw_platform_perf_game_profile(const char *system,
                                                       int refresh_hz,
                                                       jw_platform_perf_profile requested);

/* ---- The launcher's input boost (perf_boost.h) ------------------------------
 *
 * The launcher's UI is latency-bound and idles between presses, so schedutil
 * has the CPU at its lowest step when a press starts an animation, and the
 * frame that answers it is drawn while the clock catches up. Raising the
 * CPU's floor while a button or direction is held and for a moment after
 * fixes most of it. On a stock MLP1 it cut press to frame by a third to a
 * half (Tabs' tab switch 41-46 to 25-27 ms, opening a system at worst 113 to
 * 45 ms); under xylem scroll frames that took two refreshes went from 14-17%
 * to none. A GPU floor of 400 or 600 MHz measured no different. Only the
 * launcher gets it: plain apps and games run on their profile alone.
 *
 * With Leaf's window on a second screen the GPU's floor goes up too. Both
 * screens then change at every press, and on an RG DS Plus, at the 200 MHz it
 * rests on, the GPU can't draw both within a refresh: each got every second
 * one only. Its governor looks every 100 ms, by which time most of the
 * animation is over. At 300 MHz a refresh still went missing now and then, at
 * 400 none did.
 *
 * The numbers are the RK356x CPU table's. */

/* The CPU's floor while the boost is up, in kHz: the lowest available
   frequency at or above it. */
#define JW_PLATFORM_PERF_INPUT_BOOST_CPU_KHZ 1416000
/* The GPU's, with a second screen in use. */
#define JW_PLATFORM_PERF_INPUT_BOOST_GPU_KHZ 400000
/* How long the boost lasts after the last release. */
#define JW_PLATFORM_PERF_INPUT_BOOST_MS 250
/* While something is held, how long after the latest input the boost lets go
   anyway, in case the release was lost. */
#define JW_PLATFORM_PERF_INPUT_BOOST_HELD_MAX_MS 10000
/* How long it lasts when the launcher comes back after a game or an app, to
   cover the launcher's start. */
#define JW_PLATFORM_PERF_LAUNCHER_START_BOOST_MS 1000

/* The frequency a floor resolves to against a space-separated list of
 * available frequencies: the lowest at or above `wanted`, the highest when
 * none is, the lowest when `wanted` <= 0. -1 when the list has no frequency. */
int jw_platform_perf_pick_floor(const char *available, int wanted);

#endif

/* The panel's refresh rate, colour temperature and screen count on xylem, and
 * the TV on a board with an HDMI port.
 *
 * The OS owns the compositor, so the rate is Weston's output mode and the OS
 * sets it. Its one script, /usr/sbin/xylem-display, keeps the board's rates
 * and the rate chosen, and restarts Weston at a new one:
 *
 *   xylem-display rates          the rates offered, low to high, on one line
 *                                ("60 100 120"); nothing on a board with one
 *   xylem-display rate HZ        choose HZ (kept by the OS) and restart Weston
 *                                at it; Weston's clients lose their compositor
 *
 * and writes the rate the running Weston was started at, one line, to
 * /run/xylem/display-rate. No script means an image without the choice.
 * Contract: umrk-workspace/plans/xylem/refresh-rate.md.
 *
 * On images that support colour temperature, the same script keeps and applies
 * it live without restarting Weston:
 *
 *   xylem-display info           key=value lines; includes "temperature=K"
 *                                (chosen kelvin, 6500 when none) and
 *                                "temperature-applied=K" when offered
 *   xylem-display temperature    print the chosen value in kelvin, one line
 *   xylem-display temperature K  choose K (4000..10000; 6500 = no correction),
 *                                keep it across reboots and apply it live
 *
 * A board with two panels to use (the RG DS Plus) can run the display on one
 * of them or on both, and the same script keeps that choice too:
 *
 *   xylem-display info           "screens=" is among its lines only where
 *                                there are two panels to use
 *   xylem-display screens N      choose 1 or 2 (kept by the OS); the display
 *                                takes it at its next start
 *   xylem-display restart        start the display again now, where Leaf's
 *                                start runs it; Weston's clients lose it
 *
 * and the number the running Weston was started with is one line in
 * /run/xylem/display-screens. Contract:
 * umrk-workspace/plans/xylem/two-screens/switch.md.
 *
 * On a board with an HDMI port the OS puts the picture on a TV by itself, and
 * the same script keeps where it goes:
 *
 *   xylem-display info           "hdmi=" is among its lines only where there
 *                                is a port the OS can use: tv until chosen
 *   xylem-display hdmi           print the choice, one line
 *   xylem-display hdmi WORD      choose tv (the TV alone, the panel off), both
 *                                or off (the port isn't used); kept by the OS
 *                                and taken by the running compositor at once
 *   xylem-display hdmi-picture WORD
 *                                off: no signal to the TV, and no screen is
 *                                turned on, until on. Not kept: a compositor
 *                                starts with it on. "hdmi-picture=" in info
 *                                says which. Programs go on as with it on
 *
 * What the screens show now is one line in /run/xylem/display/hdmi-active:
 * "off", or "tv 1280x720@60" / "both 1280x720@60" with the TV's mode. Each
 * change replaces the file, and there is none on a board without a port. With
 * the picture off it still says what would be shown.
 * Weston's clients never hear of a TV: they keep drawing for the panel, and
 * the TV shows that picture in its middle. The OS turns the panel and its
 * backlight off and on again. Contract: leaf-contracts docs/xylem-os.md, "A TV
 * on the HDMI port".
 *
 * $LEAF_XYLEM_DISPLAY names another script, $LEAF_XYLEM_DISPLAY_RATE another
 * rate file, $LEAF_XYLEM_DISPLAY_SCREENS another screens file and
 * $LEAF_XYLEM_DISPLAY_HDMI_ACTIVE another hdmi-active file (tests, the lab). */
#ifndef JW_PLATFORM_XYLEM_DISPLAY_H
#define JW_PLATFORM_XYLEM_DISPLAY_H

#include <stdbool.h>

/* The OS offers a choice of rates: two or more. Asks the script the first
 * time (at most 2 s) and keeps the answer for the process's life. */
bool jw_xylem_display_offered(void);

/* `hz` is one of the rates offered. */
bool jw_xylem_display_offers(int hz);

/* The rate the running compositor was started at, in Hz; -1 when unknown.
 * One read of a small file: cheap enough for every status. */
int  jw_xylem_display_rate(void);

/* Choose `hz` and return at once: a detached child runs the script, which
 * restarts Weston, then kills jawaka-launcher, which has lost its compositor,
 * so jawakad starts a fresh one on the new one (the OSD starts again by
 * itself). 0 when started; -1 when `hz` isn't offered or the child couldn't
 * start. */
int  jw_xylem_display_set(int hz);

/* The OS offers colour temperature control. Asks `info` the first time (at
 * most 2 s), keeps the answer for the process's life and keeps the
 * `temperature=` value from that same answer. */
bool jw_xylem_display_temperature_offered(void);

/* The chosen colour temperature in kelvin, from that `info` answer and updated
 * by every successful set; -1 when not offered. Runs no script per call. */
int  jw_xylem_display_temperature(void);

/* Choose `kelvin` and wait for the script to apply it live (at most 2 s).
 * 0 on exit 0 (updating the cached value); -1 otherwise, logging stderr. */
int  jw_xylem_display_set_temperature(int kelvin);

/* The OS has two panels to use here and offers the choice. Asks the script
 * the first time (at most 2 s) and keeps the answer for the process's life,
 * so ask only on a board with a second panel. */
bool jw_xylem_display_screens_offered(void);

/* How many panels the running compositor was started with: 2, or 1 for
 * anything else (one panel, no file, no compositor yet). One read of a small
 * file. */
int  jw_xylem_display_screens(void);

/* Choose 1 or 2 screens and start the display again with them. The choice is
 * made before this returns (at most 2 s); the restart is a detached child,
 * which then kills jawaka-launcher as jw_xylem_display_set does. 0 when the
 * choice was kept and the restart started; -1 when the OS offers no choice,
 * refused this one (what it said is logged) or the child couldn't start.
 * Nothing is restarted after a -1. */
int  jw_xylem_display_set_screens(int count);

/* Where the picture goes with a TV on the HDMI port. The same numbers are the
 * platform's (device.h: hdmi_output_mode, hdmi_active, set-hdmi-output). */
typedef enum {
    JW_XYLEM_HDMI_OFF  = 0,   /* the panel alone */
    JW_XYLEM_HDMI_TV   = 1,   /* the TV alone, the panel off */
    JW_XYLEM_HDMI_BOTH = 2,   /* the same on both */
} jw_xylem_hdmi;

/* The OS can put the picture on a TV here. Asks `info` the first time (at
 * most 2 s) and keeps the answer for the process's life, and the choice from
 * that same answer. */
bool jw_xylem_display_hdmi_offered(void);

/* The choice, a jw_xylem_hdmi, updated by every set; -1 when not offered.
 * Runs no script per call. A choice says nothing about a TV being there. */
int  jw_xylem_display_hdmi(void);

/* Choose, and wait for the running compositor to take it (at most 2 s). 0 once
 * it has; -1 when it isn't offered, isn't one of the three, or failed (what
 * the script said is logged). The OS may have kept a choice that failed, so
 * the script is asked again for what it is now. */
int  jw_xylem_display_set_hdmi(int choice);

/* What the screens show now. */
typedef struct {
    jw_xylem_hdmi active;
    int width, height, hz;    /* the TV's mode; 0 while active is off, or unknown */
} jw_xylem_hdmi_now;

/* One read of a small file: cheap enough for every status and every backlight
 * write. Off when there is no file or it names nothing known. */
void jw_xylem_display_hdmi_now(jw_xylem_hdmi_now *out);

/* The rate programs' frames follow, in Hz, on a panel running at `panel_hz`
 * (-1 when unknown): the TV's while it has the picture alone, the faster of
 * the two while both show it, and the panel's otherwise. */
int  jw_xylem_hdmi_frame_rate(const jw_xylem_hdmi_now *now, int panel_hz);

/* The TV has the picture and the panel is off, so its backlight must stay
 * off too. */
bool jw_xylem_display_tv_alone(void);

/* Turn the TV's picture off with the screen, or on again, whether or not a TV
 * is there: one that comes later takes it too. Returns at once. A thread runs
 * the script, one word at a time and the last one wins; a failure is logged
 * and tried twice more. Nothing where HDMI isn't offered. */
void jw_xylem_display_set_picture(bool on);

/* Wait at most `wait_ms` for the OS to have taken the last word; false when it
 * hasn't. */
bool jw_xylem_display_settle_picture(int wait_ms);

/* For a start: the picture on again when the OS said it was off, which an
 * earlier jawakad that ended in the dark leaves behind. */
void jw_xylem_display_recover_picture(void);

#endif /* JW_PLATFORM_XYLEM_DISPLAY_H */

/* Bluetooth audio on xylem (OS=xylem): no BlueALSA. A connected headset is a
 * PulseAudio sink whose name starts "bluez_sink.", so routing to it is making
 * it the default sink and moving the running streams there. Games need nothing
 * else: RetroArch is a PulseAudio client and SDL reaches it through ALSA's
 * pulse plugin.
 *
 * All of it runs on jawakad's loop thread. */
#ifndef JW_PLATFORM_XYLEM_BT_AUDIO_H
#define JW_PLATFORM_XYLEM_BT_AUDIO_H

#include <stdbool.h>

/* Follow the sinks: keeps `pactl subscribe` running while there is a Bluetooth
 * adapter and lists the sinks again when it reports one coming or going. Call
 * on every pass; with nothing to do it is a read that returns EAGAIN. */
void jw_xylem_bt_audio_tick(void);

/* Look again at the next tick (a wake: events may have been lost). */
void jw_xylem_bt_audio_resync(void);

/* A headset's sink is there, as of the last tick. */
bool jw_xylem_bt_audio_present(void);

/* The event pipe for the daemon's poll set, -1 when not running. */
int  jw_xylem_bt_audio_fd(void);

/* Play on the headset. 0 on success. */
int  jw_xylem_bt_audio_route(void);

/* Play on the board again: on `sink`, or NULL for its first that is not a
 * headset's (a board with one). */
void jw_xylem_bt_audio_leave(const char *sink);

/* End the event child. */
void jw_xylem_bt_audio_stop(void);

#endif /* JW_PLATFORM_XYLEM_BT_AUDIO_H */

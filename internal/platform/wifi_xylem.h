/* wifi_mlp1.c's xylem side (OS=xylem): what does not go through wpa_cli.
 *
 * On xylem the OS runs wpa_supplicant and DHCP, its wpa_supplicant.conf is
 * live and durable (save_config is enough), and the radio is xylem_radio.h's.
 * wifi_mlp1.c keeps everything that is the same wpa_supplicant on both. */
#ifndef JW_PLATFORM_WIFI_XYLEM_H
#define JW_PLATFORM_WIFI_XYLEM_H

#include <stdbool.h>

/* wpa_supplicant's control socket is there to talk to. */
bool jw_xylem_wifi_up(void);

/* Signal of the current association in dBm, 0 when there is none. Asks
 * wpa_supplicant over its control socket, without a process, in 300 ms at
 * most: mainline has no /proc/net/wireless unless the kernel is built with
 * wireless extensions, and rtw88's number there is not the vendor driver's. */
int jw_xylem_wifi_rssi(void);

/* One network={} block of a wpa_supplicant.conf. */
typedef struct {
    char ssid[64];       /* decoded bytes */
    char psk[160];       /* as set_network takes it: 64 hex digits or "quoted" */
    char key_mgmt[64];   /* "" when the block names none */
    int  pmf;            /* ieee80211w, -1 when the block names none */
    bool hidden;         /* scan_ssid=1 */
} jw_xylem_wifi_profile;

/* Read the blocks of `path` that have an SSID. The number read, at most max;
 * -1 when the file can't be opened. Keys stay in *out alone. */
int jw_xylem_wifi_read_conf(const char *path, jw_xylem_wifi_profile *out, int max);

#endif /* JW_PLATFORM_WIFI_XYLEM_H */

#ifndef JW_PLATFORM_PLATFORM_ID_H
#define JW_PLATFORM_PLATFORM_ID_H

/* The boards Leaf runs on as the device's own launcher, as against the host
   builds. They share the card layout, the paths and the settings; only the id
   below, which every one of those paths carries, differs. */
#if defined(PLATFORM_MLP1) || defined(PLATFORM_RGDSPLUS)
#define JW_LEAF_DEVICE 1
#endif

/* The board's facts that must be known when compiling; what can be looked up
   is in xylem_board.h. Host builds stand in for the MLP1. */
#if defined(PLATFORM_RGDSPLUS)
#define JW_LEAF_DEVICE_ID     "rgdsplus"
#define JW_LEAF_DEVICE_NAME   "Anbernic RG DS Plus"
#define JW_LEAF_LED_RING      0
#define JW_LEAF_SCREEN_WIDTH  1024
#define JW_LEAF_SCREEN_HEIGHT 768
#define JW_LEAF_PANEL_TURN    0
#else
#define JW_LEAF_DEVICE_ID     "mlp1"
#define JW_LEAF_DEVICE_NAME   "Miniloong Pocket 1"
#define JW_LEAF_LED_RING      1
#define JW_LEAF_SCREEN_WIDTH  960
#define JW_LEAF_SCREEN_HEIGHT 720
/* Quarter turns clockwise from the panel's own scanout to the picture the user
   sees: the MLP1's 720x960 panel sits on its side. For what draws to the
   framebuffer itself (jawaka-osd --screen on xylem). */
#define JW_LEAF_PANEL_TURN    1
#endif

const char *jw_platform_compiled_id(void);

/* Device/system facts for the About screen. */
typedef struct {
    char os_version[48];   /* stock OS version string, e.g. "1.3.0.32"; on xylem
                              its os-release's, e.g. "xylem beta1 (b73b9a7)" */
    char kernel[64];       /* uname release, e.g. "5.10.209" */
    char device[80];       /* raw device-tree model, e.g. "Rockchip RK3566 RK817 MANGMI LP4X Board" */
    char soc[48];          /* parsed SoC marketing name, e.g. "Rockchip RK3566"; "" if unknown */
    char pmic[24];         /* parsed power-management IC, e.g. "RK817"; "" if unknown */
    char board[24];        /* parsed board / ODM name, e.g. "MANGMI"; "" if unknown */
    char ram_type[16];     /* parsed memory technology, e.g. "LPDDR4X"; "" if unknown */
    char ip[40];           /* legacy alias for ipv4; "" if none */
    char ipv4[40];         /* primary non-loopback IPv4, prefers wlan; "" if none */
    char ipv6[72];         /* primary non-loopback IPv6; link-local includes %iface */
#ifdef JW_OS_XYLEM
    char usb_ipv4[40];     /* the USB cable's (usb0) IPv4; "" if none */
    char wifi_ipv4[40];    /* Wi-Fi's (wlan*) IPv4; "" if none */
#endif
    long mem_total_kb;     /* -1 if unknown */
    long mem_avail_kb;     /* -1 if unknown */
    long sd_total_mb;      /* -1 if unknown */
    long sd_free_mb;       /* -1 if unknown */
    int  battery_percent;  /* -1 if unknown */
    int  charging;         /* 1 if charging, else 0 */
    int  cpu_temp_c;       /* -1 if unknown */
    long uptime_s;         /* -1 if unknown */
} jw_system_info;

/* Fill out with best-effort device facts. Unknown strings are left empty and
 * unknown numbers set to -1. fs_path is any path on the filesystem whose
 * free/total space should be reported (e.g. the SD card root or DB path). */
void jw_platform_system_info(const char *fs_path, jw_system_info *out);

#ifdef JW_OS_XYLEM
#include <stddef.h>
/* The OS's name and version from an os-release file at `path`: "NAME VERSION"
 * ("xylem beta1 (b73b9a7)"), else PRETTY_NAME, else NAME; "" when the file is
 * missing or names neither. */
void jw_platform_os_release_version(const char *path, char *out, size_t out_size);
#endif

#endif /* JW_PLATFORM_PLATFORM_ID_H */

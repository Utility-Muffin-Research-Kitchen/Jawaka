/* The CRTC that drives the panel Leaf draws on, for grabbing what it shows on a
 * board with more than one (xylem).
 *
 * Header-only; Linux only. */
#ifndef JW_PLATFORM_DRM_PANEL_H
#define JW_PLATFORM_DRM_PANEL_H

#include "internal/platform/xylem_board.h"

#include <drm/drm.h>
#include <drm/drm_mode.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define JW_DRM_PANEL_MAX_CONNECTORS 16

/* Whether this is the connector the kernel calls `name` ("DSI-2"). */
static inline bool jw_drm_connector_is(uint32_t type, uint32_t type_id, const char *name) {
    const char *kind = type == DRM_MODE_CONNECTOR_DSI      ? "DSI"
                     : type == DRM_MODE_CONNECTOR_HDMIA    ? "HDMI-A"
                     : type == DRM_MODE_CONNECTOR_eDP      ? "eDP"
                                                           : NULL;
    char got[32];
    if (!kind) {
        return false;
    }
    snprintf(got, sizeof(got), "%s-%u", kind, (unsigned)type_id);
    return strcmp(got, name) == 0;
}

/* The CRTC this connector of an open card is on, or -1. */
static inline int jw_drm_connector_crtc_on(int fd, const char *name) {
    uint32_t ids[JW_DRM_PANEL_MAX_CONNECTORS];
    struct drm_mode_card_res res;
    memset(&res, 0, sizeof(res));
    if (ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res) != 0) {
        return -1;
    }
    uint32_t count = res.count_connectors;
    if (count > JW_DRM_PANEL_MAX_CONNECTORS) {
        return -1;
    }
    memset(&res, 0, sizeof(res));
    res.connector_id_ptr = (uint64_t)(uintptr_t)ids;
    res.count_connectors = count;
    if (ioctl(fd, DRM_IOCTL_MODE_GETRESOURCES, &res) != 0) {
        return -1;
    }
    for (uint32_t i = 0; i < count && i < res.count_connectors; i++) {
        struct drm_mode_modeinfo mode;
        struct drm_mode_get_connector conn;
        memset(&conn, 0, sizeof(conn));
        conn.connector_id = ids[i];
        /* Room for one mode: asking for none would probe the connector. */
        conn.modes_ptr = (uint64_t)(uintptr_t)&mode;
        conn.count_modes = 1;
        if (ioctl(fd, DRM_IOCTL_MODE_GETCONNECTOR, &conn) != 0 ||
            !jw_drm_connector_is(conn.connector_type, conn.connector_type_id, name)) {
            continue;
        }
        struct drm_mode_get_encoder enc;
        memset(&enc, 0, sizeof(enc));
        enc.encoder_id = conn.encoder_id;
        if (conn.encoder_id == 0 || ioctl(fd, DRM_IOCTL_MODE_GETENCODER, &enc) != 0 ||
            enc.crtc_id == 0) {
            return -1;
        }
        return (int)enc.crtc_id;
    }
    return -1;
}

/* The CRTC of this board's panel: $JAWAKA_KMS_CRTC when set, else the one its
   connector is on. -1 where the board names no connector or the panel isn't
   driven: kmsgrab then says which CRTC shows the picture (scanout_capture.h),
   the panel's before a TV's. A board names one where kmsgrab's answer would be
   the wrong panel. */
static inline int jw_xylem_panel_crtc(void) {
    const char *forced = getenv("JAWAKA_KMS_CRTC");
    if (forced && forced[0]) {
        int crtc = atoi(forced);
        return crtc > 0 ? crtc : -1;
    }
    const char *connector = jw_xylem_board_current()->connector;
    int crtc = -1;
    for (int i = 0; connector && crtc < 0 && i < 4; i++) {
        char path[32];
        snprintf(path, sizeof(path), "/dev/dri/card%d", i);
        int fd = open(path, O_RDWR | O_CLOEXEC);
        if (fd < 0) {
            continue;
        }
        crtc = jw_drm_connector_crtc_on(fd, connector);
        close(fd);
    }
    return crtc;
}

#endif /* JW_PLATFORM_DRM_PANEL_H */

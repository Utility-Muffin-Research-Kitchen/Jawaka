/* Wi-Fi on xylem beside wifi_mlp1.c; see wifi_xylem.h. */
#include "internal/platform/wifi_xylem.h"
#include "internal/platform/wifi_ssid.h"

#include <ctype.h>
#include <poll.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

/* /var/run is a link to /run. */
#ifndef JW_XYLEM_WPA_SOCKET
#define JW_XYLEM_WPA_SOCKET "/var/run/wpa_supplicant/wlan0"
#endif
#define JW_XYLEM_WPA_TIMEOUT_MS 300

bool jw_xylem_wifi_up(void) {
    return access(JW_XYLEM_WPA_SOCKET, F_OK) == 0;
}

/* One request and its reply over the control socket. The kernel picks this
   end's address (Linux autobind), so there is no file to clean up. */
static int jw__wifi_xylem_ask(const char *request, char *out, size_t out_size) {
    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) {
        return -1;
    }
    struct sockaddr_un here = { .sun_family = AF_UNIX };
    struct sockaddr_un there = { .sun_family = AF_UNIX };
    snprintf(there.sun_path, sizeof(there.sun_path), "%s", JW_XYLEM_WPA_SOCKET);
    ssize_t got = -1;
    if (bind(fd, (struct sockaddr *)&here, offsetof(struct sockaddr_un, sun_path)) == 0 &&
        connect(fd, (struct sockaddr *)&there, sizeof(there)) == 0 &&
        send(fd, request, strlen(request), MSG_NOSIGNAL) == (ssize_t)strlen(request)) {
        struct pollfd pfd = { .fd = fd, .events = POLLIN };
        if (poll(&pfd, 1, JW_XYLEM_WPA_TIMEOUT_MS) == 1) {
            got = recv(fd, out, out_size - 1, 0);
        }
    }
    close(fd);
    out[got > 0 ? got : 0] = '\0';
    return got > 0 ? 0 : -1;
}

int jw_xylem_wifi_rssi(void) {
    char reply[512];
    if (jw__wifi_xylem_ask("SIGNAL_POLL", reply, sizeof(reply)) != 0) {
        return 0;
    }
    const char *p = strstr(reply, "RSSI=");
    int rssi = p ? atoi(p + strlen("RSSI=")) : 0;
    /* -9999 is wpa_supplicant's "no signal". */
    return rssi < 0 && rssi > -200 ? rssi : 0;
}

static void jw__wifi_xylem_rstrip(char *s) {
    size_t n = strlen(s);
    while (n > 0 && isspace((unsigned char)s[n - 1])) {
        s[--n] = '\0';
    }
}

/* Keep a value only when it is whole and made of these characters. */
static void jw__wifi_xylem_keep(char *out, size_t out_size, const char *value,
                                int (*ok)(int)) {
    size_t n = strlen(value);
    out[0] = '\0';
    if (n == 0 || n >= out_size) {
        return;
    }
    for (size_t i = 0; i < n; i++) {
        if (!ok((unsigned char)value[i])) {
            return;
        }
    }
    memcpy(out, value, n + 1);
}

static int jw__wifi_xylem_key_mgmt_char(int c) {
    return isupper(c) || isdigit(c) || c == '-' || c == ' ';
}

/* A psk= value: 64 hex digits stay hashed, "quoted" stays quoted. */
static void jw__wifi_xylem_psk(char *out, size_t out_size, const char *value) {
    size_t n = strlen(value);
    if (n >= 2 && value[0] == '"' && value[n - 1] == '"') {
        if (n < out_size) {
            memcpy(out, value, n + 1);
        }
        return;
    }
    if (n == 64) {
        jw__wifi_xylem_keep(out, out_size, value, isxdigit);
    }
}

int jw_xylem_wifi_read_conf(const char *path, jw_xylem_wifi_profile *out, int max) {
    FILE *fp = path ? fopen(path, "r") : NULL;
    if (!fp) {
        return -1;
    }
    char line[256];
    jw_xylem_wifi_profile cur = { .pmf = -1 };
    bool in_block = false;
    int count = 0;
    while (count < max && fgets(line, sizeof(line), fp)) {
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        jw__wifi_xylem_rstrip(p);
        if (strcmp(p, "network={") == 0) {
            memset(&cur, 0, sizeof(cur));
            cur.pmf = -1;
            in_block = true;
            continue;
        }
        if (!in_block) {
            continue;
        }
        if (strcmp(p, "}") == 0) {
            if (cur.ssid[0]) {
                out[count++] = cur;
            }
            in_block = false;
            continue;
        }
        char *value = strchr(p, '=');
        if (!value) {
            continue;
        }
        *value++ = '\0';
        if (strcmp(p, "ssid") == 0) {
            if (jw_wifi_ssid_parse_config(value, cur.ssid, sizeof(cur.ssid)) < 0) {
                cur.ssid[0] = '\0';
            }
        } else if (strcmp(p, "psk") == 0) {
            jw__wifi_xylem_psk(cur.psk, sizeof(cur.psk), value);
        } else if (strcmp(p, "key_mgmt") == 0) {
            jw__wifi_xylem_keep(cur.key_mgmt, sizeof(cur.key_mgmt), value,
                                jw__wifi_xylem_key_mgmt_char);
        } else if (strcmp(p, "ieee80211w") == 0) {
            cur.pmf = value[0] >= '0' && value[0] <= '2' && !value[1] ? value[0] - '0' : -1;
        } else if (strcmp(p, "scan_ssid") == 0) {
            cur.hidden = strcmp(value, "1") == 0;
        }
    }
    fclose(fp);
    return count;
}

#include "internal/platform/wifi.h"
#include "internal/platform/wifi_ssid.h"
#include "internal/platform/paths.h"
#include "cJSON.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/wait.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/time.h>
#include <sys/select.h>
#include <fcntl.h>
#include <dirent.h>
#include <limits.h>
#include <errno.h>
#include <signal.h>
#include <dlfcn.h>
#include <sys/stat.h>
#include <spawn.h>
#include <sqlite3.h>
/* The OS owns the radio, wpa_supplicant and DHCP (wifi_xylem.h); the rest
   is wpa_cli. */
#include "internal/core/log.h"
#include "internal/platform/wifi_xylem.h"
#include "internal/platform/xylem_radio.h"
#include <pthread.h>
#include <sys/file.h>
#include <time.h>

extern char **environ;

bool jw_wifi_available(void) {
    return jw_xylem_radio_available(JW_XYLEM_RADIO_WIFI);
}

#define JW_WIFI_CMD_TIMEOUT_MS 6000   /* hard cap so a stuck wpa_cli can't freeze the UI */

#define JW_WIFI_IFACE       "wlan0"
#define JW_WIFI_CTRL_DIR    "/var/run/wpa_supplicant"
#define JW_WIFI_CTRL_SOCK   JW_WIFI_CTRL_DIR "/" JW_WIFI_IFACE

/* Run `wpa_cli -i wlan0 <args...>` and capture stdout into buf (NUL-terminated).
 * fork/exec + pipe — no system(). Returns bytes read (>=0), or -1 on failure. */
static int jw__wifi_run(const char *const *args, int nargs,
                        char *buf, size_t buf_size) {
    if (!buf || buf_size == 0) {
        return -1;
    }
    buf[0] = '\0';

    int pipefd[2];
    if (pipe(pipefd) != 0) {
        return -1;
    }

    /* Build argv in the parent — posix_spawn takes it here, not in a child. */
    char *argv[16];
    int a = 0;
    argv[a++] = "wpa_cli";
    argv[a++] = "-i";
    argv[a++] = (char *)JW_WIFI_IFACE;
    for (int i = 0; i < nargs && a < 15; i++) {
        argv[a++] = (char *)args[i];
    }
    argv[a] = NULL;

    /* posix_spawn rather than fork()+execvp: plain fork() duplicates the
       launcher's large page tables and contends on the malloc lock, stalling the
       render thread for a frame on each status poll. posix_spawn is vfork-backed
       (shares the address space, suspends only this thread until exec), so the
       render thread is never blocked. Child stdout -> pipe. */
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_adddup2(&fa, pipefd[1], STDOUT_FILENO);
    posix_spawn_file_actions_addclose(&fa, pipefd[0]);
    posix_spawn_file_actions_addclose(&fa, pipefd[1]);

    pid_t pid = 0;
    int spawn_rc = posix_spawnp(&pid, "wpa_cli", &fa, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    if (spawn_rc != 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return -1;
    }

    /* Parent: read the child's stdout with a hard deadline. wpa_cli can block
       indefinitely when the interface/wpa is in a bad state; without this the
       whole UI freezes (the rescan-while-off lockup). */
    close(pipefd[1]);
    fcntl(pipefd[0], F_SETFL, O_NONBLOCK);
    size_t total = 0;
    int elapsed_ms = 0;
    int timed_out = 0;
    while (total + 1 < buf_size) {
        fd_set rf;
        FD_ZERO(&rf);
        FD_SET(pipefd[0], &rf);
        struct timeval tv = { 0, 200000 };   /* 200ms slices */
        int s = select(pipefd[0] + 1, &rf, NULL, NULL, &tv);
        if (s > 0) {
            ssize_t n = read(pipefd[0], buf + total, buf_size - 1 - total);
            if (n > 0) {
                total += (size_t)n;
            } else if (n == 0) {
                break;            /* child closed stdout */
            } else if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                break;
            }
        } else if (s == 0) {
            elapsed_ms += 200;
            if (elapsed_ms >= JW_WIFI_CMD_TIMEOUT_MS) {
                kill(pid, SIGKILL);
                timed_out = 1;
                break;
            }
        } else if (errno != EINTR) {
            break;
        }
    }
    buf[total] = '\0';
    close(pipefd[0]);

    int status = 0;
    waitpid(pid, &status, 0);
    if (timed_out || !(WIFEXITED(status) && WEXITSTATUS(status) == 0)) {
        return -1;
    }
    return (int)total;
}

/* Convenience: single-argument wpa_cli command. */
static int jw__wifi_wpa_cli(const char *arg, char *buf, size_t buf_size) {
    const char *args[1] = { arg };
    return jw__wifi_run(args, 1, buf, buf_size);
}

/* Copy the value following "key=" on its line in a wpa_cli status dump. */
static void jw__wifi_field(const char *dump, const char *key,
                           char *out, size_t out_size) {
    if (out_size == 0) {
        return;
    }
    out[0] = '\0';

    size_t key_len = strlen(key);
    const char *p = dump;
    while (p && *p) {
        /* Match "key=" at the start of a line. */
        if (strncmp(p, key, key_len) == 0 && p[key_len] == '=') {
            const char *val = p + key_len + 1;
            size_t i = 0;
            while (val[i] && val[i] != '\n' && val[i] != '\r' && i + 1 < out_size) {
                out[i] = val[i];
                i++;
            }
            out[i] = '\0';
            return;
        }
        const char *nl = strchr(p, '\n');
        p = nl ? nl + 1 : NULL;
    }
}

/* RSSI (dBm) of the current network (wifi_xylem.c); 0 if unavailable or
   disconnected. */
static int jw__wifi_rssi(void) {
    return jw_xylem_wifi_rssi();
}

/* Map RSSI to a 0..3 strength using the SAME thresholds as the status-bar wifi
 * icon (catastrophe cat__map_rssi_to_wifi_strength), so the page and icon agree. */
static int jw__wifi_strength(int rssi) {
    if (rssi == 0)   return 0;
    if (rssi >= -60) return 3;
    if (rssi >= -70) return 2;
    return 1;
}

/* The current network's number is its RSSI here, on the scan results' scale,
   so it agrees with them as stock's /proc number agrees with jawakad's. */
static int jw__wifi_link_quality(void) {
    return jw__wifi_rssi();
}

static int jw__wifi_link_strength(int rssi) {
    return jw__wifi_strength(rssi);
}

int jw_wifi_strength_now(void) {
    /* The same source as the Network page's connected entry, so the status-bar
       icon (which renders this) and the page cannot disagree. 0 when
       disconnected or the radio is off. */
    return jw__wifi_link_strength(jw__wifi_link_quality());
}

static int jw__wifi_saved_id(const char *ssid);
static bool jw__wifi_saved_profile_has_security(int id);
static void jw__wifi_joined(const char *ssid);

int jw_wifi_status(jw_wifi_status_t *out) {
    if (!out) {
        return -1;
    }
    memset(out, 0, sizeof(*out));

    bool starting = false;
    if (jw_xylem_radio_pending(JW_XYLEM_RADIO_WIFI, &starting) && starting) {
        snprintf(out->state, sizeof(out->state), "STARTING");
        out->valid = true;
        return 0;
    }
    char dump[2048];
    if (jw__wifi_wpa_cli("status", dump, sizeof(dump)) < 0 || dump[0] == '\0') {
        return -1;
    }

    jw__wifi_field(dump, "wpa_state", out->state, sizeof(out->state));
    char encoded_ssid[JW_WIFI_SSID_PRINTABLE_SIZE];
    jw__wifi_field(dump, "ssid", encoded_ssid, sizeof(encoded_ssid));
    if (encoded_ssid[0]) {
        (void)jw_wifi_ssid_decode(encoded_ssid, out->ssid, sizeof(out->ssid));
    }
    jw__wifi_field(dump, "ip_address", out->ip, sizeof(out->ip));
    out->connected = (strcmp(out->state, "COMPLETED") == 0);
    out->rssi = out->connected ? jw__wifi_rssi() : 0;
    out->strength = out->connected ? jw__wifi_link_strength(jw__wifi_link_quality()) : 0;
    out->valid = true;
    if (out->connected) {
        jw__wifi_joined(out->ssid);
    }
    return 0;
}

int jw_wifi_scan_start(void) {
    char buf[64];
    /* "OK" / "FAIL-BUSY" — either way the command reached wpa_supplicant. */
    return jw__wifi_wpa_cli("scan", buf, sizeof(buf)) < 0 ? -1 : 0;
}

static int jw__wifi_net_cmp(const void *a, const void *b) {
    const jw_wifi_network_t *na = (const jw_wifi_network_t *)a;
    const jw_wifi_network_t *nb = (const jw_wifi_network_t *)b;
    return nb->rssi - na->rssi;   /* strongest first */
}

/* Collect saved-profile SSIDs from `list_networks` (col 2). Returns count. */
static int jw__wifi_saved_ssids(char out[][64], int max) {
    char dump[4096];
    if (jw__wifi_wpa_cli("list_networks", dump, sizeof(dump)) < 0) {
        return 0;
    }
    int count = 0;
    char *save_line = NULL;
    char *line = strtok_r(dump, "\n", &save_line);   /* header */
    if (line) {
        line = strtok_r(NULL, "\n", &save_line);
    }
    for (; line && count < max; line = strtok_r(NULL, "\n", &save_line)) {
        char *st = NULL;
        char *id   = strtok_r(line, "\t", &st);
        char *name = id ? strtok_r(NULL, "\t", &st) : NULL;
        if (name && jw_wifi_ssid_decode(name, out[count], 64) >= 0) {
            count++;
        }
    }
    return count;
}

/* The launcher can open the Network page while boot Wi-Fi is still settling.
   Try one SD-backed restore from the UI process too, so a temporarily-empty
   live tmpfs config doesn't make saved networks look unsaved. */
static void jw__wifi_restore_once(void) {
    static int restored = 0;
    if (restored) {
        return;
    }
    if (jw_wifi_restore() >= 0) {
        restored = 1;
    }
}

int jw_wifi_scan_results(const char *current_ssid, jw_wifi_network_t *out, int max) {
    if (!out || max <= 0) {
        return -1;
    }
    char dump[8192];
    if (jw__wifi_wpa_cli("scan_results", dump, sizeof(dump)) < 0) {
        return -1;
    }

    int count = 0;
    char *save_line = NULL;
    /* Header: "bssid / frequency / signal level / flags / ssid". Skip it. */
    char *line = strtok_r(dump, "\n", &save_line);
    if (line) {
        line = strtok_r(NULL, "\n", &save_line);
    }
    for (; line; line = strtok_r(NULL, "\n", &save_line)) {
        /* Tab-separated: bssid, freq, signal(dBm), flags, ssid (rest). */
        char *save_tok = NULL;
        char *bssid = strtok_r(line, "\t", &save_tok);
        char *freq  = bssid ? strtok_r(NULL, "\t", &save_tok) : NULL;
        char *sig   = freq  ? strtok_r(NULL, "\t", &save_tok) : NULL;
        char *flags = sig   ? strtok_r(NULL, "\t", &save_tok) : NULL;
        char *encoded_ssid = flags ? strtok_r(NULL, "\t", &save_tok) : NULL;
        (void)bssid; (void)freq;
        char ssid[64];
        if (!sig || !flags || !encoded_ssid ||
            jw_wifi_ssid_decode(encoded_ssid, ssid, sizeof(ssid)) < 0) {
            continue;
        }
        int rssi = atoi(sig);
        bool secured = (strstr(flags, "WPA") != NULL) ||
                       (strstr(flags, "WEP") != NULL) ||
                       (strstr(flags, "WPA3") != NULL);

        /* Dedup by SSID, keeping the strongest signal. */
        int found = -1;
        for (int i = 0; i < count; i++) {
            if (strcmp(out[i].ssid, ssid) == 0) { found = i; break; }
        }
        if (found >= 0) {
            if (rssi > out[found].rssi) {
                out[found].rssi = rssi;
                out[found].strength = jw__wifi_strength(rssi);
                out[found].secured = secured;
            }
            continue;
        }
        if (count >= max) {
            continue;
        }
        jw_wifi_network_t *n = &out[count++];
        memset(n, 0, sizeof(*n));
        snprintf(n->ssid, sizeof(n->ssid), "%s", ssid);
        n->rssi = rssi;
        n->strength = jw__wifi_strength(rssi);
        n->secured = secured;
        n->current = (current_ssid && current_ssid[0] &&
                      strcmp(current_ssid, ssid) == 0);
    }

    /* Mark networks that have a usable saved profile. A secured AP with a stale
       open profile must prompt for a password instead of looking saved. */
    jw__wifi_restore_once();
    char saved[JW_WIFI_MAX_NETWORKS][64];
    int nsaved = jw__wifi_saved_ssids(saved, JW_WIFI_MAX_NETWORKS);
    for (int i = 0; i < count; i++) {
        for (int j = 0; j < nsaved; j++) {
            if (strcmp(out[i].ssid, saved[j]) == 0) {
                int id = jw__wifi_saved_id(out[i].ssid);
                out[i].saved = (id >= 0 &&
                                (!out[i].secured || jw__wifi_saved_profile_has_security(id)));
                break;
            }
        }
    }

    qsort(out, (size_t)count, sizeof(out[0]), jw__wifi_net_cmp);
    return count;
}

/* Saved-profile network id for ssid, or -1 if none. Parses `list_networks`:
 *   network id / ssid / bssid / flags   (tab-separated, header line first) */
static int jw__wifi_saved_id(const char *ssid) {
    char dump[4096];
    if (jw__wifi_wpa_cli("list_networks", dump, sizeof(dump)) < 0) {
        return -1;
    }
    char *save_line = NULL;
    char *line = strtok_r(dump, "\n", &save_line);   /* header */
    if (line) {
        line = strtok_r(NULL, "\n", &save_line);
    }
    for (; line; line = strtok_r(NULL, "\n", &save_line)) {
        char *save_tok = NULL;
        char *id   = strtok_r(line, "\t", &save_tok);
        char *encoded_name = id ? strtok_r(NULL, "\t", &save_tok) : NULL;
        char name[64];
        if (id && encoded_name &&
            jw_wifi_ssid_decode(encoded_name, name, sizeof(name)) >= 0 &&
            strcmp(name, ssid) == 0) {
            return atoi(id);
        }
    }
    return -1;
}

static void jw__wifi_trim_line(char *s) {
    if (!s) {
        return;
    }
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r' ||
                     s[n - 1] == ' ' || s[n - 1] == '\t')) {
        s[--n] = '\0';
    }
}

static const char *jw__wifi_config_value(const char *line, const char *field) {
    while (*line == ' ' || *line == '\t') line++;
    size_t field_len = strlen(field);
    return strncmp(line, field, field_len) == 0 && line[field_len] == '='
               ? line + field_len + 1
               : NULL;
}

static int jw__wifi_run_ok(const char *const *args, int nargs) {
    char buf[128];
    if (jw__wifi_run(args, nargs, buf, sizeof(buf)) < 0) {
        return -1;
    }
    jw__wifi_trim_line(buf);
    return strncmp(buf, "FAIL", 4) == 0 ? -1 : 0;
}

static int jw__wifi_set_ssid(const char *idbuf, const char *ssid) {
    char hex[JW_WIFI_SSID_HEX_SIZE];
    if (jw_wifi_ssid_hex(ssid, hex, sizeof(hex)) < 0) {
        return -1;
    }
    const char *args[] = { "set_network", idbuf, "ssid", hex };
    return jw__wifi_run_ok(args, 4);
}

static int jw__wifi_get_network(int id, const char *field,
                                char *out, size_t out_size) {
    if (!out || out_size == 0 || !field) {
        return -1;
    }
    out[0] = '\0';
    char idbuf[16];
    snprintf(idbuf, sizeof(idbuf), "%d", id);
    const char *args[] = { "get_network", idbuf, field };
    if (jw__wifi_run(args, 3, out, out_size) < 0) {
        return -1;
    }
    jw__wifi_trim_line(out);
    if (out[0] == '\0' || strncmp(out, "FAIL", 4) == 0) {
        out[0] = '\0';
        return -1;
    }
    return 0;
}

static bool jw__wifi_saved_profile_has_security(int id) {
    char psk[160];
    if (jw__wifi_get_network(id, "psk", psk, sizeof(psk)) == 0 && psk[0]) {
        return true;
    }

    char wep[160];
    if (jw__wifi_get_network(id, "wep_key0", wep, sizeof(wep)) == 0 && wep[0]) {
        return true;
    }

    char key_mgmt[128];
    if (jw__wifi_get_network(id, "key_mgmt", key_mgmt, sizeof(key_mgmt)) == 0 &&
        strstr(key_mgmt, "NONE") == NULL) {
        return true;
    }
    return false;
}


/* Durable store on the SD card (survives reboots, unlike the tmpfs wpa conf).
 * Lives in the canonical durable-state dir (jw_state_dir = <primary SD>/.umrk,
 * auto-created), so it routes to the first SD like the rest of our state. */
static int jw__wifi_durable_path(char *out, size_t out_size) {
    char *dir = jw_state_dir();
    if (!dir) {
        return -1;
    }
    int r = snprintf(out, out_size, "%s/wifi.conf", dir);
    free(dir);
    return (r > 0 && (size_t)r < out_size) ? 0 : -1;
}

/* The live wpa_supplicant config file = the running process's -c argument. We
 * discover it (rather than hardcode /tmp vs /var/run) since stock varies it. */
static int jw__wifi_live_conf_path(char *out, size_t out_size) {
    DIR *proc = opendir("/proc");
    if (!proc) {
        return -1;
    }
    int found = -1;
    struct dirent *e;
    while ((e = readdir(proc)) != NULL) {
        if (e->d_name[0] < '0' || e->d_name[0] > '9') {
            continue;
        }
        char path[PATH_MAX];
        char comm[64] = { 0 };
        snprintf(path, sizeof(path), "/proc/%s/comm", e->d_name);
        FILE *cf = fopen(path, "r");
        if (!cf) {
            continue;
        }
        if (!fgets(comm, sizeof(comm), cf)) { fclose(cf); continue; }
        fclose(cf);
        if (strncmp(comm, "wpa_supplicant", 14) != 0) {
            continue;
        }
        snprintf(path, sizeof(path), "/proc/%s/cmdline", e->d_name);
        FILE *xf = fopen(path, "r");
        if (!xf) {
            continue;
        }
        char buf[1024];
        size_t len = fread(buf, 1, sizeof(buf) - 1, xf);
        fclose(xf);
        buf[len] = '\0';
        for (size_t i = 0; i < len; ) {
            size_t al = strlen(buf + i);
            if (strcmp(buf + i, "-c") == 0 && i + al + 1 < len) {
                snprintf(out, out_size, "%s", buf + i + al + 1);
                found = 0;
                break;
            }
            i += al + 1;
        }
        break;
    }
    closedir(proc);
    return found;
}

/* The live file is the durable one. */
static void jw__wifi_export(void) {
}

/* Derive the wpa PMK hex for (ssid, passphrase) via `wpa_passphrase`, so we can
 * store the network-specific hash instead of the reusable passphrase. Writes the
 * 64-hex PMK to out. Returns 0 on success, -1 otherwise. */
static int jw__wifi_derive_psk(const char *ssid, const char *passphrase,
                               char *out, size_t out_size) {
    if (!ssid || !passphrase || !out || out_size == 0) {
        return -1;
    }
    out[0] = '\0';

    int pipefd[2];
    if (pipe(pipefd) != 0) {
        return -1;
    }
    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return -1;
    }
    if (pid == 0) {
        dup2(pipefd[1], STDOUT_FILENO);
        close(pipefd[0]);
        close(pipefd[1]);
        execlp("wpa_passphrase", "wpa_passphrase", ssid, passphrase, (char *)NULL);
        _exit(127);
    }
    close(pipefd[1]);
    char dump[512];
    size_t total = 0;
    ssize_t n;
    while (total + 1 < sizeof(dump) &&
           (n = read(pipefd[0], dump + total, sizeof(dump) - 1 - total)) > 0) {
        total += (size_t)n;
    }
    dump[total] = '\0';
    close(pipefd[0]);
    int status = 0;
    waitpid(pid, &status, 0);
    if (!(WIFEXITED(status) && WEXITSTATUS(status) == 0)) {
        return -1;
    }

    /* Output has a commented "#psk=\"...\"" line and the real "psk=<hex>" line.
       Take the uncommented, unquoted psk= line. */
    char *save = NULL;
    for (char *ln = strtok_r(dump, "\n", &save); ln; ln = strtok_r(NULL, "\n", &save)) {
        while (*ln == ' ' || *ln == '\t') ln++;
        if (strncmp(ln, "psk=", 4) == 0 && ln[4] != '"') {
            snprintf(out, out_size, "%s", ln + 4);
            return (out[0] != '\0') ? 0 : -1;
        }
    }
    return -1;
}


/* The network being joined, until it is. Only the settings page joins, on one
   thread. */
static char s_wifi_joining[64];

/* Save, then switch to the network. select_network disables every other one,
   and the file outlives this boot here: saved afterwards, it would come back
   with one network enabled. So all of them are enabled and saved first. */
static jw_wifi_connect_result jw__wifi_join(const char *idbuf, const char *ssid) {
    char buf[64];
    const char *enable_all[] = { "enable_network", "all" };
    const char *save[] = { "save_config" };
    const char *select[] = { "select_network", idbuf };
    (void)jw__wifi_run(enable_all, 2, buf, sizeof(buf));
    (void)jw__wifi_run(save, 1, buf, sizeof(buf));   /* best-effort persistence */
    if (jw__wifi_run_ok(select, 2) < 0) {
        return JW_WIFI_CONNECT_FAILED;
    }
    snprintf(s_wifi_joining, sizeof(s_wifi_joining), "%s", ssid);
    return JW_WIFI_CONNECT_OK;
}

/* Connected to it: the other networks may be used again when it goes away.
   Not earlier: wpa_supplicant would take one of them instead. */
static void jw__wifi_joined(const char *ssid) {
    if (!s_wifi_joining[0] || strcmp(s_wifi_joining, ssid) != 0) {
        return;
    }
    char buf[64];
    const char *enable_all[] = { "enable_network", "all" };
    (void)jw__wifi_run(enable_all, 2, buf, sizeof(buf));
    s_wifi_joining[0] = '\0';
}

jw_wifi_connect_result jw_wifi_connect(const char *ssid, bool secured) {
    if (!ssid || !ssid[0]) {
        return JW_WIFI_CONNECT_FAILED;
    }
    char buf[128];
    char idbuf[16];
    int id = jw__wifi_saved_id(ssid);
    if (id < 0 && secured) {
        jw_wifi_restore();
        id = jw__wifi_saved_id(ssid);
    }

    if (id < 0) {
        /* No saved profile. Only open networks can connect without a password. */
        if (secured) {
            return JW_WIFI_CONNECT_NEED_PASSWORD;
        }
        const char *add[] = { "add_network" };
        if (jw__wifi_run(add, 1, buf, sizeof(buf)) < 0) {
            return JW_WIFI_CONNECT_FAILED;
        }
        id = atoi(buf);
        if (id < 0) {
            return JW_WIFI_CONNECT_FAILED;
        }
        snprintf(idbuf, sizeof(idbuf), "%d", id);

        const char *set_open[] = { "set_network", idbuf, "key_mgmt", "NONE" };
        if (jw__wifi_set_ssid(idbuf, ssid) < 0 ||
            jw__wifi_run(set_open, 4, buf, sizeof(buf)) < 0) {
            return JW_WIFI_CONNECT_FAILED;
        }
    } else {
        if (secured && !jw__wifi_saved_profile_has_security(id)) {
            return JW_WIFI_CONNECT_NEED_PASSWORD;
        }
        snprintf(idbuf, sizeof(idbuf), "%d", id);
    }

    return jw__wifi_join(idbuf, ssid);
}

/* Does the SSID advertise SAE (WPA3) in the latest scan? 1=yes, 0=secured but no
 * SAE, -1=not found. SAE can't use a stored PMK hash — it needs the passphrase —
 * so we only hash when this returns 0 (confirmed WPA2-only). */
static int jw__wifi_ssid_sae(const char *ssid) {
    char dump[8192];
    if (jw__wifi_wpa_cli("scan_results", dump, sizeof(dump)) < 0) {
        return -1;
    }
    char *save_line = NULL;
    char *line = strtok_r(dump, "\n", &save_line);   /* header */
    if (line) {
        line = strtok_r(NULL, "\n", &save_line);
    }
    for (; line; line = strtok_r(NULL, "\n", &save_line)) {
        char *st = NULL;
        char *bssid = strtok_r(line, "\t", &st);
        char *freq  = bssid ? strtok_r(NULL, "\t", &st) : NULL;
        char *sig   = freq  ? strtok_r(NULL, "\t", &st) : NULL;
        char *flags = sig   ? strtok_r(NULL, "\t", &st) : NULL;
        char *encoded_name = flags ? strtok_r(NULL, "\t", &st) : NULL;
        char name[64];
        if (encoded_name &&
            jw_wifi_ssid_decode(encoded_name, name, sizeof(name)) >= 0 &&
            strcmp(name, ssid) == 0) {
            return (flags && strstr(flags, "SAE") != NULL) ? 1 : 0;
        }
    }
    return -1;
}

/* Management-frame protection. WPA2/WPA3 transition APs advertise PMF-capable;
   if the client leaves ieee80211w unset, wpa_supplicant defaults PMF off and the
   AP silently drops data frames after a SAE association (associates fine, then
   DHCP gets no reply). ieee80211w=1 (optional) negotiates PMF with SAE yet still
   lets a pure WPA2-PSK AP associate without it — so it is safe for every secured
   network. =2 (required) would break the WPA2 fallback, so we never use it. */
static void jw__wifi_set_pmf(const char *idbuf, int mode) {
    char val[4];
    snprintf(val, sizeof(val), "%d", mode);
    const char *set_pmf[] = { "set_network", idbuf, "ieee80211w", val };
    (void)jw__wifi_run_ok(set_pmf, 4);
}

static int jw__wifi_set_secured_key_mgmt(const char *idbuf, int sae) {
    const char *primary = (sae == 1) ? "WPA-PSK SAE" : "WPA-PSK";
    const char *set_primary[] = { "set_network", idbuf, "key_mgmt", primary };
    if (jw__wifi_run_ok(set_primary, 4) == 0) {
        jw__wifi_set_pmf(idbuf, 1);
        return 0;
    }
    if (sae == 1) {
        const char *set_fallback[] = { "set_network", idbuf, "key_mgmt", "WPA-PSK" };
        if (jw__wifi_run_ok(set_fallback, 4) == 0) {
            jw__wifi_set_pmf(idbuf, 1);
            return 0;
        }
    }
    return -1;
}

jw_wifi_connect_result jw_wifi_connect_psk(const char *ssid, const char *psk) {
    if (!ssid || !ssid[0] || !psk) {
        return JW_WIFI_CONNECT_FAILED;
    }
    char buf[128];
    char idbuf[16];
    int id = jw__wifi_saved_id(ssid);
    if (id < 0) {
        const char *add[] = { "add_network" };
        if (jw__wifi_run(add, 1, buf, sizeof(buf)) < 0) {
            return JW_WIFI_CONNECT_FAILED;
        }
        id = atoi(buf);
        if (id < 0) {
            return JW_WIFI_CONNECT_FAILED;
        }
    }
    snprintf(idbuf, sizeof(idbuf), "%d", id);

    if (jw__wifi_set_ssid(idbuf, ssid) < 0) {
        return JW_WIFI_CONNECT_FAILED;
    }

    int sae = jw__wifi_ssid_sae(ssid);
    if (jw__wifi_set_secured_key_mgmt(idbuf, sae) < 0) {
        return JW_WIFI_CONNECT_FAILED;
    }

    /* Key storage depends on the security type:
       - confirmed WPA2-only (sae==0): store the derived PMK hash, so the reusable
         passphrase never hits disk (the security win).
       - SAE/WPA3 (sae==1) or unknown (-1): SAE cannot use a stored PMK hash — it
         needs the actual passphrase — so store it quoted. (Unavoidable plaintext
         for SAE; only applies to WPA3 networks.) */
    char hex[80];
    bool stored = false;
    if (sae == 0 && jw__wifi_derive_psk(ssid, psk, hex, sizeof(hex)) == 0) {
        const char *set_psk[] = { "set_network", idbuf, "psk", hex };
        stored = (jw__wifi_run_ok(set_psk, 4) == 0);
    }
    if (!stored) {
        char qpsk[140];
        snprintf(qpsk, sizeof(qpsk), "\"%s\"", psk);
        const char *set_psk[] = { "set_network", idbuf, "psk", qpsk };
        if (jw__wifi_run_ok(set_psk, 4) < 0) {
            return JW_WIFI_CONNECT_FAILED;
        }
    }

    return jw__wifi_join(idbuf, ssid);
}

int jw_wifi_forget(const char *ssid) {
    if (!ssid || !ssid[0]) {
        return -1;
    }
    int id = jw__wifi_saved_id(ssid);
    if (id < 0) {
        return -1;
    }
    char idbuf[16];
    char buf[64];
    snprintf(idbuf, sizeof(idbuf), "%d", id);
    const char *rm[] = { "remove_network", idbuf };
    if (jw__wifi_run(rm, 2, buf, sizeof(buf)) < 0) {
        return -1;
    }
    /* A join left the others disabled; don't save them that way. */
    const char *enable_all[] = { "enable_network", "all" };
    (void)jw__wifi_run(enable_all, 2, buf, sizeof(buf));
    s_wifi_joining[0] = '\0';
    const char *save[] = { "save_config" };
    (void)jw__wifi_run(save, 1, buf, sizeof(buf));
    jw__wifi_export();
    return 0;
}

int jw_wifi_disconnect(void) {
    char buf[64];
    const char *cmd[] = { "disconnect" };
    return jw__wifi_run(cmd, 1, buf, sizeof(buf)) < 0 ? -1 : 0;
}

static void jw__wifi_monitor_local_path(char *out, size_t n) {
    snprintf(out, n, "/tmp/umrk-wpa-mon-%d", (int)getpid());
}

int jw_wifi_monitor_open(void) {
    int fd = socket(AF_UNIX, SOCK_DGRAM, 0);
    if (fd < 0) {
        return -1;
    }
    char local_path[64];
    jw__wifi_monitor_local_path(local_path, sizeof(local_path));
    unlink(local_path);

    struct sockaddr_un local;
    memset(&local, 0, sizeof(local));
    local.sun_family = AF_UNIX;
    snprintf(local.sun_path, sizeof(local.sun_path), "%s", local_path);
    if (bind(fd, (struct sockaddr *)&local, sizeof(local)) < 0) {
        close(fd);
        return -1;
    }
    struct sockaddr_un dest;
    memset(&dest, 0, sizeof(dest));
    dest.sun_family = AF_UNIX;
    snprintf(dest.sun_path, sizeof(dest.sun_path), "%s", JW_WIFI_CTRL_SOCK);
    if (connect(fd, (struct sockaddr *)&dest, sizeof(dest)) < 0) {
        close(fd);
        unlink(local_path);
        return -1;
    }

    /* Attach for unsolicited events; wait briefly for the OK reply. */
    struct timeval tv = { 1, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    if (send(fd, "ATTACH", 6, 0) < 0) {
        close(fd);
        unlink(local_path);
        return -1;
    }
    char reply[16] = { 0 };
    ssize_t rn = recv(fd, reply, sizeof(reply) - 1, 0);   /* expect "OK\n" */
    if (rn > 0) reply[rn] = '\0';

    (void)reply;
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) {
        fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    }
    return fd;
}

jw_wifi_evt jw_wifi_monitor_poll(int fd) {
    if (fd < 0) {
        return JW_WIFI_EVT_NONE;
    }
    jw_wifi_evt result = JW_WIFI_EVT_NONE;
    char buf[512];
    for (;;) {
        ssize_t n = recv(fd, buf, sizeof(buf) - 1, 0);
        if (n <= 0) {
            break;   /* drained (EAGAIN) or closed */
        }
        buf[n] = '\0';
        /* Definitive wrong key (WPA2-PSK 4-way handshake failure). */
        if (strstr(buf, "WRONG_KEY") != NULL) {
            result = JW_WIFI_EVT_WRONG_KEY;   /* strongest; keep draining */
        } else if (result != JW_WIFI_EVT_WRONG_KEY &&
                   ((strstr(buf, "Authentication") && strstr(buf, "timed out")) ||
                    strstr(buf, "CTRL-EVENT-ASSOC-REJECT") != NULL)) {
            /* SAE/WPA3 bad key, or assoc rejected — likely-but-not-certain bad key.
               A connect that succeeds can still emit one: an iPhone hotspot seen as
               two BSSIDs rejected on one and accepted on the other a second later.
               jw_wifi_attempt_resolve decides how many end the attempt. */
            result = JW_WIFI_EVT_AUTH_FAIL;
        }
    }
    return result;
}

void jw_wifi_monitor_close(int fd) {
    if (fd < 0) {
        return;
    }
    (void)send(fd, "DETACH", 6, 0);
    close(fd);
    char local_path[64];
    jw__wifi_monitor_local_path(local_path, sizeof(local_path));
    unlink(local_path);
}

/* On the radio's own thread, once the OS has wpa_supplicant running. */
static void jw__wifi_radio_done(bool on) {
    if (on) {
        (void)jw_wifi_restore();
    }
}

bool jw_wifi_radio_is_on(void) {
    return jw_xylem_radio_is_on(JW_XYLEM_RADIO_WIFI);
}

int jw_wifi_set_radio(bool on) {
    return jw_xylem_radio_set(JW_XYLEM_RADIO_WIFI, on, jw__wifi_radio_done);
}

bool jw_wifi_radio_switching(void) {
    return jw_xylem_radio_pending(JW_XYLEM_RADIO_WIFI, NULL);
}

int jw_wifi_radio_result(bool *on) {
    if (jw_xylem_radio_pending(JW_XYLEM_RADIO_WIFI, NULL)) {
        return 0;
    }
    return jw_xylem_radio_take_result(JW_XYLEM_RADIO_WIFI, on);
}

void jw_wifi_recover(void) {
    char buf[64];
    const char *enable_all[] = { "enable_network", "all" };
    const char *reconnect[]  = { "reconnect" };
    (void)jw__wifi_run(enable_all, 2, buf, sizeof(buf));
    (void)jw__wifi_run(reconnect, 1, buf, sizeof(buf));
    s_wifi_joining[0] = '\0';
}

/* Add one imported profile. A key stays as it was stored, hashed or quoted. */
static int jw__wifi_import_profile(const jw_xylem_wifi_profile *net) {
    char buf[128];
    char idbuf[16];
    bool open = !net->psk[0];
    if (open && strcmp(net->key_mgmt, "NONE") != 0) {
        return -1;   /* not a network a key or its absence can join */
    }
    const char *add[] = { "add_network" };
    if (jw__wifi_run(add, 1, buf, sizeof(buf)) < 0) {
        return -1;
    }
    int id = atoi(buf);
    if (id < 0 || buf[0] < '0' || buf[0] > '9') {
        return -1;
    }
    snprintf(idbuf, sizeof(idbuf), "%d", id);

    char pmf[4];
    snprintf(pmf, sizeof(pmf), "%d", net->pmf);
    const char *mgmt[] = { "set_network", idbuf, "key_mgmt", net->key_mgmt };
    const char *set_pmf[] = { "set_network", idbuf, "ieee80211w", pmf };
    const char *hidden[] = { "set_network", idbuf, "scan_ssid", "1" };
    const char *key[] = { "set_network", idbuf, "psk", net->psk };
    const char *enable[] = { "enable_network", idbuf };
    int rc = jw__wifi_set_ssid(idbuf, net->ssid);
    if (rc == 0 && net->key_mgmt[0]) {
        rc = jw__wifi_run_ok(mgmt, 4);
    } else if (rc == 0) {
        rc = jw__wifi_set_secured_key_mgmt(idbuf, -1);
    }
    if (rc == 0 && net->pmf >= 0) {
        rc = jw__wifi_run_ok(set_pmf, 4);
    }
    if (rc == 0 && net->hidden) {
        rc = jw__wifi_run_ok(hidden, 4);
    }
    if (rc == 0 && !open) {
        rc = jw__wifi_run_ok(key, 4);
    }
    if (rc == 0) {
        rc = jw__wifi_run_ok(enable, 2);
    }
    if (rc != 0) {
        const char *undo[] = { "remove_network", idbuf };
        (void)jw__wifi_run(undo, 2, buf, sizeof(buf));
    }
    return rc;
}

/* The networks of a card that came from stock (.umrk/wifi.conf), for a
   wpa_supplicant.conf that has none. The number added, -1 on failure. */
static int jw__wifi_import(void) {
    /* list_networks answers a header line whatever is saved. */
    char dump[4096];
    if (jw__wifi_wpa_cli("list_networks", dump, sizeof(dump)) <= 0) {
        return -1;
    }
    jw__wifi_trim_line(dump);
    char path[PATH_MAX];
    if (strchr(dump, '\n') || jw__wifi_durable_path(path, sizeof(path)) != 0) {
        return 0;
    }
    jw_xylem_wifi_profile *nets = calloc(JW_WIFI_MAX_NETWORKS, sizeof(*nets));
    if (!nets) {
        return -1;
    }
    int added = 0;
    int count = jw_xylem_wifi_read_conf(path, nets, JW_WIFI_MAX_NETWORKS);
    for (int i = 0; i < count; i++) {
        if (jw__wifi_import_profile(&nets[i]) == 0) {
            added++;
        }
    }
    free(nets);
    if (added > 0) {
        char buf[64];
        const char *save[] = { "save_config" };
        const char *reconnect[] = { "reconnect" };
        if (jw__wifi_run_ok(save, 1) < 0) {
            return -1;
        }
        (void)jw__wifi_run(reconnect, 1, buf, sizeof(buf));
        jw_log_info("wifi: %d network(s) imported from the card", added);
    }
    return added;
}

/* The import, once per OS: what is forgotten here stays forgotten. The note
   that it is over lies beside the OS's wpa_supplicant.conf, so the two are
   lost together; empty, it is the lock of an import under way (the launcher's
   page, the radio's thread and jawakad's startup can all get here). */
int jw_wifi_restore(void) {
    char live[PATH_MAX];
    char mark[PATH_MAX + 16];
    if (!jw_xylem_wifi_up() || jw__wifi_live_conf_path(live, sizeof(live)) != 0) {
        return -1;
    }
    snprintf(mark, sizeof(mark), "%s.imported", live);
    int fd = open(mark, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    struct stat st;
    if (fd < 0) {
        jw_log_warn("wifi: cannot open %s: %s", mark, strerror(errno));
        return -1;
    }
    int rc = -1;
    if (flock(fd, LOCK_EX | LOCK_NB) == 0 && fstat(fd, &st) == 0) {
        rc = st.st_size > 0 ? 0 : jw__wifi_import();
        if (rc >= 0 && st.st_size == 0 && write(fd, "done\n", 5) != 5) {
            jw_log_warn("wifi: cannot write %s: %s", mark, strerror(errno));
        }
    }
    close(fd);
    return rc;
}

static void *jw__wifi_startup_main(void *arg) {
    (void)arg;
    /* Init brings the radio up in the background; with it off, nothing to do.
       SIGCHLD can cut a sleep short, so the clock decides. */
    struct timespec now, until;
    clock_gettime(CLOCK_MONOTONIC, &until);
    until.tv_sec += 60;
    do {
        struct timespec nap = { 1, 0 };
        (void)nanosleep(&nap, NULL);
        clock_gettime(CLOCK_MONOTONIC, &now);
    } while (!jw_xylem_wifi_up() && now.tv_sec < until.tv_sec);
    if (jw_xylem_wifi_up()) {
        int restored = jw_wifi_restore();
        int hardened = jw_wifi_harden();
        jw_log_info("wifi startup maintenance restore=%d harden=%d", restored, hardened);
    }
    return NULL;
}

void jw_wifi_startup(void) {
    pthread_t thread;
    if (jw_xylem_radio_present() &&
        pthread_create(&thread, NULL, jw__wifi_startup_main, NULL) == 0) {
        pthread_detach(thread);
    }
}

int jw_wifi_harden(void) {
    char path[PATH_MAX];
    if (jw__wifi_live_conf_path(path, sizeof(path)) != 0) {
        return -1;
    }
    FILE *f = fopen(path, "rb");
    if (!f) {
        return -1;
    }
    char line[256];
    char ssid[64] = { 0 };
    char pass[128] = { 0 };
    int in_block = 0;
    int has_plaintext = 0;
    int migrated = 0;
    while (fgets(line, sizeof(line), f)) {
        if (strstr(line, "network={")) {
            in_block = 1;
            ssid[0] = '\0';
            pass[0] = '\0';
            has_plaintext = 0;
            continue;
        }
        if (in_block && strchr(line, '}')) {
            /* Only hash networks we can CONFIRM are WPA2-only (sae==0). SAE/WPA3
               or unknown stays plaintext — hashing would break SAE auth. */
            if (ssid[0] && has_plaintext) {
                char hex[80];
                int id = jw__wifi_saved_id(ssid);
                if (id >= 0 && jw__wifi_ssid_sae(ssid) == 0 &&
                    jw__wifi_derive_psk(ssid, pass, hex, sizeof(hex)) == 0) {
                    char idbuf[16];
                    char buf[64];
                    snprintf(idbuf, sizeof(idbuf), "%d", id);
                    const char *set_psk[] = { "set_network", idbuf, "psk", hex };
                    /* jw__wifi_run returns bytes read (>=0) on success, -1 on error. */
                    if (jw__wifi_run(set_psk, 4, buf, sizeof(buf)) >= 0) {
                        migrated++;
                    }
                }
            }
            in_block = 0;
            continue;
        }
        if (in_block) {
            const char *p = jw__wifi_config_value(line, "ssid");
            if (p) {
                if (jw_wifi_ssid_parse_config(p, ssid, sizeof(ssid)) < 0) {
                    ssid[0] = '\0';
                }
            } else if ((p = jw__wifi_config_value(line, "psk")) != NULL &&
                       *p == '"') {
                /* Quoted psk = a plaintext passphrase that needs hashing. */
                sscanf(p, "\"%127[^\"]\"", pass);
                has_plaintext = 1;
            }
        }
    }
    fclose(f);

    if (migrated > 0) {
        char buf[64];
        const char *save[] = { "save_config" };
        (void)jw__wifi_run(save, 1, buf, sizeof(buf));
        jw__wifi_export();
    }
    return migrated;
}

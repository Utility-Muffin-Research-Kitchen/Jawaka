/* wifi_mlp1.c's xylem side against a fake wpa_supplicant: a wpa_cli that keeps
 * networks in files, a control socket that answers SIGNAL_POLL, and a fake
 * radio script. Linux only. */
#define _GNU_SOURCE
#include "internal/platform/xylem_test_util.h"

#define JW_XYLEM_WPA_SOCKET t_path("wlan0")
#include "internal/platform/wifi_xylem.c"
#include "internal/platform/wifi_mlp1.c"

#define HASH "0123456789abcdef0123456789abcdef0123456789abcdef0123456789ABCDEF"

char *jw_state_dir(void) {
    return strdup(t_path("umrk"));
}

/* set_network's values are files in nets/<id>/; save_config lists the networks
   with the disabled flag, as wpa_supplicant writes it. */
static const char fake_wpa_cli[] =
    "#!/bin/bash\n"
    "shift 2\n"
    "echo \"$*\" >> $T/cli.log\n"
    "N=$T/nets\n"
    "name() { printf \"$(sed 's/../\\\\x&/g' $N/$1/ssid)\"; }\n"
    "case $1 in\n"
    "list_networks) echo 'network id / ssid / bssid / flags'\n"
    "  for i in $(ls $N); do printf '%s\\t%s\\tany\\t\\n' $i \"$(name $i)\"; done ;;\n"
    "add_network) i=0; while [ -d $N/$i ]; do i=$((i+1)); done; mkdir $N/$i\n"
    "  echo 1 > $N/$i/disabled; echo $i ;;\n"
    "set_network) printf '%s' \"$4\" > $N/$2/$3; echo OK ;;\n"
    "get_network) cat $N/$2/$3 2>/dev/null || echo FAIL ;;\n"
    "remove_network) mv $N/$2 $T/gone.$2; echo OK ;;\n"
    "enable_network) for i in $(ls $N); do\n"
    "  if [ $2 = all ] || [ $2 = $i ]; then echo 0 > $N/$i/disabled; fi; done; echo OK ;;\n"
    "select_network) for i in $(ls $N); do echo 1 > $N/$i/disabled; done\n"
    "  echo 0 > $N/$2/disabled; echo $2 > $T/selected; echo OK ;;\n"
    "save_config) for i in $(ls $N); do\n"
    "  echo \"$(name $i) disabled=$(cat $N/$i/disabled) psk=$(cat $N/$i/psk 2>/dev/null)\n"
    " mgmt=$(cat $N/$i/key_mgmt)\" | tr -d '\\n'; echo; done > $T/saved; echo OK ;;\n"
    "scan_results) echo 'bssid / frequency / signal level / flags / ssid'\n"
    "  printf '00:11:22:33:44:55\\t2437\\t-50\\t[WPA2-PSK-CCMP][ESS]\\tHome Net\\n'\n"
    "  printf '00:11:22:33:44:56\\t2437\\t-65\\t[WPA2-PSK+SAE-CCMP][ESS]\\tNew\\n' ;;\n"
    "status) cat $T/status ;;\n"
    "*) echo OK ;;\n"
    "esac\n";

static void *signal_server(void *arg) {
    int fd = *(int *)arg;
    for (;;) {
        char req[64];
        struct sockaddr_un from;
        socklen_t len = sizeof(from);
        ssize_t got = recvfrom(fd, req, sizeof(req) - 1, 0, (struct sockaddr *)&from, &len);
        if (got <= 0) {
            return NULL;
        }
        req[got] = '\0';
        const char *reply = strcmp(req, "SIGNAL_POLL") == 0 ? t_read("signal") : "FAIL\n";
        if (reply[0]) {
            (void)sendto(fd, reply, strlen(reply), 0, (struct sockaddr *)&from, len);
        }
    }
}

static void networks_clear(void) {
    char cmd[256];
    snprintf(cmd, sizeof(cmd), "find %s -mindepth 1 -delete", t_path("nets"));
    CHECK(system(cmd) == 0);
}

int main(void) {
    t_init();
    setenv("LEAF_XYLEM_RADIO", t_path("xylem-radio"), 1);
    CHECK(mkdir(t_path("nets"), 0755) == 0 && mkdir(t_path("umrk"), 0755) == 0);
    t_script("bin/wpa_cli", fake_wpa_cli);
    t_script("bin/wpa_passphrase", "#!/bin/sh\nprintf '#psk=\"%s\"\\npsk=" HASH "\\n' \"$2\"\n");

    /* No script: no Wi-Fi, and nothing is asked. */
    jw_wifi_status_t st;
    CHECK(!jw_wifi_available());
    CHECK(!jw_wifi_radio_is_on());
    CHECK(jw_wifi_set_radio(true) == -1);
    CHECK(jw_wifi_strength_now() == 0);

    /* The card's networks, as stock's Leaf exported them. */
    t_write("umrk/wifi.conf",
            "ctrl_interface=/var/run/wpa_supplicant\nupdate_config=1\n\n"
            "network={\n\tssid=\"Home Net\"\n\tpsk=" HASH "\n\tdisabled=1\n}\n"
            "network={\n\tssid=4361665c\n\tpsk=\"a\"quoted\"key\"\n"
            "\tkey_mgmt=WPA-PSK SAE\n\tieee80211w=1\n\tscan_ssid=1\n}\n"
            "network={\n\tssid=\"Free\"\n\tkey_mgmt=NONE\n}\n"
            "network={\n\tssid=\"Office\"\n\tkey_mgmt=WPA-EAP\n\tidentity=\"me\"\n}\n"
            "network={\n\tssid=\"Bad\"\n\tpsk=nothex\n}\n");
    jw_xylem_wifi_profile nets[8];
    CHECK(jw_xylem_wifi_read_conf(t_path("umrk/wifi.conf"), nets, 8) == 5);
    CHECK(strcmp(nets[0].ssid, "Home Net") == 0 && strcmp(nets[0].psk, HASH) == 0);
    CHECK(nets[0].pmf == -1 && !nets[0].hidden && !nets[0].key_mgmt[0]);
    CHECK(strcmp(nets[1].ssid, "Caf\\") == 0 && strcmp(nets[1].psk, "\"a\"quoted\"key\"") == 0);
    CHECK(strcmp(nets[1].key_mgmt, "WPA-PSK SAE") == 0 && nets[1].pmf == 1 && nets[1].hidden);
    CHECK(!nets[4].psk[0]);

    t_write("wifi", "on\n");
    t_script("xylem-radio", "#!/bin/sh\necho \"$*\" >> $T/radio.log\n"
                            "case $2 in status) cat $T/wifi;; *) sleep 0.3; echo $2 > $T/wifi;; esac\n");
    CHECK(jw_wifi_available() && jw_wifi_radio_is_on());

    /* Nothing to import into while wpa_supplicant is down. */
    CHECK(jw_wifi_restore() == -1);

    int fd = socket(AF_UNIX, SOCK_DGRAM, 0);
    struct sockaddr_un addr = { .sun_family = AF_UNIX };
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", t_path("wlan0"));
    CHECK(fd >= 0 && bind(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0);
    pthread_t server;
    CHECK(pthread_create(&server, NULL, signal_server, &fd) == 0);

    /* Strength from the control socket, on the scan results' scale. */
    t_write("signal", "RSSI=-58\nLINKSPEED=65\n");
    CHECK(jw_wifi_strength_now() == 3);
    t_write("signal", "RSSI=-69\n");
    CHECK(jw_wifi_strength_now() == 2);
    t_write("signal", "RSSI=-80\n");
    CHECK(jw_wifi_strength_now() == 1);
    t_write("signal", "FAIL\n");
    CHECK(jw_wifi_strength_now() == 0);
    t_write("signal", "");   /* no answer at all */
    long long started = t_ms();
    CHECK(jw_wifi_strength_now() == 0 && t_ms() - started < 1000);

    /* The OS's supplicant, for its -c argument. */
    t_script("bin/wpa_supplicant", "#!/bin/sh\nwhile :; do sleep 1; done\n");
    pid_t supplicant = fork();
    if (supplicant == 0) {
        execl(t_path("bin/wpa_supplicant"), "wpa_supplicant", "-i", "wlan0", "-c",
              t_path("wpa.conf"), (char *)NULL);
        _exit(127);
    }
    char live[PATH_MAX];
    WAIT_FOR(jw__wifi_live_conf_path(live, sizeof(live)) == 0 &&
             strcmp(live, t_path("wpa.conf")) == 0);

    /* Once: the joinable networks, keys as stored, all of them enabled. */
    CHECK(jw_wifi_restore() == 3);
    CHECK(t_has("saved", "Home Net disabled=0 psk=" HASH " mgmt=WPA-PSK\n"));
    CHECK(t_has("saved", "Caf\\ disabled=0 psk=\"a\"quoted\"key\" mgmt=WPA-PSK SAE\n"));
    CHECK(t_has("saved", "Free disabled=0 psk= mgmt=NONE\n"));
    CHECK(!t_has("saved", "Office") && !t_has("saved", "Bad"));
    CHECK(t_has("wpa.conf.imported", "done"));
    networks_clear();
    CHECK(jw_wifi_restore() == 0);
    CHECK(access(t_path("nets/0"), F_OK) != 0);   /* forgotten stays forgotten */

    /* A config that already has networks takes none, and is never asked again. */
    CHECK(unlink(t_path("wpa.conf.imported")) == 0);
    CHECK(jw_wifi_connect_psk("Home Net", "my own key") == JW_WIFI_CONNECT_OK);
    CHECK(jw_wifi_restore() == 0);
    CHECK(access(t_path("nets/1"), F_OK) != 0);
    CHECK(t_has("wpa.conf.imported", "done"));

    /* WPA2 stores the hash, SAE the key; the file keeps every network enabled
       although the running one disabled the rest; no DHCP from here. */
    CHECK(t_has("saved", "Home Net disabled=0 psk=" HASH " mgmt=WPA-PSK\n"));
    CHECK(jw_wifi_connect_psk("New", "another key") == JW_WIFI_CONNECT_OK);
    CHECK(t_has("saved", "Home Net disabled=0"));
    CHECK(t_has("saved", "New disabled=0 psk=\"another key\" mgmt=WPA-PSK SAE\n"));
    CHECK(t_has("selected", "1"));
    CHECK(t_has("nets/0/disabled", "1"));

    /* Still connecting: the rest stay off. Connected: they may be used again. */
    t_write("status", "wpa_state=SCANNING\n");
    CHECK(jw_wifi_status(&st) == 0 && st.valid && !st.connected);
    CHECK(t_has("nets/0/disabled", "1"));
    t_write("signal", "RSSI=-65\n");
    t_write("status", "ssid=New\nwpa_state=COMPLETED\nip_address=10.0.0.7\n");
    CHECK(jw_wifi_status(&st) == 0 && st.connected && st.strength == 2 && st.rssi == -65);
    CHECK(strcmp(st.ip, "10.0.0.7") == 0);
    CHECK(t_has("nets/0/disabled", "0"));
    t_write("cli.log", "");
    CHECK(jw_wifi_status(&st) == 0);
    CHECK(strcmp(t_read("cli.log"), "status\n") == 0);

    /* A wrong key: the network goes, the others are saved enabled. */
    CHECK(jw_wifi_connect("Home Net", true) == JW_WIFI_CONNECT_OK);
    CHECK(t_has("nets/1/disabled", "1"));
    CHECK(jw_wifi_forget("Home Net") == 0);
    CHECK(!t_has("saved", "Home Net") && t_has("saved", "New disabled=0"));

    /* Saved and secured or not at all. */
    CHECK(jw_wifi_connect("Home Net", true) == JW_WIFI_CONNECT_NEED_PASSWORD);

    /* The radio: not waited for, and not talked to while it starts. */
    started = t_ms();
    CHECK(jw_wifi_set_radio(true) == 0 && t_ms() - started < 200);
    t_write("cli.log", "");
    CHECK(jw_wifi_radio_is_on());
    CHECK(jw_wifi_status(&st) == 0 && st.valid && !st.connected);
    CHECK(strcmp(st.state, "STARTING") == 0 && !t_read("cli.log")[0]);
    WAIT_FOR(!jw_xylem_radio_pending(JW_XYLEM_RADIO_WIFI, NULL));
    CHECK(jw_wifi_set_radio(false) == 0);
    CHECK(!jw_wifi_radio_is_on());
    WAIT_FOR(!jw_xylem_radio_pending(JW_XYLEM_RADIO_WIFI, NULL));
    CHECK(!jw_wifi_radio_is_on());

    CHECK(kill(supplicant, SIGKILL) == 0);
    waitpid(supplicant, NULL, 0);
    printf("wifi-xylem-test: ok\n");
    return 0;
}

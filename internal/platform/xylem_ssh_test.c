/* The OS's SSH script as Info > Device asks it (xylem_ssh.c), against a fake one. */
#include "internal/platform/xylem_ssh.h"
#include "internal/platform/xylem_test_util.h"

static const char fake[] =
    "#!/bin/sh\n"
    "echo \"$*\" >> $T/log\n"
    "case \"$1\" in\n"
    "info) cat $T/info; exit $(cat $T/rc 2>/dev/null || echo 0) ;;\n"
    "*) exit 2 ;;\n"
    "esac\n";

static const char fp[] = "SHA256:Xq1bJ0m7mA3oP1qkzS5o0T6V0b4cN9yD2fW8eR3tU7k";

int main(void) {
    t_init();
    CHECK(chdir(t_dir) == 0);
    setenv("LEAF_XYLEM_SSH", t_path("xylem-ssh"), 1);
    jw_xylem_ssh_info info;

    /* An image without the script. */
    CHECK(!jw_xylem_ssh_read(&info));
    CHECK(!info.known && info.keys == -1 && info.port == -1 && !info.fingerprint[0]);

    t_script("xylem-ssh", fake);

    /* Out of the box: off, no keys, no host key yet. */
    t_write("info", "state=off\nrunning=no\nport=22\nkeys=0\nfingerprint=\n");
    CHECK(jw_xylem_ssh_read(&info));
    CHECK(info.known && !info.on && !info.running);
    CHECK(info.port == 22 && info.keys == 0 && !info.fingerprint[0]);
    CHECK(t_has("log", "info"));

    /* On, with keys from the LEAF drive. */
    char text[256];
    snprintf(text, sizeof(text),
             "state=on\nrunning=yes\nport=22\nkeys=2\nfingerprint=%s\n", fp);
    t_write("info", text);
    CHECK(jw_xylem_ssh_read(&info));
    CHECK(info.known && info.on && info.running);
    CHECK(info.keys == 2 && strcmp(info.fingerprint, fp) == 0);

    /* On, no keys yet; Dropbear down. */
    t_write("info", "state=on\nrunning=no\nport=22\nkeys=0\nfingerprint=\n");
    CHECK(jw_xylem_ssh_read(&info));
    CHECK(info.known && info.on && !info.running && info.keys == 0);

    /* A failing script is not believed, whatever it printed. */
    t_write("rc", "1\n");
    CHECK(!jw_xylem_ssh_read(&info));
    CHECK(!info.known);
    CHECK(unlink(t_path("rc")) == 0);

    /* The parsing: unknown lines and keys skipped, CRs dropped, bad numbers
       unknown, no state no answer. */
    CHECK(jw_xylem_ssh_parse("junk\nfuture=1\r\nstate=on\r\nkeys=x\nport=\n", &info));
    CHECK(info.on && info.keys == -1 && info.port == -1);
    CHECK(!jw_xylem_ssh_parse("state=maybe\nkeys=1\n", &info));
    CHECK(!jw_xylem_ssh_parse("running=yes\nkeys=1", &info));
    CHECK(!jw_xylem_ssh_parse("", &info));
    CHECK(!jw_xylem_ssh_parse(NULL, &info));
    CHECK(jw_xylem_ssh_parse("keys=3\nstate=off", &info));   /* no last newline */
    CHECK(!info.on && info.keys == 3);
    char longline[400];
    memset(longline, 'x', sizeof(longline));
    memcpy(longline, "fingerprint=", 12);
    snprintf(longline + 300, sizeof(longline) - 300, "\r\nstate=on\r\n");
    CHECK(jw_xylem_ssh_parse(longline, &info));   /* a line too long is skipped */
    CHECK(info.on && !info.fingerprint[0]);

    printf("xylem-ssh-test: ok\n");
    return 0;
}

/* The OS's updater (xylem_update.c), against a fake script and history. */
#include "internal/platform/xylem_update.h"
#include "internal/platform/xylem_test_util.h"

#include <errno.h>
#include <sys/wait.h>

static const char fake[] =
    "#!/bin/sh\n"
    "echo \"$*\" >> $T/log\n"
    "case \"$1\" in\n"
    "info) cat $T/info; exit $(cat $T/rc 2>/dev/null || echo 0) ;;\n"
    "*) exit 2 ;;\n"
    "esac\n";

static const char hang[] =
    "#!/bin/sh\n"
    "exec sleep 30\n";

static const char sha_a[] =
    "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
static const char sha_a_upper[] =
    "0123456789ABCDEF0123456789ABCDEF0123456789ABCDEF0123456789ABCDEF";
static const char sha_b[] =
    "fedcba9876543210fedcba9876543210fedcba9876543210fedcba9876543210";

int main(void) {
    t_init();
    CHECK(chdir(t_dir) == 0);
    setenv("LEAF_XYLEM_UPDATE", t_path("xylem-update"), 1);
    setenv("LEAF_XYLEM_UPDATE_HISTORY", t_path("history"), 1);
    setenv("LEAF_XYLEM_OS_RELEASE", t_path("os-release"), 1);

    jw_xylem_update_info info;

    /* No script and no os-release. */
    CHECK(!jw_xylem_update_read(&info));
    CHECK(!info.known && !info.takes_files);
    CHECK(!info.slot[0] && !info.chain[0] && !info.version[0] && !info.build[0]);

    /* No script: the version and the build from os-release. */
    t_write("os-release", "NAME=xylem\nVERSION=\"beta 1.1\"\nVERSION_ID=0.1.0\nBUILD_ID=\"4fc9fd2\"\n");
    CHECK(!jw_xylem_update_read(&info));
    CHECK(!info.known && !info.takes_files);
    CHECK(!info.slot[0]);
    CHECK(strcmp(info.version, "0.1.0") == 0);
    CHECK(strcmp(info.build, "4fc9fd2") == 0);

    /* The same without asking, and beta 1's one odd version. */
    jw_xylem_update_running(&info);
    CHECK(!info.known && strcmp(info.version, "0.1.0") == 0 && strcmp(info.build, "4fc9fd2") == 0);
    t_write("os-release", "VERSION_ID='beta1'\nBUILD_ID=b73b9a7");
    jw_xylem_update_running(&info);
    CHECK(strcmp(info.version, "0.1") == 0 && strcmp(info.build, "b73b9a7") == 0);
    CHECK(unlink(t_path("os-release")) == 0);
    jw_xylem_update_running(&info);
    CHECK(!info.version[0] && !info.build[0]);

    /* Good answer from the script. */
    t_script("xylem-update", fake);
    t_write("info",
            "slot=a\n"
            "chain=mainline\n"
            "version=0.1.1\n"
            "build=abc1234\n"
            "state=none\n");
    CHECK(jw_xylem_update_read(&info));
    CHECK(info.known && info.takes_files);
    CHECK(strcmp(info.slot, "a") == 0);
    CHECK(strcmp(info.chain, "mainline") == 0);
    CHECK(strcmp(info.version, "0.1.1") == 0);
    CHECK(strcmp(info.build, "abc1234") == 0);
    CHECK(strcmp(info.state, "none") == 0);
    CHECK(t_has("log", "info"));

    /* Slot b on trial, rkuboot. */
    t_write("info",
            "slot=b\n"
            "chain=rkuboot\n"
            "version=0.2.0\n"
            "build=def5678\n"
            "state=trial\n");
    CHECK(jw_xylem_update_read(&info));
    CHECK(info.known && info.takes_files);
    CHECK(strcmp(info.slot, "b") == 0);
    CHECK(strcmp(info.chain, "rkuboot") == 0);
    CHECK(strcmp(info.version, "0.2.0") == 0);
    CHECK(strcmp(info.build, "def5678") == 0);
    CHECK(strcmp(info.state, "trial") == 0);

    /* slot=none: known, but the card cannot take update files. */
    t_write("info",
            "slot=none\n"
            "chain=mainline\n"
            "version=0.1.1\n"
            "build=abc1234\n"
            "state=\n");
    CHECK(jw_xylem_update_read(&info));
    CHECK(info.known && !info.takes_files);
    CHECK(strcmp(info.slot, "none") == 0);
    CHECK(strcmp(info.state, "none") == 0);

    /* Exit 1 is not believed, whatever it printed; os-release still works. */
    t_write("info", "slot=a\nversion=0.9.9\n");
    t_write("rc", "1\n");
    t_write("os-release", "VERSION_ID=0.1.1\r\nBUILD_ID=1122334\r\n");
    CHECK(!jw_xylem_update_read(&info));
    CHECK(!info.known && !info.takes_files);
    CHECK(strcmp(info.version, "0.1.1") == 0);
    CHECK(strcmp(info.build, "1122334") == 0);
    CHECK(unlink(t_path("rc")) == 0);
    CHECK(unlink(t_path("os-release")) == 0);

    /* Parse cases: missing keys, unknown keys, CR line ends, empty state,
       overflowing values left empty. */
    CHECK(!jw_xylem_update_parse(NULL, &info));
    CHECK(!jw_xylem_update_parse("", &info));
    CHECK(!jw_xylem_update_parse("slot=a\nchain=mainline\n", &info));
    CHECK(!info.known && !info.takes_files);
    CHECK(!jw_xylem_update_parse("version=0.1.1\nchain=mainline\n", &info));
    CHECK(!info.known && !info.takes_files);

    CHECK(jw_xylem_update_parse(
        "junk\r\nfuture=42\r\nslot=a\r\nversion=dev\r\nbuild=999\r\n", &info));
    CHECK(info.known && info.takes_files);
    CHECK(strcmp(info.slot, "a") == 0);
    CHECK(strcmp(info.version, "dev") == 0);
    CHECK(strcmp(info.build, "999") == 0);
    CHECK(strcmp(info.state, "none") == 0);

    CHECK(jw_xylem_update_parse(
        "slot=b\n"
        "chain=chain_name_that_is_far_too_long\n"
        "version=0.2.0\n"
        "build=0123456789012345678901234567890123456789012345678901234567890123456789\n"
        "state=state_name_that_is_too_long",
        &info));
    CHECK(info.known && info.takes_files);
    CHECK(!info.chain[0] && !info.build[0] && !info.state[0]);

    CHECK(!jw_xylem_update_parse("slot=slot_too_long\nversion=0.2.0\n", &info));
    CHECK(!info.known && !info.slot[0]);

    /* A hanging script is killed after 2 s with no child left behind. */
    t_script("xylem-update", hang);
    long long t0 = t_ms();
    CHECK(!jw_xylem_update_read(&info));
    long long elapsed = t_ms() - t0;
    CHECK(!info.known && !info.takes_files);
    CHECK(elapsed >= 1800 && elapsed < 5000);
    errno = 0;
    CHECK(waitpid(-1, NULL, WNOHANG) == -1 && errno == ECHILD);

    /* History: no file. */
    char result[32];
    CHECK(!jw_xylem_update_history(sha_a, result, sizeof(result)));
    CHECK(!result[0]);

    /* History: one line, case-insensitive whole match, prefix rejected. */
    char hist[2048];
    snprintf(hist, sizeof(hist), "%s confirmed 0.1.2 abc1234 2026-12-10T12:00Z\n", sha_a);
    t_write("history", hist);
    CHECK(jw_xylem_update_history(sha_a, result, sizeof(result)));
    CHECK(strcmp(result, "confirmed") == 0);
    CHECK(jw_xylem_update_history(sha_a_upper, result, sizeof(result)));
    CHECK(strcmp(result, "confirmed") == 0);
    CHECK(!jw_xylem_update_history("0123456789abcdef", result, sizeof(result)));
    CHECK(!result[0]);
    CHECK(!jw_xylem_update_history(sha_b, result, sizeof(result)));

    /* History: two lines for one ID (last wins), prefix ID in file, damaged
       lines, and a line over 512 bytes skipped. */
    char longline[620];
    memset(longline, 'z', 560);
    longline[560] = '\0';
    snprintf(hist, sizeof(hist),
             "0123456789abcdef rolled-back 0.1.0 old 2026-12-01T00:00Z\n"
             "%s rolled-back 0.1.2 abc1234 2026-12-10T12:00Z\n"
             "%s\n"
             "%s \n"
             "garbage\n"
             "%s %s\n"
             "%s confirmed 0.1.2 abc1234 2026-12-11T12:00Z\r\n"
             "%s gave-up 0.1.3 def5678 2026-12-12T12:00Z\n",
             sha_a, sha_a, sha_a, sha_a, longline, sha_a, sha_b);
    t_write("history", hist);
    CHECK(jw_xylem_update_history(sha_a, result, sizeof(result)));
    CHECK(strcmp(result, "confirmed") == 0);
    CHECK(jw_xylem_update_history(sha_b, result, sizeof(result)));
    CHECK(strcmp(result, "gave-up") == 0);

    /* Result that does not fit the caller's buffer is an error, not truncated. */
    char tiny[4];
    CHECK(!jw_xylem_update_history(sha_a, tiny, sizeof(tiny)));
    CHECK(!tiny[0]);

    printf("xylem-update-test: ok\n");
    return 0;
}

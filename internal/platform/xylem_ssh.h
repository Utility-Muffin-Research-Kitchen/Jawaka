/* SSH on xylem (OS=xylem, -DJW_OS_XYLEM), as the OS reports it.
 *
 * The OS owns Dropbear, off out of the box. Its one script,
 * /usr/sbin/xylem-ssh, turns it on and off (Leaf's ssh-server app, the setup
 * file on the LEAF drive) and answers
 *
 *   xylem-ssh info    key=value lines: state (on|off: what was chosen),
 *                     running (yes|no), port, keys (root's authorized keys),
 *                     fingerprint (the ED25519 host key's, "SHA256:...";
 *                     empty before SSH was first turned on)
 *
 * Info > Device asks it once each time the page opens: the fingerprint costs
 * a dropbearkey run. No script means an image without it (the lab's).
 *
 * $LEAF_XYLEM_SSH names another script (tests, the lab). */
#ifndef JW_PLATFORM_XYLEM_SSH_H
#define JW_PLATFORM_XYLEM_SSH_H

#include <stdbool.h>

typedef struct {
    bool known;             /* the script said on or off */
    bool on;                /* state=on */
    bool running;           /* running=yes: Dropbear is up */
    int  port;              /* -1 when not said */
    int  keys;              /* root's authorized keys; -1 when not said */
    char fingerprint[96];   /* the host key's; "" when there is none yet */
} jw_xylem_ssh_info;

/* Ask the script and fill `out`. False, with `out->known` false, when the
 * script is missing, fails, takes longer than 2 s or names no state. Blocks
 * while it runs (a few tens of milliseconds on the MLP1). */
bool jw_xylem_ssh_read(jw_xylem_ssh_info *out);

/* The script's answer, `text`, into `out`; what `jw_xylem_ssh_read` does with
 * it. Lines and keys it doesn't know are skipped. Returns `out->known`. */
bool jw_xylem_ssh_parse(const char *text, jw_xylem_ssh_info *out);

#endif /* JW_PLATFORM_XYLEM_SSH_H */

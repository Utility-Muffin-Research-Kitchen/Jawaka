/* Which update a unit is offered: version ordering, manifest validation, and
 * choosing a Leaf and an xylem that fit each other. */
#include "internal/update/update_plan.h"
#include "cJSON.h"

#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define JW_PLAN_MAX_SAFE_INT 9007199254740992.0 /* 2^53 */
#define JW_PLAN_HEADROOM_BYTES (64LL * 1024LL * 1024LL)

/* Compare two ASCII digit runs as non-negative integers without overflow. */
static int jw__cmp_digits(const char *a, size_t alen,
                          const char *b, size_t blen) {
    while (alen > 0 && *a == '0') {
        a++;
        alen--;
    }
    while (blen > 0 && *b == '0') {
        b++;
        blen--;
    }
    if (alen != blen) {
        return alen < blen ? -1 : 1;
    }
    if (alen == 0) {
        return 0;
    }
    int d = memcmp(a, b, alen);
    return d < 0 ? -1 : (d > 0 ? 1 : 0);
}

/* ── Versions ─────────────────────────────────────────────────────────────── */

bool jw_update_xylem_version_valid(const char *version) {
    if (!version || !version[0]) {
        return false;
    }
    /* Starting true rejects a leading dot and any consecutive dots. */
    bool prev_dot = true;
    for (const char *p = version; *p; p++) {
        if (*p >= '0' && *p <= '9') {
            prev_dot = false;
        } else if (*p == '.') {
            if (prev_dot) {
                return false;
            }
            prev_dot = true;
        } else {
            return false;
        }
    }
    return !prev_dot;
}

int jw_update_xylem_version_cmp(const char *a, const char *b) {
    bool va = jw_update_xylem_version_valid(a);
    bool vb = jw_update_xylem_version_valid(b);
    if (!va && !vb) {
        return 0;
    }
    if (!va) {
        return -1;
    }
    if (!vb) {
        return 1;
    }

    const char *pa = a;
    const char *pb = b;
    while (*pa || *pb) {
        const char *sa = pa;
        size_t la = 0;
        if (*pa) {
            while (*pa && *pa != '.') {
                pa++;
                la++;
            }
            if (*pa == '.') {
                pa++;
            }
        }

        const char *sb = pb;
        size_t lb = 0;
        if (*pb) {
            while (*pb && *pb != '.') {
                pb++;
                lb++;
            }
            if (*pb == '.') {
                pb++;
            }
        }

        int cmp = jw__cmp_digits(sa, la, sb, lb);
        if (cmp != 0) {
            return cmp;
        }
    }
    return 0;
}

bool jw_update_xylem_meets(const char *running, const char *min) {
    if (!min || !min[0]) {
        return true;
    }
    if (running && strcmp(running, "dev") == 0) {
        return true;
    }
    if (!jw_update_xylem_version_valid(running) ||
        !jw_update_xylem_version_valid(min)) {
        return false;
    }
    return jw_update_xylem_version_cmp(running, min) >= 0;
}

static bool jw__is_semver_ident_char(char c) {
    return (c >= '0' && c <= '9') ||
           (c >= 'A' && c <= 'Z') ||
           (c >= 'a' && c <= 'z') ||
           c == '-';
}

typedef struct {
    const char *part[3];
    size_t part_len[3];
    const char *pre;
    size_t pre_len;
} jw__semver;

static bool jw__parse_leaf_version(const char *version, jw__semver *out) {
    if (!version || !version[0]) {
        return false;
    }

    const char *s = version;
    if (*s == 'v' || *s == 'V') {
        s++;
    }

    jw__semver parsed;
    memset(&parsed, 0, sizeof(parsed));

    for (int i = 0; i < 3; i++) {
        const char *start = s;
        while (*s >= '0' && *s <= '9') {
            s++;
        }
        size_t len = (size_t)(s - start);
        if (len == 0 || (len > 1 && start[0] == '0')) {
            return false;
        }
        parsed.part[i] = start;
        parsed.part_len[i] = len;
        if (i < 2) {
            if (*s != '.') {
                return false;
            }
            s++;
        }
    }

    if (*s == '-') {
        s++;
        const char *pre_start = s;
        for (;;) {
            const char *id = s;
            bool all_digits = true;
            while (*s && *s != '.' && *s != '+') {
                if (!jw__is_semver_ident_char(*s)) {
                    return false;
                }
                if (!(*s >= '0' && *s <= '9')) {
                    all_digits = false;
                }
                s++;
            }
            size_t id_len = (size_t)(s - id);
            if (id_len == 0) {
                return false;
            }
            if (all_digits && id_len > 1 && id[0] == '0') {
                return false;
            }
            if (*s != '.') {
                break;
            }
            s++;
        }
        parsed.pre = pre_start;
        parsed.pre_len = (size_t)(s - pre_start);
    }

    if (*s == '+') {
        s++;
        for (;;) {
            const char *id = s;
            while (*s && *s != '.') {
                if (!jw__is_semver_ident_char(*s)) {
                    return false;
                }
                s++;
            }
            if (s == id) {
                return false;
            }
            if (*s != '.') {
                break;
            }
            s++;
        }
    }

    if (*s != '\0') {
        return false;
    }

    if (out) {
        *out = parsed;
    }
    return true;
}

bool jw_update_leaf_version_valid(const char *version) {
    return jw__parse_leaf_version(version, NULL);
}

int jw_update_leaf_version_cmp(const char *a, const char *b) {
    jw__semver sa;
    jw__semver sb;
    bool va = jw__parse_leaf_version(a, &sa);
    bool vb = jw__parse_leaf_version(b, &sb);
    if (!va && !vb) {
        return 0;
    }
    if (!va) {
        return -1;
    }
    if (!vb) {
        return 1;
    }

    for (int i = 0; i < 3; i++) {
        int cmp = jw__cmp_digits(sa.part[i], sa.part_len[i],
                                 sb.part[i], sb.part_len[i]);
        if (cmp != 0) {
            return cmp;
        }
    }

    if (!sa.pre && !sb.pre) {
        return 0;
    }
    if (!sa.pre) {
        return 1;
    }
    if (!sb.pre) {
        return -1;
    }

    const char *pa = sa.pre;
    const char *ea = sa.pre + sa.pre_len;
    const char *pb = sb.pre;
    const char *eb = sb.pre + sb.pre_len;
    while (pa < ea && pb < eb) {
        const char *ida = pa;
        bool numa = true;
        while (pa < ea && *pa != '.') {
            if (!(*pa >= '0' && *pa <= '9')) {
                numa = false;
            }
            pa++;
        }
        size_t la = (size_t)(pa - ida);
        if (pa < ea && *pa == '.') {
            pa++;
        }

        const char *idb = pb;
        bool numb = true;
        while (pb < eb && *pb != '.') {
            if (!(*pb >= '0' && *pb <= '9')) {
                numb = false;
            }
            pb++;
        }
        size_t lb = (size_t)(pb - idb);
        if (pb < eb && *pb == '.') {
            pb++;
        }

        if (numa && numb) {
            int cmp = jw__cmp_digits(ida, la, idb, lb);
            if (cmp != 0) {
                return cmp;
            }
        } else if (numa != numb) {
            return numa ? -1 : 1;
        } else {
            size_t min_len = la < lb ? la : lb;
            int cmp = memcmp(ida, idb, min_len);
            if (cmp != 0) {
                return cmp < 0 ? -1 : 1;
            }
            if (la != lb) {
                return la < lb ? -1 : 1;
            }
        }
    }

    if (pa < ea) {
        return 1;
    }
    if (pb < eb) {
        return -1;
    }
    return 0;
}

bool jw_update_leaf_meets(const char *installed, const char *min) {
    if (!min || !min[0]) {
        return true;
    }
    if (!installed || !installed[0]) {
        return true;
    }
    if (!jw_update_leaf_version_valid(installed) ||
        !jw_update_leaf_version_valid(min)) {
        return false;
    }
    return jw_update_leaf_version_cmp(installed, min) >= 0;
}

/* ── The manifests ────────────────────────────────────────────────────────── */

static void jw__set_why(char *why, size_t why_size, const char *fmt, ...) {
    if (!why || why_size == 0) {
        return;
    }
    va_list args;
    va_start(args, fmt);
    vsnprintf(why, why_size, fmt ? fmt : "", args);
    va_end(args);
}

static bool jw__copy_fit(char *dst, size_t dst_size, const char *src) {
    if (!dst || dst_size == 0 || !src) {
        return false;
    }
    size_t len = strlen(src);
    if (len >= dst_size) {
        return false;
    }
    memcpy(dst, src, len + 1u);
    return true;
}

static bool jw__copy_sha256(char dst[JW_UPDATE_PLAN_SHA_MAX], const char *src) {
    if (!src) {
        return false;
    }
    for (size_t i = 0; i < 64u; i++) {
        char c = src[i];
        if (c >= '0' && c <= '9') {
            dst[i] = c;
        } else if (c >= 'a' && c <= 'f') {
            dst[i] = c;
        } else if (c >= 'A' && c <= 'F') {
            dst[i] = (char)(c - 'A' + 'a');
        } else {
            return false;
        }
    }
    if (src[64] != '\0') {
        return false;
    }
    dst[64] = '\0';
    return true;
}

static const char *jw__json_string(const cJSON *obj, const char *key) {
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (!cJSON_IsString(item) || !item->valuestring) {
        return NULL;
    }
    return item->valuestring;
}

static bool jw__json_whole(const cJSON *obj, const char *key, long long *out) {
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (!cJSON_IsNumber(item)) {
        return false;
    }
    double v = item->valuedouble;
    /* Reject NaN, infinity, negatives, fractions, and values above 2^53. */
    if (!(v >= 0.0 && v <= JW_PLAN_MAX_SAFE_INT)) {
        return false;
    }
    long long n = (long long)v;
    if ((double)n != v) {
        return false;
    }
    *out = n;
    return true;
}

static bool jw__json_pos_whole(const cJSON *obj, const char *key,
                               long long *out) {
    long long n = 0;
    if (!jw__json_whole(obj, key, &n) || n <= 0) {
        return false;
    }
    *out = n;
    return true;
}

static bool jw__artifact_name_ok(const char *name) {
    if (!name || !name[0] || name[0] == '.') {
        return false;
    }
    size_t len = 0;
    bool prev_dot = false;
    for (const char *p = name; *p; p++) {
        char c = *p;
        bool ok = (c >= 'A' && c <= 'Z') ||
                  (c >= 'a' && c <= 'z') ||
                  (c >= '0' && c <= '9') ||
                  c == '.' || c == '_' || c == '+' || c == '-';
        if (!ok) {
            return false;
        }
        if (c == '.') {
            if (prev_dot) {
                return false;
            }
            prev_dot = true;
        } else {
            prev_dot = false;
        }
        len++;
        if (len >= JW_UPDATE_PLAN_NAME_MAX) {
            return false;
        }
    }
    return true;
}

static bool jw__leaf_artifact_name_ok(const char *name, const char *board) {
    if (!jw__artifact_name_ok(name) || !board || !board[0]) {
        return false;
    }
    if (strncmp(name, "Leaf", 4) != 0 && strncmp(name, "leaf", 4) != 0) {
        return false;
    }
    size_t len = strlen(name);
    if (len < 8u || strcmp(name + len - 4u, ".zip") != 0) {
        return false;
    }

    char needle[JW_UPDATE_PLAN_NAME_MAX];
    int n = snprintf(needle, sizeof(needle), "-xylem-%s", board);
    if (n < 0 || (size_t)n >= sizeof(needle)) {
        return false;
    }
    const char *match = strstr(name + 4u, needle);
    if (!match) {
        return false;
    }
    return (size_t)(match - name) + (size_t)n <= len - 4u;
}

static bool jw__os_artifact_name_ok(const char *name, const char *board,
                                    const char *chain, const char *version) {
    if (!jw__artifact_name_ok(name) || !board || !board[0] ||
        !chain || !chain[0] || !version || !version[0]) {
        return false;
    }
    char expected[JW_UPDATE_PLAN_NAME_MAX];
    int n = snprintf(expected, sizeof(expected), "xylem-%s-%s-%s.xup",
                     board, chain, version);
    if (n < 0 || (size_t)n >= sizeof(expected)) {
        return false;
    }
    return strcmp(name, expected) == 0;
}

jw_update_manifest_result jw_update_leaf_manifest(const char *text,
                                                  const char *board,
                                                  jw_update_leaf *out,
                                                  char *why, size_t why_size) {
    if (why && why_size > 0) {
        why[0] = '\0';
    }
    if (!out) {
        jw__set_why(why, why_size, "missing output struct");
        return JW_UPDATE_MANIFEST_BAD;
    }
    memset(out, 0, sizeof(*out));

    if (!text || !board || !board[0]) {
        jw__set_why(why, why_size, "missing manifest input or board");
        return JW_UPDATE_MANIFEST_BAD;
    }

    cJSON *root = cJSON_ParseWithOpts(text, NULL, 1);
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        jw__set_why(why, why_size, "manifest is not a JSON object");
        return JW_UPDATE_MANIFEST_BAD;
    }

    jw_update_manifest_result rc = JW_UPDATE_MANIFEST_BAD;
    jw_update_leaf parsed;
    memset(&parsed, 0, sizeof(parsed));

    long long schema = 0;
    if (!jw__json_whole(root, "schema", &schema) || schema != 1) {
        jw__set_why(why, why_size, "unknown manifest schema");
        rc = JW_UPDATE_MANIFEST_UNKNOWN;
        goto done;
    }

    const char *product = jw__json_string(root, "product");
    if (!product || strcmp(product, "leaf") != 0) {
        jw__set_why(why, why_size, "unknown manifest product");
        rc = JW_UPDATE_MANIFEST_UNKNOWN;
        goto done;
    }

    const char *version = jw__json_string(root, "version");
    if (!version || !jw_update_leaf_version_valid(version) ||
        !jw__copy_fit(parsed.version, sizeof(parsed.version), version)) {
        jw__set_why(why, why_size, "invalid or missing version");
        goto done;
    }

    const cJSON *release_id_item = cJSON_GetObjectItemCaseSensitive(root, "release_id");
    if (release_id_item) {
        if (!cJSON_IsString(release_id_item) || !release_id_item->valuestring ||
            !release_id_item->valuestring[0] ||
            !jw__copy_fit(parsed.release_id, sizeof(parsed.release_id),
                          release_id_item->valuestring)) {
            jw__set_why(why, why_size, "invalid release_id");
            goto done;
        }
    } else if (!jw__copy_fit(parsed.release_id, sizeof(parsed.release_id),
                             parsed.version)) {
        jw__set_why(why, why_size, "version does not fit release_id");
        goto done;
    }

    const cJSON *platforms = cJSON_GetObjectItemCaseSensitive(root, "platforms");
    if (!cJSON_IsObject(platforms)) {
        jw__set_why(why, why_size, "missing platforms object");
        goto done;
    }

    const cJSON *plat = cJSON_GetObjectItemCaseSensitive(platforms, board);
    if (!plat) {
        jw__set_why(why, why_size, "board %s is not in manifest", board);
        rc = JW_UPDATE_MANIFEST_OTHER;
        goto done;
    }
    if (!cJSON_IsObject(plat)) {
        jw__set_why(why, why_size, "platform entry is not an object");
        goto done;
    }

    const cJSON *artifact = cJSON_GetObjectItemCaseSensitive(plat, "artifact");
    if (!cJSON_IsObject(artifact)) {
        jw__set_why(why, why_size, "missing artifact object");
        goto done;
    }

    /* Check artifact kind before its fields so a future kind returns UNKNOWN. */
    const char *kind = jw__json_string(artifact, "kind");
    if (!kind || strcmp(kind, "xylem_leaf_zip") != 0) {
        jw__set_why(why, why_size, "unknown artifact kind");
        rc = JW_UPDATE_MANIFEST_UNKNOWN;
        goto done;
    }

    if (!jw__json_pos_whole(plat, "build", &parsed.build)) {
        jw__set_why(why, why_size, "invalid or missing build");
        goto done;
    }

    const cJSON *min_xylem_item =
        cJSON_GetObjectItemCaseSensitive(plat, "min_xylem_version");
    if (min_xylem_item) {
        if (!cJSON_IsString(min_xylem_item) || !min_xylem_item->valuestring ||
            !jw_update_xylem_version_valid(min_xylem_item->valuestring) ||
            !jw__copy_fit(parsed.min_xylem, sizeof(parsed.min_xylem),
                          min_xylem_item->valuestring)) {
            jw__set_why(why, why_size, "invalid min_xylem_version");
            goto done;
        }
    }

    const char *name = jw__json_string(artifact, "name");
    if (!name || !jw__leaf_artifact_name_ok(name, board) ||
        !jw__copy_fit(parsed.file.name, sizeof(parsed.file.name), name)) {
        jw__set_why(why, why_size, "invalid artifact name");
        goto done;
    }

    if (!jw__json_pos_whole(artifact, "size", &parsed.file.size)) {
        jw__set_why(why, why_size, "invalid or missing artifact size");
        goto done;
    }

    if (!jw__json_pos_whole(artifact, "installed_size", &parsed.installed_size)) {
        jw__set_why(why, why_size, "invalid or missing installed_size");
        goto done;
    }

    const char *sha = jw__json_string(artifact, "sha256");
    if (!sha || !jw__copy_sha256(parsed.file.sha256, sha)) {
        jw__set_why(why, why_size, "invalid or missing artifact sha256");
        goto done;
    }

    *out = parsed;
    rc = JW_UPDATE_MANIFEST_OK;

done:
    cJSON_Delete(root);
    return rc;
}

jw_update_manifest_result jw_update_os_manifest(const char *text,
                                                const char *board,
                                                const char *chain,
                                                bool prerelease,
                                                jw_update_os *out,
                                                char *why, size_t why_size) {
    if (why && why_size > 0) {
        why[0] = '\0';
    }
    if (!out) {
        jw__set_why(why, why_size, "missing output struct");
        return JW_UPDATE_MANIFEST_BAD;
    }
    memset(out, 0, sizeof(*out));

    if (!text || !board || !board[0] || !chain || !chain[0]) {
        jw__set_why(why, why_size, "missing manifest input, board, or chain");
        return JW_UPDATE_MANIFEST_BAD;
    }

    cJSON *root = cJSON_ParseWithOpts(text, NULL, 1);
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        jw__set_why(why, why_size, "manifest is not a JSON object");
        return JW_UPDATE_MANIFEST_BAD;
    }

    jw_update_manifest_result rc = JW_UPDATE_MANIFEST_BAD;
    jw_update_os parsed;
    memset(&parsed, 0, sizeof(parsed));

    long long schema = 0;
    if (!jw__json_whole(root, "schema", &schema) || schema != 1) {
        jw__set_why(why, why_size, "unknown manifest schema");
        rc = JW_UPDATE_MANIFEST_UNKNOWN;
        goto done;
    }

    const char *product = jw__json_string(root, "product");
    if (!product || strcmp(product, "xylem") != 0) {
        jw__set_why(why, why_size, "unknown manifest product");
        rc = JW_UPDATE_MANIFEST_UNKNOWN;
        goto done;
    }

    const char *version = jw__json_string(root, "version");
    if (!version || !jw_update_xylem_version_valid(version) ||
        !jw__copy_fit(parsed.version, sizeof(parsed.version), version)) {
        jw__set_why(why, why_size, "invalid or missing version");
        goto done;
    }

    const char *build = jw__json_string(root, "build");
    if (!build || !build[0] ||
        !jw__copy_fit(parsed.build, sizeof(parsed.build), build)) {
        jw__set_why(why, why_size, "invalid or missing build");
        goto done;
    }

    const cJSON *name_item = cJSON_GetObjectItemCaseSensitive(root, "name");
    if (name_item) {
        if (!cJSON_IsString(name_item) || !name_item->valuestring ||
            !jw__copy_fit(parsed.name, sizeof(parsed.name),
                          name_item->valuestring)) {
            jw__set_why(why, why_size, "invalid release name");
            goto done;
        }
    }

    const char *channel = jw__json_string(root, "channel");
    if (!channel ||
        (strcmp(channel, "stable") != 0 && strcmp(channel, "beta") != 0)) {
        jw__set_why(why, why_size, "invalid or missing channel");
        goto done;
    }
    parsed.beta = prerelease || strcmp(channel, "beta") == 0;

    const cJSON *targets = cJSON_GetObjectItemCaseSensitive(root, "targets");
    if (!cJSON_IsObject(targets)) {
        jw__set_why(why, why_size, "missing targets object");
        goto done;
    }

    const cJSON *board_obj = cJSON_GetObjectItemCaseSensitive(targets, board);
    if (!board_obj) {
        jw__set_why(why, why_size, "board %s is not in manifest", board);
        rc = JW_UPDATE_MANIFEST_OTHER;
        goto done;
    }
    if (!cJSON_IsObject(board_obj)) {
        jw__set_why(why, why_size, "board target is not an object");
        goto done;
    }

    const cJSON *target = cJSON_GetObjectItemCaseSensitive(board_obj, chain);
    if (!target) {
        jw__set_why(why, why_size, "chain %s is not in manifest", chain);
        rc = JW_UPDATE_MANIFEST_OTHER;
        goto done;
    }
    if (!cJSON_IsObject(target)) {
        jw__set_why(why, why_size, "chain target is not an object");
        goto done;
    }

    const cJSON *artifact = cJSON_GetObjectItemCaseSensitive(target, "artifact");
    if (!cJSON_IsObject(artifact)) {
        jw__set_why(why, why_size, "missing artifact object");
        goto done;
    }

    /* Check artifact kind before its fields so a future kind returns UNKNOWN. */
    const char *kind = jw__json_string(artifact, "kind");
    if (!kind || strcmp(kind, "xylem_xup") != 0) {
        jw__set_why(why, why_size, "unknown artifact kind");
        rc = JW_UPDATE_MANIFEST_UNKNOWN;
        goto done;
    }

    const cJSON *min_leaf_item =
        cJSON_GetObjectItemCaseSensitive(target, "min_leaf_version");
    if (min_leaf_item) {
        if (!cJSON_IsString(min_leaf_item) || !min_leaf_item->valuestring ||
            !jw_update_leaf_version_valid(min_leaf_item->valuestring) ||
            !jw__copy_fit(parsed.min_leaf, sizeof(parsed.min_leaf),
                          min_leaf_item->valuestring)) {
            jw__set_why(why, why_size, "invalid min_leaf_version");
            goto done;
        }
    }

    const char *file_name = jw__json_string(artifact, "name");
    if (!file_name ||
        !jw__os_artifact_name_ok(file_name, board, chain, parsed.version) ||
        !jw__copy_fit(parsed.file.name, sizeof(parsed.file.name), file_name)) {
        jw__set_why(why, why_size, "invalid artifact name");
        goto done;
    }

    if (!jw__json_pos_whole(artifact, "size", &parsed.file.size)) {
        jw__set_why(why, why_size, "invalid or missing artifact size");
        goto done;
    }

    const char *sha = jw__json_string(artifact, "sha256");
    if (!sha || !jw__copy_sha256(parsed.file.sha256, sha)) {
        jw__set_why(why, why_size, "invalid or missing artifact sha256");
        goto done;
    }

    const char *msha = jw__json_string(artifact, "manifest_sha256");
    if (!msha || !jw__copy_sha256(parsed.manifest_sha256, msha)) {
        jw__set_why(why, why_size, "invalid or missing manifest_sha256");
        goto done;
    }

    *out = parsed;
    rc = JW_UPDATE_MANIFEST_OK;

done:
    cJSON_Delete(root);
    return rc;
}

/* ── The choice ───────────────────────────────────────────────────────────── */

static jw_update_plan jw__plan_nothing(jw_update_why why, int leaf, int os) {
    jw_update_plan plan;
    memset(&plan, 0, sizeof(plan));
    plan.what = JW_UPDATE_NOTHING;
    plan.leaf = leaf;
    plan.os = os;
    plan.why = why;
    return plan;
}

static bool jw__leaf_needs_request(const jw_update_unit *unit,
                                   const jw_update_leaf *leaf) {
    return unit->leaf_build > 0 && leaf->build <= unit->leaf_build;
}

static bool jw__leaf_usable(const jw_update_unit *unit,
                            const jw_update_leaf *leaf) {
    if (!jw_update_leaf_version_valid(leaf->version)) {
        return false;
    }
    if (jw__leaf_needs_request(unit, leaf) && !unit->os_guard) {
        return false;
    }
    if (!unit->leaf_version[0]) {
        return true;
    }
    int cmp = jw_update_leaf_version_cmp(leaf->version, unit->leaf_version);
    if (cmp > 0) {
        return true;
    }
    if (cmp == 0 && unit->leaf_build > 0 && leaf->build > unit->leaf_build) {
        return true;
    }
    return false;
}

/* True when leaves[a] ranks above leaves[b]. */
static bool jw__leaf_better(const jw_update_leaf *leaves, int a, int b) {
    int cmp = jw_update_leaf_version_cmp(leaves[a].version, leaves[b].version);
    if (cmp != 0) {
        return cmp > 0;
    }
    if (leaves[a].build != leaves[b].build) {
        return leaves[a].build > leaves[b].build;
    }
    return a < b;
}

static bool jw__os_newer(const jw_update_unit *unit, const jw_update_os *os) {
    if (!jw_update_xylem_version_valid(os->version)) {
        return false;
    }
    if (!unit->os_version[0]) {
        return false;
    }
    if (strcmp(unit->os_version, "dev") == 0) {
        return true;
    }
    if (!jw_update_xylem_version_valid(unit->os_version)) {
        return false;
    }
    return jw_update_xylem_version_cmp(os->version, unit->os_version) > 0;
}

/* Eligible by channel, history, and version, ignoring card slot and busy state. */
static bool jw__os_candidate(const jw_update_unit *unit,
                             const jw_update_os *os) {
    if (os->spent) {
        return false;
    }
    if (os->beta && !unit->beta) {
        return false;
    }
    return jw__os_newer(unit, os);
}

static bool jw__os_usable(const jw_update_unit *unit, const jw_update_os *os) {
    return unit->os_takes_files && !unit->os_busy && jw__os_candidate(unit, os);
}

/* True when oses[a] ranks above oses[b]. */
static bool jw__os_better(const jw_update_os *oses, int a, int b) {
    int cmp = jw_update_xylem_version_cmp(oses[a].version, oses[b].version);
    if (cmp != 0) {
        return cmp > 0;
    }
    return a < b;
}

/* Check a release's Leaf version against min_leaf without the unknown-installed
   bypass that jw_update_leaf_meets grants to an empty string. */
static bool jw__release_leaf_meets(const char *leaf_version,
                                   const char *min_leaf) {
    if (!min_leaf || !min_leaf[0]) {
        return true;
    }
    if (!leaf_version || !leaf_version[0]) {
        return false;
    }
    return jw_update_leaf_meets(leaf_version, min_leaf);
}

static jw_update_why jw__why_os_blocked(const jw_update_unit *unit,
                                        jw_update_why fallback) {
    if (!unit->os_takes_files) {
        return JW_UPDATE_WHY_NO_SLOT;
    }
    if (unit->os_busy) {
        return JW_UPDATE_WHY_OS_BUSY;
    }
    return fallback;
}

/* True when pair (la, oa) ranks above pair (lb, ob). */
static bool jw__pair_better(const jw_update_leaf *leaves, int la,
                            const jw_update_os *oses, int oa,
                            int lb, int ob) {
    /* Every usable Leaf is newer than installed, so any pair with a Leaf beats
       one without. */
    if ((la >= 0) != (lb >= 0)) {
        return la >= 0;
    }
    if (la >= 0 && lb >= 0) {
        int lcmp = jw_update_leaf_version_cmp(leaves[la].version,
                                              leaves[lb].version);
        if (lcmp != 0) {
            return lcmp > 0;
        }
        if (leaves[la].build != leaves[lb].build) {
            return leaves[la].build > leaves[lb].build;
        }
    }

    /* Every usable xylem is newer than running (or valid on dev). */
    if ((oa >= 0) != (ob >= 0)) {
        return oa >= 0;
    }
    if (oa >= 0 && ob >= 0) {
        int ocmp = jw_update_xylem_version_cmp(oses[oa].version,
                                               oses[ob].version);
        if (ocmp != 0) {
            return ocmp > 0;
        }
    }

    if (la != lb) {
        return la < lb;
    }
    return oa < ob;
}

jw_update_plan jw_update_plan_latest(const jw_update_unit *unit,
                                     const jw_update_leaf *leaves, int leaf_count,
                                     const jw_update_os *oses, int os_count) {
    if (!unit) {
        return jw__plan_nothing(JW_UPDATE_WHY_NO_RELEASES, -1, -1);
    }
    if (!leaves || leaf_count < 0) {
        leaf_count = 0;
    }
    if (!oses || os_count < 0) {
        os_count = 0;
    }

    bool have_best = false;
    int best_li = -1;
    int best_oi = -1;
    jw_update_plan best_plan = jw__plan_nothing(JW_UPDATE_WHY_NONE, -1, -1);

    for (int li = -1; li < leaf_count; li++) {
        if (li >= 0 && !jw__leaf_usable(unit, &leaves[li])) {
            continue;
        }
        for (int oi = -1; oi < os_count; oi++) {
            if (li < 0 && oi < 0) {
                continue;
            }
            if (oi >= 0 && !jw__os_usable(unit, &oses[oi])) {
                continue;
            }

            const char *next_os = oi >= 0 ? oses[oi].version : unit->os_version;
            if (li >= 0 && !jw_update_xylem_meets(next_os, leaves[li].min_xylem)) {
                continue;
            }
            if (oi >= 0) {
                bool leaf_ok = li >= 0
                    ? jw__release_leaf_meets(leaves[li].version, oses[oi].min_leaf)
                    : jw_update_leaf_meets(unit->leaf_version, oses[oi].min_leaf);
                if (!leaf_ok) {
                    continue;
                }
            }

            jw_update_plan step;
            memset(&step, 0, sizeof(step));
            step.leaf = -1;
            step.os = -1;

            if (li >= 0 && oi >= 0) {
                if (unit->os_guard) {
                    step.what = JW_UPDATE_BOTH;
                    step.leaf = li;
                    step.os = oi;
                    step.leaf_request = jw__leaf_needs_request(unit, &leaves[li]);
                } else if (jw_update_leaf_meets(unit->leaf_version,
                                                oses[oi].min_leaf)) {
                    /* Without the guard, upgrade the OS first and leave Leaf
                       for the next check. */
                    step.what = JW_UPDATE_OS;
                    step.os = oi;
                    step.leaf_later = true;
                } else if (jw_update_xylem_meets(unit->os_version,
                                                 leaves[li].min_xylem)) {
                    step.what = JW_UPDATE_LEAF;
                    step.leaf = li;
                    step.leaf_request = jw__leaf_needs_request(unit, &leaves[li]);
                } else {
                    continue;
                }
            } else if (li >= 0) {
                step.what = JW_UPDATE_LEAF;
                step.leaf = li;
                step.leaf_request = jw__leaf_needs_request(unit, &leaves[li]);
            } else {
                step.what = JW_UPDATE_OS;
                step.os = oi;
            }

            if (!have_best ||
                jw__pair_better(leaves, li, oses, oi, best_li, best_oi)) {
                have_best = true;
                best_li = li;
                best_oi = oi;
                best_plan = step;
            }
        }
    }

    if (have_best) {
        return best_plan;
    }

    if (leaf_count == 0 && os_count == 0) {
        return jw__plan_nothing(JW_UPDATE_WHY_NO_RELEASES, -1, -1);
    }

    int newest_leaf = -1;
    for (int i = 0; i < leaf_count; i++) {
        if (!jw__leaf_usable(unit, &leaves[i])) {
            continue;
        }
        if (newest_leaf < 0 || jw__leaf_better(leaves, i, newest_leaf)) {
            newest_leaf = i;
        }
    }
    if (newest_leaf >= 0) {
        return jw__plan_nothing(
            jw__why_os_blocked(unit, JW_UPDATE_WHY_NEEDS_XYLEM),
            newest_leaf, -1);
    }

    int newest_os = -1;
    for (int i = 0; i < os_count; i++) {
        if (!jw__os_candidate(unit, &oses[i])) {
            continue;
        }
        if (newest_os < 0 || jw__os_better(oses, i, newest_os)) {
            newest_os = i;
        }
    }
    if (newest_os >= 0) {
        return jw__plan_nothing(
            jw__why_os_blocked(unit, JW_UPDATE_WHY_NEEDS_LEAF),
            -1, newest_os);
    }

    return jw__plan_nothing(JW_UPDATE_WHY_CURRENT, -1, -1);
}

jw_update_plan jw_update_plan_pick(const jw_update_unit *unit,
                                   const jw_update_leaf *leaves, int leaf_count,
                                   const jw_update_os *oses, int os_count,
                                   int pick) {
    if (!unit || !leaves || leaf_count <= 0 || pick < 0 || pick >= leaf_count) {
        return jw__plan_nothing(JW_UPDATE_WHY_NO_RELEASES, -1, -1);
    }
    if (!oses || os_count < 0) {
        os_count = 0;
    }

    const jw_update_leaf *chosen = &leaves[pick];
    bool needs_request = jw__leaf_needs_request(unit, chosen);
    if (needs_request && !unit->os_guard) {
        return jw__plan_nothing(JW_UPDATE_WHY_OLD_OS, pick, -1);
    }

    /* Do not let a downgrade put a Leaf on a running xylem that refuses it. */
    if (jw_update_xylem_version_valid(unit->os_version) && unit->os_build[0]) {
        for (int i = 0; i < os_count; i++) {
            if (!jw_update_xylem_version_valid(oses[i].version)) {
                continue;
            }
            if (jw_update_xylem_version_cmp(unit->os_version,
                                            oses[i].version) == 0 &&
                strcmp(unit->os_build, oses[i].build) == 0) {
                if (!jw__release_leaf_meets(chosen->version, oses[i].min_leaf)) {
                    return jw__plan_nothing(JW_UPDATE_WHY_NEEDS_LEAF, pick, i);
                }
            }
        }
    }

    if (jw_update_xylem_meets(unit->os_version, chosen->min_xylem)) {
        jw_update_plan plan;
        memset(&plan, 0, sizeof(plan));
        plan.what = JW_UPDATE_LEAF;
        plan.leaf = pick;
        plan.os = -1;
        plan.leaf_request = needs_request;
        return plan;
    }

    int best_os = -1;
    for (int i = 0; i < os_count; i++) {
        if (!jw__os_usable(unit, &oses[i])) {
            continue;
        }
        if (!jw_update_xylem_meets(oses[i].version, chosen->min_xylem)) {
            continue;
        }
        if (!jw__release_leaf_meets(chosen->version, oses[i].min_leaf)) {
            continue;
        }
        if (!unit->os_guard &&
            !jw_update_leaf_meets(unit->leaf_version, oses[i].min_leaf)) {
            continue;
        }
        if (best_os < 0 || jw__os_better(oses, i, best_os)) {
            best_os = i;
        }
    }

    if (best_os >= 0) {
        jw_update_plan plan;
        memset(&plan, 0, sizeof(plan));
        if (unit->os_guard) {
            plan.what = JW_UPDATE_BOTH;
            plan.leaf = pick;
            plan.os = best_os;
            plan.leaf_request = needs_request;
        } else {
            plan.what = JW_UPDATE_OS;
            plan.leaf = -1;
            plan.os = best_os;
            plan.leaf_later = true;
        }
        return plan;
    }

    return jw__plan_nothing(
        jw__why_os_blocked(unit, JW_UPDATE_WHY_NEEDS_XYLEM),
        pick, -1);
}

/* ── Room ─────────────────────────────────────────────────────────────────── */

static long long jw__add_ll_sat(long long a, long long b) {
    if (b <= 0) {
        return a;
    }
    if (a > LLONG_MAX - b) {
        return LLONG_MAX;
    }
    return a + b;
}

long long jw_update_plan_room(const jw_update_plan *plan,
                              const jw_update_leaf *leaves,
                              const jw_update_os *oses) {
    if (!plan) {
        return 0;
    }

    long long total = JW_PLAN_HEADROOM_BYTES;
    switch (plan->what) {
    case JW_UPDATE_NOTHING:
        return 0;
    case JW_UPDATE_LEAF:
        if (!leaves || plan->leaf < 0) {
            return 0;
        }
        total = jw__add_ll_sat(total, leaves[plan->leaf].file.size);
        total = jw__add_ll_sat(total, leaves[plan->leaf].installed_size);
        return total;
    case JW_UPDATE_OS:
        if (!oses || plan->os < 0) {
            return 0;
        }
        total = jw__add_ll_sat(total, oses[plan->os].file.size);
        return total;
    case JW_UPDATE_BOTH:
        if (!leaves || plan->leaf < 0 || !oses || plan->os < 0) {
            return 0;
        }
        total = jw__add_ll_sat(total, leaves[plan->leaf].file.size);
        total = jw__add_ll_sat(total, leaves[plan->leaf].installed_size);
        total = jw__add_ll_sat(total, oses[plan->os].file.size);
        return total;
    default:
        return 0;
    }
}

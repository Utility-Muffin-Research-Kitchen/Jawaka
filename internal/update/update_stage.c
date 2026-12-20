/* Handing an update to the OS, and settling the receipt; see update_stage.h. */
#include "internal/update/update_stage.h"

#include "internal/core/log.h"
#include "internal/i18n/i18n.h"   /* JW_UI only: Settings translates these */

#include "cJSON.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif
#ifndef O_DIRECTORY
#define O_DIRECTORY 0
#endif

#define JW_STAGE_PATH_MAX          1024
#define JW_STAGE_BOOT_ID_MAX       128
#define JW_STAGE_RECEIPT_SCHEMA    2
#define JW_STAGE_RECEIPT_FILE      "install-result.json"
#define JW_STAGE_RECEIPT_TMP       ".install-result.json.tmp"
#define JW_STAGE_RECEIPT_MAX_BYTES (64u * 1024u)
#define JW_STAGE_LINE_MAX          512
/* Doubles represent integers exactly up to 2^53. */
#define JW_STAGE_JSON_INT_MAX      9007199254740992LL

typedef struct {
    jw_update_receipt receipt;
    char boot_id[JW_STAGE_BOOT_ID_MAX];
} jw__receipt_full;

typedef struct {
    char **items;
    size_t count;
    size_t cap;
} jw__name_list;

static void jw__set_error(char *error, size_t error_size, const char *msg) {
    if (error && error_size > 0) {
        snprintf(error, error_size, "%s", msg ? msg : "");
    }
}

static bool jw__copy_str(char *dst, size_t size, const char *src) {
    if (!dst || size == 0 || !src) {
        return false;
    }
    size_t len = strlen(src);
    if (len >= size) {
        return false;
    }
    memcpy(dst, src, len + 1);
    return true;
}

static bool jw__join2(char *dst, size_t size, const char *a, const char *b) {
    if (!dst || size == 0 || !a || !a[0] || !b || !b[0]) {
        return false;
    }
    int n = snprintf(dst, size, "%s/%s", a, b);
    return n >= 0 && (size_t)n < size;
}

static bool jw__join3(char *dst, size_t size,
                      const char *a, const char *b, const char *c) {
    if (!dst || size == 0 || !a || !a[0] || !b || !b[0] || !c || !c[0]) {
        return false;
    }
    int n = snprintf(dst, size, "%s/%s/%s", a, b, c);
    return n >= 0 && (size_t)n < size;
}

static bool jw__field_char_ok(unsigned char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') || c == '.' || c == '_' ||
           c == '+' || c == '-';
}

static bool jw__board_ok(const char *board) {
    if (!board || !board[0]) {
        return false;
    }
    size_t len = strlen(board);
    if (len >= 64) {
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)board[i];
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))) {
            return false;
        }
    }
    return true;
}

static bool jw__filename_ok(const char *name) {
    if (!name || !name[0] || name[0] == '.') {
        return false;
    }
    size_t len = strlen(name);
    if (len >= 256) {
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        if (!jw__field_char_ok((unsigned char)name[i])) {
            return false;
        }
    }
    return true;
}

static bool jw__ends_with_xup_ci(const char *name) {
    if (!name) {
        return false;
    }
    size_t len = strlen(name);
    if (len < 5) {
        return false;
    }
    const char *ext = name + len - 4;
    return ext[0] == '.' &&
           (ext[1] == 'x' || ext[1] == 'X') &&
           (ext[2] == 'u' || ext[2] == 'U') &&
           (ext[3] == 'p' || ext[3] == 'P');
}

/* Match leaf-install's glob: [Ll]eaf*-xylem-BOARD*.zip. */
static bool jw__matches_leaf_zip(const char *name, const char *board) {
    if (!name || !jw__board_ok(board)) {
        return false;
    }
    size_t len = strlen(name);
    size_t blen = strlen(board);
    if (len < 4 + 7 + blen + 4) {
        return false;
    }
    if ((name[0] != 'L' && name[0] != 'l') || memcmp(name + 1, "eaf", 3) != 0) {
        return false;
    }
    if (memcmp(name + len - 4, ".zip", 4) != 0) {
        return false;
    }
    char needle[80];
    int n = snprintf(needle, sizeof(needle), "-xylem-%s", board);
    if (n < 0 || (size_t)n >= sizeof(needle)) {
        return false;
    }
    const char *hit = strstr(name + 4, needle);
    return hit != NULL && (size_t)(hit - name) + (size_t)n <= len - 4;
}

static bool jw__leaf_file_ok(const char *name, const char *board) {
    return jw__filename_ok(name) && jw__matches_leaf_zip(name, board);
}

static bool jw__os_file_ok(const char *name) {
    return jw__filename_ok(name) && jw__ends_with_xup_ci(name);
}

static void jw__name_list_free(jw__name_list *list) {
    if (!list) {
        return;
    }
    for (size_t i = 0; i < list->count; i++) {
        free(list->items[i]);
    }
    free(list->items);
    list->items = NULL;
    list->count = 0;
    list->cap = 0;
}

static bool jw__name_list_push(jw__name_list *list, const char *name) {
    if (list->count == list->cap) {
        size_t next = list->cap ? list->cap * 2 : 8;
        char **grown = realloc(list->items, next * sizeof(*grown));
        if (!grown) {
            return false;
        }
        list->items = grown;
        list->cap = next;
    }
    size_t len = strlen(name);
    char *copy = malloc(len + 1);
    if (!copy) {
        return false;
    }
    memcpy(copy, name, len + 1);
    list->items[list->count++] = copy;
    return true;
}

static bool jw__fsync_fd(int fd) {
    int rc;
    do {
        rc = fsync(fd);
    } while (rc != 0 && errno == EINTR);
    return rc == 0;
}

static bool jw__fsync_file(const char *path) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return false;
    }
    bool ok = jw__fsync_fd(fd);
    int saved = errno;
    close(fd);
    errno = saved;
    return ok;
}

static bool jw__fsync_dir(const char *dir) {
    int fd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (fd < 0) {
        return false;
    }
    bool ok = jw__fsync_fd(fd);
    int saved = errno;
    close(fd);
    errno = saved;
    return ok;
}

static bool jw__write_all(int fd, const char *data, size_t len) {
    size_t written = 0;
    while (written < len) {
        ssize_t n = write(fd, data + written, len - written);
        if (n > 0) {
            written += (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR) {
            continue;
        }
        return false;
    }
    return true;
}

static bool jw__is_regular_file(const char *path, off_t *size_out) {
    struct stat st;
    if (lstat(path, &st) != 0 || !S_ISREG(st.st_mode)) {
        return false;
    }
    if (size_out) {
        *size_out = st.st_size;
    }
    return true;
}

static bool jw__is_dir(const char *path) {
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static bool jw__unlink_regular(const char *path, bool *deleted) {
    if (!jw__is_regular_file(path, NULL)) {
        return true;
    }
    if (unlink(path) != 0 && errno != ENOENT) {
        return false;
    }
    if (deleted) {
        *deleted = true;
    }
    return true;
}

static bool jw__mkdir_p(const char *path) {
    char tmp[JW_STAGE_PATH_MAX];
    if (!jw__copy_str(tmp, sizeof(tmp), path) || !tmp[0]) {
        return false;
    }
    size_t len = strlen(tmp);
    while (len > 1 && tmp[len - 1] == '/') {
        tmp[--len] = '\0';
    }
    for (char *p = tmp + 1; *p; p++) {
        if (*p != '/') {
            continue;
        }
        *p = '\0';
        if (mkdir(tmp, 0755) != 0 && (errno != EEXIST || !jw__is_dir(tmp))) {
            return false;
        }
        *p = '/';
    }
    return mkdir(tmp, 0755) == 0 || (errno == EEXIST && jw__is_dir(tmp));
}

static bool jw__split_parent(const char *path,
                             char *dir, size_t dir_size,
                             char *base, size_t base_size) {
    if (!path || !path[0]) {
        return false;
    }
    const char *slash = strrchr(path, '/');
    if (!slash) {
        return jw__copy_str(dir, dir_size, ".") &&
               jw__copy_str(base, base_size, path);
    }
    if (!slash[1]) {
        return false;
    }
    if (slash == path) {
        return jw__copy_str(dir, dir_size, "/") &&
               jw__copy_str(base, base_size, slash + 1);
    }
    size_t dlen = (size_t)(slash - path);
    if (dlen >= dir_size) {
        return false;
    }
    memcpy(dir, path, dlen);
    dir[dlen] = '\0';
    return jw__copy_str(base, base_size, slash + 1);
}

static bool jw__write_file_atomic(const char *dir, const char *final_path,
                                  const char *tmp_name,
                                  const char *data, size_t len) {
    char tmp_path[JW_STAGE_PATH_MAX];
    if (!jw__join2(tmp_path, sizeof(tmp_path), dir, tmp_name)) {
        errno = ENAMETOOLONG;
        return false;
    }
    (void)unlink(tmp_path);
    int fd = open(tmp_path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (fd < 0) {
        return false;
    }
    bool ok = jw__write_all(fd, data, len) && jw__fsync_fd(fd);
    int saved = errno;
    if (close(fd) != 0 && ok) {
        ok = false;
        saved = errno;
    }
    if (!ok) {
        (void)unlink(tmp_path);
        errno = saved;
        return false;
    }
    if (rename(tmp_path, final_path) != 0) {
        saved = errno;
        (void)unlink(tmp_path);
        errno = saved;
        return false;
    }
    return jw__fsync_dir(dir);
}

/* Read one line of at most cap - 1 bytes into buf, stripping CR/LF.
   Returns 1 for a usable line, 0 at EOF, -1 for an overlong or NUL line. */
static int jw__read_line(FILE *fp, char *buf, size_t cap) {
    size_t n = 0;
    bool over = false;
    int c;
    while ((c = fgetc(fp)) != EOF) {
        if (c == '\n') {
            break;
        }
        if (c == '\0') {
            over = true;
        } else if (n < cap - 1) {
            buf[n++] = (char)c;
        } else {
            over = true;
        }
    }
    if (c == EOF && n == 0 && !over) {
        return 0;
    }
    if (over) {
        return -1;
    }
    if (n > 0 && buf[n - 1] == '\r') {
        n--;
    }
    buf[n] = '\0';
    return 1;
}

static bool jw__request_write(const char *req_path, const char *leaf_file) {
    char req_dir[JW_STAGE_PATH_MAX];
    char req_base[256];
    char tmp_name[280];
    char content[260];
    if (!jw__split_parent(req_path, req_dir, sizeof(req_dir),
                          req_base, sizeof(req_base))) {
        errno = EINVAL;
        return false;
    }
    int n = snprintf(tmp_name, sizeof(tmp_name), ".%s.tmp", req_base);
    if (n < 0 || (size_t)n >= sizeof(tmp_name)) {
        errno = ENAMETOOLONG;
        return false;
    }
    int clen = snprintf(content, sizeof(content), "%s\n", leaf_file);
    if (clen < 0 || (size_t)clen >= sizeof(content)) {
        errno = ENAMETOOLONG;
        return false;
    }
    return jw__write_file_atomic(req_dir, req_path, tmp_name,
                                 content, (size_t)clen);
}

static void jw__request_remove_if_ours(const char *req_path, const char *leaf_file) {
    if (!req_path || !req_path[0] || !leaf_file || !leaf_file[0]) {
        return;
    }
    FILE *fp = fopen(req_path, "r");
    if (!fp) {
        return;
    }
    char line[JW_STAGE_LINE_MAX + 1];
    int r = jw__read_line(fp, line, sizeof(line));
    fclose(fp);
    if (r != 1 || strcmp(line, leaf_file) != 0) {
        return;
    }
    if (unlink(req_path) != 0 && errno != ENOENT) {
        jw_log_warn("update_stage: couldn't remove request %s: %s",
                    req_path, strerror(errno));
        return;
    }
    char req_dir[JW_STAGE_PATH_MAX];
    char req_base[256];
    if (jw__split_parent(req_path, req_dir, sizeof(req_dir),
                         req_base, sizeof(req_base))) {
        (void)jw__fsync_dir(req_dir);
    }
}

const char *jw_update_receipt_state_name(jw_update_receipt_state state) {
    switch (state) {
    case JW_UPDATE_RECEIPT_NONE:           return "none";
    case JW_UPDATE_RECEIPT_ARMED:          return "armed";
    case JW_UPDATE_RECEIPT_INSTALLED:      return "installed";
    case JW_UPDATE_RECEIPT_OS_REFUSED:     return "os-refused";
    case JW_UPDATE_RECEIPT_OS_ROLLED_BACK: return "os-rolled-back";
    case JW_UPDATE_RECEIPT_OS_RETRYING:    return "os-retrying";
    case JW_UPDATE_RECEIPT_OS_FAILED:      return "os-failed";
    case JW_UPDATE_RECEIPT_LEAF_REFUSED:   return "leaf-refused";
    case JW_UPDATE_RECEIPT_LEAF_LEFT:      return "leaf-left";
    }
    return "none";
}

static bool jw__parse_receipt_state(const char *name, jw_update_receipt_state *out) {
    if (!name) {
        return false;
    }
    static const jw_update_receipt_state states[] = {
        JW_UPDATE_RECEIPT_ARMED,
        JW_UPDATE_RECEIPT_INSTALLED,
        JW_UPDATE_RECEIPT_OS_REFUSED,
        JW_UPDATE_RECEIPT_OS_ROLLED_BACK,
        JW_UPDATE_RECEIPT_OS_RETRYING,
        JW_UPDATE_RECEIPT_OS_FAILED,
        JW_UPDATE_RECEIPT_LEAF_REFUSED,
        JW_UPDATE_RECEIPT_LEAF_LEFT
    };
    for (size_t i = 0; i < sizeof(states) / sizeof(states[0]); i++) {
        if (strcmp(name, jw_update_receipt_state_name(states[i])) == 0) {
            *out = states[i];
            return true;
        }
    }
    return false;
}

static bool jw__json_nonneg_ll(const cJSON *item, long long *out) {
    if (!cJSON_IsNumber(item)) {
        return false;
    }
    double d = item->valuedouble;
    if (!(d >= 0.0 && d <= (double)JW_STAGE_JSON_INT_MAX)) {
        return false;
    }
    long long v = (long long)d;
    if ((double)v != d) {
        return false;
    }
    *out = v;
    return true;
}

static bool jw__json_str(const cJSON *obj, const char *key,
                         char *dst, size_t size, bool allow_empty) {
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (!cJSON_IsString(item) || !item->valuestring) {
        return false;
    }
    if (!allow_empty && !item->valuestring[0]) {
        return false;
    }
    return jw__copy_str(dst, size, item->valuestring);
}

static bool jw__json_bool(const cJSON *obj, const char *key, bool *out) {
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (!cJSON_IsBool(item)) {
        return false;
    }
    *out = cJSON_IsTrue(item) != 0;
    return true;
}

static bool jw__receipt_read_full(const jw_update_stage_paths *paths,
                                  jw__receipt_full *out) {
    memset(out, 0, sizeof(*out));
    if (!paths || !paths->state_dir || !paths->state_dir[0] ||
        !jw__board_ok(paths->board)) {
        return false;
    }
    char path[JW_STAGE_PATH_MAX];
    if (!jw__join3(path, sizeof(path),
                   paths->state_dir, "update", JW_STAGE_RECEIPT_FILE)) {
        return false;
    }
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return false;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) ||
        st.st_size <= 0 || (unsigned long long)st.st_size > JW_STAGE_RECEIPT_MAX_BYTES) {
        close(fd);
        return false;
    }
    size_t len = (size_t)st.st_size;
    char *buf = malloc(len + 1);
    if (!buf) {
        close(fd);
        return false;
    }
    size_t got = 0;
    while (got < len) {
        ssize_t n = read(fd, buf + got, len - got);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            break;
        }
        got += (size_t)n;
    }
    close(fd);
    if (got != len || memchr(buf, '\0', len) != NULL) {
        free(buf);
        return false;
    }
    buf[len] = '\0';

    const char *end = NULL;
    cJSON *root = cJSON_ParseWithOpts(buf, &end, 1);
    free(buf);
    if (!root || !cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return false;
    }

    bool ok = true;
    long long schema = 0;
    char product[16];
    char state_str[32];
    if (!jw__json_nonneg_ll(cJSON_GetObjectItemCaseSensitive(root, "schema"), &schema) ||
        schema != JW_STAGE_RECEIPT_SCHEMA ||
        !jw__json_str(root, "product", product, sizeof(product), false) ||
        strcmp(product, "leaf") != 0 ||
        !jw__json_str(root, "state", state_str, sizeof(state_str), false) ||
        !jw__parse_receipt_state(state_str, &out->receipt.state) ||
        !jw__json_str(root, "boot_id", out->boot_id, sizeof(out->boot_id), false)) {
        ok = false;
    }

    const cJSON *armed_at = cJSON_GetObjectItemCaseSensitive(root, "armed_at");
    if (ok && armed_at) {
        if (!jw__json_nonneg_ll(armed_at, &out->receipt.armed_at)) {
            ok = false;
        }
    }

    const cJSON *leaf = cJSON_GetObjectItemCaseSensitive(root, "leaf");
    if (ok && leaf) {
        long long build = 0;
        if (!cJSON_IsObject(leaf) ||
            !jw__json_str(leaf, "file", out->receipt.staged.leaf_file,
                          sizeof(out->receipt.staged.leaf_file), false) ||
            !jw__leaf_file_ok(out->receipt.staged.leaf_file, paths->board) ||
            !jw__json_str(leaf, "version", out->receipt.staged.leaf_version,
                          sizeof(out->receipt.staged.leaf_version), false) ||
            !jw__json_nonneg_ll(cJSON_GetObjectItemCaseSensitive(leaf, "build"), &build) ||
            build <= 0 ||
            !jw__json_bool(leaf, "request", &out->receipt.staged.leaf_request) ||
            !jw__json_str(leaf, "from", out->receipt.staged.leaf_from,
                          sizeof(out->receipt.staged.leaf_from), true) ||
            !jw__json_bool(leaf, "done", &out->receipt.leaf_done)) {
            ok = false;
        } else {
            out->receipt.staged.leaf = true;
            out->receipt.staged.leaf_build = build;
        }
    }

    const cJSON *os = cJSON_GetObjectItemCaseSensitive(root, "os");
    if (ok && os) {
        if (!cJSON_IsObject(os) ||
            !jw__json_str(os, "file", out->receipt.staged.os_file,
                          sizeof(out->receipt.staged.os_file), false) ||
            !jw__os_file_ok(out->receipt.staged.os_file) ||
            !jw__json_str(os, "version", out->receipt.staged.os_version,
                          sizeof(out->receipt.staged.os_version), false) ||
            !jw__json_str(os, "build", out->receipt.staged.os_build,
                          sizeof(out->receipt.staged.os_build), true) ||
            !jw__json_str(os, "manifest_sha256", out->receipt.staged.os_manifest_sha256,
                          sizeof(out->receipt.staged.os_manifest_sha256), true) ||
            !jw__json_str(os, "from", out->receipt.staged.os_from,
                          sizeof(out->receipt.staged.os_from), true) ||
            !jw__json_bool(os, "done", &out->receipt.os_done)) {
            ok = false;
        } else {
            out->receipt.staged.os = true;
        }
    }

    if (ok && !out->receipt.staged.leaf && !out->receipt.staged.os) {
        ok = false;
    }

    cJSON_Delete(root);
    if (!ok) {
        memset(out, 0, sizeof(*out));
        return false;
    }
    return true;
}

static bool jw__receipt_write_full(const jw_update_stage_paths *paths,
                                   const jw__receipt_full *full) {
    char update_dir[JW_STAGE_PATH_MAX];
    char final_path[JW_STAGE_PATH_MAX];
    if (!jw__join2(update_dir, sizeof(update_dir), paths->state_dir, "update") ||
        !jw__join2(final_path, sizeof(final_path), update_dir, JW_STAGE_RECEIPT_FILE)) {
        errno = ENAMETOOLONG;
        return false;
    }

    cJSON *root = cJSON_CreateObject();
    if (!root ||
        !cJSON_AddNumberToObject(root, "schema", JW_STAGE_RECEIPT_SCHEMA) ||
        !cJSON_AddStringToObject(root, "product", "leaf") ||
        !cJSON_AddStringToObject(root, "state",
                                 jw_update_receipt_state_name(full->receipt.state)) ||
        !cJSON_AddNumberToObject(root, "armed_at", (double)full->receipt.armed_at) ||
        !cJSON_AddStringToObject(root, "boot_id", full->boot_id)) {
        cJSON_Delete(root);
        errno = ENOMEM;
        return false;
    }

    if (full->receipt.staged.leaf) {
        cJSON *leaf = cJSON_AddObjectToObject(root, "leaf");
        if (!leaf ||
            !cJSON_AddStringToObject(leaf, "file", full->receipt.staged.leaf_file) ||
            !cJSON_AddStringToObject(leaf, "version", full->receipt.staged.leaf_version) ||
            !cJSON_AddNumberToObject(leaf, "build", (double)full->receipt.staged.leaf_build) ||
            !cJSON_AddBoolToObject(leaf, "request", full->receipt.staged.leaf_request) ||
            !cJSON_AddStringToObject(leaf, "from", full->receipt.staged.leaf_from) ||
            !cJSON_AddBoolToObject(leaf, "done", full->receipt.leaf_done)) {
            cJSON_Delete(root);
            errno = ENOMEM;
            return false;
        }
    }

    if (full->receipt.staged.os) {
        cJSON *os = cJSON_AddObjectToObject(root, "os");
        if (!os ||
            !cJSON_AddStringToObject(os, "file", full->receipt.staged.os_file) ||
            !cJSON_AddStringToObject(os, "version", full->receipt.staged.os_version) ||
            !cJSON_AddStringToObject(os, "build", full->receipt.staged.os_build) ||
            !cJSON_AddStringToObject(os, "manifest_sha256",
                                     full->receipt.staged.os_manifest_sha256) ||
            !cJSON_AddStringToObject(os, "from", full->receipt.staged.os_from) ||
            !cJSON_AddBoolToObject(os, "done", full->receipt.os_done)) {
            cJSON_Delete(root);
            errno = ENOMEM;
            return false;
        }
    }

    char *json = cJSON_Print(root);
    cJSON_Delete(root);
    if (!json) {
        errno = ENOMEM;
        return false;
    }
    size_t len = strlen(json);
    char *text = malloc(len + 2);
    if (!text) {
        cJSON_free(json);
        errno = ENOMEM;
        return false;
    }
    memcpy(text, json, len);
    text[len] = '\n';
    text[len + 1] = '\0';
    cJSON_free(json);

    bool ok = jw__write_file_atomic(update_dir, final_path,
                                    JW_STAGE_RECEIPT_TMP, text, len + 1);
    int saved = errno;
    free(text);
    errno = saved;
    return ok;
}

bool jw_update_downloads_dir(const jw_update_stage_paths *paths, char *out, size_t size) {
    if (!paths || !paths->state_dir || !paths->state_dir[0] || !out || size == 0) {
        return false;
    }
    if (!jw__join3(out, size, paths->state_dir, "update", "downloads")) {
        return false;
    }
    return jw__mkdir_p(out);
}

bool jw_update_aside_dir(const jw_update_stage_paths *paths, char *out, size_t size) {
    if (!paths || !paths->state_dir || !paths->state_dir[0] || !out || size == 0) {
        return false;
    }
    if (!jw__join3(out, size, paths->state_dir, "update", "aside")) {
        return false;
    }
    return jw__mkdir_p(out);
}

void jw_update_downloads_prune(const jw_update_stage_paths *paths,
                               const char *const *keep, int keep_count) {
    if (!paths || !paths->state_dir || !paths->state_dir[0]) {
        return;
    }
    char dir_path[JW_STAGE_PATH_MAX];
    if (!jw__join3(dir_path, sizeof(dir_path), paths->state_dir, "update", "downloads")) {
        return;
    }
    DIR *dir = opendir(dir_path);
    if (!dir) {
        return;
    }

    jw__name_list drop = { 0 };
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
            continue;
        }
        bool kept = false;
        if (keep && keep_count > 0) {
            for (int i = 0; i < keep_count; i++) {
                if (keep[i] && strcmp(ent->d_name, keep[i]) == 0) {
                    kept = true;
                    break;
                }
            }
        }
        if (kept) {
            continue;
        }
        char item_path[JW_STAGE_PATH_MAX];
        if (!jw__join2(item_path, sizeof(item_path), dir_path, ent->d_name)) {
            continue;
        }
        if (!jw__is_regular_file(item_path, NULL)) {
            continue;
        }
        if (!jw__name_list_push(&drop, ent->d_name)) {
            break;
        }
    }
    closedir(dir);

    bool removed_any = false;
    for (size_t i = 0; i < drop.count; i++) {
        char item_path[JW_STAGE_PATH_MAX];
        if (!jw__join2(item_path, sizeof(item_path), dir_path, drop.items[i])) {
            continue;
        }
        if (unlink(item_path) == 0) {
            removed_any = true;
        } else if (errno != ENOENT) {
            jw_log_warn("update_stage: couldn't prune %s: %s",
                        item_path, strerror(errno));
        }
    }
    jw__name_list_free(&drop);
    if (removed_any) {
        (void)jw__fsync_dir(dir_path);
    }
}

bool jw_update_receipt_read(const jw_update_stage_paths *paths, jw_update_receipt *out) {
    if (out) {
        memset(out, 0, sizeof(*out));
    }
    jw__receipt_full full;
    if (!jw__receipt_read_full(paths, &full)) {
        return false;
    }
    if (out) {
        *out = full.receipt;
    }
    return true;
}

int jw_update_arm(const jw_update_stage_paths *paths, const jw_update_staged *staged,
                  char *error, size_t error_size) {
    jw__set_error(error, error_size, "");
    if (!paths || !staged || !paths->card || !paths->card[0] ||
        !paths->state_dir || !paths->state_dir[0] ||
        !paths->boot_id || !paths->boot_id[0] ||
        !jw__board_ok(paths->board) ||
        strlen(paths->boot_id) >= JW_STAGE_BOOT_ID_MAX) {
        jw__set_error(error, error_size, JW_UI("The update request isn't valid"));
        jw_log_warn("update_stage: arm called with invalid paths");
        return -1;
    }
    if (!staged->leaf && !staged->os) {
        jw__set_error(error, error_size, JW_UI("The update request isn't valid"));
        jw_log_warn("update_stage: arm called with neither leaf nor os part");
        return -1;
    }

    bool want_request = staged->leaf && staged->leaf_request;
    if (staged->leaf) {
        if (strnlen(staged->leaf_file, sizeof(staged->leaf_file)) >= sizeof(staged->leaf_file) ||
            !jw__leaf_file_ok(staged->leaf_file, paths->board) ||
            strnlen(staged->leaf_version, sizeof(staged->leaf_version)) >= sizeof(staged->leaf_version) ||
            !staged->leaf_version[0] ||
            staged->leaf_build <= 0 || staged->leaf_build > JW_STAGE_JSON_INT_MAX ||
            strnlen(staged->leaf_from, sizeof(staged->leaf_from)) >= sizeof(staged->leaf_from)) {
            jw__set_error(error, error_size, JW_UI("The update request isn't valid"));
            jw_log_warn("update_stage: arm called with invalid leaf fields");
            return -1;
        }
        if (want_request && (!paths->request || !paths->request[0])) {
            jw__set_error(error, error_size,
                          JW_UI("This xylem can't go back to an older Leaf. Update xylem first."));
            jw_log_warn("update_stage: leaf_request requested without LEAF_XYLEM_INSTALL_REQUEST");
            return -1;
        }
    }
    if (staged->os) {
        if (strnlen(staged->os_file, sizeof(staged->os_file)) >= sizeof(staged->os_file) ||
            !jw__os_file_ok(staged->os_file) ||
            strnlen(staged->os_version, sizeof(staged->os_version)) >= sizeof(staged->os_version) ||
            !staged->os_version[0] ||
            strnlen(staged->os_build, sizeof(staged->os_build)) >= sizeof(staged->os_build) ||
            strnlen(staged->os_manifest_sha256, sizeof(staged->os_manifest_sha256)) >= sizeof(staged->os_manifest_sha256) ||
            strnlen(staged->os_from, sizeof(staged->os_from)) >= sizeof(staged->os_from)) {
            jw__set_error(error, error_size, JW_UI("The update request isn't valid"));
            jw_log_warn("update_stage: arm called with invalid os fields");
            return -1;
        }
    }

    jw__receipt_full existing;
    if (jw__receipt_read_full(paths, &existing) &&
        existing.receipt.state == JW_UPDATE_RECEIPT_ARMED &&
        strcmp(existing.boot_id, paths->boot_id) == 0) {
        jw__set_error(error, error_size, JW_UI("An update is already waiting for a restart"));
        jw_log_warn("update_stage: already armed in boot %s", paths->boot_id);
        return -1;
    }

    char update_dir[JW_STAGE_PATH_MAX];
    char downloads_dir[JW_STAGE_PATH_MAX];
    char aside_dir[JW_STAGE_PATH_MAX];
    char receipt_path[JW_STAGE_PATH_MAX];
    char leaf_src[JW_STAGE_PATH_MAX];
    char leaf_dst[JW_STAGE_PATH_MAX];
    char os_src[JW_STAGE_PATH_MAX];
    char os_dst[JW_STAGE_PATH_MAX];
    leaf_src[0] = '\0';
    leaf_dst[0] = '\0';
    os_src[0] = '\0';
    os_dst[0] = '\0';

    if (!jw__join2(update_dir, sizeof(update_dir), paths->state_dir, "update") ||
        !jw__join2(downloads_dir, sizeof(downloads_dir), update_dir, "downloads") ||
        !jw__join2(aside_dir, sizeof(aside_dir), update_dir, "aside") ||
        !jw__join2(receipt_path, sizeof(receipt_path), update_dir, JW_STAGE_RECEIPT_FILE) ||
        (staged->leaf &&
         (!jw__join2(leaf_src, sizeof(leaf_src), downloads_dir, staged->leaf_file) ||
          !jw__join2(leaf_dst, sizeof(leaf_dst), paths->card, staged->leaf_file))) ||
        (staged->os &&
         (!jw__join2(os_src, sizeof(os_src), downloads_dir, staged->os_file) ||
          !jw__join2(os_dst, sizeof(os_dst), paths->card, staged->os_file)))) {
        jw__set_error(error, error_size, JW_UI("The update path is too long"));
        jw_log_warn("update_stage: arm path too long");
        return -1;
    }

    if (!jw__is_dir(paths->card)) {
        jw__set_error(error, error_size, JW_UI("Couldn't reach the LEAF drive"));
        jw_log_warn("update_stage: card directory missing: %s", paths->card);
        return -1;
    }

    off_t sz = 0;
    if (staged->leaf && (!jw__is_regular_file(leaf_src, &sz) || sz <= 0)) {
        jw__set_error(error, error_size, JW_UI("The downloaded update file is missing"));
        jw_log_warn("update_stage: leaf source missing or empty: %s", leaf_src);
        return -1;
    }
    if (staged->os && (!jw__is_regular_file(os_src, &sz) || sz <= 0)) {
        jw__set_error(error, error_size, JW_UI("The downloaded update file is missing"));
        jw_log_warn("update_stage: os source missing or empty: %s", os_src);
        return -1;
    }

    /* Step 2: fsync each source file before committing anything. */
    if (staged->leaf && !jw__fsync_file(leaf_src)) {
        jw__set_error(error, error_size, JW_UI("Couldn't save the update file to the LEAF drive"));
        jw_log_warn("update_stage: fsync %s failed: %s", leaf_src, strerror(errno));
        return -1;
    }
    if (staged->os && !jw__fsync_file(os_src)) {
        jw__set_error(error, error_size, JW_UI("Couldn't save the update file to the LEAF drive"));
        jw_log_warn("update_stage: fsync %s failed: %s", os_src, strerror(errno));
        return -1;
    }

    /* Step 3: write the receipt in state armed. */
    jw__receipt_full full;
    memset(&full, 0, sizeof(full));
    full.receipt.state = JW_UPDATE_RECEIPT_ARMED;
    time_t now_t = time(NULL);
    full.receipt.armed_at = now_t > 0 ? (long long)now_t : 0;
    (void)jw__copy_str(full.boot_id, sizeof(full.boot_id), paths->boot_id);
    if (staged->leaf) {
        full.receipt.staged.leaf = true;
        (void)jw__copy_str(full.receipt.staged.leaf_file,
                           sizeof(full.receipt.staged.leaf_file), staged->leaf_file);
        (void)jw__copy_str(full.receipt.staged.leaf_version,
                           sizeof(full.receipt.staged.leaf_version), staged->leaf_version);
        full.receipt.staged.leaf_build = staged->leaf_build;
        full.receipt.staged.leaf_request = staged->leaf_request;
        (void)jw__copy_str(full.receipt.staged.leaf_from,
                           sizeof(full.receipt.staged.leaf_from), staged->leaf_from);
    }
    if (staged->os) {
        full.receipt.staged.os = true;
        (void)jw__copy_str(full.receipt.staged.os_file,
                           sizeof(full.receipt.staged.os_file), staged->os_file);
        (void)jw__copy_str(full.receipt.staged.os_version,
                           sizeof(full.receipt.staged.os_version), staged->os_version);
        (void)jw__copy_str(full.receipt.staged.os_build,
                           sizeof(full.receipt.staged.os_build), staged->os_build);
        (void)jw__copy_str(full.receipt.staged.os_manifest_sha256,
                           sizeof(full.receipt.staged.os_manifest_sha256),
                           staged->os_manifest_sha256);
        (void)jw__copy_str(full.receipt.staged.os_from,
                           sizeof(full.receipt.staged.os_from), staged->os_from);
    }

    bool receipt_written = false;
    bool created_aside = false;
    bool request_written = false;
    bool leaf_moved = false;
    bool os_moved = false;
    jw__name_list aside_names = { 0 };
    size_t aside_moved = 0;

    if (!jw__receipt_write_full(paths, &full)) {
        jw__set_error(error, error_size, JW_UI("Couldn't record the update on the LEAF drive"));
        jw_log_warn("update_stage: couldn't write receipt %s: %s",
                    receipt_path, strerror(errno));
        /* It can be in place and only not known to be on the card. Left there,
           it would say until the restart that an update waits for one. */
        if (jw__receipt_read_full(paths, &existing) &&
            existing.receipt.state == JW_UPDATE_RECEIPT_ARMED &&
            strcmp(existing.boot_id, paths->boot_id) == 0) {
            receipt_written = true;
        }
        goto rollback;
    }
    receipt_written = true;

    /* Step 4: move competing .xup and Leaf zips out of the way into aside. */
    if (staged->os || want_request) {
        DIR *card_dir = opendir(paths->card);
        if (!card_dir) {
            jw__set_error(error, error_size,
                          JW_UI("Couldn't move older update files out of the way"));
            jw_log_warn("update_stage: couldn't open %s: %s",
                        paths->card, strerror(errno));
            goto rollback;
        }
        struct dirent *ent;
        bool list_ok = true;
        while ((ent = readdir(card_dir)) != NULL) {
            if (ent->d_name[0] == '.') {
                continue;
            }
            char item_path[JW_STAGE_PATH_MAX];
            if (!jw__join2(item_path, sizeof(item_path), paths->card, ent->d_name) ||
                !jw__is_regular_file(item_path, NULL)) {
                continue;
            }
            bool move = false;
            if (staged->os && jw__ends_with_xup_ci(ent->d_name) &&
                strcmp(ent->d_name, staged->os_file) != 0) {
                move = true;
            }
            if (want_request && jw__matches_leaf_zip(ent->d_name, paths->board) &&
                strcmp(ent->d_name, staged->leaf_file) != 0) {
                move = true;
            }
            if (move && !jw__name_list_push(&aside_names, ent->d_name)) {
                list_ok = false;
                break;
            }
        }
        closedir(card_dir);
        if (!list_ok) {
            jw__set_error(error, error_size,
                          JW_UI("Couldn't move older update files out of the way"));
            jw_log_warn("update_stage: out of memory listing %s", paths->card);
            goto rollback;
        }

        if (aside_names.count > 0) {
            if (!jw__is_dir(aside_dir)) {
                if (!jw__mkdir_p(aside_dir)) {
                    jw__set_error(error, error_size,
                                  JW_UI("Couldn't move older update files out of the way"));
                    jw_log_warn("update_stage: couldn't create %s: %s",
                                aside_dir, strerror(errno));
                    goto rollback;
                }
                created_aside = true;
            }
            for (size_t i = 0; i < aside_names.count; i++) {
                char from[JW_STAGE_PATH_MAX];
                char to[JW_STAGE_PATH_MAX];
                if (!jw__join2(from, sizeof(from), paths->card, aside_names.items[i]) ||
                    !jw__join2(to, sizeof(to), aside_dir, aside_names.items[i])) {
                    jw__set_error(error, error_size,
                                  JW_UI("Couldn't move older update files out of the way"));
                    jw_log_warn("update_stage: aside path too long for %s",
                                aside_names.items[i]);
                    goto rollback;
                }
                if (rename(from, to) != 0) {
                    jw__set_error(error, error_size,
                                  JW_UI("Couldn't move older update files out of the way"));
                    jw_log_warn("update_stage: rename %s -> %s failed: %s",
                                from, to, strerror(errno));
                    goto rollback;
                }
                aside_moved++;
            }
            if (!jw__fsync_dir(aside_dir)) {
                jw__set_error(error, error_size,
                              JW_UI("Couldn't move older update files out of the way"));
                jw_log_warn("update_stage: fsync %s failed: %s",
                            aside_dir, strerror(errno));
                goto rollback;
            }
        }
    }

    /* Step 5: write the install request when downgrading or reinstalling. */
    if (want_request) {
        if (!jw__request_write(paths->request, staged->leaf_file)) {
            jw__set_error(error, error_size, JW_UI("Couldn't write the install request"));
            jw_log_warn("update_stage: couldn't write request %s: %s",
                        paths->request, strerror(errno));
            jw__request_remove_if_ours(paths->request, staged->leaf_file);
            goto rollback;
        }
        request_written = true;
    }

    /* Step 6: rename the zip first, then the .xup. After a power cut between
       the two, leaf-install leaves a zip that needs a newer xylem alone,
       whereas a .xup alone could put a newer OS under an older Leaf. */
    if (staged->leaf) {
        if (rename(leaf_src, leaf_dst) != 0) {
            jw__set_error(error, error_size, JW_UI("Couldn't move the update to the LEAF drive"));
            jw_log_warn("update_stage: rename %s -> %s failed: %s",
                        leaf_src, leaf_dst, strerror(errno));
            goto rollback;
        }
        leaf_moved = true;
    }
    if (staged->os) {
        if (rename(os_src, os_dst) != 0) {
            jw__set_error(error, error_size, JW_UI("Couldn't move the update to the LEAF drive"));
            jw_log_warn("update_stage: rename %s -> %s failed: %s",
                        os_src, os_dst, strerror(errno));
            goto rollback;
        }
        os_moved = true;
    }

    /* Step 7: make the directory entries durable before the restart. */
    if (!jw__fsync_dir(paths->card) || !jw__fsync_dir(downloads_dir)) {
        jw__set_error(error, error_size,
                      JW_UI("Couldn't finish saving the update to the LEAF drive"));
        jw_log_warn("update_stage: final directory fsync failed: %s",
                    strerror(errno));
        goto rollback;
    }
    sync();
    jw__name_list_free(&aside_names);
    return 0;

rollback:
    if (os_moved && rename(os_dst, os_src) != 0) {
        jw_log_warn("update_stage: rollback rename %s -> %s failed: %s",
                    os_dst, os_src, strerror(errno));
    }
    if (leaf_moved && rename(leaf_dst, leaf_src) != 0) {
        jw_log_warn("update_stage: rollback rename %s -> %s failed: %s",
                    leaf_dst, leaf_src, strerror(errno));
    }
    if (request_written) {
        if (unlink(paths->request) != 0 && errno != ENOENT) {
            jw_log_warn("update_stage: rollback unlink %s failed: %s",
                        paths->request, strerror(errno));
        }
        char req_dir[JW_STAGE_PATH_MAX];
        char req_base[256];
        if (jw__split_parent(paths->request, req_dir, sizeof(req_dir),
                             req_base, sizeof(req_base))) {
            (void)jw__fsync_dir(req_dir);
        }
    }
    for (size_t i = aside_moved; i > 0; i--) {
        char from[JW_STAGE_PATH_MAX];
        char to[JW_STAGE_PATH_MAX];
        if (jw__join2(from, sizeof(from), aside_dir, aside_names.items[i - 1]) &&
            jw__join2(to, sizeof(to), paths->card, aside_names.items[i - 1])) {
            if (rename(from, to) != 0) {
                jw_log_warn("update_stage: rollback rename %s -> %s failed: %s",
                            from, to, strerror(errno));
            }
        }
    }
    if (created_aside) {
        (void)rmdir(aside_dir);
    }
    if (receipt_written) {
        if (unlink(receipt_path) != 0 && errno != ENOENT) {
            jw_log_warn("update_stage: rollback unlink %s failed: %s",
                        receipt_path, strerror(errno));
        }
        (void)jw__fsync_dir(update_dir);
    }
    if (os_moved || leaf_moved || aside_moved > 0) {
        (void)jw__fsync_dir(paths->card);
        (void)jw__fsync_dir(downloads_dir);
    }
    jw__name_list_free(&aside_names);
    return -1;
}

int jw_update_disarm(const jw_update_stage_paths *paths) {
    if (!paths || !paths->card || !paths->card[0] ||
        !paths->state_dir || !paths->state_dir[0] ||
        !paths->boot_id || !paths->boot_id[0] ||
        !jw__board_ok(paths->board)) {
        return -1;
    }

    jw__receipt_full full;
    if (!jw__receipt_read_full(paths, &full) ||
        full.receipt.state != JW_UPDATE_RECEIPT_ARMED ||
        strcmp(full.boot_id, paths->boot_id) != 0) {
        return -1;
    }

    char update_dir[JW_STAGE_PATH_MAX];
    char downloads_dir[JW_STAGE_PATH_MAX];
    char receipt_path[JW_STAGE_PATH_MAX];
    if (!jw__join2(update_dir, sizeof(update_dir), paths->state_dir, "update") ||
        !jw__join2(downloads_dir, sizeof(downloads_dir), update_dir, "downloads") ||
        !jw__join2(receipt_path, sizeof(receipt_path), update_dir, JW_STAGE_RECEIPT_FILE)) {
        return -1;
    }

    int rc = 0;
    if (full.receipt.staged.os) {
        char top[JW_STAGE_PATH_MAX];
        char dl[JW_STAGE_PATH_MAX];
        if (jw__join2(top, sizeof(top), paths->card, full.receipt.staged.os_file) &&
            jw__join2(dl, sizeof(dl), downloads_dir, full.receipt.staged.os_file) &&
            jw__is_regular_file(top, NULL)) {
            if (!jw__mkdir_p(downloads_dir) || rename(top, dl) != 0) {
                jw_log_warn("update_stage: disarm rename %s -> %s failed: %s",
                            top, dl, strerror(errno));
                rc = -1;
            }
        }
    }
    if (full.receipt.staged.leaf) {
        char top[JW_STAGE_PATH_MAX];
        char dl[JW_STAGE_PATH_MAX];
        if (jw__join2(top, sizeof(top), paths->card, full.receipt.staged.leaf_file) &&
            jw__join2(dl, sizeof(dl), downloads_dir, full.receipt.staged.leaf_file) &&
            jw__is_regular_file(top, NULL)) {
            if (!jw__mkdir_p(downloads_dir) || rename(top, dl) != 0) {
                jw_log_warn("update_stage: disarm rename %s -> %s failed: %s",
                            top, dl, strerror(errno));
                rc = -1;
            }
        }
        jw__request_remove_if_ours(paths->request, full.receipt.staged.leaf_file);
    }

    if (unlink(receipt_path) != 0 && errno != ENOENT) {
        jw_log_warn("update_stage: disarm unlink %s failed: %s",
                    receipt_path, strerror(errno));
        rc = -1;
    }
    (void)jw__fsync_dir(update_dir);
    (void)jw__fsync_dir(paths->card);
    if (jw__is_dir(downloads_dir)) {
        (void)jw__fsync_dir(downloads_dir);
    }
    sync();
    return rc;
}

bool jw_update_settle(const jw_update_stage_paths *paths, const jw_update_now *now,
                      jw_update_receipt *out) {
    if (out) {
        memset(out, 0, sizeof(*out));
    }
    if (!paths) {
        return false;
    }
    jw__receipt_full full;
    if (!jw__receipt_read_full(paths, &full)) {
        return false;
    }

    if (full.receipt.state != JW_UPDATE_RECEIPT_ARMED &&
        full.receipt.state != JW_UPDATE_RECEIPT_OS_RETRYING) {
        if (out) {
            *out = full.receipt;
        }
        return true;
    }
    if (paths->boot_id && paths->boot_id[0] &&
        strcmp(full.boot_id, paths->boot_id) == 0) {
        if (out) {
            *out = full.receipt;
        }
        return true;
    }

    jw_update_now empty_now;
    memset(&empty_now, 0, sizeof(empty_now));
    const jw_update_now *cur = now ? now : &empty_now;
    const jw_update_staged *staged = &full.receipt.staged;

    bool card_dirty = false;
    bool downloads_dirty = false;
    char downloads_dir[JW_STAGE_PATH_MAX];
    downloads_dir[0] = '\0';

    bool os_done = false;
    jw_update_receipt_state os_state = JW_UPDATE_RECEIPT_INSTALLED;
    if (staged->os) {
        char xup_path[JW_STAGE_PATH_MAX];
        char refused_path[JW_STAGE_PATH_MAX];
        bool have_xup = jw__join2(xup_path, sizeof(xup_path),
                                  paths->card, staged->os_file);
        int rn = have_xup
            ? snprintf(refused_path, sizeof(refused_path), "%s.refused", xup_path)
            : -1;
        bool have_refused = rn >= 0 && (size_t)rn < sizeof(refused_path);

        if (strcmp(cur->os_version, staged->os_version) == 0 &&
            strcmp(cur->os_build, staged->os_build) == 0) {
            os_done = true;
        } else if (strcmp(cur->os_result, "rolled-back") == 0 ||
                   strcmp(cur->os_result, "gave-up") == 0) {
            if (have_xup && !jw__unlink_regular(xup_path, &card_dirty)) {
                jw_log_warn("update_stage: couldn't delete %s: %s",
                            xup_path, strerror(errno));
            }
            if (have_refused && !jw__unlink_regular(refused_path, &card_dirty)) {
                jw_log_warn("update_stage: couldn't delete %s: %s",
                            refused_path, strerror(errno));
            }
            os_state = JW_UPDATE_RECEIPT_OS_ROLLED_BACK;
        } else if (have_refused && jw__is_regular_file(refused_path, NULL)) {
            if (!jw__unlink_regular(refused_path, &card_dirty)) {
                jw_log_warn("update_stage: couldn't delete %s: %s",
                            refused_path, strerror(errno));
            }
            os_state = JW_UPDATE_RECEIPT_OS_REFUSED;
        } else if (have_xup && jw__is_regular_file(xup_path, NULL)) {
            /* Leave the .xup, any zip, and any request in place so the next
               start can retry; the OS itself gives up after two tries. */
            full.receipt.state = JW_UPDATE_RECEIPT_OS_RETRYING;
            full.receipt.os_done = false;
            full.receipt.leaf_done = false;
            if (paths->boot_id && paths->boot_id[0]) {
                (void)jw__copy_str(full.boot_id, sizeof(full.boot_id), paths->boot_id);
            }
            if (!jw__receipt_write_full(paths, &full)) {
                jw_log_warn("update_stage: couldn't update retrying receipt: %s",
                            strerror(errno));
            }
            sync();
            if (out) {
                *out = full.receipt;
            }
            return true;
        } else {
            os_state = JW_UPDATE_RECEIPT_OS_FAILED;
        }
    }

    bool leaf_done = false;
    jw_update_receipt_state leaf_state = JW_UPDATE_RECEIPT_INSTALLED;
    if (staged->leaf) {
        char zip_path[JW_STAGE_PATH_MAX];
        char failed_path[JW_STAGE_PATH_MAX];
        bool have_zip = jw__join2(zip_path, sizeof(zip_path),
                                  paths->card, staged->leaf_file);
        int fn = have_zip
            ? snprintf(failed_path, sizeof(failed_path), "%s.failed", zip_path)
            : -1;
        bool have_failed = fn >= 0 && (size_t)fn < sizeof(failed_path);

        if (cur->leaf_build > 0 && cur->leaf_build == staged->leaf_build &&
            strcmp(cur->leaf_version, staged->leaf_version) == 0) {
            leaf_done = true;
        } else if (have_failed && jw__is_regular_file(failed_path, NULL)) {
            if (!jw__unlink_regular(failed_path, &card_dirty)) {
                jw_log_warn("update_stage: couldn't delete %s: %s",
                            failed_path, strerror(errno));
            }
            leaf_state = JW_UPDATE_RECEIPT_LEAF_REFUSED;
        } else {
            if (have_zip && jw__is_regular_file(zip_path, NULL)) {
                char dl_path[JW_STAGE_PATH_MAX];
                if (jw__join3(downloads_dir, sizeof(downloads_dir),
                              paths->state_dir, "update", "downloads") &&
                    jw__mkdir_p(downloads_dir) &&
                    jw__join2(dl_path, sizeof(dl_path), downloads_dir, staged->leaf_file)) {
                    if (rename(zip_path, dl_path) == 0) {
                        card_dirty = true;
                        downloads_dirty = true;
                    } else {
                        jw_log_warn("update_stage: couldn't return %s to downloads: %s",
                                    zip_path, strerror(errno));
                    }
                }
            }
            leaf_state = JW_UPDATE_RECEIPT_LEAF_LEFT;
        }
        jw__request_remove_if_ours(paths->request, staged->leaf_file);
    }

    bool all_done = (!staged->os || os_done) && (!staged->leaf || leaf_done);
    if (all_done) {
        full.receipt.state = JW_UPDATE_RECEIPT_INSTALLED;
    } else if (staged->os && !os_done) {
        full.receipt.state = os_state;
    } else {
        full.receipt.state = leaf_state;
    }
    full.receipt.os_done = os_done;
    full.receipt.leaf_done = leaf_done;

    if (!jw__receipt_write_full(paths, &full)) {
        jw_log_warn("update_stage: couldn't write settled receipt: %s",
                    strerror(errno));
    }
    if (card_dirty) {
        (void)jw__fsync_dir(paths->card);
    }
    if (downloads_dirty && downloads_dir[0]) {
        (void)jw__fsync_dir(downloads_dir);
    }
    sync();

    if (out) {
        *out = full.receipt;
    }
    return true;
}

static bool jw__field_value_ok(const char *val) {
    for (const unsigned char *p = (const unsigned char *)val; *p; p++) {
        if (!jw__field_char_ok(*p)) {
            return false;
        }
    }
    return true;
}

static bool jw__parse_positive_build(const char *val, long long *out) {
    if (!val || !val[0]) {
        return false;
    }
    for (const unsigned char *p = (const unsigned char *)val; *p; p++) {
        if (*p < '0' || *p > '9') {
            return false;
        }
    }
    errno = 0;
    char *end = NULL;
    long long n = strtoll(val, &end, 10);
    if (errno == ERANGE || end == val || *end != '\0' || n <= 0) {
        return false;
    }
    *out = n;
    return true;
}

bool jw_update_installed_leaf(const jw_update_stage_paths *paths,
                              char *version, size_t version_size, long long *build) {
    if (version && version_size > 0) {
        version[0] = '\0';
    }
    if (build) {
        *build = 0;
    }
    if (!paths || !paths->card || !paths->card[0] || !jw__board_ok(paths->board)) {
        return false;
    }
    char path[JW_STAGE_PATH_MAX];
    int n = snprintf(path, sizeof(path),
                     "%s/.system/leaf/platforms/%s/launcher/xylem-release",
                     paths->card, paths->board);
    if (n < 0 || (size_t)n >= sizeof(path)) {
        return false;
    }

    FILE *fp = fopen(path, "r");
    if (!fp) {
        return false;
    }

    char found_version[JW_STAGE_LINE_MAX + 1];
    found_version[0] = '\0';
    bool seen_version = false;
    bool seen_build = false;
    long long parsed_build = 0;

    char line[JW_STAGE_LINE_MAX + 1];
    int r;
    while ((r = jw__read_line(fp, line, sizeof(line))) != 0) {
        if (r < 0) {
            continue;
        }
        /* Match leaf-install's field(): ^KEY=([A-Za-z0-9._+-]*)$, first hit wins. */
        if (!seen_version && strncmp(line, "version=", 8) == 0) {
            const char *val = line + 8;
            if (jw__field_value_ok(val)) {
                (void)jw__copy_str(found_version, sizeof(found_version), val);
                seen_version = true;
            }
        } else if (!seen_build && strncmp(line, "build=", 6) == 0) {
            const char *val = line + 6;
            if (jw__field_value_ok(val)) {
                seen_build = true;
                (void)jw__parse_positive_build(val, &parsed_build);
            }
        }
    }
    fclose(fp);

    if (parsed_build <= 0) {
        return false;
    }
    if (version && version_size > 0 && seen_version) {
        if (!jw__copy_str(version, version_size, found_version)) {
            version[0] = '\0';
            return false;
        }
    }
    if (build) {
        *build = parsed_build;
    }
    return true;
}

#ifndef JW_CORE_APP_SETTINGS_H
#define JW_CORE_APP_SETTINGS_H

#include <string.h>

static int jw__path_is_within(const char *path, const char *root) {
    if (!path || !root) {
        return 0;
    }
    size_t root_len = strlen(root);
    return strncmp(path, root, root_len) == 0 &&
           (path[root_len] == '\0' || path[root_len] == '/');
}

#ifdef JW_OS_XYLEM
#include "cJSON.h"

#include <fcntl.h>
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

/* cJSON strings cannot represent embedded NUL without hiding their suffix. */
static inline bool jw__app_json_has_escaped_nul(const char *text, size_t len) {
    for (size_t i = 0; i + 1 < len; i++) {
        if (text[i] != '\\') continue;
        if (len - i >= 6 && memcmp(text + i, "\\u0000", 6) == 0) return true;
        i++;
    }
    return false;
}

static inline bool jw__app_settings_relpath(const char *path) {
    if (!path || !path[0] || path[0] == '/') return false;

    const char *segment = path;
    for (const char *p = path; ; p++) {
        if (*p == '/' || *p == '\0') {
            if (p - segment == 2 && segment[0] == '.' && segment[1] == '.') return false;
            if (*p == '\0') return true;
            segment = p + 1;
        } else if (*p == '\\' || (unsigned char)*p < 0x20 || *p == 0x7f) {
            return false;
        }
    }
}

/* The caller supplies the canonical pak directory. */
static inline cJSON *jw__read_app_manifest(const char *resolved_pak) {
    char path[PATH_MAX];
    char manifest[PATH_MAX];
    if (snprintf(path, sizeof(path), "%s/pak.json", resolved_pak) >= (int)sizeof(path) ||
        !realpath(path, manifest) || !jw__path_is_within(manifest, resolved_pak)) {
        return NULL;
    }

    int fd = open(manifest, O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return NULL;
    struct stat st;
    FILE *fp = NULL;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || !(fp = fdopen(fd, "rb"))) {
        close(fd);
        return NULL;
    }
    char text[64u * 1024u];
    size_t len = fread(text, 1, sizeof(text), fp);
    bool read_ok = feof(fp) && !ferror(fp);
    fclose(fp);
    if (!read_ok || len == sizeof(text) || memchr(text, '\0', len) ||
        jw__app_json_has_escaped_nul(text, len)) {
        return NULL;
    }
    text[len] = '\0';
    return cJSON_ParseWithLengthOpts(text, len + 1, NULL, true);
}

/* The entry is only meaningful with a manifest from jw__read_app_manifest. */
static inline bool jw__resolve_app_settings_entry(const char *resolved_pak, const cJSON *root,
                                                   char resolved_entry[PATH_MAX]) {
    char path[PATH_MAX];
    struct stat st;
    const cJSON *settings = cJSON_GetObjectItemCaseSensitive(root, "settings");
    return cJSON_IsString(settings) && jw__app_settings_relpath(settings->valuestring) &&
           snprintf(path, sizeof(path), "%s/%s", resolved_pak, settings->valuestring) < (int)sizeof(path) &&
           realpath(path, resolved_entry) &&
           jw__path_is_within(resolved_entry, resolved_pak) &&
           stat(resolved_entry, &st) == 0 && S_ISREG(st.st_mode) &&
           access(resolved_entry, X_OK) == 0;
}

static inline bool jw__resolve_app_settings(const char *resolved_pak,
                                            char resolved_entry[PATH_MAX]) {
    cJSON *root = jw__read_app_manifest(resolved_pak);
    bool valid = jw__resolve_app_settings_entry(resolved_pak, root, resolved_entry);
    cJSON_Delete(root);
    return valid;
}
#endif

#endif

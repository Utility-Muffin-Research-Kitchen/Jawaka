#include "internal/update/update.h"
#include "internal/update/sha256.h"
#include "internal/core/log.h"
#include "internal/platform/leaf_version.h"
#include "internal/platform/xylem_update.h"
#include "internal/i18n/i18n.h"   /* JW_UI only: Settings translates these */

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifdef JW_UPDATE_USE_LIBCURL
#include <curl/curl.h>
#endif

#define JW_UPDATE_MANIFEST_MAX_BYTES (1024 * 1024)
#define JW_UPDATE_RELEASES_URL_STABLE \
    "https://api.github.com/repos/Utility-Muffin-Research-Kitchen/Leaf/releases?per_page=20"
#define JW_UPDATE_RELEASES_URL_BETA \
    "https://api.github.com/repos/Utility-Muffin-Research-Kitchen/Leaf-beta/releases?per_page=20"
#define JW_UPDATE_OS_RELEASES_URL \
    "https://api.github.com/repos/Utility-Muffin-Research-Kitchen/xylem/releases?per_page=20"
#define JW_UPDATE_LEAF_MANIFEST_ASSET "leaf-xylem-update.json"
#define JW_UPDATE_OS_MANIFEST_ASSET   "xylem-update.json"
#define JW_UPDATE_USER_AGENT "Leaf-Jawaka-Updater/1"
#define JW_UPDATE_MIN_INSTALL_BATTERY_PERCENT 29
#define JW_UPDATE_MANIFEST_BATCH 5
#define JW_UPDATE_MAX_LEAF_FEEDS 2
#define JW_UPDATE_MAX_FEEDS (JW_UPDATE_MAX_LEAF_FEEDS + 1)
#define JW_UPDATE_MAX_FEED_RELEASES JW_UPDATE_MAX_OPTIONS

/* A transfer that averages under JW_UPDATE_STALL_BYTES_PER_SEC for the stall
   window is dead. The connect timeout only covers the handshake, so without this
   a Wi-Fi drop mid-response blocks the release check (or a download) forever,
   and the daemon refuses every later check while that job is still "running". */
#define JW_UPDATE_STALL_BYTES_PER_SEC 1L
#define JW_UPDATE_STALL_SECONDS 30L
/* Release metadata is small, so its fetches also get a hard cap: a connection
   that trickles bytes can't hold the check open either. Artifact downloads have
   no total cap; they can be cancelled. */
#define JW_UPDATE_METADATA_TIMEOUT_SECONDS 60L
#define JW_UPDATE_FETCH_MAX_CONNECTIONS 6L

/* How the download thread ended; jawakad's side turns it into a sentence. */
enum {
    JW__DL_OK = 0,
    JW__DL_CANCELLED,
    JW__DL_FETCH,
    JW__DL_SIZE,
    JW__DL_HASH_IO,
    JW__DL_HASH_MISMATCH,
    JW__DL_SYNC,
    JW__DL_RENAME
};

static bool jw__copy_checked(char *out, size_t out_size, const char *value) {
    if (!out || out_size == 0) {
        return false;
    }
    if (!value) {
        out[0] = '\0';
        return true;
    }
    size_t n = strlen(value);
    if (n >= out_size) {
        out[0] = '\0';
        return false;
    }
    memcpy(out, value, n + 1u);
    return true;
}

static bool jw__join_path(char *out, size_t out_size,
                          const char *dir, const char *name) {
    if (!out || out_size == 0 || !dir || !dir[0] || !name || !name[0]) {
        return false;
    }
    int needed = snprintf(out, out_size, "%s/%s", dir, name);
    if (needed < 0 || (size_t)needed >= out_size) {
        out[0] = '\0';
        return false;
    }
    return true;
}

static void jw__set_message(jw_update_status *status, const char *fmt, ...) {
    if (!status) {
        return;
    }
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(status->message, sizeof(status->message),
                      fmt ? fmt : "", args);
    va_end(args);
    if (n < 0 || (size_t)n >= sizeof(status->message)) {
        status->message[sizeof(status->message) - 1u] = '\0';
    }
}

static void jw__set_install_message(jw_update_status *status,
                                    const char *reason,
                                    const char *fmt,
                                    ...) {
    if (!status) {
        return;
    }
    if (!jw__copy_checked(status->install_reason,
                          sizeof(status->install_reason),
                          reason ? reason : "")) {
        status->install_reason[0] = '\0';
    }
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(status->install_message, sizeof(status->install_message),
                      fmt ? fmt : "", args);
    va_end(args);
    if (n < 0 || (size_t)n >= sizeof(status->install_message)) {
        status->install_message[sizeof(status->install_message) - 1u] = '\0';
    }
}

static jw_update_stage_paths jw__stage_paths(const jw_update_config *cfg) {
    jw_update_stage_paths paths = {
        .card = cfg && cfg->card[0] ? cfg->card : NULL,
        .state_dir = cfg && cfg->state_dir[0] ? cfg->state_dir : NULL,
        .board = cfg && cfg->board[0] ? cfg->board : NULL,
        .request = cfg && cfg->request[0] ? cfg->request : NULL,
        .boot_id = cfg && cfg->boot_id[0] ? cfg->boot_id : NULL
    };
    return paths;
}

static void jw__clear_install_preflight(jw_update_status *status) {
    if (!status) {
        return;
    }
    status->install_ready = false;
    status->install_blocked = false;
    status->install_needs_confirmation = false;
    status->install_battery_percent = -1;
    status->install_charging = -1;
    status->install_required_free = 0;
    status->install_available_free = 0;
    status->install_reason[0] = '\0';
    status->install_message[0] = '\0';
}

static void jw__clear_plan_state(jw_update_status *status) {
    if (!status) {
        return;
    }
    status->has_update = false;
    memset(&status->plan, 0, sizeof(status->plan));
    status->plan.what = JW_UPDATE_NOTHING;
    status->plan.leaf = -1;
    status->plan.os = -1;
    status->selected_option = -1;
    status->downloaded = false;
    status->download_active = false;
    status->download_received = 0;
    status->download_total = 0;
    status->download_percent = -1;
    status->install_armed = false;
    jw__clear_install_preflight(status);
}

static bool jw__filename_safe(const char *name) {
    if (!name || !name[0] || strlen(name) >= JW_UPDATE_PLAN_NAME_MAX) {
        return false;
    }
    if (strstr(name, "..")) {
        return false;
    }
    for (const unsigned char *p = (const unsigned char *)name; *p; p++) {
        if (*p < 0x20 || *p == '/' || *p == '\\') {
            return false;
        }
    }
    return true;
}

static bool jw__https_url_safe(const char *url) {
    return url && strncmp(url, "https://", 8) == 0 &&
           strlen(url) < JW_UPDATE_PLAN_URL_MAX;
}

static bool jw__ascii_equal_ci(const char *a, const char *b) {
    if (!a || !b) {
        return false;
    }
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) {
            return false;
        }
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static bool jw__sha256_looks_valid(const char *sha) {
    if (!sha || strlen(sha) != 64u) {
        return false;
    }
    for (size_t i = 0; i < 64u; i++) {
        if (!isxdigit((unsigned char)sha[i])) {
            return false;
        }
    }
    return true;
}

static bool jw__env_truthy(const char *name) {
    const char *value = getenv(name);
    return value && value[0] &&
           !jw__ascii_equal_ci(value, "0") &&
           !jw__ascii_equal_ci(value, "false") &&
           !jw__ascii_equal_ci(value, "no") &&
           !jw__ascii_equal_ci(value, "off");
}

/* JAWAKA_UPDATE_STALL_SECONDS shortens the stall window for tests. */
static long jw__stall_seconds(void) {
    const char *value = getenv("JAWAKA_UPDATE_STALL_SECONDS");
    if (value && value[0]) {
        char *end = NULL;
        long seconds = strtol(value, &end, 10);
        if (end && *end == '\0' && seconds > 0) {
            return seconds;
        }
    }
    return JW_UPDATE_STALL_SECONDS;
}

#ifdef JW_UPDATE_USE_LIBCURL
static bool jw__file_exists(const char *path) {
    struct stat st;
    return path && path[0] && stat(path, &st) == 0;
}

static struct curl_slist *jw__curl_accept_header(const char *accept) {
    char accept_header[160];
    int n = snprintf(accept_header, sizeof(accept_header), "Accept: %s",
                     accept && accept[0] ? accept : "application/octet-stream");
    if (n < 0 || (size_t)n >= sizeof(accept_header)) {
        return NULL;
    }
    return curl_slist_append(NULL, accept_header);
}

static CURLcode jw__curl_apply_options(CURL *easy,
                                       const char *url,
                                       struct curl_slist *headers,
                                       char *error_buffer,
                                       long total_timeout) {
    CURLcode rc = CURLE_OK;
#define JW_CURL_TRY(option, value) \
    do { \
        rc = curl_easy_setopt(easy, option, value); \
        if (rc != CURLE_OK) { \
            return rc; \
        } \
    } while (0)

    JW_CURL_TRY(CURLOPT_URL, url);
    JW_CURL_TRY(CURLOPT_ERRORBUFFER, error_buffer);
    JW_CURL_TRY(CURLOPT_HTTPHEADER, headers);
    JW_CURL_TRY(CURLOPT_USERAGENT, JW_UPDATE_USER_AGENT);
    JW_CURL_TRY(CURLOPT_FAILONERROR, 1L);
    JW_CURL_TRY(CURLOPT_FOLLOWLOCATION, 1L);
    JW_CURL_TRY(CURLOPT_CONNECTTIMEOUT, 15L);
    JW_CURL_TRY(CURLOPT_LOW_SPEED_LIMIT, JW_UPDATE_STALL_BYTES_PER_SEC);
    JW_CURL_TRY(CURLOPT_LOW_SPEED_TIME, jw__stall_seconds());
    if (total_timeout > 0) {
        JW_CURL_TRY(CURLOPT_TIMEOUT, total_timeout);
    }
    JW_CURL_TRY(CURLOPT_NOSIGNAL, 1L);
#if LIBCURL_VERSION_NUM >= 0x075500
    JW_CURL_TRY(CURLOPT_PROTOCOLS_STR, "https");
    JW_CURL_TRY(CURLOPT_REDIR_PROTOCOLS_STR, "https");
#else
    JW_CURL_TRY(CURLOPT_PROTOCOLS, CURLPROTO_HTTPS);
    JW_CURL_TRY(CURLOPT_REDIR_PROTOCOLS, CURLPROTO_HTTPS);
#endif

    /* Verify TLS against the launcher's bundled Mozilla CA roots when present
       so verification does not depend on the host system's CA path. */
    {
        const char *bundle = getenv("UMRK_LAUNCHER_PATH");
        char ca_path[PATH_MAX];
        if (bundle && bundle[0] &&
            jw__join_path(ca_path, sizeof(ca_path), bundle, "res/certs/cacert.pem") &&
            jw__file_exists(ca_path)) {
            JW_CURL_TRY(CURLOPT_CAINFO, ca_path);
        }
    }

    /* Developer escape hatch only; normal builds verify TLS. */
    if (jw__env_truthy("JAWAKA_UPDATE_INSECURE_TLS")) {
        JW_CURL_TRY(CURLOPT_SSL_VERIFYPEER, 0L);
        JW_CURL_TRY(CURLOPT_SSL_VERIFYHOST, 0L);
    }

#undef JW_CURL_TRY
    return CURLE_OK;
}

static void jw__curl_failure(char *error, size_t error_size,
                             CURLcode rc, const char *curl_error) {
    if (!error || error_size == 0) {
        return;
    }
    const char *msg = curl_easy_strerror(rc);
    snprintf(error, error_size, "libcurl download failed: %s",
             curl_error && curl_error[0] ? curl_error :
             (msg && msg[0] ? msg : "unknown error"));
}

/* curl asks this about once a second, and more often while data comes in. */
static int jw__curl_cancelled(void *user, curl_off_t dltotal, curl_off_t dlnow,
                              curl_off_t ultotal, curl_off_t ulnow) {
    (void)dltotal;
    (void)dlnow;
    (void)ultotal;
    (void)ulnow;
    return atomic_load_explicit((atomic_bool *)user, memory_order_relaxed) ? 1 : 0;
}

static int jw__download_with_libcurl(const char *url,
                                     const char *out_path,
                                     const char *accept,
                                     long total_timeout,
                                     atomic_bool *cancel,
                                     char *error,
                                     size_t error_size) {
    if (error && error_size > 0) {
        error[0] = '\0';
    }

    int result = -1;
    bool global_started = false;
    CURL *easy = NULL;
    struct curl_slist *headers = NULL;
    FILE *fp = NULL;
    char curl_error[CURL_ERROR_SIZE];
    curl_error[0] = '\0';

    CURLcode rc = curl_global_init(CURL_GLOBAL_DEFAULT);
    if (rc != CURLE_OK) {
        if (error && error_size > 0) {
            snprintf(error, error_size, "libcurl global init failed: %s",
                     curl_easy_strerror(rc));
        }
        goto cleanup;
    }
    global_started = true;

    easy = curl_easy_init();
    if (!easy) {
        if (error && error_size > 0) {
            snprintf(error, error_size, "%s", "libcurl easy init failed");
        }
        goto cleanup;
    }

    fp = fopen(out_path, "wb");
    if (!fp) {
        if (error && error_size > 0) {
            snprintf(error, error_size, "cannot open download output: %s",
                     strerror(errno));
        }
        goto cleanup;
    }

    headers = jw__curl_accept_header(accept);
    if (!headers) {
        if (error && error_size > 0) {
            snprintf(error, error_size, "%s", "cannot allocate libcurl header list");
        }
        goto cleanup;
    }

    rc = jw__curl_apply_options(easy, url, headers, curl_error, total_timeout);
    if (rc == CURLE_OK) {
        rc = curl_easy_setopt(easy, CURLOPT_WRITEDATA, fp);
    }
    if (rc == CURLE_OK && cancel) {
        rc = curl_easy_setopt(easy, CURLOPT_XFERINFOFUNCTION, jw__curl_cancelled);
        if (rc == CURLE_OK) {
            rc = curl_easy_setopt(easy, CURLOPT_XFERINFODATA, cancel);
        }
        if (rc == CURLE_OK) {
            rc = curl_easy_setopt(easy, CURLOPT_NOPROGRESS, 0L);
        }
    }
    if (rc != CURLE_OK) {
        if (error && error_size > 0) {
            snprintf(error, error_size, "libcurl option failed: %s",
                     curl_easy_strerror(rc));
        }
        goto cleanup;
    }

    rc = curl_easy_perform(easy);
    if (rc != CURLE_OK) {
        jw__curl_failure(error, error_size, rc, curl_error);
        goto cleanup;
    }

    if (fflush(fp) != 0 || fclose(fp) != 0) {
        fp = NULL;
        if (error && error_size > 0) {
            snprintf(error, error_size, "cannot finish download output: %s",
                     strerror(errno));
        }
        goto cleanup;
    }
    fp = NULL;
    result = 0;

cleanup:
    if (fp) {
        fclose(fp);
    }
    if (headers) {
        curl_slist_free_all(headers);
    }
    if (easy) {
        curl_easy_cleanup(easy);
    }
    if (global_started) {
        curl_global_cleanup();
    }
    return result;
}
#else
static int jw__mkdir_if_needed(const char *path, mode_t mode) {
    if (mkdir(path, mode) == 0 || errno == EEXIST) {
        return 0;
    }
    return -1;
}

static int jw__mkdir_p(const char *path, mode_t mode) {
    if (!path || !path[0]) {
        return -1;
    }
    char buf[PATH_MAX];
    if (!jw__copy_checked(buf, sizeof(buf), path)) {
        return -1;
    }
    size_t len = strlen(buf);
    while (len > 1 && buf[len - 1] == '/') {
        buf[--len] = '\0';
    }
    for (char *p = buf + 1; *p; p++) {
        if (*p != '/') {
            continue;
        }
        *p = '\0';
        if (buf[0] && jw__mkdir_if_needed(buf, mode) != 0) {
            return -1;
        }
        *p = '/';
    }
    return jw__mkdir_if_needed(buf, mode);
}

static int jw__download_with_curl_cli(const char *url,
                                      const char *out_path,
                                      const char *accept,
                                      long total_timeout,
                                      atomic_bool *cancel,
                                      char *error,
                                      size_t error_size) {
    if (error && error_size > 0) {
        error[0] = '\0';
    }
    if (!jw__https_url_safe(url) || !out_path || !out_path[0]) {
        if (error && error_size > 0) {
            snprintf(error, error_size, "%s", "invalid HTTPS download request");
        }
        return -1;
    }

    char accept_header[160];
    char user_agent_header[160];
    char speed_limit[24];
    char speed_time[24];
    char max_time[24];
    int n1 = snprintf(accept_header, sizeof(accept_header), "Accept: %s",
                      accept && accept[0] ? accept : "application/octet-stream");
    int n2 = snprintf(user_agent_header, sizeof(user_agent_header), "User-Agent: %s",
                      JW_UPDATE_USER_AGENT);
    int n3 = snprintf(speed_limit, sizeof(speed_limit), "%ld",
                      JW_UPDATE_STALL_BYTES_PER_SEC);
    int n4 = snprintf(speed_time, sizeof(speed_time), "%ld", jw__stall_seconds());
    int n5 = snprintf(max_time, sizeof(max_time), "%ld", total_timeout);
    if (n1 < 0 || (size_t)n1 >= sizeof(accept_header) ||
        n2 < 0 || (size_t)n2 >= sizeof(user_agent_header) ||
        n3 < 0 || (size_t)n3 >= sizeof(speed_limit) ||
        n4 < 0 || (size_t)n4 >= sizeof(speed_time) ||
        n5 < 0 || (size_t)n5 >= sizeof(max_time)) {
        if (error && error_size > 0) {
            snprintf(error, error_size, "%s", "HTTPS download header is too long");
        }
        return -1;
    }

    const char *argv[36];
    int argc = 0;
    argv[argc++] = "curl";
    argv[argc++] = "--fail";
    argv[argc++] = "--location";
    argv[argc++] = "--silent";
    argv[argc++] = "--show-error";
    argv[argc++] = "--proto";
    argv[argc++] = "=https";
    argv[argc++] = "--tlsv1.2";
    argv[argc++] = "--retry";
    argv[argc++] = "2";
    argv[argc++] = "--connect-timeout";
    argv[argc++] = "15";
    argv[argc++] = "--speed-limit";
    argv[argc++] = speed_limit;
    argv[argc++] = "--speed-time";
    argv[argc++] = speed_time;
    if (total_timeout > 0) {
        argv[argc++] = "--max-time";
        argv[argc++] = max_time;
    }
    if (jw__env_truthy("JAWAKA_UPDATE_INSECURE_TLS")) {
        argv[argc++] = "--insecure";
    }
    argv[argc++] = "-H";
    argv[argc++] = accept_header;
    argv[argc++] = "-H";
    argv[argc++] = user_agent_header;
    argv[argc++] = "-o";
    argv[argc++] = out_path;
    argv[argc++] = url;
    argv[argc] = NULL;

    pid_t pid = fork();
    if (pid < 0) {
        if (error && error_size > 0) {
            snprintf(error, error_size, "cannot start HTTPS downloader: %s",
                     strerror(errno));
        }
        return -1;
    }
    if (pid == 0) {
        execvp("curl", (char *const *)argv);
        _exit(127);
    }

    int status = 0;
    for (;;) {
        bool stop = cancel && atomic_load_explicit(cancel, memory_order_relaxed);
        if (stop) {
            (void)kill(pid, SIGKILL);
        }
        pid_t waited = waitpid(pid, &status, cancel && !stop ? WNOHANG : 0);
        if (waited == pid) {
            break;
        }
        if (waited < 0 && errno != EINTR) {
            if (error && error_size > 0) {
                snprintf(error, error_size, "HTTPS downloader wait failed: %s",
                         strerror(errno));
            }
            return -1;
        }
        if (waited == 0) {
            struct timespec pause = { 0, 50 * 1000 * 1000 };
            nanosleep(&pause, NULL);
        }
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        if (error && error_size > 0) {
            snprintf(error, error_size, "HTTPS download failed for %s", url);
        }
        return -1;
    }
    return 0;
}

static char *jw__read_text_file(const char *path, char *error, size_t error_size) {
    if (error && error_size > 0) {
        error[0] = '\0';
    }
    if (!path || !path[0]) {
        if (error && error_size > 0) {
            snprintf(error, error_size, "%s", "missing file path");
        }
        return NULL;
    }

    struct stat st;
    if (stat(path, &st) != 0) {
        if (error && error_size > 0) {
            snprintf(error, error_size, "cannot stat %s: %s", path, strerror(errno));
        }
        return NULL;
    }
    if (!S_ISREG(st.st_mode)) {
        if (error && error_size > 0) {
            snprintf(error, error_size, "not a regular file: %s", path);
        }
        return NULL;
    }
    if (st.st_size < 0 || st.st_size > JW_UPDATE_MANIFEST_MAX_BYTES) {
        if (error && error_size > 0) {
            snprintf(error, error_size, "file too large: %s", path);
        }
        return NULL;
    }

    FILE *fp = fopen(path, "rb");
    if (!fp) {
        if (error && error_size > 0) {
            snprintf(error, error_size, "cannot open %s: %s", path, strerror(errno));
        }
        return NULL;
    }

    size_t len = (size_t)st.st_size;
    char *buf = (char *)malloc(len + 1u);
    if (!buf) {
        fclose(fp);
        if (error && error_size > 0) {
            snprintf(error, error_size, "%s", "out of memory");
        }
        return NULL;
    }

    size_t got = fread(buf, 1, len, fp);
    int read_error = ferror(fp);
    fclose(fp);
    if (got != len || read_error) {
        free(buf);
        if (error && error_size > 0) {
            snprintf(error, error_size, "cannot read %s", path);
        }
        return NULL;
    }

    buf[len] = '\0';
    return buf;
}
#endif

static int jw__download_to_path(const char *url,
                                const char *out_path,
                                const char *accept,
                                long total_timeout,
                                atomic_bool *cancel,
                                char *error,
                                size_t error_size) {
#ifdef JW_UPDATE_USE_LIBCURL
    return jw__download_with_libcurl(url, out_path, accept, total_timeout,
                                     cancel, error, error_size);
#else
    return jw__download_with_curl_cli(url, out_path, accept, total_timeout,
                                      cancel, error, error_size);
#endif
}

/* One small HTTPS resource fetched into memory: a release list or a manifest. */
typedef struct {
    const char *url;
    char *data;   /* NUL-terminated body when ok; release with jw__fetch_item_free */
    size_t size;
    bool ok;
    char error[256];
} jw__fetch_item;

/* Fetches release metadata. With libcurl, one multi handle lives for the whole
   check: the transfers in a batch run concurrently, and its connection cache
   keeps the GitHub and asset-CDN connections open between batches, so every
   manifest after the first skips the TCP and TLS handshakes. Without libcurl,
   each item goes through the curl CLI in turn via a scratch file. */
typedef struct {
#ifdef JW_UPDATE_USE_LIBCURL
    CURLM *multi;
    bool global_started;
#else
    char scratch_path[PATH_MAX];
#endif
} jw__fetcher;

static void jw__fetch_item_free(jw__fetch_item *item) {
    if (!item) {
        return;
    }
    free(item->data);
    item->data = NULL;
    item->size = 0;
    item->ok = false;
}

static void jw__fetcher_close(jw__fetcher *fetcher) {
    if (!fetcher) {
        return;
    }
#ifdef JW_UPDATE_USE_LIBCURL
    if (fetcher->multi) {
        curl_multi_cleanup(fetcher->multi);
        fetcher->multi = NULL;
    }
    if (fetcher->global_started) {
        curl_global_cleanup();
        fetcher->global_started = false;
    }
#endif
}

static int jw__fetcher_open(jw__fetcher *fetcher,
                            const char *state_dir,
                            char *error,
                            size_t error_size) {
    if (error && error_size > 0) {
        error[0] = '\0';
    }
    memset(fetcher, 0, sizeof(*fetcher));

#ifdef JW_UPDATE_USE_LIBCURL
    (void)state_dir;
    CURLcode rc = curl_global_init(CURL_GLOBAL_DEFAULT);
    if (rc != CURLE_OK) {
        if (error && error_size > 0) {
            snprintf(error, error_size, "libcurl global init failed: %s",
                     curl_easy_strerror(rc));
        }
        return -1;
    }
    fetcher->global_started = true;

    fetcher->multi = curl_multi_init();
    if (!fetcher->multi) {
        if (error && error_size > 0) {
            snprintf(error, error_size, "%s", "libcurl multi init failed");
        }
        jw__fetcher_close(fetcher);
        return -1;
    }
    curl_multi_setopt(fetcher->multi, CURLMOPT_MAX_TOTAL_CONNECTIONS,
                      JW_UPDATE_FETCH_MAX_CONNECTIONS);
#else
    char update_dir[PATH_MAX];
    if (!jw__join_path(update_dir, sizeof(update_dir), state_dir, "update") ||
        jw__mkdir_p(update_dir, 0755) != 0) {
        if (error && error_size > 0) {
            snprintf(error, error_size, "%s", JW_UI("Cannot prepare update state directory"));
        }
        return -1;
    }
    int needed = snprintf(fetcher->scratch_path, sizeof(fetcher->scratch_path),
                          "%s/.metadata.%ld", update_dir, (long)getpid());
    if (needed < 0 || needed >= (int)sizeof(fetcher->scratch_path)) {
        if (error && error_size > 0) {
            snprintf(error, error_size, "%s", "Update metadata path is too long");
        }
        return -1;
    }
#endif
    return 0;
}

#ifdef JW_UPDATE_USE_LIBCURL
static size_t jw__fetch_item_write(char *ptr, size_t size, size_t nmemb, void *user) {
    jw__fetch_item *item = (jw__fetch_item *)user;
    size_t n = size * nmemb;
    if (n == 0) {
        return 0;
    }
    if (item->size + n > JW_UPDATE_MANIFEST_MAX_BYTES) {
        snprintf(item->error, sizeof(item->error), "response too large: %s", item->url);
        return 0;
    }
    char *grown = (char *)realloc(item->data, item->size + n + 1u);
    if (!grown) {
        snprintf(item->error, sizeof(item->error), "%s", "out of memory");
        return 0;
    }
    memcpy(grown + item->size, ptr, n);
    item->size += n;
    grown[item->size] = '\0';
    item->data = grown;
    return n;
}
#endif

/* Fetch every item, concurrently where libcurl allows. Each item comes back with
   ok and data set, or with error explaining why not. */
static void jw__fetcher_run(jw__fetcher *fetcher,
                            jw__fetch_item *items,
                            int count,
                            const char *accept) {
    if (!fetcher || !items || count <= 0) {
        return;
    }
    for (int i = 0; i < count; i++) {
        items[i].data = NULL;
        items[i].size = 0;
        items[i].ok = false;
        items[i].error[0] = '\0';
        if (!jw__https_url_safe(items[i].url)) {
            snprintf(items[i].error, sizeof(items[i].error), "%s",
                     "invalid HTTPS download request");
        }
    }

#ifdef JW_UPDATE_USE_LIBCURL
    CURL **easies = (CURL **)calloc((size_t)count, sizeof(*easies));
    char (*curl_errors)[CURL_ERROR_SIZE] =
        calloc((size_t)count, sizeof(*curl_errors));
    struct curl_slist *headers = jw__curl_accept_header(accept);
    if (!fetcher->multi || !easies || !curl_errors || !headers) {
        for (int i = 0; i < count; i++) {
            if (!items[i].error[0]) {
                snprintf(items[i].error, sizeof(items[i].error), "%s",
                         "cannot prepare libcurl transfers");
            }
        }
        goto done;
    }

    for (int i = 0; i < count; i++) {
        if (items[i].error[0]) {
            continue;
        }
        CURL *easy = curl_easy_init();
        if (!easy) {
            snprintf(items[i].error, sizeof(items[i].error), "%s",
                     "libcurl easy init failed");
            continue;
        }
        CURLcode rc = jw__curl_apply_options(easy, items[i].url, headers,
                                             curl_errors[i],
                                             JW_UPDATE_METADATA_TIMEOUT_SECONDS);
        if (rc == CURLE_OK) {
            rc = curl_easy_setopt(easy, CURLOPT_WRITEFUNCTION, jw__fetch_item_write);
        }
        if (rc == CURLE_OK) {
            rc = curl_easy_setopt(easy, CURLOPT_WRITEDATA, &items[i]);
        }
        if (rc != CURLE_OK) {
            snprintf(items[i].error, sizeof(items[i].error),
                     "libcurl option failed: %s", curl_easy_strerror(rc));
            curl_easy_cleanup(easy);
            continue;
        }
        if (curl_multi_add_handle(fetcher->multi, easy) != CURLM_OK) {
            snprintf(items[i].error, sizeof(items[i].error), "%s",
                     "cannot queue libcurl transfer");
            curl_easy_cleanup(easy);
            continue;
        }
        easies[i] = easy;
    }

    for (;;) {
        int running = 0;
        CURLMcode mc = curl_multi_perform(fetcher->multi, &running);
        CURLMsg *msg = NULL;
        int left = 0;
        while ((msg = curl_multi_info_read(fetcher->multi, &left)) != NULL) {
            if (msg->msg != CURLMSG_DONE) {
                continue;
            }
            for (int i = 0; i < count; i++) {
                if (easies[i] != msg->easy_handle) {
                    continue;
                }
                if (msg->data.result == CURLE_OK) {
                    items[i].ok = true;
                } else if (!items[i].error[0]) {
                    jw__curl_failure(items[i].error, sizeof(items[i].error),
                                     msg->data.result, curl_errors[i]);
                }
                break;
            }
        }
        if (mc != CURLM_OK || running == 0) {
            break;
        }
        if (curl_multi_wait(fetcher->multi, NULL, 0, 1000, NULL) != CURLM_OK) {
            break;
        }
    }

    for (int i = 0; i < count; i++) {
        if (!easies[i]) {
            continue;
        }
        if (!items[i].ok && !items[i].error[0]) {
            snprintf(items[i].error, sizeof(items[i].error), "%s",
                     "libcurl transfer did not finish");
        }
        curl_multi_remove_handle(fetcher->multi, easies[i]);
        curl_easy_cleanup(easies[i]);
    }

done:
    free(easies);
    free(curl_errors);
    if (headers) {
        curl_slist_free_all(headers);
    }
    for (int i = 0; i < count; i++) {
        if (items[i].ok && !items[i].data) {
            items[i].data = (char *)calloc(1, 1);   /* empty body */
            if (!items[i].data) {
                items[i].ok = false;
                snprintf(items[i].error, sizeof(items[i].error), "%s", "out of memory");
            }
        }
    }
#else
    for (int i = 0; i < count; i++) {
        if (items[i].error[0]) {
            continue;
        }
        unlink(fetcher->scratch_path);
        if (jw__download_with_curl_cli(items[i].url, fetcher->scratch_path, accept,
                                       JW_UPDATE_METADATA_TIMEOUT_SECONDS, NULL,
                                       items[i].error, sizeof(items[i].error)) != 0) {
            unlink(fetcher->scratch_path);
            continue;
        }
        char *text = jw__read_text_file(fetcher->scratch_path, items[i].error,
                                        sizeof(items[i].error));
        unlink(fetcher->scratch_path);
        if (!text) {
            continue;
        }
        items[i].data = text;
        items[i].size = strlen(text);
        items[i].ok = true;
    }
#endif

    for (int i = 0; i < count; i++) {
        if (!items[i].ok) {
            jw__fetch_item_free(&items[i]);
        }
    }
}

static const char *jw__json_string(const cJSON *obj, const char *name) {
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(obj, name);
    return cJSON_IsString(item) && item->valuestring ? item->valuestring : NULL;
}

static void jw__json_add_string_or_null(cJSON *root,
                                        const char *name,
                                        const char *value) {
    if (value && value[0]) {
        cJSON_AddStringToObject(root, name, value);
    } else {
        cJSON_AddNullToObject(root, name);
    }
}

const char *jw_update_status_name(jw_update_status_code status) {
    switch (status) {
    case JW_UPDATE_STATUS_IDLE:
        return "idle";
    case JW_UPDATE_STATUS_CHECKING:
        return "checking";
    case JW_UPDATE_STATUS_AVAILABLE:
        return "available";
    case JW_UPDATE_STATUS_UP_TO_DATE:
        return "up-to-date";
    case JW_UPDATE_STATUS_INCOMPATIBLE:
        return "incompatible";
    case JW_UPDATE_STATUS_DOWNLOADING:
        return "downloading";
    case JW_UPDATE_STATUS_DOWNLOADED:
        return "downloaded";
    case JW_UPDATE_STATUS_ARMED:
        return "armed";
    case JW_UPDATE_STATUS_CANCELLED:
        return "cancelled";
    case JW_UPDATE_STATUS_ERROR:
        return "error";
    }
    return "error";
}

static const char *jw__what_name(jw_update_what what) {
    switch (what) {
    case JW_UPDATE_NOTHING:
        return "none";
    case JW_UPDATE_LEAF:
        return "leaf";
    case JW_UPDATE_OS:
        return "os";
    case JW_UPDATE_BOTH:
        return "both";
    }
    return "none";
}

static const char *jw__leaf_relation(const jw_update_unit *unit,
                                     const jw_update_leaf *leaf) {
    if (!unit || !leaf || !unit->leaf_version[0]) {
        return "newer";
    }
    if (!jw_update_leaf_version_valid(unit->leaf_version) ||
        !jw_update_leaf_version_valid(leaf->version)) {
        return strcmp(leaf->version, unit->leaf_version) == 0 ? "installed" : "newer";
    }
    int cmp = jw_update_leaf_version_cmp(leaf->version, unit->leaf_version);
    if (cmp > 0) {
        return "newer";
    }
    if (cmp < 0) {
        return "older";
    }
    if (unit->leaf_build > 0 && leaf->build > 0) {
        if (leaf->build > unit->leaf_build) {
            return "newer";
        }
        if (leaf->build < unit->leaf_build) {
            return "older";
        }
    }
    return "installed";
}

static void jw__format_last_message(const jw_update_receipt *receipt,
                                    char *out, size_t out_size) {
    if (!out || out_size == 0) {
        return;
    }
    out[0] = '\0';
    if (!receipt) {
        return;
    }

    const jw_update_staged *s = &receipt->staged;
    switch (receipt->state) {
    case JW_UPDATE_RECEIPT_NONE:
        return;
    case JW_UPDATE_RECEIPT_ARMED:
        snprintf(out, out_size, "%s", JW_UI("Restart to finish installing"));
        return;
    case JW_UPDATE_RECEIPT_INSTALLED:
        if (s->leaf && s->os) {
            snprintf(out, out_size, JW_UI("Leaf %s and xylem %s installed"),
                     s->leaf_version, s->os_version);
        } else if (s->leaf) {
            snprintf(out, out_size, JW_UI("Leaf %s installed"), s->leaf_version);
        } else if (s->os) {
            snprintf(out, out_size, JW_UI("xylem %s installed"), s->os_version);
        }
        return;
    case JW_UPDATE_RECEIPT_OS_REFUSED:
        snprintf(out, out_size,
                 JW_UI("xylem %s was refused. xylem.log on the card says why."),
                 s->os_version);
        return;
    case JW_UPDATE_RECEIPT_OS_ROLLED_BACK:
        snprintf(out, out_size,
                 JW_UI("xylem %s didn't start, so the one before it is back"),
                 s->os_version);
        return;
    case JW_UPDATE_RECEIPT_OS_RETRYING:
        snprintf(out, out_size,
                 JW_UI("xylem %s isn't installed yet. Restart to try again."),
                 s->os_version);
        return;
    case JW_UPDATE_RECEIPT_OS_FAILED:
        snprintf(out, out_size, JW_UI("xylem %s wasn't installed"), s->os_version);
        return;
    case JW_UPDATE_RECEIPT_LEAF_REFUSED:
        snprintf(out, out_size,
                 JW_UI("Leaf %s wasn't installed: its file was damaged"),
                 s->leaf_version);
        return;
    case JW_UPDATE_RECEIPT_LEAF_LEFT:
        snprintf(out, out_size,
                 JW_UI("Leaf %s wasn't installed. xylem.log on the card says why."),
                 s->leaf_version);
        return;
    }
}

/* What is installed. `ask` asks the OS's script too, for what only a check needs
   (the slot, the boot chain, a trial); without it no program runs. */
static void jw__read_unit(const jw_update_config *cfg,
                          bool ask,
                          bool beta,
                          jw_update_unit *unit,
                          char *chain,
                          size_t chain_size) {
    memset(unit, 0, sizeof(*unit));
    if (chain && chain_size > 0) {
        chain[0] = '\0';
    }
    unit->beta = beta;
    unit->os_guard = cfg && cfg->request[0] != '\0';

    jw_xylem_update_info os_info;
    memset(&os_info, 0, sizeof(os_info));
    if (ask) {
        jw_xylem_update_read(&os_info);
    } else {
        jw_xylem_update_running(&os_info);
    }
    (void)jw__copy_checked(unit->os_version, sizeof(unit->os_version),
                           os_info.version);
    (void)jw__copy_checked(unit->os_build, sizeof(unit->os_build),
                           os_info.build);
    unit->os_takes_files = os_info.takes_files;
    unit->os_busy = os_info.known && os_info.state[0] &&
                    strcmp(os_info.state, "none") != 0;
    if (chain && chain_size > 0) {
        (void)jw__copy_checked(chain, chain_size, os_info.chain);
    }

    if (!cfg) {
        return;
    }

    jw_update_stage_paths paths = jw__stage_paths(cfg);
    long long build = 0;
    if (jw_update_installed_leaf(&paths, unit->leaf_version,
                                 sizeof(unit->leaf_version), &build)) {
        unit->leaf_build = build;
        return;
    }

    unit->leaf_version[0] = '\0';
    unit->leaf_build = 0;
    jw_installed_release rel;
    if (cfg->state_dir[0] &&
        jw_installed_release_read(cfg->state_dir, &rel) == 0) {
        const char *ver = rel.version[0] ? rel.version : rel.release_id;
        if (ver[0]) {
            (void)jw__copy_checked(unit->leaf_version,
                                   sizeof(unit->leaf_version), ver);
        }
    }
}

bool jw_update_config_init(jw_update_config *out,
                           const char *card,
                           const char *state_dir,
                           const char *board,
                           const char *request,
                           const char *boot_id) {
    if (!out) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    if (!card || !card[0] || !state_dir || !state_dir[0] || !board || !board[0]) {
        return false;
    }
    if (!jw__copy_checked(out->card, sizeof(out->card), card) ||
        !jw__copy_checked(out->state_dir, sizeof(out->state_dir), state_dir) ||
        !jw__copy_checked(out->board, sizeof(out->board), board) ||
        !jw__copy_checked(out->request, sizeof(out->request), request) ||
        !jw__copy_checked(out->boot_id, sizeof(out->boot_id), boot_id)) {
        memset(out, 0, sizeof(*out));
        return false;
    }
    return true;
}

void jw_update_status_init(jw_update_status *status,
                           const jw_update_config *config) {
    if (!status) {
        return;
    }

    memset(status, 0, sizeof(*status));
    if (config) {
        status->config = *config;
    }
    status->status = JW_UPDATE_STATUS_IDLE;
    jw__clear_plan_state(status);
    jw__set_message(status, "%s", JW_UI("No update check has been run"));

    /* Every start of Leaf comes through here, so it costs a few small files. */
    jw__read_unit(&status->config, false, false, &status->unit, NULL, 0);

    jw_update_stage_paths paths = jw__stage_paths(&status->config);
    jw_update_receipt receipt;
    memset(&receipt, 0, sizeof(receipt));
    if (!jw_update_receipt_read(&paths, &receipt)) {
        return;
    }

    jw_update_now now;
    memset(&now, 0, sizeof(now));
    (void)jw__copy_checked(now.leaf_version, sizeof(now.leaf_version),
                           status->unit.leaf_version);
    now.leaf_build = status->unit.leaf_build;
    (void)jw__copy_checked(now.os_version, sizeof(now.os_version),
                           status->unit.os_version);
    (void)jw__copy_checked(now.os_build, sizeof(now.os_build),
                           status->unit.os_build);
    if (receipt.staged.os && receipt.staged.os_manifest_sha256[0]) {
        if (!jw_xylem_update_history(receipt.staged.os_manifest_sha256,
                                     now.os_result, sizeof(now.os_result))) {
            now.os_result[0] = '\0';
        }
    }

    jw_update_receipt settled;
    memset(&settled, 0, sizeof(settled));
    if (!jw_update_settle(&paths, &now, &settled)) {
        return;
    }

    status->last = settled;
    jw__format_last_message(&status->last, status->last_message,
                            sizeof(status->last_message));
    if (settled.state == JW_UPDATE_RECEIPT_ARMED) {
        status->status = JW_UPDATE_STATUS_ARMED;
        status->install_armed = true;
        status->install_blocked = true;
        jw__set_install_message(status, "restart_needed", "%s",
                                JW_UI("Restart to finish installing"));
        jw__set_message(status, "%s", JW_UI("Restart to finish installing"));
    }
}

static long long jw__plan_file_sizes(const jw_update_status *status) {
    if (!status) {
        return 0;
    }
    long long total = 0;
    const jw_update_plan *p = &status->plan;
    if ((p->what == JW_UPDATE_LEAF || p->what == JW_UPDATE_BOTH) &&
        p->leaf >= 0 && p->leaf < status->leaf_count) {
        total += status->leaves[p->leaf].file.size;
    }
    if ((p->what == JW_UPDATE_OS || p->what == JW_UPDATE_BOTH) &&
        p->os >= 0 && p->os < status->os_count) {
        total += status->oses[p->os].file.size;
    }
    return total;
}

static void jw__apply_plan(jw_update_status *status,
                           const jw_update_plan *plan,
                           bool from_pick,
                           int pick_index) {
    jw__clear_plan_state(status);
    status->plan = *plan;

    if (plan->what != JW_UPDATE_NOTHING) {
        status->status = JW_UPDATE_STATUS_AVAILABLE;
        status->has_update = true;
        status->download_total = jw__plan_file_sizes(status);
        if ((plan->what == JW_UPDATE_LEAF || plan->what == JW_UPDATE_BOTH) &&
            plan->leaf >= 0 && plan->leaf < status->leaf_count) {
            status->selected_option = plan->leaf;
        }

        if (from_pick) {
            const jw_update_leaf *leaf =
                (plan->leaf >= 0 && plan->leaf < status->leaf_count)
                    ? &status->leaves[plan->leaf]
                    : NULL;
            const jw_update_os *os =
                (plan->os >= 0 && plan->os < status->os_count)
                    ? &status->oses[plan->os]
                    : NULL;
            if (plan->what == JW_UPDATE_BOTH && leaf && os) {
                jw__set_message(status,
                                JW_UI("Leaf %s selected, with xylem %s"),
                                leaf->version, os->version);
            } else if (leaf &&
                       strcmp(jw__leaf_relation(&status->unit, leaf),
                              "installed") == 0) {
                jw__set_message(status,
                                JW_UI("Leaf %s is already installed"),
                                leaf->version);
            } else if (leaf) {
                jw__set_message(status, JW_UI("Leaf %s selected"), leaf->version);
            }
            return;
        }

        if (plan->what == JW_UPDATE_LEAF &&
            plan->leaf >= 0 && plan->leaf < status->leaf_count) {
            jw__set_message(status, JW_UI("Leaf %s is available"),
                            status->leaves[plan->leaf].version);
        } else if (plan->what == JW_UPDATE_OS &&
                   plan->os >= 0 && plan->os < status->os_count) {
            if (plan->leaf_later) {
                const char *later_ver =
                    (plan->leaf >= 0 && plan->leaf < status->leaf_count)
                        ? status->leaves[plan->leaf].version
                        : (status->leaf_count > 0 ? status->leaves[0].version : "");
                jw__set_message(status,
                                JW_UI("xylem %s is available. Check again after it for Leaf %s."),
                                status->oses[plan->os].version, later_ver);
            } else {
                jw__set_message(status, JW_UI("xylem %s is available"),
                                status->oses[plan->os].version);
            }
        } else if (plan->what == JW_UPDATE_BOTH &&
                   plan->leaf >= 0 && plan->leaf < status->leaf_count &&
                   plan->os >= 0 && plan->os < status->os_count) {
            jw__set_message(status, JW_UI("Leaf %s and xylem %s are available"),
                            status->leaves[plan->leaf].version,
                            status->oses[plan->os].version);
        }
        return;
    }

    if (from_pick && status->plan.leaf < 0 &&
        pick_index >= 0 && pick_index < status->leaf_count &&
        (plan->why == JW_UPDATE_WHY_NEEDS_LEAF ||
         plan->why == JW_UPDATE_WHY_NEEDS_XYLEM)) {
        status->plan.leaf = pick_index;
    }

    switch (plan->why) {
    case JW_UPDATE_WHY_CURRENT:
        status->status = JW_UPDATE_STATUS_UP_TO_DATE;
        jw__set_message(status, "%s", JW_UI("Leaf and xylem are up to date"));
        break;
    case JW_UPDATE_WHY_NO_RELEASES:
        status->status = JW_UPDATE_STATUS_INCOMPATIBLE;
        jw__set_message(status, "%s", JW_UI("No releases for this device yet"));
        break;
    case JW_UPDATE_WHY_NEEDS_XYLEM: {
        status->status = JW_UPDATE_STATUS_INCOMPATIBLE;
        const char *lv = (status->plan.leaf >= 0 &&
                          status->plan.leaf < status->leaf_count)
                             ? status->leaves[status->plan.leaf].version
                             : "";
        jw__set_message(status, JW_UI("Leaf %s needs a newer xylem"), lv);
        break;
    }
    case JW_UPDATE_WHY_NEEDS_LEAF:
        status->status = JW_UPDATE_STATUS_INCOMPATIBLE;
        if (from_pick) {
            const char *lv = (status->plan.leaf >= 0 &&
                              status->plan.leaf < status->leaf_count)
                                 ? status->leaves[status->plan.leaf].version
                                 : "";
            jw__set_message(status, JW_UI("Leaf %s is too old for this xylem"), lv);
        } else {
            const char *ov = (status->plan.os >= 0 &&
                              status->plan.os < status->os_count)
                                 ? status->oses[status->plan.os].version
                                 : "";
            jw__set_message(status, JW_UI("xylem %s needs a newer Leaf"), ov);
        }
        break;
    case JW_UPDATE_WHY_NO_SLOT:
        status->status = JW_UPDATE_STATUS_INCOMPATIBLE;
        jw__set_message(status, "%s",
                        JW_UI("This card can't take xylem updates. Flash it again to get them."));
        break;
    case JW_UPDATE_WHY_OS_BUSY:
        status->status = JW_UPDATE_STATUS_INCOMPATIBLE;
        jw__set_message(status, "%s",
                        JW_UI("An xylem update is still on trial. Restart, then check again."));
        break;
    case JW_UPDATE_WHY_OLD_OS:
        status->status = JW_UPDATE_STATUS_INCOMPATIBLE;
        jw__set_message(status, "%s",
                        JW_UI("Update xylem first to reinstall Leaf or go back to an older one"));
        break;
    case JW_UPDATE_WHY_NONE:
    default:
        status->status = JW_UPDATE_STATUS_INCOMPATIBLE;
        jw__set_message(status, "%s", JW_UI("No releases for this device yet"));
        break;
    }
}

int jw_update_select_option(jw_update_status *status, int option_index) {
    if (!status || option_index < 0 || option_index >= status->leaf_count ||
        option_index >= JW_UPDATE_MAX_OPTIONS) {
        if (status) {
            status->status = JW_UPDATE_STATUS_ERROR;
            jw__set_message(status, "%s",
                            JW_UI("Selected update is no longer available"));
        }
        return -1;
    }

    jw_update_plan plan = jw_update_plan_pick(&status->unit,
                                              status->leaves, status->leaf_count,
                                              status->oses, status->os_count,
                                              option_index);
    jw__apply_plan(status, &plan, true, option_index);
    return 0;
}

static const cJSON *jw__find_release_asset(const cJSON *release,
                                           const char *asset_name) {
    const cJSON *assets = cJSON_GetObjectItemCaseSensitive(release, "assets");
    if (!cJSON_IsArray(assets) || !asset_name || !asset_name[0]) {
        return NULL;
    }

    const cJSON *asset = NULL;
    cJSON_ArrayForEach(asset, assets) {
        const char *name = jw__json_string(asset, "name");
        if (name && strcmp(name, asset_name) == 0) {
            return asset;
        }
    }
    return NULL;
}

static const char *jw__release_asset_download_url(const cJSON *asset) {
    const char *url = jw__json_string(asset, "browser_download_url");
    if (jw__https_url_safe(url)) {
        return url;
    }
    return NULL;
}

static int jw__leaf_cmp_desc(const void *pa, const void *pb) {
    const jw_update_leaf *a = (const jw_update_leaf *)pa;
    const jw_update_leaf *b = (const jw_update_leaf *)pb;
    int cmp = jw_update_leaf_version_cmp(b->version, a->version);
    if (cmp != 0) {
        return cmp;
    }
    if (b->build > a->build) {
        return 1;
    }
    if (b->build < a->build) {
        return -1;
    }
    return 0;
}

typedef struct {
    bool is_os;
    const char *url;
    cJSON *releases_json;
    const cJSON *candidates[JW_UPDATE_MAX_FEED_RELEASES];
    bool prerelease[JW_UPDATE_MAX_FEED_RELEASES];
    const char *manifest_urls[JW_UPDATE_MAX_FEED_RELEASES];
    int candidate_count;
    int next;
    bool done;
    bool all_fetched;
} jw__feed_state;

static bool jw__parse_leaf_release(const cJSON *release,
                                   const char *manifest_text,
                                   const char *board,
                                   jw_update_leaf *out) {
    char why[JW_UPDATE_PLAN_WHY_MAX];
    if (jw_update_leaf_manifest(manifest_text, board, out, why, sizeof(why)) !=
        JW_UPDATE_MANIFEST_OK) {
        return false;
    }
    const cJSON *asset = jw__find_release_asset(release, out->file.name);
    const char *url = jw__release_asset_download_url(asset);
    if (!url || !jw__copy_checked(out->file.url, sizeof(out->file.url), url)) {
        return false;
    }
    const char *notes = jw__json_string(release, "html_url");
    if (notes && notes[0] &&
        !jw__copy_checked(out->notes_url, sizeof(out->notes_url), notes)) {
        return false;
    }
    const char *published = jw__json_string(release, "published_at");
    if (published && published[0] &&
        !jw__copy_checked(out->published_at, sizeof(out->published_at), published)) {
        return false;
    }
    return true;
}

static bool jw__parse_os_release(const cJSON *release,
                                 const char *manifest_text,
                                 const char *board,
                                 const char *chain,
                                 bool prerelease,
                                 jw_update_os *out) {
    char why[JW_UPDATE_PLAN_WHY_MAX];
    if (jw_update_os_manifest(manifest_text, board, chain, prerelease, out,
                              why, sizeof(why)) != JW_UPDATE_MANIFEST_OK) {
        return false;
    }
    const cJSON *asset = jw__find_release_asset(release, out->file.name);
    const char *url = jw__release_asset_download_url(asset);
    if (!url || !jw__copy_checked(out->file.url, sizeof(out->file.url), url)) {
        return false;
    }
    char history_result[32];
    history_result[0] = '\0';
    out->spent = out->manifest_sha256[0] &&
                 jw_xylem_update_history(out->manifest_sha256,
                                         history_result, sizeof(history_result)) &&
                 history_result[0] != '\0';
    return true;
}

int jw_update_check_feeds(jw_update_status *status,
                          const char *const *leaf_urls,
                          int leaf_url_count,
                          const char *os_url,
                          jw_update_channel channel,
                          jw_update_check_scope scope) {
    if (!status) {
        return -1;
    }

    jw__clear_plan_state(status);
    status->leaf_count = 0;
    status->os_count = 0;
    status->options_complete = false;
    memset(status->leaves, 0, sizeof(status->leaves));
    memset(status->oses, 0, sizeof(status->oses));
    status->checked_at = time(NULL);

    if (!status->config.board[0]) {
        status->status = JW_UPDATE_STATUS_ERROR;
        jw__set_message(status, "%s", JW_UI("Cannot prepare update state directory"));
        return -1;
    }

    /* Read the running system and installed Leaf on the worker thread because
       the OS script can block briefly. */
    char chain[16];
    jw__read_unit(&status->config, true, channel == JW_UPDATE_CHANNEL_BETA,
                  &status->unit, chain, sizeof(chain));

    const char *resolved_leaf[JW_UPDATE_MAX_LEAF_FEEDS];
    int resolved_leaf_count = 0;
    if (leaf_urls && leaf_url_count > 0) {
        if (leaf_url_count > JW_UPDATE_MAX_LEAF_FEEDS) {
            leaf_url_count = JW_UPDATE_MAX_LEAF_FEEDS;
        }
        for (int i = 0; i < leaf_url_count; i++) {
            resolved_leaf[resolved_leaf_count++] = leaf_urls[i];
        }
    } else {
        const char *leaf_override = getenv("JAWAKA_UPDATE_RELEASES_URL");
        if (leaf_override && leaf_override[0]) {
            resolved_leaf[resolved_leaf_count++] = leaf_override;
        } else if (channel == JW_UPDATE_CHANNEL_BETA) {
            resolved_leaf[resolved_leaf_count++] = JW_UPDATE_RELEASES_URL_BETA;
            resolved_leaf[resolved_leaf_count++] = JW_UPDATE_RELEASES_URL_STABLE;
        } else {
            resolved_leaf[resolved_leaf_count++] = JW_UPDATE_RELEASES_URL_STABLE;
        }
    }

    const char *resolved_os = os_url;
    if (!resolved_os || !resolved_os[0]) {
        const char *os_override = getenv("JAWAKA_UPDATE_OS_RELEASES_URL");
        resolved_os = (os_override && os_override[0]) ? os_override
                                                      : JW_UPDATE_OS_RELEASES_URL;
    }

    char error[256];
    jw__fetcher fetcher;
    if (jw__fetcher_open(&fetcher, status->config.state_dir, error, sizeof(error)) != 0) {
        status->status = JW_UPDATE_STATUS_ERROR;
        jw__set_message(status, "%s",
                        error[0] ? error : JW_UI("Cannot fetch Leaf releases"));
        return -1;
    }

    int feed_count = resolved_leaf_count + 1;
    int os_feed_idx = resolved_leaf_count;
    jw__feed_state feeds[JW_UPDATE_MAX_FEEDS];
    memset(feeds, 0, sizeof(feeds));

    jw__fetch_item lists[JW_UPDATE_MAX_FEEDS];
    memset(lists, 0, sizeof(lists));
    for (int f = 0; f < resolved_leaf_count; f++) {
        feeds[f].is_os = false;
        feeds[f].url = resolved_leaf[f];
        feeds[f].all_fetched = true;
        lists[f].url = resolved_leaf[f];
    }
    feeds[os_feed_idx].is_os = true;
    feeds[os_feed_idx].url = resolved_os;
    feeds[os_feed_idx].all_fetched = true;
    lists[os_feed_idx].url = resolved_os;

    /* Fetch every release list at once on one multi handle. */
    jw__fetcher_run(&fetcher, lists, feed_count, "application/vnd.github+json");

    bool os_feed_failed = false;
    char os_feed_error[256];
    os_feed_error[0] = '\0';

    for (int f = 0; f < resolved_leaf_count; f++) {
        if (!lists[f].ok) {
            jw__set_message(status, "%s",
                            lists[f].error[0] ? lists[f].error
                                              : JW_UI("Cannot fetch Leaf releases"));
            for (int k = 0; k < feed_count; k++) {
                jw__fetch_item_free(&lists[k]);
                cJSON_Delete(feeds[k].releases_json);
            }
            jw__fetcher_close(&fetcher);
            status->status = JW_UPDATE_STATUS_ERROR;
            return -1;
        }
        feeds[f].releases_json = cJSON_Parse(lists[f].data);
        jw__fetch_item_free(&lists[f]);
        if (!cJSON_IsArray(feeds[f].releases_json)) {
            for (int k = 0; k < feed_count; k++) {
                jw__fetch_item_free(&lists[k]);
                cJSON_Delete(feeds[k].releases_json);
            }
            jw__fetcher_close(&fetcher);
            status->status = JW_UPDATE_STATUS_ERROR;
            jw__set_message(status, "%s",
                            JW_UI("Leaf releases response was not a JSON array"));
            return -1;
        }
    }

    if (!lists[os_feed_idx].ok) {
        os_feed_failed = true;
        snprintf(os_feed_error, sizeof(os_feed_error), "%s",
                 lists[os_feed_idx].error[0] ? lists[os_feed_idx].error
                                             : JW_UI("Cannot fetch xylem releases"));
        jw__fetch_item_free(&lists[os_feed_idx]);
        feeds[os_feed_idx].done = true;
    } else {
        feeds[os_feed_idx].releases_json = cJSON_Parse(lists[os_feed_idx].data);
        jw__fetch_item_free(&lists[os_feed_idx]);
        if (!cJSON_IsArray(feeds[os_feed_idx].releases_json)) {
            cJSON_Delete(feeds[os_feed_idx].releases_json);
            feeds[os_feed_idx].releases_json = NULL;
            os_feed_failed = true;
            snprintf(os_feed_error, sizeof(os_feed_error), "%s",
                     JW_UI("xylem releases response was not a JSON array"));
            feeds[os_feed_idx].done = true;
        }
    }

    for (int f = 0; f < feed_count; f++) {
        if (!feeds[f].releases_json) {
            feeds[f].done = true;
            continue;
        }
        const char *asset_name = feeds[f].is_os ? JW_UPDATE_OS_MANIFEST_ASSET
                                                : JW_UPDATE_LEAF_MANIFEST_ASSET;
        const cJSON *release = NULL;
        cJSON_ArrayForEach(release, feeds[f].releases_json) {
            if (feeds[f].candidate_count >= JW_UPDATE_MAX_FEED_RELEASES) {
                break;
            }
            if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(release, "draft"))) {
                continue;
            }
            bool pre = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(release, "prerelease"));
            if (!feeds[f].is_os && pre) {
                continue;
            }
            const cJSON *manifest_asset = jw__find_release_asset(release, asset_name);
            const char *manifest_url = jw__release_asset_download_url(manifest_asset);
            if (!manifest_url) {
                continue;
            }
            int idx = feeds[f].candidate_count++;
            feeds[f].candidates[idx] = release;
            feeds[f].prerelease[idx] = pre;
            feeds[f].manifest_urls[idx] = manifest_url;
        }
        if (feeds[f].candidate_count == 0) {
            feeds[f].done = true;
        }
    }

    bool leaf_manifest_failed = false;
    char leaf_manifest_error[256];
    leaf_manifest_error[0] = '\0';
    bool os_manifest_failed = false;
    char os_manifest_error[256];
    os_manifest_error[0] = '\0';

    jw_update_leaf raw_leaves[JW_UPDATE_MAX_LEAF_FEEDS * JW_UPDATE_MAX_FEED_RELEASES];
    int raw_leaf_count = 0;
    jw_update_os raw_oses[JW_UPDATE_MAX_FEED_RELEASES];
    int raw_os_count = 0;

    for (;;) {
        jw__fetch_item batch[JW_UPDATE_MAX_FEEDS * JW_UPDATE_MAX_FEED_RELEASES];
        int batch_feed[JW_UPDATE_MAX_FEEDS * JW_UPDATE_MAX_FEED_RELEASES];
        int batch_cand[JW_UPDATE_MAX_FEEDS * JW_UPDATE_MAX_FEED_RELEASES];
        int batch_count = 0;

        for (int f = 0; f < feed_count; f++) {
            if (feeds[f].done) {
                continue;
            }
            int remaining = feeds[f].candidate_count - feeds[f].next;
            int take = (scope == JW_UPDATE_SCOPE_ALL || remaining <= JW_UPDATE_MANIFEST_BATCH)
                           ? remaining
                           : JW_UPDATE_MANIFEST_BATCH;
            for (int k = 0; k < take; k++) {
                int cidx = feeds[f].next + k;
                memset(&batch[batch_count], 0, sizeof(batch[batch_count]));
                batch[batch_count].url = feeds[f].manifest_urls[cidx];
                batch_feed[batch_count] = f;
                batch_cand[batch_count] = cidx;
                batch_count++;
            }
            feeds[f].next += take;
        }

        if (batch_count == 0) {
            break;
        }

        jw__fetcher_run(&fetcher, batch, batch_count, "application/octet-stream");

        bool feed_hit[JW_UPDATE_MAX_FEEDS];
        memset(feed_hit, 0, sizeof(feed_hit));

        for (int i = 0; i < batch_count; i++) {
            int f = batch_feed[i];
            int cidx = batch_cand[i];
            if (!batch[i].ok) {
                feeds[f].all_fetched = false;
                if (feeds[f].is_os) {
                    if (!os_manifest_failed) {
                        os_manifest_failed = true;
                        snprintf(os_manifest_error, sizeof(os_manifest_error), "%s",
                                 batch[i].error[0] ? batch[i].error
                                                   : JW_UI("Cannot fetch release manifest"));
                    }
                } else if (!leaf_manifest_failed) {
                    leaf_manifest_failed = true;
                    snprintf(leaf_manifest_error, sizeof(leaf_manifest_error), "%s",
                             batch[i].error[0] ? batch[i].error
                                               : JW_UI("Cannot fetch release manifest"));
                }
                jw__fetch_item_free(&batch[i]);
                continue;
            }
            if (feeds[f].is_os) {
                jw_update_os parsed;
                memset(&parsed, 0, sizeof(parsed));
                if (jw__parse_os_release(feeds[f].candidates[cidx], batch[i].data,
                                         status->config.board, chain,
                                         feeds[f].prerelease[cidx], &parsed)) {
                    if (raw_os_count < JW_UPDATE_MAX_OPTIONS) {
                        raw_oses[raw_os_count++] = parsed;
                    }
                    feed_hit[f] = true;
                }
            } else {
                jw_update_leaf parsed;
                memset(&parsed, 0, sizeof(parsed));
                if (jw__parse_leaf_release(feeds[f].candidates[cidx], batch[i].data,
                                           status->config.board, &parsed)) {
                    if (raw_leaf_count <
                        (int)(sizeof(raw_leaves) / sizeof(raw_leaves[0]))) {
                        raw_leaves[raw_leaf_count++] = parsed;
                    }
                    feed_hit[f] = true;
                }
            }
            jw__fetch_item_free(&batch[i]);
        }

        for (int f = 0; f < feed_count; f++) {
            if (feeds[f].done) {
                continue;
            }
            if (feeds[f].next >= feeds[f].candidate_count ||
                (scope == JW_UPDATE_SCOPE_LATEST && feed_hit[f])) {
                feeds[f].done = true;
            }
        }
    }

    bool leaf_complete = true;
    for (int f = 0; f < resolved_leaf_count; f++) {
        if (!feeds[f].all_fetched || feeds[f].next < feeds[f].candidate_count) {
            leaf_complete = false;
        }
    }
    status->options_complete = leaf_complete;

    for (int f = 0; f < feed_count; f++) {
        cJSON_Delete(feeds[f].releases_json);
    }
    jw__fetcher_close(&fetcher);

    if (raw_leaf_count == 0 && leaf_manifest_failed) {
        status->status = JW_UPDATE_STATUS_ERROR;
        jw__set_message(status, "%s", leaf_manifest_error);
        return -1;
    }
    if (!os_feed_failed && raw_os_count == 0 && os_manifest_failed) {
        os_feed_failed = true;
        snprintf(os_feed_error, sizeof(os_feed_error), "%s", os_manifest_error);
    }

    if (raw_leaf_count > 1) {
        qsort(raw_leaves, (size_t)raw_leaf_count, sizeof(raw_leaves[0]),
              jw__leaf_cmp_desc);
    }
    for (int i = 0; i < raw_leaf_count && status->leaf_count < JW_UPDATE_MAX_OPTIONS; i++) {
        if (status->leaf_count > 0) {
            const jw_update_leaf *prev = &status->leaves[status->leaf_count - 1];
            if (jw_update_leaf_version_cmp(prev->version, raw_leaves[i].version) == 0 &&
                prev->build == raw_leaves[i].build) {
                continue;
            }
        }
        status->leaves[status->leaf_count++] = raw_leaves[i];
    }

    for (int i = 0; i < raw_os_count && status->os_count < JW_UPDATE_MAX_OPTIONS; i++) {
        status->oses[status->os_count++] = raw_oses[i];
    }

    jw_update_plan plan = jw_update_plan_latest(&status->unit,
                                                status->leaves, status->leaf_count,
                                                status->oses, status->os_count);

    /* When only the OS feed failed, continue if a Leaf alone can be offered;
       otherwise report that feed's error instead of masking it as up-to-date
       or incompatible. */
    if (os_feed_failed && plan.what != JW_UPDATE_LEAF) {
        status->status = JW_UPDATE_STATUS_ERROR;
        jw__set_message(status, "%s",
                        os_feed_error[0] ? os_feed_error
                                         : JW_UI("Cannot fetch xylem releases"));
        return -1;
    }

    jw__apply_plan(status, &plan, false, -1);
    return 0;
}

int jw_update_check_github(jw_update_status *status,
                           jw_update_channel channel,
                           jw_update_check_scope scope) {
    return jw_update_check_feeds(status, NULL, 0, NULL, channel, scope);
}

void jw_update_download_job_init(jw_update_download_job *job) {
    if (!job) {
        return;
    }
    memset(job, 0, sizeof(*job));
    atomic_init(&job->cancel, false);
    atomic_init(&job->done, false);
}

static bool jw__plan_files(const jw_update_status *status,
                           const jw_update_file *out[2],
                           int *out_count) {
    *out_count = 0;
    if (!status) {
        return false;
    }
    const jw_update_plan *p = &status->plan;
    if (p->what == JW_UPDATE_LEAF || p->what == JW_UPDATE_BOTH) {
        if (p->leaf < 0 || p->leaf >= status->leaf_count) {
            return false;
        }
        out[(*out_count)++] = &status->leaves[p->leaf].file;
    }
    if (p->what == JW_UPDATE_OS || p->what == JW_UPDATE_BOTH) {
        if (p->os < 0 || p->os >= status->os_count) {
            return false;
        }
        out[(*out_count)++] = &status->oses[p->os].file;
    }
    return *out_count > 0;
}

static void jw__update_download_progress(jw_update_status *status,
                                         const jw_update_download_job *job) {
    if (!status || !job || !job->active) {
        return;
    }

    long long received = 0;
    for (int i = 0; i < job->file_count; i++) {
        struct stat st;
        if (stat(job->files[i].out_path, &st) == 0 && S_ISREG(st.st_mode) &&
            st.st_size > 0) {
            received += st.st_size;
        } else if (stat(job->files[i].part_path, &st) == 0 && S_ISREG(st.st_mode) &&
                   st.st_size > 0) {
            received += st.st_size;
        }
    }
    if (job->total_size > 0 && received > job->total_size) {
        received = job->total_size;
    }

    status->download_received = received;
    status->download_total = job->total_size;
    if (status->download_total > 0) {
        long long percent = (status->download_received * 100LL) /
                            status->download_total;
        if (percent < 0) percent = 0;
        if (percent > 99) percent = 99;
        status->download_percent = (int)percent;
    } else {
        status->download_percent = -1;
    }
}

/* The file's SHA-256 against `want`: JW__DL_OK, _HASH_MISMATCH, _HASH_IO or
   _CANCELLED. In pieces, so that a cancel doesn't wait for 350 MB. */
static int jw__check_sha256(const char *path, const char *want, atomic_bool *cancel) {
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        return JW__DL_HASH_IO;
    }
    jw_sha256_ctx ctx;
    jw_sha256_init(&ctx);
    unsigned char buf[32768];
    size_t got;
    while ((got = fread(buf, 1, sizeof(buf), fp)) > 0) {
        if (atomic_load_explicit(cancel, memory_order_relaxed)) {
            fclose(fp);
            return JW__DL_CANCELLED;
        }
        jw_sha256_update(&ctx, buf, got);
    }
    bool failed = ferror(fp) != 0;
    fclose(fp);
    if (failed) {
        return JW__DL_HASH_IO;
    }
    char actual[JW_UPDATE_PLAN_SHA_MAX];
    jw_sha256_final_hex(&ctx, actual);
    return jw__ascii_equal_ci(actual, want) ? JW__DL_OK : JW__DL_HASH_MISMATCH;
}

static bool jw__sync_file(const char *path) {
    int fd = open(path, O_RDWR);
    if (fd < 0) {
        return false;
    }
    bool ok = fsync(fd) == 0;
    close(fd);
    return ok;
}

/* One file, whole and checked under its name in downloads, or not there. */
static int jw__download_one(const jw_update_download_file *f, atomic_bool *cancel) {
    struct stat st;
    if (stat(f->out_path, &st) == 0 && S_ISREG(st.st_mode) && st.st_size == f->size) {
        int rc = jw__check_sha256(f->out_path, f->sha256, cancel);
        if (rc == JW__DL_OK || rc == JW__DL_CANCELLED) {
            return rc;
        }
    }
    unlink(f->out_path);
    unlink(f->part_path);

    char err[256];
    int rc = JW__DL_OK;
    if (jw__download_to_path(f->url, f->part_path, "application/octet-stream", 0,
                             cancel, err, sizeof(err)) != 0) {
        if (atomic_load_explicit(cancel, memory_order_relaxed)) {
            rc = JW__DL_CANCELLED;
        } else {
            jw_log_warn("update: %s: %s", f->name, err[0] ? err : "download failed");
            rc = JW__DL_FETCH;
        }
    } else if (stat(f->part_path, &st) != 0 || st.st_size != f->size) {
        rc = JW__DL_SIZE;
    } else {
        rc = jw__check_sha256(f->part_path, f->sha256, cancel);
        if (rc == JW__DL_OK && !jw__sync_file(f->part_path)) {
            rc = JW__DL_SYNC;
        }
        if (rc == JW__DL_OK && rename(f->part_path, f->out_path) != 0) {
            rc = JW__DL_RENAME;
        }
    }
    if (rc != JW__DL_OK) {
        unlink(f->part_path);
    }
    return rc;
}

static void *jw__download_worker(void *arg) {
    jw_update_download_job *job = (jw_update_download_job *)arg;
    int rc = JW__DL_OK;
    for (int i = 0; i < job->file_count && rc == JW__DL_OK; i++) {
        rc = atomic_load_explicit(&job->cancel, memory_order_relaxed)
                 ? JW__DL_CANCELLED
                 : jw__download_one(&job->files[i], &job->cancel);
    }
    job->result = rc;
    atomic_store_explicit(&job->done, true, memory_order_release);
    return NULL;
}

/* The worker is done and joined: its result into the status. */
static void jw__finish_download_job(jw_update_status *status,
                                    jw_update_download_job *job) {
    bool cancelled = job->cancelling;
    jw__update_download_progress(status, job);
    job->active = false;
    job->cancelling = false;
    status->download_active = false;
    if (cancelled) {
        return;   /* said when it was asked for */
    }

    if (job->result == JW__DL_OK) {
        status->downloaded = true;
        status->download_total = job->total_size;
        status->download_received = job->total_size;
        status->download_percent = job->total_size > 0 ? 100 : -1;
        status->status = JW_UPDATE_STATUS_DOWNLOADED;
        jw__set_message(status, "%s", JW_UI("Update downloaded and checked"));
        return;
    }

    status->downloaded = false;
    status->status = JW_UPDATE_STATUS_ERROR;
    switch (job->result) {
    case JW__DL_SIZE:
        jw__set_message(status, "%s",
                        JW_UI("Downloaded update size does not match metadata"));
        break;
    case JW__DL_HASH_IO:
        jw__set_message(status, "%s", JW_UI("Cannot verify update artifact"));
        break;
    case JW__DL_HASH_MISMATCH:
        jw__set_message(status, "%s",
                        JW_UI("Downloaded update SHA-256 does not match metadata"));
        break;
    case JW__DL_SYNC:
    case JW__DL_RENAME:
        jw__set_message(status, "%s", JW_UI("Cannot move update download into place"));
        break;
    default:
        jw__set_message(status, "%s", JW_UI("Update download failed"));
        break;
    }
}

int jw_update_download_start(jw_update_status *status,
                             jw_update_download_job *job) {
    if (!status || !job) {
        return -1;
    }
    if (job->active) {
        jw__update_download_progress(status, job);
        jw__set_message(status, "%s", JW_UI("Update download already in progress"));
        return 0;
    }
    if (status->install_armed || status->status == JW_UPDATE_STATUS_ARMED) {
        jw__set_message(status, "%s", JW_UI("Restart to finish installing"));
        return -1;
    }

    const jw_update_file *plan_files[2];
    int file_count = 0;
    if (!jw__plan_files(status, plan_files, &file_count)) {
        status->status = JW_UPDATE_STATUS_ERROR;
        jw__set_message(status, "%s", JW_UI("No downloadable update artifact is selected"));
        return -1;
    }

    long long total_size = 0;
    for (int i = 0; i < file_count; i++) {
        if (!jw__https_url_safe(plan_files[i]->url) ||
            !jw__filename_safe(plan_files[i]->name) ||
            !jw__sha256_looks_valid(plan_files[i]->sha256) ||
            plan_files[i]->size <= 0) {
            status->status = JW_UPDATE_STATUS_ERROR;
            jw__set_message(status, "%s",
                            JW_UI("No downloadable update artifact is selected"));
            return -1;
        }
        total_size += plan_files[i]->size;
    }

    status->downloaded = false;
    status->download_active = false;
    status->download_received = 0;
    status->download_total = total_size;
    status->download_percent = total_size > 0 ? 0 : -1;
    jw__clear_install_preflight(status);

    jw_update_stage_paths paths = jw__stage_paths(&status->config);
    char downloads_dir[JW_UPDATE_PATH_MAX];
    if (!jw_update_downloads_dir(&paths, downloads_dir, sizeof(downloads_dir))) {
        status->status = JW_UPDATE_STATUS_ERROR;
        jw__set_message(status, "%s", JW_UI("Cannot prepare update download directory"));
        return -1;
    }

    jw_update_download_file files[2];
    memset(files, 0, sizeof(files));
    const char *keep[2] = { NULL, NULL };
    for (int i = 0; i < file_count; i++) {
        if (!jw__copy_checked(files[i].name, sizeof(files[i].name),
                              plan_files[i]->name) ||
            !jw__copy_checked(files[i].url, sizeof(files[i].url),
                              plan_files[i]->url) ||
            !jw__copy_checked(files[i].sha256, sizeof(files[i].sha256),
                              plan_files[i]->sha256) ||
            !jw__join_path(files[i].out_path, sizeof(files[i].out_path),
                           downloads_dir, plan_files[i]->name)) {
            status->status = JW_UPDATE_STATUS_ERROR;
            jw__set_message(status, "%s", JW_UI("Update download path is too long"));
            return -1;
        }
        int needed = snprintf(files[i].part_path, sizeof(files[i].part_path),
                              "%s/.%s.part", downloads_dir, plan_files[i]->name);
        if (needed < 0 || (size_t)needed >= sizeof(files[i].part_path)) {
            status->status = JW_UPDATE_STATUS_ERROR;
            jw__set_message(status, "%s", JW_UI("Update temporary path is too long"));
            return -1;
        }
        files[i].size = plan_files[i]->size;
        keep[i] = files[i].name;
    }

    /* Drop earlier downloads and cut-off parts before checking room so the new
       plan doesn't fail against space held by old files. */
    jw_update_downloads_prune(&paths, keep, file_count);

    long long required = jw_update_plan_room(&status->plan,
                                             status->leaves, status->oses);
    for (int i = 0; i < file_count; i++) {
        struct stat st;
        if (stat(files[i].out_path, &st) == 0 && S_ISREG(st.st_mode) &&
            st.st_size == files[i].size) {
            required -= files[i].size;
        }
    }
    if (required < 0) {
        required = 0;
    }

    if (required > 0) {
        struct statvfs fs;
        if (statvfs(downloads_dir, &fs) == 0) {
            long long available = (long long)fs.f_bavail * (long long)fs.f_frsize;
            if (available < required) {
                status->status = JW_UPDATE_STATUS_ERROR;
                jw__set_message(status, "%s",
                                JW_UI("Not enough free space for update download"));
                return -1;
            }
        }
    }

    job->file_count = file_count;
    job->total_size = total_size;
    memcpy(job->files, files, sizeof(job->files));
    job->result = JW__DL_OK;
    job->cancelling = false;
    atomic_store_explicit(&job->cancel, false, memory_order_relaxed);
    atomic_store_explicit(&job->done, false, memory_order_relaxed);
    if (pthread_create(&job->thread, NULL, jw__download_worker, job) != 0) {
        status->status = JW_UPDATE_STATUS_ERROR;
        jw__set_message(status, "%s", JW_UI("Cannot start update download"));
        return -1;
    }
    job->active = true;

    status->status = JW_UPDATE_STATUS_DOWNLOADING;
    status->download_active = true;
    jw__update_download_progress(status, job);
    jw__set_message(status, "%s", JW_UI("Downloading the update"));
    return 0;
}

void jw_update_download_poll(jw_update_status *status,
                             jw_update_download_job *job) {
    if (!status || !job || !job->active) {
        return;
    }
    if (!atomic_load_explicit(&job->done, memory_order_acquire)) {
        if (!job->cancelling) {
            jw__update_download_progress(status, job);
        }
        return;
    }
    pthread_join(job->thread, NULL);
    jw__finish_download_job(status, job);
}

int jw_update_download_cancel(jw_update_status *status,
                              jw_update_download_job *job) {
    if (!status || !job || !job->active || job->cancelling) {
        if (status && !(job && job->cancelling)) {
            jw__set_message(status, "%s", JW_UI("No update download is active"));
        }
        return -1;
    }
    atomic_store_explicit(&job->cancel, true, memory_order_relaxed);
    job->cancelling = true;
    status->download_active = false;
    status->downloaded = false;
    status->status = JW_UPDATE_STATUS_CANCELLED;
    jw__set_message(status, "%s", JW_UI("Update download cancelled"));
    return 0;
}

void jw_update_download_job_wait(jw_update_download_job *job) {
    if (!job || !job->active) {
        return;
    }
    atomic_store_explicit(&job->cancel, true, memory_order_relaxed);
    pthread_join(job->thread, NULL);
    job->active = false;
    job->cancelling = false;
}

static void *jw__update_check_worker(void *arg) {
    jw_update_check_job *job = (jw_update_check_job *)arg;
    job->result = jw_update_check_github(&job->scratch, job->channel, job->scope);
    atomic_store_explicit(&job->done, true, memory_order_release);
    return NULL;
}

/* Hand a finished job's result to the live status. A routine check replaces the
   whole status. A release-list load only swaps in the lists and re-maps the
   active plan's indices, so the selected candidate and any download stay. */
static void jw__finish_check_job(jw_update_status *status,
                                 const jw_update_check_job *job) {
    if (job->scope == JW_UPDATE_SCOPE_LATEST) {
        *status = job->scratch;
        status->options_loading = false;
        return;
    }

    status->options_loading = false;
    if (job->result != 0) {
        status->options_complete = false;
        jw__set_message(status, "%s", job->scratch.message);
        return;
    }

    bool had_leaf = status->plan.leaf >= 0 && status->plan.leaf < status->leaf_count;
    jw_update_leaf prev_leaf;
    memset(&prev_leaf, 0, sizeof(prev_leaf));
    if (had_leaf) {
        prev_leaf = status->leaves[status->plan.leaf];
    }

    bool had_os = status->plan.os >= 0 && status->plan.os < status->os_count;
    jw_update_os prev_os;
    memset(&prev_os, 0, sizeof(prev_os));
    if (had_os) {
        prev_os = status->oses[status->plan.os];
    }
    bool had_selected = status->selected_option >= 0;

    status->unit = job->scratch.unit;
    memcpy(status->leaves, job->scratch.leaves, sizeof(status->leaves));
    status->leaf_count = job->scratch.leaf_count;
    memcpy(status->oses, job->scratch.oses, sizeof(status->oses));
    status->os_count = job->scratch.os_count;
    status->options_complete = job->scratch.options_complete;
    if (!status->options_complete) {
        jw__set_message(status, "%s", JW_UI("Some releases could not be loaded"));
    }

    status->plan.leaf = -1;
    status->selected_option = -1;
    if (had_leaf) {
        for (int i = 0; i < status->leaf_count; i++) {
            if (jw_update_leaf_version_cmp(status->leaves[i].version,
                                           prev_leaf.version) == 0 &&
                status->leaves[i].build == prev_leaf.build &&
                strcmp(status->leaves[i].file.name, prev_leaf.file.name) == 0) {
                status->plan.leaf = i;
                if (had_selected) {
                    status->selected_option = i;
                }
                break;
            }
        }
    }

    status->plan.os = -1;
    if (had_os) {
        for (int i = 0; i < status->os_count; i++) {
            if (strcmp(status->oses[i].manifest_sha256,
                       prev_os.manifest_sha256) == 0 &&
                strcmp(status->oses[i].file.name, prev_os.file.name) == 0) {
                status->plan.os = i;
                break;
            }
        }
    }
}

void jw_update_check_job_init(jw_update_check_job *job) {
    if (!job) {
        return;
    }
    memset(job, 0, sizeof(*job));
    atomic_init(&job->done, false);
}

int jw_update_check_start(jw_update_status *status,
                          jw_update_check_job *job,
                          jw_update_channel channel,
                          jw_update_check_scope scope) {
    if (!status || !job) {
        return -1;
    }
    if (job->active) {
        /* One job at a time. A release-list load asked for during a routine check
           runs once that check lands, against the same channel, so the picker is
           not left waiting on a request that was dropped. */
        if (scope == JW_UPDATE_SCOPE_ALL && job->scope == JW_UPDATE_SCOPE_LATEST) {
            job->queued_all = true;
            status->options_loading = true;
        }
        return 0;
    }

    /* Seed the worker's scratch from the live status so fields the check does not
       touch (config, last receipt) are preserved when we copy it back. */
    job->scratch = *status;
    atomic_store_explicit(&job->done, false, memory_order_relaxed);
    job->result = 0;
    job->channel = channel;
    job->scope = scope;
    job->queued_all = false;

    if (pthread_create(&job->thread, NULL, jw__update_check_worker, job) != 0) {
        job->result = jw_update_check_github(&job->scratch, channel, scope);
        jw__finish_check_job(status, job);
        return 0;
    }

    job->active = true;
    if (scope == JW_UPDATE_SCOPE_ALL) {
        status->options_loading = true;
    } else {
        status->status = JW_UPDATE_STATUS_CHECKING;
        /* Until the routine check lands, don't let the picker take the previous
           list as complete: asking for the full list now has to queue behind it. */
        status->options_complete = false;
        jw__set_message(status, "%s", JW_UI("Checking for updates"));
    }
    return 0;
}

void jw_update_check_poll(jw_update_status *status,
                          jw_update_check_job *job) {
    if (!status || !job || !job->active ||
        !atomic_load_explicit(&job->done, memory_order_acquire)) {
        return;
    }
    pthread_join(job->thread, NULL);   /* makes the worker's writes visible */
    jw__finish_check_job(status, job);
    job->active = false;
    atomic_store_explicit(&job->done, false, memory_order_relaxed);

    if (job->queued_all) {
        job->queued_all = false;
        if (!status->options_complete) {
            jw_update_check_start(status, job, job->channel, JW_UPDATE_SCOPE_ALL);
        }
    }
}

void jw_update_check_job_wait(jw_update_check_job *job) {
    if (!job || !job->active) {
        return;
    }
    pthread_join(job->thread, NULL);
    job->active = false;
    job->queued_all = false;
    atomic_store_explicit(&job->done, false, memory_order_relaxed);
}

int jw_update_install_preflight(jw_update_status *status,
                                bool device_idle,
                                int battery_percent,
                                int charging,
                                bool confirm_unknown_battery) {
    if (!status) {
        return -1;
    }

    jw__clear_install_preflight(status);
    status->install_battery_percent = battery_percent;
    status->install_charging = charging;

    /* The downloaded files are already on the card, so exclude their sizes from
       the plan's room requirement. */
    long long required = 0;
    if (status->plan.what != JW_UPDATE_NOTHING) {
        long long room = jw_update_plan_room(&status->plan,
                                             status->leaves, status->oses);
        long long file_sizes = jw__plan_file_sizes(status);
        required = room - file_sizes;
        if (required < 0) {
            required = 0;
        }
    }
    status->install_required_free = required;

    struct statvfs fs;
    if (status->config.card[0] && statvfs(status->config.card, &fs) == 0) {
        status->install_available_free =
            (long long)fs.f_bavail * (long long)fs.f_frsize;
    } else {
        status->install_available_free = -1;
    }

    if (status->install_armed || status->status == JW_UPDATE_STATUS_ARMED) {
        status->install_blocked = true;
        jw__set_install_message(status, "restart_needed",
                                "%s", JW_UI("Restart to finish installing"));
        return 0;
    }

    if (status->download_active) {
        status->install_blocked = true;
        jw__set_install_message(status, "download_active",
                                "%s", JW_UI("Update download is still in progress"));
        return 0;
    }

    const jw_update_file *plan_files[2];
    int file_count = 0;
    if (!status->downloaded || !jw__plan_files(status, plan_files, &file_count)) {
        status->install_blocked = true;
        jw__set_install_message(status, "not_downloaded",
                                "%s", JW_UI("Update artifact has not been downloaded"));
        return 0;
    }

    jw_update_stage_paths paths = jw__stage_paths(&status->config);
    char downloads_dir[JW_UPDATE_PATH_MAX];
    if (!jw_update_downloads_dir(&paths, downloads_dir, sizeof(downloads_dir))) {
        status->install_blocked = true;
        jw__set_install_message(status, "download_missing",
                                "%s", JW_UI("Downloaded update artifact is missing"));
        return 0;
    }
    for (int i = 0; i < file_count; i++) {
        char path[JW_UPDATE_PATH_MAX];
        struct stat st;
        if (!jw__join_path(path, sizeof(path), downloads_dir, plan_files[i]->name) ||
            stat(path, &st) != 0 || !S_ISREG(st.st_mode) ||
            (plan_files[i]->size > 0 && st.st_size != plan_files[i]->size)) {
            status->install_blocked = true;
            jw__set_install_message(status, "download_missing",
                                    "%s", JW_UI("Downloaded update artifact is missing"));
            return 0;
        }
    }

    if (!device_idle) {
        status->install_blocked = true;
        jw__set_install_message(status, "not_idle",
                                "%s", JW_UI("Close running games or apps before installing"));
        return 0;
    }

    if (battery_percent < 0) {
        if (!confirm_unknown_battery) {
            status->install_needs_confirmation = true;
            jw__set_install_message(status, "battery_unknown",
                                    "%s", JW_UI("Battery status is unknown; confirmation required"));
            return 0;
        }
    } else if (battery_percent < JW_UPDATE_MIN_INSTALL_BATTERY_PERCENT &&
               charging != 1) {
        status->install_blocked = true;
        jw__set_install_message(status, "battery_low",
                                JW_UI("Battery must be at least %d%% or charging"),
                                JW_UPDATE_MIN_INSTALL_BATTERY_PERCENT);
        return 0;
    }

    if (required > 0 &&
        status->install_available_free >= 0 &&
        status->install_available_free < required) {
        status->install_blocked = true;
        jw__set_install_message(status, "space_low",
                                "%s", JW_UI("Not enough free space to install update"));
        return 0;
    }

    if (status->install_available_free < 0) {
        status->install_needs_confirmation = true;
        jw__set_install_message(status, "space_unknown",
                                "%s", JW_UI("Free space could not be checked; confirmation required"));
        return 0;
    }

    status->install_ready = true;
    jw__set_install_message(status, "ready", "%s", JW_UI("Update is ready to install"));
    return 0;
}

int jw_update_install(jw_update_status *status) {
    if (!status) {
        return -1;
    }
    if (!status->install_ready || status->plan.what == JW_UPDATE_NOTHING) {
        status->status = JW_UPDATE_STATUS_ERROR;
        jw__set_message(status, "%s", JW_UI("Update is not ready to install"));
        return -1;
    }

    jw_update_staged staged;
    memset(&staged, 0, sizeof(staged));

    if (status->plan.what == JW_UPDATE_LEAF || status->plan.what == JW_UPDATE_BOTH) {
        if (status->plan.leaf < 0 || status->plan.leaf >= status->leaf_count) {
            status->status = JW_UPDATE_STATUS_ERROR;
            jw__set_message(status, "%s", JW_UI("Update is not ready to install"));
            return -1;
        }
        const jw_update_leaf *leaf = &status->leaves[status->plan.leaf];
        staged.leaf = true;
        staged.leaf_build = leaf->build;
        staged.leaf_request = status->plan.leaf_request;
        if (!jw__copy_checked(staged.leaf_file, sizeof(staged.leaf_file),
                              leaf->file.name) ||
            !jw__copy_checked(staged.leaf_version, sizeof(staged.leaf_version),
                              leaf->version) ||
            !jw__copy_checked(staged.leaf_from, sizeof(staged.leaf_from),
                              status->unit.leaf_version)) {
            status->status = JW_UPDATE_STATUS_ERROR;
            jw__set_message(status, "%s", JW_UI("Update install could not be prepared"));
            return -1;
        }
    }

    if (status->plan.what == JW_UPDATE_OS || status->plan.what == JW_UPDATE_BOTH) {
        if (status->plan.os < 0 || status->plan.os >= status->os_count) {
            status->status = JW_UPDATE_STATUS_ERROR;
            jw__set_message(status, "%s", JW_UI("Update is not ready to install"));
            return -1;
        }
        const jw_update_os *os = &status->oses[status->plan.os];
        staged.os = true;
        if (!jw__copy_checked(staged.os_file, sizeof(staged.os_file),
                              os->file.name) ||
            !jw__copy_checked(staged.os_version, sizeof(staged.os_version),
                              os->version) ||
            !jw__copy_checked(staged.os_build, sizeof(staged.os_build),
                              os->build) ||
            !jw__copy_checked(staged.os_manifest_sha256,
                              sizeof(staged.os_manifest_sha256),
                              os->manifest_sha256) ||
            !jw__copy_checked(staged.os_from, sizeof(staged.os_from),
                              status->unit.os_version)) {
            status->status = JW_UPDATE_STATUS_ERROR;
            jw__set_message(status, "%s", JW_UI("Update install could not be prepared"));
            return -1;
        }
    }

    jw_update_stage_paths paths = jw__stage_paths(&status->config);
    char error[JW_UPDATE_MESSAGE_MAX];
    error[0] = '\0';
    if (jw_update_arm(&paths, &staged, error, sizeof(error)) != 0) {
        status->status = JW_UPDATE_STATUS_ERROR;
        status->install_armed = false;
        jw__set_message(status, "%s",
                        error[0] ? error : JW_UI("Update install could not be prepared"));
        return -1;
    }

    status->status = JW_UPDATE_STATUS_ARMED;
    status->install_armed = true;
    status->install_ready = false;
    status->install_blocked = true;
    status->install_needs_confirmation = false;
    jw__set_install_message(status, "restart_needed", "%s",
                            JW_UI("Restart to finish installing"));
    jw__set_message(status, "%s", JW_UI("Restart to finish installing"));

    if (!jw_update_receipt_read(&paths, &status->last)) {
        memset(&status->last, 0, sizeof(status->last));
        status->last.state = JW_UPDATE_RECEIPT_ARMED;
        status->last.staged = staged;
    }
    jw__format_last_message(&status->last, status->last_message,
                            sizeof(status->last_message));
    return 0;
}

int jw_update_install_undo(jw_update_status *status) {
    if (!status) {
        return -1;
    }
    jw_update_stage_paths paths = jw__stage_paths(&status->config);
    int rc = jw_update_disarm(&paths);
    status->install_armed = false;
    jw__clear_install_preflight(status);
    if (status->downloaded) {
        status->status = JW_UPDATE_STATUS_DOWNLOADED;
        jw__set_message(status, "%s", JW_UI("Update downloaded and checked"));
    } else {
        status->status = JW_UPDATE_STATUS_IDLE;
    }

    memset(&status->last, 0, sizeof(status->last));
    status->last_message[0] = '\0';
    if (jw_update_receipt_read(&paths, &status->last)) {
        jw__format_last_message(&status->last, status->last_message,
                                sizeof(status->last_message));
    }
    return rc;
}

cJSON *jw_update_status_to_json(const jw_update_status *status) {
    cJSON *root = cJSON_CreateObject();
    if (!status) {
        cJSON_AddStringToObject(root, "type", "update-status");
        cJSON_AddStringToObject(root, "state", "error");
        cJSON_AddStringToObject(root, "message", "update status unavailable");
        return root;
    }

    cJSON_AddStringToObject(root, "type", "update-status");
    cJSON_AddStringToObject(root, "state", jw_update_status_name(status->status));
    cJSON_AddStringToObject(root, "platform_id", status->config.board);
    cJSON_AddStringToObject(root, "message", status->message);
    if (status->checked_at > 0) {
        cJSON_AddNumberToObject(root, "checked_at", (double)status->checked_at);
    } else {
        cJSON_AddNullToObject(root, "checked_at");
    }
    cJSON_AddBoolToObject(root, "has_update", status->has_update);

    cJSON *current = cJSON_CreateObject();
    jw__json_add_string_or_null(current, "leaf_version", status->unit.leaf_version);
    jw__json_add_string_or_null(current, "os_version", status->unit.os_version);
    jw__json_add_string_or_null(current, "os_build", status->unit.os_build);
    cJSON_AddBoolToObject(current, "os_takes_files", status->unit.os_takes_files);
    cJSON_AddItemToObject(root, "current", current);

    const jw_update_plan *plan = &status->plan;
    bool has_leaf = plan->what == JW_UPDATE_LEAF || plan->what == JW_UPDATE_BOTH;
    bool has_os = plan->what == JW_UPDATE_OS || plan->what == JW_UPDATE_BOTH;
    int cand_leaf_idx = (plan->leaf >= 0 && plan->leaf < status->leaf_count)
                            ? plan->leaf
                            : ((plan->what == JW_UPDATE_OS && plan->leaf_later &&
                                status->leaf_count > 0)
                                   ? 0
                                   : -1);
    int cand_os_idx = (plan->os >= 0 && plan->os < status->os_count)
                          ? plan->os
                          : -1;
    const jw_update_leaf *cand_leaf =
        cand_leaf_idx >= 0 ? &status->leaves[cand_leaf_idx] : NULL;
    const jw_update_os *cand_os =
        cand_os_idx >= 0 ? &status->oses[cand_os_idx] : NULL;

    const char *relation = "newer";
    if (cand_leaf && (has_leaf || plan->what == JW_UPDATE_NOTHING)) {
        relation = jw__leaf_relation(&status->unit, cand_leaf);
    }

    cJSON *candidate = cJSON_CreateObject();
    cJSON_AddStringToObject(candidate, "what", jw__what_name(plan->what));
    jw__json_add_string_or_null(candidate, "leaf_version",
                                cand_leaf ? cand_leaf->version : NULL);
    jw__json_add_string_or_null(candidate, "os_version",
                                cand_os ? cand_os->version : NULL);
    jw__json_add_string_or_null(candidate, "os_name",
                                cand_os ? cand_os->name : NULL);
    cJSON_AddBoolToObject(candidate, "leaf_later", has_os && plan->leaf_later);
    cJSON_AddStringToObject(candidate, "relation", relation);
    cJSON_AddNumberToObject(candidate, "size", (double)jw__plan_file_sizes(status));
    jw__json_add_string_or_null(candidate, "notes_url",
                                (has_leaf && cand_leaf) ? cand_leaf->notes_url : NULL);
    jw__json_add_string_or_null(candidate, "published_at",
                                (has_leaf && cand_leaf) ? cand_leaf->published_at : NULL);
    cJSON_AddItemToObject(root, "candidate", candidate);

    cJSON_AddNumberToObject(root, "selected_option", status->selected_option);

    cJSON *options = cJSON_CreateArray();
    for (int i = 0; i < status->leaf_count && i < JW_UPDATE_MAX_OPTIONS; i++) {
        const jw_update_leaf *leaf = &status->leaves[i];
        cJSON *item = cJSON_CreateObject();
        cJSON_AddNumberToObject(item, "index", i);
        cJSON_AddBoolToObject(item, "selected", i == status->selected_option);
        cJSON_AddStringToObject(item, "relation",
                                jw__leaf_relation(&status->unit, leaf));
        cJSON_AddStringToObject(item, "version", leaf->version);
        jw__json_add_string_or_null(item, "published_at", leaf->published_at);
        jw__json_add_string_or_null(item, "notes_url", leaf->notes_url);
        cJSON_AddNumberToObject(item, "size", (double)leaf->file.size);
        cJSON_AddItemToArray(options, item);
    }
    cJSON_AddItemToObject(root, "options", options);
    cJSON_AddBoolToObject(root, "options_complete", status->options_complete);
    cJSON_AddBoolToObject(root, "options_loading", status->options_loading);

    cJSON *download = cJSON_CreateObject();
    cJSON_AddBoolToObject(download, "done", status->downloaded);
    cJSON_AddBoolToObject(download, "active", status->download_active);
    cJSON_AddNumberToObject(download, "received", (double)status->download_received);
    cJSON_AddNumberToObject(download, "total", (double)status->download_total);
    if (status->download_percent >= 0) {
        cJSON_AddNumberToObject(download, "percent", status->download_percent);
    } else {
        cJSON_AddNullToObject(download, "percent");
    }
    cJSON_AddItemToObject(root, "download", download);

    cJSON *install = cJSON_CreateObject();
    cJSON_AddBoolToObject(install, "ready", status->install_ready);
    cJSON_AddBoolToObject(install, "blocked", status->install_blocked);
    cJSON_AddBoolToObject(install, "needs_confirmation",
                          status->install_needs_confirmation);
    cJSON_AddBoolToObject(install, "armed", status->install_armed);
    cJSON_AddNumberToObject(install, "battery_percent",
                            status->install_battery_percent);
    cJSON_AddNumberToObject(install, "charging", status->install_charging);
    cJSON_AddNumberToObject(install, "required_free",
                            (double)status->install_required_free);
    cJSON_AddNumberToObject(install, "available_free",
                            (double)status->install_available_free);
    jw__json_add_string_or_null(install, "reason", status->install_reason);
    jw__json_add_string_or_null(install, "message", status->install_message);
    cJSON_AddItemToObject(root, "install", install);

    cJSON *last = cJSON_CreateObject();
    cJSON_AddStringToObject(last, "state",
                            jw_update_receipt_state_name(status->last.state));
    jw__json_add_string_or_null(last, "leaf_version",
                                status->last.staged.leaf
                                    ? status->last.staged.leaf_version
                                    : NULL);
    jw__json_add_string_or_null(last, "os_version",
                                status->last.staged.os
                                    ? status->last.staged.os_version
                                    : NULL);
    jw__json_add_string_or_null(last, "message", status->last_message);
    cJSON_AddItemToObject(root, "last", last);

    return root;
}

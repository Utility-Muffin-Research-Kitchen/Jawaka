#ifndef JW_UPDATE_UPDATE_H
#define JW_UPDATE_UPDATE_H

#include "cJSON.h"
#include "internal/update/update_plan.h"
#include "internal/update/update_stage.h"

#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdatomic.h>
#include <time.h>

#define JW_UPDATE_PLATFORM_ID_MAX 32
#define JW_UPDATE_PATH_MAX 512
#define JW_UPDATE_BOOT_ID_MAX 64
#define JW_UPDATE_MESSAGE_MAX 256
#define JW_UPDATE_INSTALL_REASON_MAX 64
#define JW_UPDATE_MAX_OPTIONS 20

typedef enum {
    JW_UPDATE_STATUS_IDLE = 0,
    JW_UPDATE_STATUS_CHECKING,
    JW_UPDATE_STATUS_AVAILABLE,
    JW_UPDATE_STATUS_UP_TO_DATE,
    JW_UPDATE_STATUS_INCOMPATIBLE,
    JW_UPDATE_STATUS_DOWNLOADING,
    JW_UPDATE_STATUS_DOWNLOADED,
    JW_UPDATE_STATUS_ARMED,
    JW_UPDATE_STATUS_CANCELLED,
    JW_UPDATE_STATUS_ERROR
} jw_update_status_code;

/* Fixed-buffer paths jawakad fills once at start; copied by value with the
   status so the async check worker never holds pointers into live state. */
typedef struct {
    char card[JW_UPDATE_PATH_MAX];
    char state_dir[JW_UPDATE_PATH_MAX];
    char board[JW_UPDATE_PLATFORM_ID_MAX];
    char request[JW_UPDATE_PATH_MAX];
    char boot_id[JW_UPDATE_BOOT_ID_MAX];
} jw_update_config;

typedef struct {
    jw_update_config config;
    jw_update_status_code status;
    bool has_update;
    char message[JW_UPDATE_MESSAGE_MAX];
    time_t checked_at;

    jw_update_unit unit;
    jw_update_leaf leaves[JW_UPDATE_MAX_OPTIONS];
    int leaf_count;
    jw_update_os oses[JW_UPDATE_MAX_OPTIONS];
    int os_count;
    jw_update_plan plan;
    int selected_option;
    /* A routine check stops for each feed once a batch has a release for this
       board, so options may hold only the newest ones until the release picker
       loads the rest. options_complete says every release in the Leaf feeds
       has been looked at; options_loading says a release-list load is under way. */
    bool options_complete;
    bool options_loading;

    bool downloaded;
    bool download_active;
    long long download_received;
    long long download_total;
    int download_percent;

    bool install_ready;
    bool install_blocked;
    bool install_needs_confirmation;
    bool install_armed;
    int install_battery_percent;
    int install_charging;
    long long install_required_free;
    long long install_available_free;
    char install_reason[JW_UPDATE_INSTALL_REASON_MAX];
    char install_message[JW_UPDATE_MESSAGE_MAX];

    jw_update_receipt last;
    char last_message[JW_UPDATE_MESSAGE_MAX];
} jw_update_status;

typedef struct {
    char name[JW_UPDATE_PLAN_NAME_MAX];
    char url[JW_UPDATE_PLAN_URL_MAX];
    char sha256[JW_UPDATE_PLAN_SHA_MAX];
    long long size;
    char out_path[JW_UPDATE_PATH_MAX];
    char part_path[JW_UPDATE_PATH_MAX];
} jw_update_download_file;

/* The download runs on a thread, as the check does. Not in a forked child:
   jawakad has other threads, and a fork that goes on to use curl and TLS can
   find a lock held by a thread that isn't there any more. The worker only
   reads `files` and watches `cancel`; `result` is its answer, valid once `done`
   is set. A cancelled job stays active until the worker has let go. */
typedef struct {
    bool active;
    bool cancelling;
    atomic_bool cancel;
    atomic_bool done;
    pthread_t thread;
    int result;
    int file_count;
    jw_update_download_file files[2];
    long long total_size;
} jw_update_download_job;

/* Update channel: Stable reads Leaf's releases; Beta reads Leaf-beta's and
   Leaf's, so a newer stable release reaches testers too. Both read xylem's. */
typedef enum {
    JW_UPDATE_CHANNEL_STABLE = 0,
    JW_UPDATE_CHANNEL_BETA
} jw_update_channel;

/* How far a GitHub check reads. LATEST fetches manifests five at a time from
   each feed, newest first, and stops for a feed once a batch gave at least one
   release for this board. ALL fetches every manifest in every feed, for the
   release picker. */
typedef enum {
    JW_UPDATE_SCOPE_LATEST = 0,
    JW_UPDATE_SCOPE_ALL
} jw_update_check_scope;

/* Async release check. The GitHub fetch is a blocking libcurl call (up to 15s on
   bad Wi-Fi); running it on the daemon's request path froze the launcher render
   loop, so we thread it. The worker fills `scratch`; the main loop's poll copies
   it back once `done` is atomically published and `pthread_join` completes. */
typedef struct {
    bool active;
    atomic_bool done;
    pthread_t thread;
    int result;
    jw_update_status scratch;
    jw_update_channel channel;
    jw_update_check_scope scope;
    bool queued_all;   /* run an ALL load once the running LATEST check lands */
} jw_update_check_job;

const char *jw_update_status_name(jw_update_status_code status);

bool jw_update_config_init(jw_update_config *out,
                           const char *card,
                           const char *state_dir,
                           const char *board,
                           const char *request,
                           const char *boot_id);

void jw_update_status_init(jw_update_status *status,
                           const jw_update_config *config);

int jw_update_check_github(jw_update_status *status,
                           jw_update_channel channel,
                           jw_update_check_scope scope);

/* jw_update_check_github against explicit GitHub-shaped release list URLs.
   NULL/0 for leaf_urls or NULL for os_url uses the channel or env defaults. */
int jw_update_check_feeds(jw_update_status *status,
                          const char *const *leaf_urls,
                          int leaf_url_count,
                          const char *os_url,
                          jw_update_channel channel,
                          jw_update_check_scope scope);

void jw_update_check_job_init(jw_update_check_job *job);
/* Kick off an async GitHub release check and return immediately; the result
   lands via jw_update_check_poll(). LATEST sets status to CHECKING and replaces
   the candidate when it lands. ALL sets options_loading and only replaces the
   options, keeping the selected candidate and any download. If a job is already
   in flight this is a no-op (returns 0), except that an ALL request during a
   LATEST check is queued to run after it. */
int jw_update_check_start(jw_update_status *status,
                          jw_update_check_job *job,
                          jw_update_channel channel,
                          jw_update_check_scope scope);
void jw_update_check_poll(jw_update_status *status,
                          jw_update_check_job *job);
void jw_update_check_job_wait(jw_update_check_job *job);

int jw_update_select_option(jw_update_status *status, int option_index);

void jw_update_download_job_init(jw_update_download_job *job);
int jw_update_download_start(jw_update_status *status,
                             jw_update_download_job *job);
void jw_update_download_poll(jw_update_status *status,
                             jw_update_download_job *job);
/* Ask the download to stop, and say so at once; the poll ends the job when the
   worker has stopped, within about a second. A file already complete stays. */
int jw_update_download_cancel(jw_update_status *status,
                              jw_update_download_job *job);
/* Stop the download and wait for it: for the daemon's own end. */
void jw_update_download_job_wait(jw_update_download_job *job);

int jw_update_install_preflight(jw_update_status *status,
                                bool device_idle,
                                int battery_percent,
                                int charging,
                                bool confirm_unknown_battery);
int jw_update_install(jw_update_status *status);
int jw_update_install_undo(jw_update_status *status);

cJSON *jw_update_status_to_json(const jw_update_status *status);

#endif /* JW_UPDATE_UPDATE_H */

#include "internal/update/update.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static void jw__usage(FILE *stream) {
    fprintf(stream,
            "Usage: jawaka-update-smoke --state-dir PATH --platform ID [--card PATH]\n"
            "                           [--request PATH] [--boot-id ID]\n"
            "                           [--leaf-url URL ...] [--os-url URL]\n"
            "                           [--beta] [--all] [--pick INDEX]\n"
            "                           [--download] [--install]\n"
            "       jawaka-update-smoke --state-dir PATH --platform ID [--card PATH]\n"
            "                           [--request PATH] [--boot-id ID] --job-scenario\n"
            "\n"
            "--job-scenario drives the async check job the way jawakad does, against\n"
            "the feeds in JAWAKA_UPDATE_RELEASES_URL and JAWAKA_UPDATE_OS_RELEASES_URL,\n"
            "and prints one JSON object.\n");
}

static void jw__wait_for_check_job(jw_update_status *status,
                                   jw_update_check_job *job) {
    for (int i = 0; i < 400 && job->active; i++) {
        struct timespec pause = { 0, 50 * 1000 * 1000 };
        nanosleep(&pause, NULL);
        jw_update_check_poll(status, job);
    }
}

static void jw__wait_for_download_job(jw_update_status *status,
                                      jw_update_download_job *job) {
    for (int i = 0; i < 3000 && job->active; i++) {
        struct timespec pause = { 0, 20 * 1000 * 1000 };
        nanosleep(&pause, NULL);
        jw_update_download_poll(status, job);
    }
}

/* Cancel a download once it has stopped moving halfway. The answer has to be
   there at once, and the worker gone soon after. Returns how long that took in
   milliseconds, -1 when it didn't go as it should. */
static long jw__cancel_download(jw_update_status *status,
                                jw_update_download_job *job) {
    struct timespec tick = { 0, 20 * 1000 * 1000 };
    long long seen = 0;
    for (int still = 0, i = 0; still < 25; i++) {
        if (i >= 1500 || !job->active) {
            return -1;
        }
        nanosleep(&tick, NULL);
        jw_update_download_poll(status, job);
        still = status->download_received > 0 && status->download_received == seen
                    ? still + 1 : 0;
        seen = status->download_received;
    }
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    if (jw_update_download_cancel(status, job) != 0 || status->download_active ||
        status->status != JW_UPDATE_STATUS_CANCELLED) {
        return -1;
    }
    jw__wait_for_download_job(status, job);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    return job->active ? -1
                       : (long)((t1.tv_sec - t0.tv_sec) * 1000 +
                                (t1.tv_nsec - t0.tv_nsec) / 1000000);
}

/* A release-list load asked for during a routine check queues behind it, and a
   later reload keeps the chosen release and its finished download. */
static int jw__run_job_scenario(const jw_update_config *cfg) {
    jw_update_status status;
    jw_update_check_job job;
    jw_update_status_init(&status, cfg);
    jw_update_check_job_init(&job);

    cJSON *out = cJSON_CreateObject();
    jw_update_check_start(&status, &job, JW_UPDATE_CHANNEL_BETA,
                          JW_UPDATE_SCOPE_LATEST);
    cJSON_AddStringToObject(out, "state_while_checking",
                            jw_update_status_name(status.status));
    jw_update_check_start(&status, &job, JW_UPDATE_CHANNEL_BETA,
                          JW_UPDATE_SCOPE_ALL);
    cJSON_AddBoolToObject(out, "loading_after_queue", status.options_loading);
    jw__wait_for_check_job(&status, &job);
    cJSON_AddItemToObject(out, "after_queue", jw_update_status_to_json(&status));

    int pick = status.leaf_count - 1;
    jw_update_select_option(&status, pick);
    status.downloaded = true;   /* as if the chosen release had finished downloading */
    jw_update_check_start(&status, &job, JW_UPDATE_CHANNEL_BETA,
                          JW_UPDATE_SCOPE_ALL);
    cJSON_AddStringToObject(out, "state_while_loading",
                            jw_update_status_name(status.status));
    jw__wait_for_check_job(&status, &job);
    cJSON_AddNumberToObject(out, "picked", pick);
    cJSON_AddItemToObject(out, "after_reload", jw_update_status_to_json(&status));

    /* Reopening the page runs a routine check. Asking for the list during it
       must queue a fresh load, not trust the complete list from before. */
    jw_update_check_start(&status, &job, JW_UPDATE_CHANNEL_BETA,
                          JW_UPDATE_SCOPE_LATEST);
    cJSON_AddBoolToObject(out, "complete_while_rechecking", status.options_complete);
    jw_update_check_start(&status, &job, JW_UPDATE_CHANNEL_BETA,
                          JW_UPDATE_SCOPE_ALL);
    cJSON_AddBoolToObject(out, "loading_after_second_queue", status.options_loading);
    jw__wait_for_check_job(&status, &job);
    cJSON_AddItemToObject(out, "after_recheck", jw_update_status_to_json(&status));
    jw_update_check_job_wait(&job);

    char *printed = cJSON_Print(out);
    cJSON_Delete(out);
    if (!printed) {
        return 1;
    }
    puts(printed);
    free(printed);
    return 0;
}

static bool jw__parse_int(const char *text, int *out) {
    if (!text || !text[0] || !out) {
        return false;
    }
    char *end = NULL;
    long v = strtol(text, &end, 10);
    if (!end || *end != '\0' || v < -1 || v > 1000000L) {
        return false;
    }
    *out = (int)v;
    return true;
}

int main(int argc, char **argv) {
    const char *state_dir = NULL;
    const char *card = NULL;
    const char *platform = NULL;
    const char *request_path = NULL;
    const char *boot_id = NULL;
    const char *leaf_urls[2] = { NULL, NULL };
    int leaf_url_count = 0;
    const char *os_url = NULL;
    jw_update_channel channel = JW_UPDATE_CHANNEL_STABLE;
    jw_update_check_scope scope = JW_UPDATE_SCOPE_LATEST;
    bool has_pick = false;
    int pick_index = -1;
    bool do_download = false;
    bool do_install = false;
    bool do_cancel = false;
    long cancel_ms = -1;
    bool job_scenario = false;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--state-dir") == 0 && i + 1 < argc) {
            state_dir = argv[++i];
        } else if (strcmp(argv[i], "--card") == 0 && i + 1 < argc) {
            card = argv[++i];
        } else if (strcmp(argv[i], "--platform") == 0 && i + 1 < argc) {
            platform = argv[++i];
        } else if (strcmp(argv[i], "--request") == 0 && i + 1 < argc) {
            request_path = argv[++i];
        } else if (strcmp(argv[i], "--boot-id") == 0 && i + 1 < argc) {
            boot_id = argv[++i];
        } else if (strcmp(argv[i], "--leaf-url") == 0 && i + 1 < argc) {
            if (leaf_url_count >= 2) {
                fprintf(stderr, "at most two --leaf-url flags are supported\n");
                return 2;
            }
            leaf_urls[leaf_url_count++] = argv[++i];
        } else if (strcmp(argv[i], "--os-url") == 0 && i + 1 < argc) {
            os_url = argv[++i];
        } else if (strcmp(argv[i], "--beta") == 0) {
            channel = JW_UPDATE_CHANNEL_BETA;
        } else if (strcmp(argv[i], "--all") == 0) {
            scope = JW_UPDATE_SCOPE_ALL;
        } else if (strcmp(argv[i], "--pick") == 0 && i + 1 < argc) {
            if (!jw__parse_int(argv[++i], &pick_index)) {
                jw__usage(stderr);
                return 2;
            }
            has_pick = true;
        } else if (strcmp(argv[i], "--download") == 0) {
            do_download = true;
        } else if (strcmp(argv[i], "--cancel") == 0) {
            do_cancel = true;
        } else if (strcmp(argv[i], "--install") == 0) {
            do_install = true;
        } else if (strcmp(argv[i], "--job-scenario") == 0) {
            job_scenario = true;
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            jw__usage(stdout);
            return 0;
        } else {
            jw__usage(stderr);
            return 2;
        }
    }

    if (!state_dir || !platform) {
        jw__usage(stderr);
        return 2;
    }
    if (!card) {
        card = state_dir;
    }

    jw_update_config cfg;
    if (!jw_update_config_init(&cfg, card, state_dir, platform,
                               request_path, boot_id)) {
        fprintf(stderr, "invalid update configuration paths\n");
        return 2;
    }

    if (job_scenario) {
        if (leaf_url_count > 0 || os_url || has_pick || do_download || do_install) {
            jw__usage(stderr);
            return 2;
        }
        return jw__run_job_scenario(&cfg);
    }

    jw_update_status status;
    jw_update_status_init(&status, &cfg);

    int rc = (leaf_url_count > 0 || os_url)
                 ? jw_update_check_feeds(&status, leaf_urls, leaf_url_count,
                                         os_url, channel, scope)
                 : jw_update_check_github(&status, channel, scope);

    if (rc == 0 && has_pick) {
        rc = jw_update_select_option(&status, pick_index);
    }

    if (rc == 0 && do_cancel) {
        jw_update_download_job dl;
        jw_update_download_job_init(&dl);
        rc = jw_update_download_start(&status, &dl);
        if (rc == 0) {
            cancel_ms = jw__cancel_download(&status, &dl);
            rc = cancel_ms < 0 ? -1 : 0;
        }
        jw_update_download_job_wait(&dl);
    } else if (rc == 0 && do_download) {
        jw_update_download_job dl;
        jw_update_download_job_init(&dl);
        rc = jw_update_download_start(&status, &dl);
        if (rc == 0) {
            jw__wait_for_download_job(&status, &dl);
            if (dl.active) {
                jw_update_download_job_wait(&dl);
                rc = -1;
            } else if (status.status != JW_UPDATE_STATUS_DOWNLOADED) {
                rc = -1;
            }
        }
    }

    if (rc == 0 && do_install) {
        jw_update_install_preflight(&status, true, 80, 1, false);
        rc = jw_update_install(&status);
    }

    cJSON *json = jw_update_status_to_json(&status);
    if (do_cancel) {
        cJSON_AddNumberToObject(json, "cancel_ms", (double)cancel_ms);
    }
    char *printed = cJSON_Print(json);
    cJSON_Delete(json);
    if (!printed) {
        return 1;
    }
    puts(printed);
    free(printed);
    return rc == 0 ? 0 : 1;
}

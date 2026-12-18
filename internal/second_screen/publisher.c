/* The launcher's scenes on their way to jawakad; see publisher.h. */
#include "internal/second_screen/publisher.h"

#include "internal/core/log.h"
#include "internal/ipc/ipc.h"

#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* jawakad answers on the loop that forwards the D-pad, and takes a scene
   without acting on it there: an answer that takes longer than this means it
   is busy with something else, and the scene is offered again. */
#define JW_SECOND_PUBLISHER_TIMEOUT_MS 1000

static struct {
    bool            started;
    pthread_t       thread;
    pthread_mutex_t mu;
    pthread_cond_t  cond;
    char            socket_path[PATH_MAX];
    jw_second_scene offered;     /* the newest scene */
    bool            have_offer;
    unsigned        offer_seq;   /* moves with every new scene */
    unsigned        sent_seq;    /* the scene jawakad has */
    struct timespec settled_at;  /* when the newest one may go */
    bool            stop;
} s_pub = {
    .mu = PTHREAD_MUTEX_INITIALIZER,
};

static struct timespec jw__pub_after_ms(int ms) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    ts.tv_sec += ms / 1000;
    ts.tv_nsec += (long)(ms % 1000) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) {
        ts.tv_sec += 1;
        ts.tv_nsec -= 1000000000L;
    }
    return ts;
}

static bool jw__pub_reached(const struct timespec *when) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return now.tv_sec > when->tv_sec ||
           (now.tv_sec == when->tv_sec && now.tv_nsec >= when->tv_nsec);
}

/* One round trip, outside the lock. */
static bool jw__pub_send(const char *socket_path, const jw_second_scene *scene) {
    cJSON *request = cJSON_CreateObject();
    cJSON *scene_json = jw_second_scene_to_json(scene);
    char *text = NULL;
    if (request && scene_json) {
        cJSON_AddStringToObject(request, "type", "second-screen");
        cJSON_AddItemToObject(request, "scene", scene_json);
        scene_json = NULL;
        text = cJSON_PrintUnformatted(request);
    }
    cJSON_Delete(scene_json);
    cJSON_Delete(request);
    if (!text) {
        return false;
    }
    char *response = NULL;
    size_t response_len = 0;
    bool ok = jw_ipc_request_timeout(socket_path, text, strlen(text), &response,
                                     &response_len, JW_SECOND_PUBLISHER_TIMEOUT_MS) == 0;
    if (ok) {
        cJSON *reply = response ? cJSON_Parse(response) : NULL;
        const cJSON *type = cJSON_GetObjectItemCaseSensitive(reply, "type");
        ok = cJSON_IsString(type) && strcmp(type->valuestring, "ok") == 0;
        cJSON_Delete(reply);
    }
    free(response);
    free(text);
    return ok;
}

static void *jw__pub_thread(void *arg) {
    (void)arg;
    pthread_mutex_lock(&s_pub.mu);
    while (!s_pub.stop) {
        if (!s_pub.have_offer || s_pub.sent_seq == s_pub.offer_seq) {
            pthread_cond_wait(&s_pub.cond, &s_pub.mu);
            continue;
        }
        if (!jw__pub_reached(&s_pub.settled_at)) {
            struct timespec until = s_pub.settled_at;
            (void)pthread_cond_timedwait(&s_pub.cond, &s_pub.mu, &until);
            continue;
        }
        jw_second_scene scene = s_pub.offered;
        unsigned seq = s_pub.offer_seq;
        pthread_mutex_unlock(&s_pub.mu);
        bool ok = jw__pub_send(s_pub.socket_path, &scene);
        pthread_mutex_lock(&s_pub.mu);
        if (ok) {
            s_pub.sent_seq = seq;
        } else if (seq == s_pub.offer_seq) {
            /* Still the newest: again in a while. A newer one has its own
               moment already. */
            s_pub.settled_at = jw__pub_after_ms(JW_SECOND_PUBLISHER_RETRY_MS);
        }
    }
    pthread_mutex_unlock(&s_pub.mu);
    return NULL;
}

void jw_second_publisher_start(const char *socket_path) {
    const char *in_use = getenv("JAWAKA_SECOND_SCREEN");
    if (s_pub.started || !socket_path || !socket_path[0] || !in_use ||
        strcmp(in_use, "1") != 0) {
        return;
    }
    snprintf(s_pub.socket_path, sizeof(s_pub.socket_path), "%s", socket_path);
    /* The waits are on the monotonic clock: setting the time must not hold a
       scene back or send it early. */
    pthread_condattr_t attr;
    if (pthread_condattr_init(&attr) != 0) {
        return;
    }
    (void)pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
    int rc = pthread_cond_init(&s_pub.cond, &attr);
    pthread_condattr_destroy(&attr);
    if (rc != 0) {
        return;
    }
    s_pub.stop = false;
    s_pub.have_offer = false;
    s_pub.offer_seq = 0;
    s_pub.sent_seq = 0;
    if (pthread_create(&s_pub.thread, NULL, jw__pub_thread, NULL) != 0) {
        jw_log_warn("second screen: no thread for its scenes: %s", strerror(errno));
        pthread_cond_destroy(&s_pub.cond);
        return;
    }
    s_pub.started = true;
    jw_log_info("second screen: in use; the launcher describes it");
}

bool jw_second_publisher_active(void) {
    return s_pub.started;
}

void jw_second_publisher_offer_after(const jw_second_scene *scene, int stood_ms) {
    if (!s_pub.started || !scene) {
        return;
    }
    int wait_ms = JW_SECOND_PUBLISHER_SETTLE_MS - (stood_ms > 0 ? stood_ms : 0);
    pthread_mutex_lock(&s_pub.mu);
    if (!s_pub.have_offer || !jw_second_scene_equal(scene, &s_pub.offered)) {
        s_pub.offered = *scene;
        s_pub.have_offer = true;
        s_pub.offer_seq++;
        s_pub.settled_at = jw__pub_after_ms(wait_ms > 0 ? wait_ms : 0);
        pthread_cond_signal(&s_pub.cond);
    }
    pthread_mutex_unlock(&s_pub.mu);
}

void jw_second_publisher_offer(const jw_second_scene *scene) {
    jw_second_publisher_offer_after(scene, 0);
}

void jw_second_publisher_stop(void) {
    if (!s_pub.started) {
        return;
    }
    pthread_mutex_lock(&s_pub.mu);
    s_pub.stop = true;
    pthread_cond_signal(&s_pub.cond);
    pthread_mutex_unlock(&s_pub.mu);
    pthread_join(s_pub.thread, NULL);
    pthread_cond_destroy(&s_pub.cond);
    s_pub.started = false;
}

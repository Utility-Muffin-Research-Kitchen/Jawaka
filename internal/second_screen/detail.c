/* The library's answers for the second screen, read ahead; see detail.h. */
#include "internal/second_screen/detail.h"

#include "internal/core/log.h"

#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    jw_second_detail_key key;
    bool used;
    bool read;          /* `detail` is an answer */
    bool due;           /* to be read, maybe again */
    jw_second_detail detail;
} jw_detail_slot;

static struct {
    bool            started;
    bool            stop;
    pthread_t       thread;
    pthread_mutex_t mu;
    pthread_cond_t  cond;
    char            db_path[PATH_MAX];
    int             generation;
    jw_detail_slot  slots[JW_SECOND_DETAIL_WANTED];   /* as wanted: urgent first */
} s_detail = {
    .mu = PTHREAD_MUTEX_INITIALIZER,
    .cond = PTHREAD_COND_INITIALIZER,
};

static bool jw__detail_same(const jw_second_detail_key *a, const jw_second_detail_key *b) {
    if (a->game_id > 0 || b->game_id > 0) return a->game_id == b->game_id;
    return strcmp(a->system, b->system) == 0;
}

static jw_detail_slot *jw__detail_find(const jw_second_detail_key *key) {
    for (int i = 0; i < JW_SECOND_DETAIL_WANTED; i++) {
        if (s_detail.slots[i].used && jw__detail_same(&s_detail.slots[i].key, key)) {
            return &s_detail.slots[i];
        }
    }
    return NULL;
}

/* One read, outside the lock. An answer the library can't give is an empty
   one: the view does without. */
static void jw__detail_read(const char *db_path, const jw_second_detail_key *key,
                            jw_second_detail *out) {
    memset(out, 0, sizeof(*out));
    if (key->game_id > 0) {
        if (jw_db_get_game_meta(db_path, key->game_id, &out->meta) != 0) {
            memset(&out->meta, 0, sizeof(out->meta));
        }
    } else if (jw_db_read_system_stats(db_path, key->system, &out->stats) != 0) {
        memset(&out->stats, 0, sizeof(out->stats));
    }
}

static void *jw__detail_thread(void *arg) {
    (void)arg;
    pthread_mutex_lock(&s_detail.mu);
    while (!s_detail.stop) {
        jw_detail_slot *next = NULL;
        for (int i = 0; i < JW_SECOND_DETAIL_WANTED && !next; i++) {
            if (s_detail.slots[i].used && s_detail.slots[i].due) next = &s_detail.slots[i];
        }
        if (!next) {
            pthread_cond_wait(&s_detail.cond, &s_detail.mu);
            continue;
        }
        jw_second_detail_key key = next->key;
        int generation = s_detail.generation;
        pthread_mutex_unlock(&s_detail.mu);
        jw_second_detail detail;
        jw__detail_read(s_detail.db_path, &key, &detail);
        pthread_mutex_lock(&s_detail.mu);
        /* It may no longer be wanted, or the library has changed since. */
        jw_detail_slot *slot = jw__detail_find(&key);
        if (slot) {
            slot->detail = detail;
            slot->read = true;
            if (generation == s_detail.generation) slot->due = false;
        }
    }
    pthread_mutex_unlock(&s_detail.mu);
    return NULL;
}

bool jw_second_detail_start(const char *db_path) {
    if (s_detail.started) return true;
    if (!db_path || !db_path[0]) return false;
    snprintf(s_detail.db_path, sizeof(s_detail.db_path), "%s", db_path);
    memset(s_detail.slots, 0, sizeof(s_detail.slots));
    s_detail.stop = false;
    s_detail.started = pthread_create(&s_detail.thread, NULL, jw__detail_thread, NULL) == 0;
    if (!s_detail.started) {
        jw_log_warn("second screen: no thread for its details");
    }
    return s_detail.started;
}

void jw_second_detail_want(const jw_second_detail_key *keys, int count, int generation) {
    if (!s_detail.started) return;
    /* Each once: an answer goes to the first place with its name, and a second
       one would be read for ever. */
    jw_second_detail_key once[JW_SECOND_DETAIL_WANTED];
    int kept = 0;
    for (int i = 0; i < count && kept < JW_SECOND_DETAIL_WANTED; i++) {
        bool again = false;
        for (int j = 0; j < kept && !again; j++) again = jw__detail_same(&once[j], &keys[i]);
        if (!again) once[kept++] = keys[i];
    }
    keys = once;
    count = kept;
    pthread_mutex_lock(&s_detail.mu);
    bool same = generation == s_detail.generation;
    for (int i = 0; same && i < JW_SECOND_DETAIL_WANTED; i++) {
        const jw_detail_slot *slot = &s_detail.slots[i];
        same = i < count ? slot->used && jw__detail_same(&slot->key, &keys[i]) : !slot->used;
    }
    if (!same) {
        static jw_detail_slot old[JW_SECOND_DETAIL_WANTED];   /* under the lock */
        memcpy(old, s_detail.slots, sizeof(old));
        memset(s_detail.slots, 0, sizeof(s_detail.slots));
        for (int i = 0; i < count; i++) {
            jw_detail_slot *slot = &s_detail.slots[i];
            slot->key = keys[i];
            slot->used = true;
            slot->due = true;
            for (int j = 0; j < JW_SECOND_DETAIL_WANTED; j++) {
                if (!old[j].used || !jw__detail_same(&old[j].key, &keys[i])) continue;
                *slot = old[j];
                slot->due = old[j].due || generation != s_detail.generation;
                break;
            }
        }
        s_detail.generation = generation;
        pthread_cond_signal(&s_detail.cond);
    }
    pthread_mutex_unlock(&s_detail.mu);
}

bool jw_second_detail_get(const jw_second_detail_key *key, jw_second_detail *out) {
    if (!s_detail.started || !key) return false;
    pthread_mutex_lock(&s_detail.mu);
    const jw_detail_slot *slot = jw__detail_find(key);
    bool read = slot && slot->read;
    if (read && out) *out = slot->detail;
    pthread_mutex_unlock(&s_detail.mu);
    return read;
}

bool jw_second_detail_pending(const jw_second_detail_key *key) {
    if (!s_detail.started || !key) return false;
    pthread_mutex_lock(&s_detail.mu);
    const jw_detail_slot *slot = jw__detail_find(key);
    bool pending = slot && slot->due;
    pthread_mutex_unlock(&s_detail.mu);
    return pending;
}

void jw_second_detail_stop(void) {
    if (!s_detail.started) return;
    pthread_mutex_lock(&s_detail.mu);
    s_detail.stop = true;
    pthread_cond_signal(&s_detail.cond);
    pthread_mutex_unlock(&s_detail.mu);
    pthread_join(s_detail.thread, NULL);
    s_detail.started = false;
}

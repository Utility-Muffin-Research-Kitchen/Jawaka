/* Who has the second screen (holders.h). */
#include "internal/second_screen/holders.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* What /proc says of a process: its parent, when it started, and whether it
   is only a zombie. False without /proc, or when there is no such process. */
static bool jw__proc_look(pid_t pid, pid_t *parent, unsigned long long *start, bool *zombie) {
#ifdef __linux__
    char path[64], line[1024];
    snprintf(path, sizeof(path), "/proc/%d/stat", (int)pid);
    FILE *file = fopen(path, "r");
    if (!file) {
        return false;
    }
    bool read = fgets(line, sizeof(line), file) != NULL;
    fclose(file);
    /* The name, field 2, may hold spaces and brackets: from its last one on. */
    char *cursor = read ? strrchr(line, ')') : NULL;
    if (!cursor || cursor[1] != ' ' || !cursor[2] || cursor[3] != ' ') {
        return false;
    }
    *zombie = cursor[2] == 'Z' || cursor[2] == 'X';
    cursor += 4;                                    /* field 4: the parent */
    for (int field = 4; field <= 22; field++) {
        char *end = NULL;
        unsigned long long value = strtoull(cursor, &end, 10);
        if (end == cursor) {
            return false;
        }
        if (field == 4) {
            *parent = (pid_t)value;
        } else if (field == 22) {
            *start = value;
            return true;
        }
        cursor = end;
    }
    return false;
#else
    (void)pid; (void)parent; (void)start; (void)zombie;
    return false;
#endif
}

/* Whether `pid` is `ancestor` or descends from it. Up to this daemon and no
   further: what is above it is nobody's to name. */
static bool jw__descends(pid_t pid, pid_t ancestor) {
    pid_t self = getpid();
    if (ancestor <= 1 || ancestor == self) {
        return false;
    }
    for (int step = 0; step < 32 && pid > 1; step++) {
        if (pid == ancestor) {
            return true;
        }
        pid_t parent = 0;
        unsigned long long start = 0;
        bool zombie = false;
        if (pid == self || !jw__proc_look(pid, &parent, &start, &zombie)) {
            return false;
        }
        pid = parent;
    }
    return false;
}

/* Part of the game or app in front: in the process group jawakad gave it, or
   started from it. */
static bool jw__in_front(pid_t pid, pid_t front_child) {
    return front_child > 0 && (getpgid(pid) == front_child || jw__descends(pid, front_child));
}

static bool jw__holder_front(const jw_second_holder *holder, const jw_second_ask *ask) {
    return holder->front_child > 0 && holder->front_child == ask->front_child;
}

static bool jw__front_has_it(const jw_second_holders *holders, const jw_second_ask *ask) {
    if (ask->front_has_it) {
        return true;
    }
    for (int i = 0; i < JW_SECOND_HOLDERS_MAX; i++) {
        if (holders->holders[i].pid > 0 && jw__holder_front(&holders->holders[i], ask)) {
            return true;
        }
    }
    return false;
}

static bool jw__reason_ok(const char *reason) {
    if (!reason || !reason[0] || strlen(reason) >= sizeof(((jw_second_holder *)0)->reason)) {
        return false;
    }
    for (const unsigned char *p = (const unsigned char *)reason; *p; p++) {
        if (*p < 0x20 || *p == 0x7f) {
            return false;
        }
    }
    return true;
}

jw_second_result jw_second_holders_acquire(jw_second_holders *holders,
                                           const jw_second_ask *ask, pid_t pid,
                                           const char *reason) {
    if (pid <= 1 || !jw__reason_ok(reason)) {
        return JW_SECOND_INVALID;
    }
    if (!ask->two) {
        return JW_SECOND_ONE_SCREEN;
    }
    (void)jw_second_holders_reap(holders);

    jw_second_holder *place = NULL;
    bool companion = false;     /* another one that isn't part of what is in front */
    for (int i = 0; i < JW_SECOND_HOLDERS_MAX; i++) {
        jw_second_holder *holder = &holders->holders[i];
        if (holder->pid == pid) {
            place = holder;
        } else if (holder->pid > 0) {
            companion = companion || !jw__holder_front(holder, ask);
        }
    }
    bool front = jw__in_front(pid, ask->front_child);
    if (!front && (jw__front_has_it(holders, ask) || companion)) {
        return JW_SECOND_BUSY;
    }
    if (!place) {
        for (int i = 0; i < JW_SECOND_HOLDERS_MAX && !place; i++) {
            if (holders->holders[i].pid <= 0) {
                place = &holders->holders[i];
            }
        }
        if (!place) {
            return JW_SECOND_FULL;
        }
        pid_t parent = 0;
        bool zombie = false;
        memset(place, 0, sizeof(*place));
        place->pid = pid;
        place->since_ms = ask->now_ms;
        (void)jw__proc_look(pid, &parent, &place->start, &zombie);
    }
    place->front_child = front ? ask->front_child : 0;
    snprintf(place->reason, sizeof(place->reason), "%s", reason);
    return JW_SECOND_OK;
}

bool jw_second_holders_release(jw_second_holders *holders, pid_t pid) {
    for (int i = 0; i < JW_SECOND_HOLDERS_MAX; i++) {
        if (pid > 0 && holders->holders[i].pid == pid) {
            memset(&holders->holders[i], 0, sizeof(holders->holders[i]));
            return true;
        }
    }
    return false;
}

int jw_second_holders_reap(jw_second_holders *holders) {
    int reaped = 0;
    for (int i = 0; i < JW_SECOND_HOLDERS_MAX; i++) {
        jw_second_holder *holder = &holders->holders[i];
        if (holder->pid <= 0) {
            continue;
        }
        bool ended = kill(holder->pid, 0) != 0 && errno == ESRCH;
        pid_t parent = 0;
        unsigned long long start = 0;
        bool zombie = false;
        if (!ended && jw__proc_look(holder->pid, &parent, &start, &zombie)) {
            ended = zombie || (holder->start != 0 && start != holder->start);
        }
        if (ended) {
            memset(holder, 0, sizeof(*holder));
            reaped++;
        }
    }
    return reaped;
}

int jw_second_holders_count(const jw_second_holders *holders) {
    int count = 0;
    for (int i = 0; i < JW_SECOND_HOLDERS_MAX; i++) {
        count += holders->holders[i].pid > 0;
    }
    return count;
}

const char *jw_second_result_code(jw_second_result result) {
    switch (result) {
        case JW_SECOND_OK:         return "ok";
        case JW_SECOND_ONE_SCREEN: return "one-screen";
        case JW_SECOND_BUSY:       return "busy";
        case JW_SECOND_FULL:       return "full";
        case JW_SECOND_NOT_YOURS:  return "not-yours";
        default:                   return "invalid";
    }
}

static const char *jw__result_message(jw_second_result result) {
    switch (result) {
        case JW_SECOND_ONE_SCREEN: return "the display runs on one screen";
        case JW_SECOND_BUSY:       return "another program has the second screen";
        case JW_SECOND_FULL:       return "too many programs ask for the second screen";
        case JW_SECOND_NOT_YOURS:  return "pid is neither the asking process nor one it descends from";
        default:                   return "invalid second-screen request";
    }
}

static cJSON *jw__status(jw_second_holders *holders, const jw_second_ask *ask) {
    (void)jw_second_holders_reap(holders);
    bool front_has_it = jw__front_has_it(holders, ask);
    cJSON *reply = cJSON_CreateObject();
    cJSON_AddStringToObject(reply, "type", "second-screen-status");
    cJSON_AddNumberToObject(reply, "screens", ask->two ? 2 : 1);
    cJSON *list = cJSON_AddArrayToObject(reply, "holders");
    for (int i = 0; i < JW_SECOND_HOLDERS_MAX; i++) {
        const jw_second_holder *holder = &holders->holders[i];
        if (holder->pid <= 0) {
            continue;
        }
        bool front = jw__holder_front(holder, ask);
        cJSON *item = cJSON_CreateObject();
        cJSON_AddNumberToObject(item, "pid", (double)holder->pid);
        cJSON_AddStringToObject(item, "reason", holder->reason);
        cJSON_AddBoolToObject(item, "front", front);
        cJSON_AddBoolToObject(item, "has_it", ask->two && (front || !front_has_it));
        cJSON_AddNumberToObject(item, "age_ms",
                                ask->now_ms > holder->since_ms
                                    ? (double)(ask->now_ms - holder->since_ms) : 0);
        cJSON_AddItemToArray(list, item);
    }
    return reply;
}

cJSON *jw_second_holders_answer(jw_second_holders *holders, const jw_second_ask *ask,
                                pid_t peer, const cJSON *request,
                                jw_second_result *result, pid_t *pid) {
    const cJSON *type = cJSON_GetObjectItemCaseSensitive(request, "type");
    const cJSON *named = cJSON_GetObjectItemCaseSensitive(request, "pid");
    const cJSON *reason = cJSON_GetObjectItemCaseSensitive(request, "reason");
    const char *what = cJSON_IsString(type) ? type->valuestring : "";

    *result = JW_SECOND_OK;
    *pid = peer;
    if (strcmp(what, "second-screen-status") == 0) {
        return jw__status(holders, ask);
    }

    bool acquire = strcmp(what, "second-screen-acquire") == 0;
    if ((!acquire && strcmp(what, "second-screen-release") != 0) || peer <= 1 ||
        (named && (!cJSON_IsNumber(named) || named->valueint <= 1))) {
        *result = JW_SECOND_INVALID;
    } else if (named && !jw__descends(peer, (pid_t)named->valueint)) {
        *result = JW_SECOND_NOT_YOURS;
    } else {
        *pid = named ? (pid_t)named->valueint : peer;
        if (acquire) {
            *result = jw_second_holders_acquire(
                holders, ask, *pid, cJSON_IsString(reason) ? reason->valuestring : NULL);
        } else {
            (void)jw_second_holders_release(holders, *pid);
        }
    }

    cJSON *reply = cJSON_CreateObject();
    if (*result != JW_SECOND_OK) {
        cJSON_AddStringToObject(reply, "type", "error");
        cJSON_AddStringToObject(reply, "code", jw_second_result_code(*result));
        cJSON_AddStringToObject(reply, "message", jw__result_message(*result));
    } else if (acquire) {
        cJSON_AddStringToObject(reply, "type", "second-screen-acquired");
    } else {
        cJSON_AddStringToObject(reply, "type", "ok");
        cJSON_AddStringToObject(reply, "action", "second-screen-release");
    }
    return reply;
}

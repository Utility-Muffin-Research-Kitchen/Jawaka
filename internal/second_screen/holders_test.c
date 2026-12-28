/* Who has the second screen, by asking for it (holders.h). This process
   stands in for jawakad; its children are the programs that ask. */
#include "internal/second_screen/holders.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define CHECK(x) do { \
    if (!(x)) { \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); \
        exit(1); \
    } \
} while (0)

/* A program that does nothing until it is ended, in a group of its own as
   jawakad's children are, or in `group`. */
static pid_t program(pid_t group) {
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        for (;;) pause();
    }
    CHECK(setpgid(pid, group ? group : pid) == 0);
    return pid;
}

static void end(pid_t pid) {
    CHECK(kill(pid, SIGKILL) == 0);
    CHECK(waitpid(pid, NULL, 0) == pid);
}

/* One message from `peer`, with its answer's type, or its code when refused. */
static const char *say(jw_second_holders *holders, const jw_second_ask *ask, pid_t peer,
                       const char *json) {
    static char said[64];
    jw_second_result result;
    pid_t pid = 0;
    cJSON *request = cJSON_Parse(json);
    CHECK(request);
    cJSON *reply = jw_second_holders_answer(holders, ask, peer, request, &result, &pid);
    CHECK(reply);
    const char *type = cJSON_GetObjectItemCaseSensitive(reply, "type")->valuestring;
    const cJSON *code = cJSON_GetObjectItemCaseSensitive(reply, "code");
    CHECK((strcmp(type, "error") == 0) == (result != JW_SECOND_OK));
    CHECK((code != NULL) == (result != JW_SECOND_OK));
    snprintf(said, sizeof(said), "%s", code ? code->valuestring : type);
    cJSON_Delete(reply);
    cJSON_Delete(request);
    return said;
}

/* "reason front has_it" of each holder, as the status says it. */
static const char *status(jw_second_holders *holders, const jw_second_ask *ask) {
    static char said[512];
    jw_second_result result;
    pid_t pid = 0;
    cJSON *request = cJSON_Parse("{\"type\":\"second-screen-status\"}");
    cJSON *reply = jw_second_holders_answer(holders, ask, 0, request, &result, &pid);
    size_t used = (size_t)snprintf(said, sizeof(said), "%d:",
        cJSON_GetObjectItemCaseSensitive(reply, "screens")->valueint);
    const cJSON *item = NULL;
    cJSON_ArrayForEach(item, cJSON_GetObjectItemCaseSensitive(reply, "holders")) {
        used += (size_t)snprintf(said + used, sizeof(said) - used, " %s%s%s",
            cJSON_GetObjectItemCaseSensitive(item, "reason")->valuestring,
            cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(item, "front")) ? "/front" : "",
            cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(item, "has_it")) ? "/has" : "");
    }
    cJSON_Delete(reply);
    cJSON_Delete(request);
    return said;
}

#define ASK(reason) "{\"type\":\"second-screen-acquire\",\"reason\":\"" reason "\"}"
#define GIVE "{\"type\":\"second-screen-release\"}"
#define IS(a, b) CHECK(strcmp((a), (b)) == 0)

int main(void) {
    jw_second_holders holders;
    memset(&holders, 0, sizeof(holders));
    pid_t app = program(0), helper = program(app), browser = program(0), other = program(0);
    jw_second_ask ask = { .two = true, .front_child = app, .now_ms = 1000 };

    /* The app in front asks, asks again, gives it back, and gives it back again. */
    IS(say(&holders, &ask, app, ASK("reader")), "second-screen-acquired");
    IS(say(&holders, &ask, app, ASK("reader")), "second-screen-acquired");
    CHECK(jw_second_holders_count(&holders) == 1);
    IS(status(&holders, &ask), "2: reader/front/has");
    IS(say(&holders, &ask, app, GIVE), "ok");
    CHECK(jw_second_holders_count(&holders) == 0);
    IS(say(&holders, &ask, app, GIVE), "ok");
    IS(status(&holders, &ask), "2:");

    /* Any process of the one in front is in front. */
    IS(say(&holders, &ask, helper, ASK("helper")), "second-screen-acquired");
    IS(say(&holders, &ask, app, ASK("reader")), "second-screen-acquired");
    IS(status(&holders, &ask), "2: helper/front/has reader/front/has");
    IS(say(&holders, &ask, helper, GIVE), "ok");

    /* While it has the panel a companion is refused, and nothing changes. */
    IS(say(&holders, &ask, browser, ASK("browser")), "busy");
    IS(status(&holders, &ask), "2: reader/front/has");
    IS(say(&holders, &ask, app, GIVE), "ok");

    /* Beside a program with one window it isn't; a second companion is. */
    IS(say(&holders, &ask, browser, ASK("browser")), "second-screen-acquired");
    IS(status(&holders, &ask), "2: browser/has");
    IS(say(&holders, &ask, other, ASK("other")), "busy");

    /* The one in front goes before it, and it has the panel again after. */
    IS(say(&holders, &ask, app, ASK("reader")), "second-screen-acquired");
    IS(status(&holders, &ask), "2: browser reader/front/has");
    IS(say(&holders, &ask, browser, ASK("browser")), "busy");
    CHECK(jw_second_holders_count(&holders) == 2);
    IS(say(&holders, &ask, app, GIVE), "ok");
    IS(status(&holders, &ask), "2: browser/has");

    /* The same with one that has it by jawakad's own rule and never asks. */
    ask.front_has_it = true;
    IS(status(&holders, &ask), "2: browser");
    IS(say(&holders, &ask, other, ASK("other")), "busy");
    IS(say(&holders, &ask, app, ASK("ds")), "second-screen-acquired");
    IS(say(&holders, &ask, app, GIVE), "ok");
    ask.front_has_it = false;

    /* In the launcher nothing is in front: a companion as before. */
    ask.front_child = 0;
    IS(status(&holders, &ask), "2: browser/has");
    IS(say(&holders, &ask, browser, GIVE), "ok");
    IS(say(&holders, &ask, other, ASK("other")), "second-screen-acquired");
    IS(say(&holders, &ask, other, GIVE), "ok");

    /* One that asked from the front and lives on when the app has gone from
       there is a companion then. */
    ask.front_child = app;
    IS(say(&holders, &ask, helper, ASK("stays")), "second-screen-acquired");
    ask.front_child = other;
    IS(status(&holders, &ask), "2: stays/has");
    IS(say(&holders, &ask, other, ASK("next")), "second-screen-acquired");
    IS(status(&holders, &ask), "2: stays next/front/has");

    /* A program that ends gives it back, whoever reaps it and when. */
    CHECK(jw_second_holders_reap(&holders) == 0);
    end(other);
    CHECK(jw_second_holders_reap(&holders) == 1);
    IS(status(&holders, &ask), "2: stays/has");
#ifdef __linux__
    CHECK(kill(helper, SIGKILL) == 0);
    siginfo_t info;
    CHECK(waitid(P_PID, (id_t)helper, &info, WEXITED | WNOWAIT) == 0);
    CHECK(jw_second_holders_reap(&holders) == 1);       /* still a zombie */
    CHECK(waitpid(helper, NULL, 0) == helper);
    /* Another process that got the holder's number isn't the holder. */
    ask.front_child = 0;
    IS(say(&holders, &ask, browser, ASK("browser")), "second-screen-acquired");
    for (int i = 0; i < JW_SECOND_HOLDERS_MAX; i++) {
        if (holders.holders[i].pid == browser) {
            CHECK(holders.holders[i].start != 0);
            holders.holders[i].start++;
        }
    }
    CHECK(jw_second_holders_reap(&holders) == 1);
#else
    end(helper);
#endif
    memset(&holders, 0, sizeof(holders));

    /* With the display on one screen the answer is no, whoever asks. */
    ask = (jw_second_ask){ .two = false, .front_child = app, .now_ms = 1000 };
    IS(say(&holders, &ask, app, ASK("reader")), "one-screen");
    IS(say(&holders, &ask, app, GIVE), "ok");
    IS(status(&holders, &ask), "1:");

    /* Nonsense. */
    ask.two = true;
    IS(say(&holders, &ask, app, "{\"type\":\"second-screen-acquire\"}"), "invalid");
    IS(say(&holders, &ask, app, "{\"type\":\"second-screen-acquire\",\"reason\":7}"), "invalid");
    IS(say(&holders, &ask, app, ASK("")), "invalid");
    IS(say(&holders, &ask, app, ASK("a\\nb")), "invalid");
    IS(say(&holders, &ask, app, ASK("0123456789012345678901234567890123456789012345678901234567890123")),
       "invalid");
    IS(say(&holders, &ask, 0, ASK("nobody")), "invalid");
    IS(say(&holders, &ask, app, "{\"type\":\"second-screen-acquire\",\"reason\":\"a\",\"pid\":\"1\"}"),
       "invalid");
    IS(say(&holders, &ask, app, "{\"type\":\"second-screen-acquire\",\"reason\":\"a\",\"pid\":1}"),
       "invalid");
    CHECK(jw_second_holders_count(&holders) == 0);

    /* Every place taken: only by the processes of the one in front. */
    pid_t many[JW_SECOND_HOLDERS_MAX + 1];
    for (int i = 0; i <= JW_SECOND_HOLDERS_MAX; i++) {
        many[i] = program(app);
        IS(say(&holders, &ask, many[i], ASK("many")),
           i < JW_SECOND_HOLDERS_MAX ? "second-screen-acquired" : "full");
    }
    for (int i = 0; i <= JW_SECOND_HOLDERS_MAX; i++) end(many[i]);
    CHECK(jw_second_holders_reap(&holders) == JW_SECOND_HOLDERS_MAX);

    /* For another process: its own, or one it descends from, and never one
       above jawakad, jawakad itself, or a stranger. */
    char named[128];
    snprintf(named, sizeof(named),
             "{\"type\":\"second-screen-acquire\",\"reason\":\"self\",\"pid\":%d}", (int)app);
    IS(say(&holders, &ask, app, named), "second-screen-acquired");
    IS(say(&holders, &ask, browser, named), "not-yours");
    snprintf(named, sizeof(named), "{\"type\":\"second-screen-release\",\"pid\":%d}", (int)app);
    IS(say(&holders, &ask, browser, named), "not-yours");
    CHECK(jw_second_holders_count(&holders) == 1);
    IS(say(&holders, &ask, app, named), "ok");
    CHECK(jw_second_holders_count(&holders) == 0);
    snprintf(named, sizeof(named),
             "{\"type\":\"second-screen-acquire\",\"reason\":\"up\",\"pid\":%d}", (int)getpid());
    IS(say(&holders, &ask, app, named), "not-yours");
    snprintf(named, sizeof(named),
             "{\"type\":\"second-screen-acquire\",\"reason\":\"up\",\"pid\":%d}", (int)getppid());
    if (getppid() > 1) {
        IS(say(&holders, &ask, app, named), "not-yours");
    }
#ifdef __linux__
    /* A launch script (in front) whose tool asks for it, from a session of
       the tool's own: the script holds it, and keeps it when the tool ends. */
    int tell[2];
    CHECK(pipe(tell) == 0);
    pid_t script = fork();
    CHECK(script >= 0);
    if (script == 0) {
        pid_t tool = fork();
        if (tool == 0) {
            setsid();
            for (;;) pause();
        }
        if (write(tell[1], &tool, sizeof(tool)) != (ssize_t)sizeof(tool)) _exit(1);
        waitpid(tool, NULL, 0);
        for (;;) pause();
    }
    pid_t tool = 0;
    CHECK(read(tell[0], &tool, sizeof(tool)) == (ssize_t)sizeof(tool));
    ask.front_child = script;
    snprintf(named, sizeof(named),
             "{\"type\":\"second-screen-acquire\",\"reason\":\"script\",\"pid\":%d}", (int)script);
    IS(say(&holders, &ask, tool, named), "second-screen-acquired");
    CHECK(kill(tool, SIGKILL) == 0);
    usleep(50000);
    CHECK(jw_second_holders_reap(&holders) == 0);
    IS(status(&holders, &ask), "2: script/front/has");
    end(script);
    CHECK(jw_second_holders_reap(&holders) == 1);
#endif

    end(app);
    end(browser);
#ifndef __linux__
    printf("second-screen-holders-test: ok (without /proc: some checks are Linux only)\n");
#else
    printf("second-screen-holders-test: ok\n");
#endif
    return 0;
}

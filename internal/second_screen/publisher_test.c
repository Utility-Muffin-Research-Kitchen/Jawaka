/* The launcher's scenes on their way to jawakad (publisher.c), against a
   stand-in for jawakad's socket. */
#include "internal/second_screen/publisher.h"

#include "internal/ipc/ipc.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define CHECK(x) do { \
    if (!(x)) { \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); \
        exit(1); \
    } \
} while (0)

/* What the stand-in was sent, in order: each scene's title. */
static pthread_mutex_t s_mu = PTHREAD_MUTEX_INITIALIZER;
#define TITLES 32
static char s_titles[TITLES][JW_SECOND_SCENE_TEXT_MAX];
static int s_count;
static int s_refuse;          /* answer this many with an error first */
static int s_slow_ms;         /* take this long over each */
static int s_next_art;        /* how much art the last one named for later */
static volatile int s_stop;

static void nap(int ms) {
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
}

static long long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void *serve(void *arg) {
    jw_ipc_server *server = arg;
    while (!s_stop) {
        jw_ipc_client *client = NULL;
        if (jw_ipc_server_accept(server, &client, 50) != 0) {
            continue;
        }
        char *body = NULL;
        size_t len = 0;
        if (jw_ipc_client_recv(client, &body, &len) == 0 && body) {
            cJSON *root = cJSON_ParseWithLength(body, len);
            const cJSON *type = cJSON_GetObjectItemCaseSensitive(root, "type");
            jw_second_scene scene;
            bool ok = cJSON_IsString(type) && strcmp(type->valuestring, "second-screen") == 0 &&
                      jw_second_scene_from_json(cJSON_GetObjectItemCaseSensitive(root, "scene"),
                                                &scene);
            pthread_mutex_lock(&s_mu);
            int slow_ms = s_slow_ms;
            pthread_mutex_unlock(&s_mu);
            nap(slow_ms);
            pthread_mutex_lock(&s_mu);
            if (ok) s_next_art = scene.next_art_count;
            if (ok && s_refuse > 0) {
                s_refuse--;
                ok = false;
            } else if (ok && s_count < TITLES) {
                snprintf(s_titles[s_count++], sizeof(s_titles[0]), "%s", scene.title);
            }
            pthread_mutex_unlock(&s_mu);
            const char *reply = ok ? "{\"type\":\"ok\"}" : "{\"type\":\"error\"}";
            (void)jw_ipc_client_send(client, reply, strlen(reply));
            cJSON_Delete(root);
        }
        free(body);
        jw_ipc_client_close(client);
    }
    return NULL;
}

static void slow(int ms) {
    pthread_mutex_lock(&s_mu);
    s_slow_ms = ms;
    pthread_mutex_unlock(&s_mu);
}

static int sent(void) {
    pthread_mutex_lock(&s_mu);
    int n = s_count;
    pthread_mutex_unlock(&s_mu);
    return n;
}

static void wait_for(int count) {
    for (int i = 0; i < 400 && sent() < count; i++) {
        nap(10);
    }
    CHECK(sent() == count);
}

/* `next`: how much art the scene names that may be shown after it. */
static void offer_with_next(const char *title, int next) {
    jw_second_scene scene;
    jw_second_scene_init(&scene);
    scene.view = JW_SECOND_VIEW_GAME;
    snprintf(scene.title, sizeof(scene.title), "%s", title);
    for (int i = 0; i < next; i++) {
        snprintf(scene.next_art[i], sizeof(scene.next_art[i]), "/art/%d.png", i);
    }
    scene.next_art_count = next;
    jw_second_publisher_offer(&scene);
}

static void offer(const char *title) {
    offer_with_next(title, 0);
}

int main(void) {
    char dir[] = "/tmp/second-publisher-XXXXXX";
    CHECK(mkdtemp(dir) != NULL);
    char path[128];
    snprintf(path, sizeof(path), "%s/jawakad.sock", dir);
    jw_ipc_server *server = NULL;
    CHECK(jw_ipc_server_listen(path, &server) == 0);
    pthread_t thread;
    CHECK(pthread_create(&thread, NULL, serve, server) == 0);

    /* No second screen in use: nothing starts, and an offer goes nowhere. */
    unsetenv("JAWAKA_SECOND_SCREEN");
    jw_second_publisher_start(path);
    CHECK(!jw_second_publisher_active());
    offer("nobody");
    nap(300);
    CHECK(sent() == 0);

    setenv("JAWAKA_SECOND_SCREEN", "1", 1);
    jw_second_publisher_start(path);
    CHECK(jw_second_publisher_active());

    /* Sent at once: no waiting to see whether the list goes on. The best of
       a few, for a machine that is busy with something else. */
    long long best = 10000;
    for (int i = 0; i < 5; i++) {
        long long offered = now_ms();
        offer(i % 2 ? "other" : "first");
        wait_for(i + 1);
        long long took = now_ms() - offered;
        if (took < best) best = took;
    }
    CHECK(strcmp(s_titles[0], "first") == 0 && best < 100);
    pthread_mutex_lock(&s_mu);
    s_count = 1;
    pthread_mutex_unlock(&s_mu);

    /* A list that scrolls faster than jawakad answers: one is on its way,
       those passed meanwhile are never sent, and the last one is. */
    slow(150);
    offer("second");
    nap(50);
    offer("passed");
    nap(20);
    offer("passed too");
    nap(20);
    offer("third");
    wait_for(3);
    CHECK(strcmp(s_titles[1], "second") == 0 && strcmp(s_titles[2], "third") == 0);
    slow(0);

    /* The same scene again, every frame: nothing more to say. */
    for (int i = 0; i < 20; i++) {
        offer("third");
        nap(10);
    }
    nap(150);
    CHECK(sent() == 3);

    /* Another list around the same picture is news: its art can be read
       ahead. */
    offer_with_next("third", 2);
    wait_for(4);
    CHECK(strcmp(s_titles[3], "third") == 0 && s_next_art == 2);
    offer_with_next("third", 2);
    nap(150);
    CHECK(sent() == 4);

    offer("fourth");
    wait_for(5);
    CHECK(strcmp(s_titles[4], "fourth") == 0);

    /* One jawakad didn't take is offered again while it is the newest. */
    pthread_mutex_lock(&s_mu);
    s_refuse = 1;
    pthread_mutex_unlock(&s_mu);
    offer("fifth");
    nap(300);
    CHECK(sent() == 5);
    wait_for(6);
    CHECK(strcmp(s_titles[5], "fifth") == 0);
    /* A newer one doesn't wait for that. */
    pthread_mutex_lock(&s_mu);
    s_refuse = 1;
    pthread_mutex_unlock(&s_mu);
    offer("refused");
    nap(100);
    long long offered = now_ms();
    offer("sixth");
    wait_for(7);
    CHECK(strcmp(s_titles[6], "sixth") == 0 &&
          now_ms() - offered < JW_SECOND_PUBLISHER_RETRY_MS - 200);

    /* Stopped: a scene not sent yet is dropped. */
    slow(100);
    offer("seventh");
    nap(30);
    offer("eighth");
    jw_second_publisher_stop();
    CHECK(!jw_second_publisher_active());
    nap(250);
    CHECK(sent() == 8 && strcmp(s_titles[7], "seventh") == 0);

    s_stop = 1;
    pthread_join(thread, NULL);
    jw_ipc_server_close(server);
    unlink(path);
    rmdir(dir);
    printf("second-publisher-test: ok\n");
    return 0;
}

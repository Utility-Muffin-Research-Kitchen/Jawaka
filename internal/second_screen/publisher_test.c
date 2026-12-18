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
static char s_titles[16][JW_SECOND_SCENE_TEXT_MAX];
static int s_count;
static int s_refuse;          /* answer this many with an error first */
static volatile int s_stop;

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
            if (ok && s_refuse > 0) {
                s_refuse--;
                ok = false;
            } else if (ok && s_count < 16) {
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

static void nap(int ms) {
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L };
    nanosleep(&ts, NULL);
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

static void offer(const char *title) {
    jw_second_scene scene;
    jw_second_scene_init(&scene);
    scene.view = JW_SECOND_VIEW_GAME;
    snprintf(scene.title, sizeof(scene.title), "%s", title);
    jw_second_publisher_offer(&scene);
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

    /* A list scrolled: a scene for every row, and only the one it stops on
       is sent, once it has stood still. */
    offer("first");
    nap(20);
    offer("second");
    nap(20);
    offer("third");
    CHECK(sent() == 0);
    wait_for(1);
    CHECK(strcmp(s_titles[0], "third") == 0);

    /* The same scene again, every frame: nothing more to say. */
    for (int i = 0; i < 20; i++) {
        offer("third");
        nap(10);
    }
    nap(JW_SECOND_PUBLISHER_SETTLE_MS + 100);
    CHECK(sent() == 1);

    /* Another one is. */
    offer("fourth");
    wait_for(2);
    CHECK(strcmp(s_titles[1], "fourth") == 0);

    /* One jawakad didn't take is offered again while it is the newest. */
    pthread_mutex_lock(&s_mu);
    s_refuse = 1;
    pthread_mutex_unlock(&s_mu);
    offer("fifth");
    nap(JW_SECOND_PUBLISHER_SETTLE_MS + 200);
    CHECK(sent() == 2);
    wait_for(3);
    CHECK(strcmp(s_titles[2], "fifth") == 0);

    /* Stopped: a scene not sent yet is dropped. */
    offer("sixth");
    jw_second_publisher_stop();
    CHECK(!jw_second_publisher_active());
    nap(JW_SECOND_PUBLISHER_SETTLE_MS + 150);
    CHECK(sent() == 3);

    s_stop = 1;
    pthread_join(thread, NULL);
    jw_ipc_server_close(server);
    unlink(path);
    rmdir(dir);
    printf("second-publisher-test: ok\n");
    return 0;
}

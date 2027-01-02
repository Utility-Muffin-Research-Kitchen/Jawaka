/* jawaka-second-screen itself, on a Weston this test starts with no display
   (the headless backend, the kiosk shell): its window, its socket and how it
   ends. Linux only; weston must be installed.

     second-screen-program-test PATH/TO/jawaka-second-screen

   What it draws is render_test.c's to check, and how two pictures blend
   fade_test.c's; here, that the right scene reaches the window, whatever
   the client does after sending it, by a fade that draws while the
   compositor shows its frames and then stops drawing. */
#include "cmd/jawaka-second-screen/test_art.h"
#include "internal/ipc/ipc.h"
#include "internal/platform/xylem_test_util.h"
#include "internal/second_screen/scene.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>

#define OUTPUT_W 800
#define OUTPUT_H 480

static const char *s_program;
static char s_socket[192];

static uint32_t art_flat(int x, int y, int w, int h) {
    (void)x; (void)y; (void)w; (void)h;
    return 0xFFE0208Au;
}

static pid_t start_weston(void) {
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        int log = open(t_path("weston.log"), O_WRONLY | O_CREAT | O_APPEND, 0644);
        if (log >= 0) {
            dup2(log, STDOUT_FILENO);
            dup2(log, STDERR_FILENO);
        }
        char width[32], height[32];
        snprintf(width, sizeof(width), "--width=%d", OUTPUT_W);
        snprintf(height, sizeof(height), "--height=%d", OUTPUT_H);
        execlp("weston", "weston", "--backend=headless-backend.so", "--shell=kiosk-shell.so",
               "--socket=jw-second", "--idle-time=0", width, height, (char *)NULL);
        _exit(127);
    }
    /* Up when its socket is: slow machines take a few seconds. */
    long long until = t_ms() + 20000;
    while (access(t_path("xdg/jw-second"), F_OK) != 0 && t_ms() < until) {
        int status = 0;
        if (waitpid(pid, &status, WNOHANG) == pid) {
            fprintf(stderr, "weston did not start (is it installed?):\n%s\n", t_read("weston.log"));
            exit(1);
        }
        t_nap(20);
    }
    CHECK(access(t_path("xdg/jw-second"), F_OK) == 0);
    return pid;
}

/* The program, with the pipe it says "ready" on. Its log, and every Wayland
   message it sends, go to program.log. */
static pid_t start_program(int *ready_fd) {
    int fds[2];
    CHECK(pipe(fds) == 0);
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        close(fds[0]);
        char fd_text[16];
        snprintf(fd_text, sizeof(fd_text), "%d", fds[1]);
        setenv("JAWAKA_SECOND_SCREEN_READY_FD", fd_text, 1);
        setenv("WAYLAND_DEBUG", "1", 1);
        int log = open(t_path("program.log"), O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (log >= 0) {
            dup2(log, STDOUT_FILENO);
            dup2(log, STDERR_FILENO);
        }
        execl(s_program, s_program, (char *)NULL);
        _exit(127);
    }
    close(fds[1]);
    *ready_fd = fds[0];
    return pid;
}

static void wait_ready(int ready_fd) {
    struct pollfd pfd = { .fd = ready_fd, .events = POLLIN };
    CHECK(poll(&pfd, 1, 15000) == 1);
    char byte = 0;
    CHECK(read(ready_fd, &byte, 1) == 1 && byte == 'R');
    close(ready_fd);
}

/* The program's exit status, within ten seconds. */
static int wait_exit(pid_t pid) {
    long long until = t_ms() + 10000;
    int status = 0;
    while (t_ms() < until) {
        if (waitpid(pid, &status, WNOHANG) == pid) {
            CHECK(WIFEXITED(status));
            return WEXITSTATUS(status);
        }
        t_nap(10);
    }
    kill(pid, SIGKILL);
    fprintf(stderr, "the program did not exit:\n%s\n", t_read("program.log"));
    exit(1);
}

static bool alive(pid_t pid) {
    int status = 0;
    return waitpid(pid, &status, WNOHANG) == 0;
}

static char *show_request(const jw_second_scene *scene) {
    cJSON *root = cJSON_CreateObject();
    CHECK(root != NULL);
    cJSON_AddStringToObject(root, "type", "show");
    cJSON_AddItemToObject(root, "scene", jw_second_scene_to_json(scene));
    char *json = cJSON_PrintUnformatted(root);
    CHECK(json != NULL);
    cJSON_Delete(root);
    return json;
}

/* A request, and the type of its answer ("" for none). */
static const char *ask(const char *json) {
    static char type[32];
    type[0] = '\0';
    char *reply = NULL;
    size_t len = 0;
    if (jw_ipc_request_timeout(s_socket, json, strlen(json), &reply, &len, 3000) == 0 && reply) {
        cJSON *root = cJSON_Parse(reply);
        const cJSON *item = cJSON_GetObjectItemCaseSensitive(root, "type");
        if (cJSON_IsString(item)) snprintf(type, sizeof(type), "%s", item->valuestring);
        cJSON_Delete(root);
    }
    free(reply);
    return type;
}

/* As jawakad sends a scene: the frame written and the connection closed at
   once, with nobody left to read the answer. */
static void send_and_leave(const char *json) {
    jw_ipc_client *client = NULL;
    CHECK(jw_ipc_client_connect(s_socket, &client) == 0);
    CHECK(jw_ipc_client_send(client, json, strlen(json)) == 0);
    jw_ipc_client_close(client);
}

static jw_second_scene game_scene(const char *title, const char *art) {
    jw_second_scene scene;
    jw_second_scene_init(&scene);
    scene.view = JW_SECOND_VIEW_GAME;
    scene.colors = (jw_second_colors){ 0x101216u, 0xF2F4F5u, 0x9AA0A6u, 0x4CAF50u };
    snprintf(scene.title, sizeof(scene.title), "%s", title);
    snprintf(scene.art, sizeof(scene.art), "%s", art ? art : "");
    snprintf(scene.lines[0], sizeof(scene.lines[0]), "Nintendo DS");
    scene.line_count = 1;
    return scene;
}

/* Where in the program's log `needle` first is; -1 when it isn't. */
static long log_at(const char *needle) {
    const char *log = t_read("program.log");
    const char *found = strstr(log, needle);
    return found ? (long)(found - log) : -1;
}

/* How often it is there, in all of the log however long it has grown. */
static long log_count(const char *needle) {
    FILE *fp = fopen(t_path("program.log"), "r");
    if (!fp) return 0;
    long count = 0;
    size_t len = strlen(needle), matched = 0;
    for (int c = fgetc(fp); c != EOF; c = fgetc(fp)) {
        /* No needle here repeats its own start, so a miss starts over. */
        matched = (char)c == needle[matched] ? matched + 1 : (char)c == needle[0] ? 1 : 0;
        if (matched == len) {
            count++;
            matched = 0;
        }
    }
    fclose(fp);
    return count;
}

/* A number from the program's line about its last picture: "frames=". */
static long state_number(const char *key) {
    const char *found = strstr(t_read("state"), key);
    return found ? strtol(found + strlen(key), NULL, 10) : -1;
}

int main(int argc, char *argv[]) {
    CHECK(argc == 2);
    s_program = argv[1];
    signal(SIGPIPE, SIG_IGN);
    t_init();
    CHECK(mkdir(t_path("xdg"), 0700) == 0);
    CHECK(mkdir(t_path("run"), 0700) == 0);
    setenv("XDG_RUNTIME_DIR", t_path("xdg"), 1);
    setenv("WAYLAND_DISPLAY", "jw-second", 1);
    setenv("UMRK_RUNTIME_PATH", t_path("run"), 1);
    setenv("UMRK_INTERNAL_DATA_PATH", t_dir, 1);
    setenv("UMRK_PLATFORM_PATH", t_dir, 1);
    setenv("JAWAKA_SECOND_SCREEN_TEST_STATE", t_path("state"), 1);
    unsetenv("JAWAKA_SECOND_SCREEN_SOCKET");
    unsetenv("CAT_WINDOW_WIDTH");
    unsetenv("CAT_WINDOW_HEIGHT");
    CHECK(jw_second_screen_socket_path(t_path("run"), s_socket, sizeof(s_socket)));

    /* No compositor: it says so and ends, with no socket left behind. */
    int ready = -1;
    pid_t program = start_program(&ready);
    CHECK(wait_exit(program) == 1);
    close(ready);
    CHECK(access(s_socket, F_OK) != 0);

    pid_t weston = start_weston();

    /* Up: ready is said once the window shows its first picture, which is
       dark, at the size the compositor gave rather than the board's. */
    program = start_program(&ready);
    wait_ready(ready);
    char size[32];
    snprintf(size, sizeof(size), "size=%dx%d", OUTPUT_W, OUTPUT_H);
    CHECK(t_has("state", "view=dark") && t_has("state", size) && t_has("state", "pictures=1 "));
    CHECK(state_number("frames=") == 1);
    CHECK(access(s_socket, F_OK) == 0);

    /* The window: its app id before its first commit (the shell places it by
       that), its title, full screen, no input, a buffer the output's size. */
    long app_id = log_at("set_app_id(\"" JW_SECOND_SCREEN_APP_ID "\")");
    long commit = log_at(".commit(");
    CHECK(app_id >= 0 && commit >= 0 && app_id < commit);
    CHECK(log_at("set_title(\"Jawaka Second Screen\")") >= 0);
    CHECK(log_at(".set_fullscreen(") >= 0 && log_at(".set_input_region(") >= 0);
    /* Shared memory, or a dma-buf where this machine has them to give. */
    char buffer[64], dma_buffer[64];
    snprintf(buffer, sizeof(buffer), ", %d, %d, %d, ", OUTPUT_W, OUTPUT_H, OUTPUT_W * 4);
    snprintf(dma_buffer, sizeof(dma_buffer), ".create(%d, %d, ", OUTPUT_W, OUTPUT_H);
    CHECK(log_at(buffer) >= 0 || log_at(dma_buffer) >= 0);

    /* A scene from a client that waits for its answer. */
    jw_second_scene scene;
    jw_second_scene_init(&scene);
    scene.view = JW_SECOND_VIEW_STATUS;
    scene.items[0] = (jw_second_item){ JW_SECOND_ICON_BATTERY, 82, "82%" };
    scene.item_count = 1;
    char *json = show_request(&scene);
    CHECK(strcmp(ask(json), "ok") == 0);
    cJSON_free(json);
    WAIT_FOR(t_has("state", "view=status"));
    /* It faded in from the dark: the picture counts once, when the fade has
       ended on it, and each of the fade's frames was asked of the
       compositor's own pace. */
    CHECK(state_number("pictures=") == 2 && state_number("frames=") >= 2);
    CHECK(log_at(".frame(new id wl_callback") >= 0);

    /* And from one that doesn't, as jawakad sends them. */
    scene = game_scene("Sent and left", NULL);
    json = show_request(&scene);
    send_and_leave(json);
    cJSON_free(json);
    WAIT_FOR(t_has("state", "title=Sent and left\n"));
    CHECK(alive(program));

    /* A list scrolling: many in a row, nobody waiting. Every one is taken,
       and the last is what shows. */
    for (int i = 0; i < 60; i++) {
        char title[64];
        snprintf(title, sizeof(title), "Game %d", i);
        scene = game_scene(title, NULL);
        json = show_request(&scene);
        send_and_leave(json);
        cJSON_free(json);
    }
    WAIT_FOR(t_has("state", "title=Game 59\n") && t_has("state", "shows=62 "));
    CHECK(alive(program));

    /* A scene in the middle of another's fade: the newer one is what the
       screen comes to show. Then nothing more is drawn: a fade is over when
       it is over. */
    scene = game_scene("First of two", NULL);
    json = show_request(&scene);
    send_and_leave(json);
    cJSON_free(json);
    t_nap(60);
    scene = game_scene("Second of two", NULL);
    json = show_request(&scene);
    send_and_leave(json);
    cJSON_free(json);
    WAIT_FOR(t_has("state", "title=Second of two\n"));
    /* More frames than pictures by now: the fades drew their way there. */
    CHECK(state_number("frames=") > state_number("pictures="));
    t_nap(100);
    long commits = log_count(".attach(");
    t_nap(400);
    CHECK(log_count(".attach(") == commits);
    CHECK(alive(program));

    /* A list that scrolls as it does for a held direction, a row every 83 ms:
       each game is there at once, one frame each and not a fade of them, and
       the last is no exception. A fade would have the time. */
    t_nap(300);
    long frames_before = state_number("frames="), pictures_before = state_number("pictures=");
    long long scroll_began = t_ms();
    for (int i = 0; i < 8; i++) {
        char title[64];
        snprintf(title, sizeof(title), "Row %d", i);
        scene = game_scene(title, NULL);
        json = show_request(&scene);
        CHECK(strcmp(ask(json), "ok") == 0);   /* taken, so none is skipped */
        cJSON_free(json);
        t_nap(83);
    }
    bool kept_up = t_ms() - scroll_began < 8 * 83 + 90;
    WAIT_FOR(t_has("state", "title=Row 7\n"));
    t_nap(300);
    /* The first came after a rest and began to fade; the next cut it off. On
       a machine too busy for the scrolling there is nothing to say. */
    CHECK(!kept_up || state_number("pictures=") - pictures_before >= 7);
    CHECK(!kept_up || state_number("frames=") - frames_before <= 8 + 8);

    /* The game doesn't wait for its art: here a pipe, which can't even be
       opened before this test writes to it, and then is no picture. */
    CHECK(mkfifo(t_path("later.png"), 0600) == 0);
    scene = game_scene("Art later", t_path("later.png"));
    json = show_request(&scene);
    send_and_leave(json);
    cJSON_free(json);
    WAIT_FOR(t_has("state", "art_pending=1 title=Art later\n"));
    int pipe_end = open(t_path("later.png"), O_WRONLY);
    CHECK(pipe_end >= 0);
    close(pipe_end);
    WAIT_FOR(t_has("state", "art_pending=0 title=Art later\n"));

    /* Art is decoded apart from the loop: the scene shows at once, and again
       with its art. */
    const char *art = test_art_png(t_dir, "cover.png", 700, 900, art_flat);
    scene = game_scene("With art", art);
    json = show_request(&scene);
    send_and_leave(json);
    cJSON_free(json);
    WAIT_FOR(t_has("state", "art_pending=0 title=With art\n"));
    /* The same game as the launcher sends one: something to read, and a
       tap that starts it. */
    scene = game_scene("With everything", art);
    scene.rating = 9;
    snprintf(scene.synopsis, sizeof(scene.synopsis), "What the game is about, in a line or two.");
    snprintf(scene.action, sizeof(scene.action), "Tap to play");
    json = show_request(&scene);
    send_and_leave(json);
    cJSON_free(json);
    WAIT_FOR(t_has("state", "art_pending=0 title=With everything\n"));
    scene = game_scene("With a JPEG", test_art_file(t_dir, "cover.jpg", flat_jpeg,
                                                    sizeof(flat_jpeg)));
    json = show_request(&scene);
    send_and_leave(json);
    cJSON_free(json);
    WAIT_FOR(t_has("state", "art_pending=0 title=With a JPEG\n"));

    /* A synopsis too long for its place: at rest at first, then on its
       way, a frame at a time. */
    scene = game_scene("A long story", NULL);
    for (int i = 0; i < 16; i++) {
        strncat(scene.synopsis, "It goes on, and then on some more, sentence after sentence. ",
                sizeof(scene.synopsis) - strlen(scene.synopsis) - 1);
    }
    snprintf(scene.action, sizeof(scene.action), "Tap to play");
    json = show_request(&scene);
    send_and_leave(json);
    WAIT_FOR(t_has("state", "title=A long story\n"));
    t_nap(100);
    long drawn = log_count(".attach(");
    t_nap(1500);
    CHECK(log_count(".attach(") == drawn);
    WAIT_FOR(log_count(".attach(") > drawn + 5);
    /* jawakad turns the panel's light off: the text goes back to its top,
       once, and then nothing is drawn, however long it stays dark. */
    CHECK(strcmp(ask("{\"type\":\"panel\",\"lit\":false}"), "ok") == 0);
    t_nap(200);
    drawn = log_count(".attach(");
    t_nap(900);
    CHECK(log_count(".attach(") == drawn);
    /* A scene that arrives in the dark is there when the light returns:
       drawn once, with no fade. */
    jw_second_scene unseen = game_scene("In the dark", NULL);
    char *unseen_json = show_request(&unseen);
    CHECK(strcmp(ask(unseen_json), "ok") == 0);
    cJSON_free(unseen_json);
    WAIT_FOR(t_has("state", "title=In the dark\n"));
    CHECK(log_count(".attach(") == drawn + 1);
    send_and_leave(json);
    WAIT_FOR(t_has("state", "title=A long story\n"));
    CHECK(log_count(".attach(") == drawn + 2);
    /* Light again: the synopsis rests at its top before it moves, as on a
       picture that has just come. Said twice, it is news once. */
    CHECK(strcmp(ask("{\"type\":\"panel\",\"lit\":true}"), "ok") == 0);
    CHECK(strcmp(ask("{\"type\":\"panel\",\"lit\":true}"), "ok") == 0);
    t_nap(1500);
    CHECK(log_count(".attach(") == drawn + 2);
    WAIT_FOR(log_count(".attach(") > drawn + 7);
    CHECK(strcmp(ask("{\"type\":\"panel\"}"), "error") == 0);
    CHECK(strcmp(ask("{\"type\":\"panel\",\"lit\":\"no\"}"), "error") == 0);
    cJSON_free(json);
    CHECK(alive(program));

    /* The same scene again draws nothing new. */
    char before[256];
    snprintf(before, sizeof(before), "%s", t_read("state"));
    json = show_request(&scene);
    CHECK(strcmp(ask(json), "ok") == 0);
    cJSON_free(json);
    t_nap(200);
    char *pictures = strstr(before, "pictures=");
    CHECK(pictures != NULL);
    /* Neither a picture nor a frame: "pictures=N frames=M". */
    char same[96];
    snprintf(same, sizeof(same), "%.*s", (int)(strstr(pictures, " shows=") - pictures), pictures);
    CHECK(strstr(same, "frames=") != NULL && t_has("state", same));

    /* What isn't a request is refused, and changes nothing. */
    CHECK(strcmp(ask("not json"), "error") == 0);
    CHECK(strcmp(ask("{\"type\":\"dance\"}"), "error") == 0);
    CHECK(strcmp(ask("{\"type\":\"show\"}"), "error") == 0);
    CHECK(strcmp(ask("{\"type\":\"show\",\"scene\":{\"view\":\"hologram\"}}"), "error") == 0);
    CHECK(strcmp(ask("{\"scene\":{\"view\":\"dark\"}}"), "error") == 0);
    /* A client that connects and says nothing holds the loop a moment only. */
    jw_ipc_client *silent = NULL;
    CHECK(jw_ipc_client_connect(s_socket, &silent) == 0);
    long long t0 = t_ms();
    CHECK(strcmp(ask("{\"type\":\"show\",\"scene\":{\"view\":\"dark\"}}"), "ok") == 0);
    CHECK(t_ms() - t0 < 2000);
    jw_ipc_client_close(silent);
    WAIT_FOR(t_has("state", "view=dark"));
    CHECK(alive(program));

    /* Asked to stop: it answers, ends with 0 and takes its socket along. */
    CHECK(strcmp(ask("{\"type\":\"shutdown\"}"), "ok") == 0);
    CHECK(wait_exit(program) == 0);
    CHECK(access(s_socket, F_OK) != 0);

    /* SIGTERM, jawakad's way to stop it: 0 as well. */
    program = start_program(&ready);
    wait_ready(ready);
    kill(program, SIGTERM);
    CHECK(wait_exit(program) == 0);

    /* The compositor goes: 3, so that jawakad starts it again on the next
       one. */
    program = start_program(&ready);
    wait_ready(ready);
    kill(weston, SIGKILL);
    CHECK(waitpid(weston, NULL, 0) == weston);
    CHECK(wait_exit(program) == 3);

    printf("second-screen-program-test: ok\n");
    return 0;
}

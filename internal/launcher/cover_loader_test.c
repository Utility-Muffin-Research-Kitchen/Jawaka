/* Failed cover decodes: the priority (selected cover) and pre-warm paths reach
   JW_COVER_FAILED, an unchanged failure is not decoded every frame, valid
   neighbouring covers still load, and replacement or a rescan recovers. The
   decoder and clock are fakes; files are real so identity checks run.

   Delivered decodes: a delivered surface comes back to the caller instead of
   being freed, an urgent delivery runs ahead of the pre-warm backlog, a full
   handback ring holds delivered work back instead of dropping it, and a
   running pre-warm can be upgraded to hand its surface back. */

#include "internal/launcher/cover_loader.h"

#include <assert.h>
#include <dirent.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#define DECODE_LOG_MAX 32

static atomic_uint g_now = 1000;
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static struct {
    char path[PATH_MAX];
    int count;
} g_decodes[DECODE_LOG_MAX];
static int g_decode_paths;
static atomic_int g_live_surfaces;

static jw_cover_loader g_loader;
static char g_root[PATH_MAX];

/* Decodes of a path containing "slow" wait here until the gate opens, so a
   test can hold the worker on one decode while it queues others. */
static pthread_mutex_t g_gate_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_gate_cv = PTHREAD_COND_INITIALIZER;
static bool g_gate_closed;
static bool g_gate_waiting;

/* Order in which the worker started decodes, for the ordering tests. */
#define ORDER_MAX 64
static char g_order[ORDER_MAX][PATH_MAX];
static int  g_order_count;

/* Art is "valid" when the file starts with "OK". */
static void *fake_decode(const char *path, const char *thumb, int max_dim, void *ud) {
    (void)thumb;
    (void)max_dim;
    (void)ud;
    pthread_mutex_lock(&g_mu);
    int i = 0;
    while (i < g_decode_paths && strcmp(g_decodes[i].path, path) != 0) i++;
    if (i == g_decode_paths) {
        assert(g_decode_paths < DECODE_LOG_MAX);
        snprintf(g_decodes[g_decode_paths++].path, PATH_MAX, "%s", path);
    }
    g_decodes[i].count++;
    if (g_order_count < ORDER_MAX) {
        snprintf(g_order[g_order_count++], PATH_MAX, "%s", path);
    }
    pthread_mutex_unlock(&g_mu);

    if (strstr(path, "slow")) {
        pthread_mutex_lock(&g_gate_mu);
        g_gate_waiting = true;
        pthread_cond_broadcast(&g_gate_cv);
        while (g_gate_closed) pthread_cond_wait(&g_gate_cv, &g_gate_mu);
        g_gate_waiting = false;
        pthread_mutex_unlock(&g_gate_mu);
    }

    char head[3] = { 0 };
    FILE *f = fopen(path, "rb");
    if (f) {
        size_t n = fread(head, 1, 2, f);
        (void)n;
        fclose(f);
    }
    if (strcmp(head, "OK") != 0) {
        return NULL;
    }
    int *surface = malloc(sizeof(*surface));
    assert(surface);
    *surface = 1;
    atomic_fetch_add(&g_live_surfaces, 1);
    return surface;
}

static void fake_free(void *surface, void *ud) {
    (void)ud;
    free(surface);
    atomic_fetch_sub(&g_live_surfaces, 1);
}

static bool fake_persisted(const char *path, const char *thumb, void *ud) {
    (void)path;
    (void)thumb;
    (void)ud;
    return true;
}

static uint32_t fake_now(void *ud) {
    (void)ud;
    return atomic_load(&g_now);
}

static void advance(uint32_t ms) {
    atomic_fetch_add(&g_now, ms);
}

static int decodes(const char *path) {
    pthread_mutex_lock(&g_mu);
    int n = 0;
    for (int i = 0; i < g_decode_paths; i++) {
        if (strcmp(g_decodes[i].path, path) == 0) n = g_decodes[i].count;
    }
    pthread_mutex_unlock(&g_mu);
    return n;
}

static void art(const char *name, const char *content, char *out, size_t out_size) {
    snprintf(out, out_size, "%s/%s", g_root, name);
    FILE *f = fopen(out, "wb");
    assert(f);
    fputs(content, f);
    fclose(f);
}

static void wait_idle(void) {
    for (int i = 0; i < 3000; i++) {
        pthread_mutex_lock(&g_loader.lock);
        bool idle = !g_loader.has_req && g_loader.q_count == 0 &&
                    g_loader.u_count == 0 &&
                    g_loader.inflight_path[0] == '\0';
        pthread_mutex_unlock(&g_loader.lock);
        if (idle) return;
        usleep(1000);
    }
    fprintf(stderr, "cover worker did not go idle\n");
    abort();
}

static jw_cover_status take_once(const char *path) {
    void *surface = NULL;
    jw_cover_status st = jw_cover_loader_take(&g_loader, path, NULL, 100, &surface);
    if (st == JW_COVER_READY) {
        assert(surface);
        fake_free(surface, NULL);
    }
    return st;
}

/* Ask for the selected cover once per frame until it settles. */
static jw_cover_status take_until_settled(const char *path) {
    for (int i = 0; i < 3000; i++) {
        jw_cover_status st = take_once(path);
        if (st != JW_COVER_PENDING) return st;
        usleep(1000);
    }
    return JW_COVER_PENDING;
}

/* Frames that keep asking for an already-failed cover. */
static void failed_frames(const char *path, int frames) {
    for (int i = 0; i < frames; i++) {
        assert(take_once(path) == JW_COVER_FAILED);
        usleep(200);
    }
    wait_idle();
}

static void test_selected_cover_failure_is_bounded(void) {
    char bad[PATH_MAX], good[PATH_MAX];
    art("selected-bad.jpg", "BAD", bad, sizeof(bad));
    art("neighbour-good.jpg", "OK", good, sizeof(good));

    assert(take_until_settled(bad) == JW_COVER_FAILED);
    assert(decodes(bad) == 1);
    failed_frames(bad, 300);
    assert(decodes(bad) == 1);

    /* Valid pre-warm work behind a failing selected cover still loads. */
    jw_cover_loader_enqueue(&g_loader, good, "thumb", 100);
    failed_frames(bad, 50);
    assert(decodes(good) == 1);

    /* Retries are spaced and capped. */
    for (int attempt = 2; attempt <= JW_COVER_FAIL_ATTEMPTS; attempt++) {
        advance(JW_COVER_FAIL_RETRY_MS);
        failed_frames(bad, 100);
        assert(decodes(bad) == attempt);
    }
    for (int i = 0; i < 5; i++) {
        advance(JW_COVER_FAIL_RETRY_MS * 4);
        failed_frames(bad, 50);
    }
    assert(decodes(bad) == JW_COVER_FAIL_ATTEMPTS);

    /* A different valid selected cover is unaffected. */
    char other[PATH_MAX];
    art("selected-good.jpg", "OK", other, sizeof(other));
    assert(take_until_settled(other) == JW_COVER_READY);

    /* Replacing the file (new inode, like a CS upload) recovers once the
       identity is rechecked. */
    char tmp[PATH_MAX];
    art("selected-bad.tmp", "OK valid now", tmp, sizeof(tmp));
    assert(rename(tmp, bad) == 0);
    advance(JW_COVER_FAIL_RECHECK_MS);
    assert(take_until_settled(bad) == JW_COVER_READY);
}

static void test_prewarm_failure_is_bounded(void) {
    char bad[PATH_MAX];
    art("prewarm-bad.jpg", "BAD", bad, sizeof(bad));

    for (int i = 0; i < 300; i++) {
        jw_cover_loader_enqueue(&g_loader, bad, "thumb", 100);
        usleep(200);
    }
    wait_idle();
    assert(decodes(bad) == 1);
    void *surface = NULL;
    assert(jw_cover_loader_poll(&g_loader, bad, &surface) == JW_COVER_FAILED);
    assert(jw_cover_loader_is_failed(&g_loader, bad));

    for (int attempt = 2; attempt <= JW_COVER_FAIL_ATTEMPTS; attempt++) {
        advance(JW_COVER_FAIL_RETRY_MS);
        for (int i = 0; i < 100; i++) {
            jw_cover_loader_enqueue(&g_loader, bad, "thumb", 100);
            usleep(200);
        }
        wait_idle();
        assert(decodes(bad) == attempt);
    }
    advance(JW_COVER_FAIL_RETRY_MS * 10);
    for (int i = 0; i < 100; i++) {
        jw_cover_loader_enqueue(&g_loader, bad, "thumb", 100);
    }
    wait_idle();
    assert(decodes(bad) == JW_COVER_FAIL_ATTEMPTS);

    /* Fix the bytes in place with the same size and mtime: the identity does
       not change, so only a rescan lets it load again. */
    struct stat before;
    assert(stat(bad, &before) == 0);
    FILE *f = fopen(bad, "r+b");
    assert(f);
    fputs("OKX", f);
    fclose(f);
    struct timeval times[2] = { { before.st_atime, 0 }, { before.st_mtime, 0 } };
    assert(utimes(bad, times) == 0);
    advance(JW_COVER_FAIL_RECHECK_MS);
    assert(jw_cover_loader_poll(&g_loader, bad, &surface) == JW_COVER_FAILED);
    assert(take_once(bad) == JW_COVER_FAILED);
    wait_idle();
    assert(decodes(bad) == JW_COVER_FAIL_ATTEMPTS);

    jw_cover_loader_forget_failures(&g_loader);
    assert(take_until_settled(bad) == JW_COVER_READY);
    assert(decodes(bad) == JW_COVER_FAIL_ATTEMPTS + 1);
}

static void test_missing_file_fails(void) {
    char missing[PATH_MAX];
    snprintf(missing, sizeof(missing), "%s/never-there.jpg", g_root);
    assert(take_until_settled(missing) == JW_COVER_FAILED);
    failed_frames(missing, 100);
    assert(decodes(missing) == 1);

    /* The art appears at that path later. */
    char created[PATH_MAX];
    art("never-there.jpg", "OK", created, sizeof(created));
    advance(JW_COVER_FAIL_RECHECK_MS);
    assert(take_until_settled(missing) == JW_COVER_READY);
}

static void test_failure_cache_eviction_resets_entry(void) {
    wait_idle();
    jw_cover_loader_forget_failures(&g_loader);
    char path[PATH_MAX], oldest[PATH_MAX];
    snprintf(oldest, sizeof(oldest), "%s/capacity-0.jpg", g_root);
    for (int i = 0; i < JW_COVER_FAIL_MAX; i++) {
        snprintf(path, sizeof(path), "%s/capacity-%d.jpg", g_root, i);
        for (int attempt = 0; attempt < JW_COVER_FAIL_ATTEMPTS; attempt++) {
            jw_cover_loader_record_failure(&g_loader, path);
        }
    }

    snprintf(path, sizeof(path), "%s/capacity-new.jpg", g_root);
    jw_cover_loader_record_failure(&g_loader, path);
    assert(jw_cover_loader_is_failed(&g_loader, path));
    assert(!jw_cover_loader_is_failed(&g_loader, oldest));
    /* The new path gets its own retry budget, not the evicted path's count. */
    advance(JW_COVER_FAIL_RETRY_MS);
    assert(!jw_cover_loader_is_failed(&g_loader, path));
}

static void gate_close(void) {
    pthread_mutex_lock(&g_gate_mu);
    g_gate_closed = true;
    pthread_mutex_unlock(&g_gate_mu);
}

static void gate_open(void) {
    pthread_mutex_lock(&g_gate_mu);
    g_gate_closed = false;
    pthread_cond_broadcast(&g_gate_cv);
    pthread_mutex_unlock(&g_gate_mu);
}

/* Block until the worker is parked inside a "slow" decode. */
static void gate_wait_held(void) {
    for (int i = 0; i < 3000; i++) {
        pthread_mutex_lock(&g_gate_mu);
        bool held = g_gate_waiting;
        pthread_mutex_unlock(&g_gate_mu);
        if (held) return;
        usleep(1000);
    }
    fprintf(stderr, "worker never reached the gate\n");
    abort();
}

static void order_reset(void) {
    pthread_mutex_lock(&g_mu);
    g_order_count = 0;
    pthread_mutex_unlock(&g_mu);
}

static int order_of(const char *path) {
    pthread_mutex_lock(&g_mu);
    int at = -1;
    for (int i = 0; i < g_order_count && at < 0; i++) {
        if (strcmp(g_order[i], path) == 0) at = i;
    }
    pthread_mutex_unlock(&g_mu);
    return at;
}

static int handbacks(void) {
    pthread_mutex_lock(&g_loader.lock);
    int n = g_loader.hb_count;
    pthread_mutex_unlock(&g_loader.lock);
    return n;
}

/* Poll `path` once, freeing a delivered surface. */
static jw_cover_status poll_once(const char *path) {
    void *surface = NULL;
    jw_cover_status st = jw_cover_loader_poll(&g_loader, path, &surface);
    if (st == JW_COVER_READY) {
        assert(surface);
        fake_free(surface, NULL);
    }
    return st;
}

static void test_deliver_hands_surface_back(void) {
    wait_idle();
    char icon[PATH_MAX], cover[PATH_MAX];
    art("deliver-icon.png", "OK", icon, sizeof(icon));
    art("prewarm-cover.png", "OK", cover, sizeof(cover));

    /* A delivered decode comes back even though its thumbnail landed; a
       pre-warm only writes the thumbnail and frees the surface. */
    jw_cover_loader_deliver(&g_loader, icon, "thumb", 100, false);
    jw_cover_loader_enqueue(&g_loader, cover, "thumb", 100);
    wait_idle();
    assert(jw_cover_loader_delivering(&g_loader));
    assert(poll_once(icon) == JW_COVER_READY);
    assert(poll_once(cover) == JW_COVER_PENDING);
    assert(!jw_cover_loader_delivering(&g_loader));

    /* Asking again every frame while it is on its way decodes it once, and the
       caller can see it is pending instead of decoding it itself. */
    char slow[PATH_MAX];
    art("slow-deliver.png", "OK", slow, sizeof(slow));
    gate_close();
    jw_cover_loader_deliver(&g_loader, slow, NULL, 100, true);
    gate_wait_held();
    assert(jw_cover_loader_is_pending(&g_loader, slow));
    assert(jw_cover_loader_delivering(&g_loader));
    for (int i = 0; i < 50; i++) {
        jw_cover_loader_deliver(&g_loader, slow, NULL, 100, true);
        jw_cover_loader_deliver(&g_loader, slow, NULL, 100, false);
        jw_cover_loader_enqueue(&g_loader, slow, NULL, 100);
    }
    gate_open();
    wait_idle();
    assert(decodes(slow) == 1);
    assert(!jw_cover_loader_is_pending(&g_loader, slow));

    /* Art nobody polls for is collected oldest first. */
    char got[PATH_MAX];
    void *surface = NULL;
    assert(jw_cover_loader_drain(&g_loader, got, sizeof(got), &surface));
    assert(strcmp(got, slow) == 0 && surface);
    fake_free(surface, NULL);
    assert(!jw_cover_loader_drain(&g_loader, got, sizeof(got), &surface));
    assert(!jw_cover_loader_delivering(&g_loader));

    /* Undecodable delivered art fails like a cover: once, then not again
       until a retry is due. */
    char bad[PATH_MAX];
    art("deliver-bad.png", "BAD", bad, sizeof(bad));
    jw_cover_loader_deliver(&g_loader, bad, NULL, 100, true);
    wait_idle();
    assert(poll_once(bad) == JW_COVER_FAILED);
    for (int i = 0; i < 50; i++) {
        jw_cover_loader_deliver(&g_loader, bad, NULL, 100, true);
    }
    wait_idle();
    assert(decodes(bad) == 1);
}

static void test_urgent_runs_before_backlog(void) {
    wait_idle();
    order_reset();
    char hold[PATH_MAX], icon[PATH_MAX], backlog[3][PATH_MAX];
    art("slow-hold.png", "OK", hold, sizeof(hold));
    art("urgent-icon.png", "OK", icon, sizeof(icon));
    for (int i = 0; i < 3; i++) {
        char name[64];
        snprintf(name, sizeof(name), "backlog-%d.png", i);
        art(name, "OK", backlog[i], sizeof(backlog[i]));
    }

    /* Hold the worker on one pre-warm, queue a backlog behind it, then ask for
       two on-screen images: one that was already in the backlog and one that
       was not. */
    gate_close();
    jw_cover_loader_enqueue(&g_loader, hold, "thumb", 100);
    gate_wait_held();
    for (int i = 0; i < 3; i++) {
        jw_cover_loader_enqueue(&g_loader, backlog[i], "thumb", 100);
    }
    jw_cover_loader_deliver(&g_loader, backlog[2], "thumb", 100, true);
    jw_cover_loader_deliver(&g_loader, icon, NULL, 100, true);
    gate_open();
    wait_idle();

    assert(order_of(hold) == 0);
    assert(order_of(backlog[2]) == 1);
    assert(order_of(icon) == 2);
    assert(order_of(backlog[0]) > order_of(icon));
    assert(decodes(backlog[2]) == 1);              /* moved, not decoded twice */
    assert(poll_once(backlog[2]) == JW_COVER_READY);
    assert(poll_once(icon) == JW_COVER_READY);
    assert(poll_once(backlog[0]) == JW_COVER_PENDING);
}

static void test_full_handbacks_hold_delivery(void) {
    wait_idle();
    enum { N = JW_COVER_HANDBACK_MAX + 2 };
    char held[N][PATH_MAX];
    for (int i = 0; i < N; i++) {
        char name[64];
        snprintf(name, sizeof(name), "held-%d.png", i);
        art(name, "OK", held[i], sizeof(held[i]));
        jw_cover_loader_deliver(&g_loader, held[i], NULL, 100, true);
    }

    /* Nobody collects: the ring fills and the rest wait, undecoded. */
    for (int i = 0; i < 3000 && handbacks() < JW_COVER_HANDBACK_MAX; i++) usleep(1000);
    usleep(20000);
    assert(handbacks() == JW_COVER_HANDBACK_MAX);
    for (int i = JW_COVER_HANDBACK_MAX; i < N; i++) {
        assert(decodes(held[i]) == 0);
        assert(jw_cover_loader_is_pending(&g_loader, held[i]));
    }
    assert(jw_cover_loader_delivering(&g_loader));

    /* A thumbnail-only pre-warm never waits on the ring. */
    char past[PATH_MAX];
    art("prewarm-past-full.png", "OK", past, sizeof(past));
    jw_cover_loader_enqueue(&g_loader, past, "thumb", 100);
    for (int i = 0; i < 3000 && decodes(past) == 0; i++) usleep(1000);
    assert(decodes(past) == 1);

    /* Collecting frees slots and the held work runs; nothing was dropped. */
    int collected = 0;
    for (int i = 0; i < 3000 && collected < N; i++) {
        char got[PATH_MAX];
        void *surface = NULL;
        while (jw_cover_loader_drain(&g_loader, got, sizeof(got), &surface)) {
            fake_free(surface, NULL);
            collected++;
        }
        usleep(1000);
    }
    assert(collected == N);
    for (int i = 0; i < N; i++) assert(decodes(held[i]) == 1);
    assert(!jw_cover_loader_delivering(&g_loader));
}

static void test_running_prewarm_upgrades_to_delivery(void) {
    wait_idle();
    char slow[PATH_MAX];
    art("slow-upgrade.png", "OK", slow, sizeof(slow));
    gate_close();
    jw_cover_loader_enqueue(&g_loader, slow, "thumb", 100);
    gate_wait_held();
    assert(!jw_cover_loader_delivering(&g_loader));
    jw_cover_loader_deliver(&g_loader, slow, "thumb", 100, true);
    assert(jw_cover_loader_delivering(&g_loader));
    gate_open();
    wait_idle();
    assert(decodes(slow) == 1);
    assert(poll_once(slow) == JW_COVER_READY);
}

static void remove_tree(const char *path) {
    DIR *d = opendir(path);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d))) {
            if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
            char child[PATH_MAX];
            snprintf(child, sizeof(child), "%s/%s", path, e->d_name);
            unlink(child);
        }
        closedir(d);
    }
    rmdir(path);
}

int main(void) {
    const char *tmp = getenv("TMPDIR");
    if (!tmp || !tmp[0]) tmp = "/tmp";
    snprintf(g_root, sizeof(g_root), "%s/jawaka-cover-failure.XXXXXX", tmp);
    assert(mkdtemp(g_root));

    jw_cover_loader_ops ops = {
        .decode = fake_decode,
        .free_surface = fake_free,
        .is_persisted = fake_persisted,
        .now_ms = fake_now,
        .default_max_dim = 100,
    };
    jw_cover_loader_init(&g_loader, &ops);
    assert(jw_cover_loader_ensure(&g_loader));

    test_selected_cover_failure_is_bounded();
    test_prewarm_failure_is_bounded();
    test_missing_file_fails();
    test_failure_cache_eviction_resets_entry();
    test_deliver_hands_surface_back();
    test_urgent_runs_before_backlog();
    test_full_handbacks_hold_delivery();
    test_running_prewarm_upgrades_to_delivery();

    /* Shutdown frees delivered surfaces nobody collected. */
    char left[PATH_MAX];
    art("left-behind.png", "OK", left, sizeof(left));
    jw_cover_loader_deliver(&g_loader, left, NULL, 100, true);
    wait_idle();
    jw_cover_loader_shutdown(&g_loader);
    assert(atomic_load(&g_live_surfaces) == 0);
    remove_tree(g_root);
    printf("cover-failure-test: ok\n");
    return 0;
}

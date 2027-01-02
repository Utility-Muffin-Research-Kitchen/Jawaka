/* The second screen's window; see window.h. */
#include "cmd/jawaka-second-screen/window.h"

#include "internal/core/log.h"
#include "internal/platform/platform_id.h"
#include "internal/second_screen/scene.h"

#include "linux-dmabuf-client-protocol.h"
#include "xdg-shell-client-protocol.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/dma-buf.h>
#include <linux/dma-heap.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>

#define JW_WINDOW_TITLE "Jawaka Second Screen"
#define JW_WINDOW_SHM_TEMPLATE "/tmp/jawaka-second-screen-shm-XXXXXX"
#define JW_WINDOW_SIZE_MAX 4096

/* Where the graphics memory comes from, and what its pictures are to the
   compositor: XRGB8888 (DRM's "XR24"), row after row. */
#define JW_WINDOW_DMA_HEAP "/dev/dma_heap/system"
#define JW_WINDOW_DRM_FORMAT 0x34325258u
#define JW_WINDOW_DRM_LINEAR 0u
/* A graphics chip wants a row to start on one of these. */
#define JW_WINDOW_STRIDE_STEP 64

/* Two buffers, so a picture is never drawn into the one the compositor may
   still be reading, and a third for when it holds both. */
#define JW_WINDOW_BUFFERS 3
/* When it holds all three, one is let go at its next refresh. One that has
   kept them this long is not showing anything. */
#define JW_WINDOW_RELEASE_WAIT_MS 50

/* A buffer is a dma-buf where there is one to be had: the compositor draws
   from that as it is. A shared memory buffer it has to copy first, for every
   frame, and on the RG DS Plus that copy takes so long that while a fade runs
   here the other screen only gets every second of its own frames too. */
typedef struct {
    struct wl_buffer *buffer;
    uint32_t *pixels;
    size_t size;
    int dma_fd;     /* -1: shared memory */
    bool writing;   /* a dma-buf the processor has been told it may write to */
    bool busy;      /* attached and not yet released */
    unsigned long shown;   /* the how manieth commit it last went with */
} jw_window_buffer;

typedef struct {
    struct wl_display *display;
    struct wl_registry *registry;
    struct wl_compositor *compositor;
    struct wl_shm *shm;
    struct xdg_wm_base *wm_base;
    struct zwp_linux_dmabuf_v1 *dmabuf;
    bool dmabuf_takes;                  /* it takes the kind of picture made here */
    bool dmabuf_failed;                 /* tried, and back to shared memory for good */

    struct wl_surface *surface;
    struct xdg_surface *xdg_surface;
    struct xdg_toplevel *toplevel;
    jw_window_buffer buffers[JW_WINDOW_BUFFERS];
    unsigned long commits;
    int drawing;                        /* the buffer handed out for a picture; -1: none */
    unsigned long held[JW_WINDOW_BUFFERS];   /* which whole picture each holds; 0: none known */
    struct wl_callback *frame;          /* asked for with the last picture, not yet answered */
    bool frames_answered;               /* the compositor has answered one */

    int width, height;                  /* the size pictures must have */
    int pending_width, pending_height;  /* from the toplevel's configure; 0: none */
    bool configured;
    bool mapped;                        /* a picture has been committed */
    bool resized;
    bool closed;
    bool lost;                          /* logged once */
} jw_window;

static jw_window s_window;

static int jw__env_size(const char *name, int fallback) {
    const char *value = getenv(name);
    if (!value || !value[0]) return fallback;
    char *end = NULL;
    long parsed = strtol(value, &end, 10);
    return (end && *end == '\0' && parsed > 0 && parsed <= JW_WINDOW_SIZE_MAX) ? (int)parsed
                                                                               : fallback;
}

static void jw__buffer_release(void *data, struct wl_buffer *buffer) {
    (void)buffer;
    ((jw_window_buffer *)data)->busy = false;
}

static const struct wl_buffer_listener s_buffer_listener = {
    .release = jw__buffer_release,
};

/* The processor is about to write to the buffer, or has: a dma-buf's caches
   have to hear of both. */
static void jw__buffer_writes(jw_window_buffer *slot, bool writes) {
    if (slot->dma_fd < 0 || !slot->pixels || slot->writing == writes) return;
    struct dma_buf_sync sync = {
        .flags = DMA_BUF_SYNC_WRITE | (writes ? DMA_BUF_SYNC_START : DMA_BUF_SYNC_END),
    };
    while (ioctl(slot->dma_fd, DMA_BUF_IOCTL_SYNC, &sync) != 0 &&
           (errno == EINTR || errno == EAGAIN)) {
    }
    slot->writing = writes;
}

static void jw__buffers_destroy(void) {
    for (int i = 0; i < JW_WINDOW_BUFFERS; i++) {
        jw_window_buffer *slot = &s_window.buffers[i];
        if (slot->buffer) wl_buffer_destroy(slot->buffer);
        jw__buffer_writes(slot, false);
        if (slot->pixels) {
            munmap(slot->pixels, slot->size);
            if (slot->dma_fd >= 0) close(slot->dma_fd);
        }
        memset(slot, 0, sizeof(*slot));
        slot->dma_fd = -1;
    }
    s_window.drawing = -1;
    memset(s_window.held, 0, sizeof(s_window.held));
}

/* The compositor has shown the picture this was asked for with, and would
   show another. */
static void jw__frame_done(void *data, struct wl_callback *callback, uint32_t time) {
    (void)data;
    (void)time;
    wl_callback_destroy(callback);
    if (s_window.frame == callback) s_window.frame = NULL;
    s_window.frames_answered = true;
}

static const struct wl_callback_listener s_frame_listener = {
    .done = jw__frame_done,
};

/* The kinds of picture the compositor takes as a dma-buf, one by one. */
static void jw__dmabuf_format(void *data, struct zwp_linux_dmabuf_v1 *dmabuf, uint32_t format) {
    (void)data;
    (void)dmabuf;
    (void)format;   /* said again with its modifiers */
}

static void jw__dmabuf_modifier(void *data, struct zwp_linux_dmabuf_v1 *dmabuf, uint32_t format,
                                uint32_t modifier_hi, uint32_t modifier_lo) {
    (void)data;
    (void)dmabuf;
    if (format == JW_WINDOW_DRM_FORMAT && modifier_hi == 0 && modifier_lo == JW_WINDOW_DRM_LINEAR) {
        s_window.dmabuf_takes = true;
    }
}

static const struct zwp_linux_dmabuf_v1_listener s_dmabuf_listener = {
    .format = jw__dmabuf_format,
    .modifier = jw__dmabuf_modifier,
};

/* The compositor's answer to one dma-buf: the buffer it made of it, or
   nothing. */
static void jw__params_created(void *data, struct zwp_linux_buffer_params_v1 *params,
                               struct wl_buffer *buffer) {
    (void)params;
    *(struct wl_buffer **)data = buffer;
}

static void jw__params_failed(void *data, struct zwp_linux_buffer_params_v1 *params) {
    (void)data;
    (void)params;
}

static const struct zwp_linux_buffer_params_v1_listener s_params_listener = {
    .created = jw__params_created,
    .failed = jw__params_failed,
};

static struct wl_buffer *jw__dmabuf_import(int fd, int w, int h) {
    /* A queue of its own: the wait for this answer must not run the window's
       other events, which may take the buffers away. */
    struct wl_event_queue *queue = wl_display_create_queue(s_window.display);
    struct zwp_linux_dmabuf_v1 *dmabuf =
        queue ? wl_proxy_create_wrapper(s_window.dmabuf) : NULL;
    struct zwp_linux_buffer_params_v1 *params = NULL;
    struct wl_buffer *buffer = NULL;
    if (dmabuf) {
        wl_proxy_set_queue((struct wl_proxy *)dmabuf, queue);
        params = zwp_linux_dmabuf_v1_create_params(dmabuf);
        wl_proxy_wrapper_destroy(dmabuf);
    }
    if (params) {
        zwp_linux_buffer_params_v1_add_listener(params, &s_params_listener, &buffer);
        zwp_linux_buffer_params_v1_add(params, fd, 0, 0, (uint32_t)w * 4u, 0,
                                       JW_WINDOW_DRM_LINEAR);
        zwp_linux_buffer_params_v1_create(params, w, h, JW_WINDOW_DRM_FORMAT, 0);
        (void)wl_display_roundtrip_queue(s_window.display, queue);
        zwp_linux_buffer_params_v1_destroy(params);
    }
    if (buffer) wl_proxy_set_queue((struct wl_proxy *)buffer, NULL);
    if (queue) wl_event_queue_destroy(queue);
    return buffer;
}

static int jw__buffer_create_dma(jw_window_buffer *slot, int w, int h) {
    if (!s_window.dmabuf || !s_window.dmabuf_takes || s_window.dmabuf_failed ||
        w * 4 % JW_WINDOW_STRIDE_STEP != 0) {
        return -1;
    }
    const char *failed = NULL;
    struct dma_heap_allocation_data wanted = {
        .len = (size_t)w * (size_t)h * 4u,
        .fd_flags = O_RDWR | O_CLOEXEC,
    };
    int heap = open(JW_WINDOW_DMA_HEAP, O_RDONLY | O_CLOEXEC);
    if (heap < 0 || ioctl(heap, DMA_HEAP_IOCTL_ALLOC, &wanted) != 0) failed = strerror(errno);
    if (heap >= 0) close(heap);
    if (!failed) {
        int fd = (int)wanted.fd;
        void *pixels = mmap(NULL, wanted.len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        struct wl_buffer *buffer = pixels != MAP_FAILED ? jw__dmabuf_import(fd, w, h) : NULL;
        if (buffer) {
            slot->buffer = buffer;
            slot->pixels = pixels;
            slot->size = wanted.len;
            slot->dma_fd = fd;
            slot->writing = false;
            return 0;
        }
        failed = pixels == MAP_FAILED ? strerror(errno) : "the compositor didn't take one";
        if (pixels != MAP_FAILED) munmap(pixels, wanted.len);
        close(fd);
    }
    s_window.dmabuf_failed = true;
    jw_log_info("second screen: no dma-bufs, shared memory instead: %s", failed);
    return -1;
}

static int jw__buffer_create_shm(jw_window_buffer *slot, int w, int h) {
    slot->dma_fd = -1;
    slot->size = (size_t)w * (size_t)h * 4u;
    char name[] = JW_WINDOW_SHM_TEMPLATE;
    int fd = mkstemp(name);
    if (fd < 0) return -1;
    unlink(name);
    if (ftruncate(fd, (off_t)slot->size) != 0) {
        close(fd);
        return -1;
    }
    void *pixels = mmap(NULL, slot->size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (pixels == MAP_FAILED) {
        close(fd);
        return -1;
    }
    struct wl_shm_pool *pool = wl_shm_create_pool(s_window.shm, fd, (int32_t)slot->size);
    close(fd);
    if (pool) {
        /* XRGB: the picture is opaque, and says so to the compositor. */
        slot->buffer = wl_shm_pool_create_buffer(pool, 0, w, h, w * 4, WL_SHM_FORMAT_XRGB8888);
        wl_shm_pool_destroy(pool);
    }
    if (!slot->buffer) {
        munmap(pixels, slot->size);
        memset(slot, 0, sizeof(*slot));
        slot->dma_fd = -1;
        return -1;
    }
    slot->pixels = pixels;
    return 0;
}

static int jw__buffer_create(jw_window_buffer *slot, int w, int h) {
    if (jw__buffer_create_dma(slot, w, h) != 0 && jw__buffer_create_shm(slot, w, h) != 0) {
        return -1;
    }
    wl_buffer_add_listener(slot->buffer, &s_buffer_listener, slot);
    return 0;
}

static void jw__wm_ping(void *data, struct xdg_wm_base *wm_base, uint32_t serial) {
    (void)data;
    xdg_wm_base_pong(wm_base, serial);
}

static const struct xdg_wm_base_listener s_wm_base_listener = {
    .ping = jw__wm_ping,
};

/* A configure ends here: what the toplevel's part of it said becomes the
   window's size. Buffers of the old size go; the next picture makes new
   ones. */
static void jw__surface_configure(void *data, struct xdg_surface *surface, uint32_t serial) {
    (void)data;
    xdg_surface_ack_configure(surface, serial);
    int w = s_window.pending_width, h = s_window.pending_height;
    s_window.pending_width = s_window.pending_height = 0;
    if (w > 0 && h > 0 && w <= JW_WINDOW_SIZE_MAX && h <= JW_WINDOW_SIZE_MAX &&
        (w != s_window.width || h != s_window.height)) {
        jw_log_info("second screen: window is %dx%d", w, h);
        s_window.width = w;
        s_window.height = h;
        jw__buffers_destroy();
        s_window.resized = s_window.configured;   /* the first one isn't a change */
    } else if (s_window.mapped) {
        /* Nothing to draw anew: the acknowledgement goes with a commit of
           its own, or it would wait for the next picture. */
        wl_surface_commit(s_window.surface);
    }
    s_window.configured = true;
}

static const struct xdg_surface_listener s_surface_listener = {
    .configure = jw__surface_configure,
};

static void jw__toplevel_configure(void *data, struct xdg_toplevel *toplevel,
                                   int32_t width, int32_t height, struct wl_array *states) {
    (void)data;
    (void)toplevel;
    (void)states;
    /* 0 leaves the size to the client: it keeps the one it has. */
    s_window.pending_width = width;
    s_window.pending_height = height;
}

static void jw__toplevel_close(void *data, struct xdg_toplevel *toplevel) {
    (void)data;
    (void)toplevel;
    s_window.closed = true;
}

static const struct xdg_toplevel_listener s_toplevel_listener = {
    .configure = jw__toplevel_configure,
    .close = jw__toplevel_close,
};

static void jw__registry_global(void *data, struct wl_registry *registry, uint32_t name,
                                const char *interface, uint32_t version) {
    (void)data;
    if (strcmp(interface, wl_compositor_interface.name) == 0) {
        s_window.compositor = wl_registry_bind(registry, name, &wl_compositor_interface,
                                               version < 4 ? version : 4);
    } else if (strcmp(interface, wl_shm_interface.name) == 0) {
        s_window.shm = wl_registry_bind(registry, name, &wl_shm_interface, 1);
    } else if (strcmp(interface, xdg_wm_base_interface.name) == 0) {
        s_window.wm_base = wl_registry_bind(registry, name, &xdg_wm_base_interface, 1);
        xdg_wm_base_add_listener(s_window.wm_base, &s_wm_base_listener, NULL);
    } else if (strcmp(interface, zwp_linux_dmabuf_v1_interface.name) == 0 && version >= 3) {
        /* 3 still says which kinds it takes as plain events. */
        s_window.dmabuf = wl_registry_bind(registry, name, &zwp_linux_dmabuf_v1_interface, 3);
        zwp_linux_dmabuf_v1_add_listener(s_window.dmabuf, &s_dmabuf_listener, NULL);
    }
}

static void jw__registry_remove(void *data, struct wl_registry *registry, uint32_t name) {
    (void)data;
    (void)registry;
    (void)name;
}

static const struct wl_registry_listener s_registry_listener = {
    .global = jw__registry_global,
    .global_remove = jw__registry_remove,
};

static void jw__window_clear(void) {
    memset(&s_window, 0, sizeof(s_window));
    for (int i = 0; i < JW_WINDOW_BUFFERS; i++) s_window.buffers[i].dma_fd = -1;
    s_window.drawing = -1;
}

int jw_second_window_init(void) {
    /* The session's display, as the OSD finds it. */
    if (!getenv("XDG_RUNTIME_DIR")) setenv("XDG_RUNTIME_DIR", "/var/run", 0);
    if (!getenv("WAYLAND_DISPLAY")) setenv("WAYLAND_DISPLAY", "wayland-0", 0);

    jw__window_clear();
    /* Until the compositor says otherwise: the size Leaf's other windows
       take. */
    s_window.width = jw__env_size("CAT_WINDOW_WIDTH", JW_LEAF_SCREEN_WIDTH);
    s_window.height = jw__env_size("CAT_WINDOW_HEIGHT", JW_LEAF_SCREEN_HEIGHT);

    s_window.display = wl_display_connect(NULL);
    if (!s_window.display) {
        jw_log_error("second screen: no compositor at %s/%s", getenv("XDG_RUNTIME_DIR"),
                     getenv("WAYLAND_DISPLAY"));
        return -1;
    }
    s_window.registry = wl_display_get_registry(s_window.display);
    wl_registry_add_listener(s_window.registry, &s_registry_listener, NULL);
    wl_display_roundtrip(s_window.display);
    if (!s_window.compositor || !s_window.shm || !s_window.wm_base) {
        jw_log_error("second screen: the compositor lacks wl_compositor, wl_shm or xdg_wm_base");
        jw_second_window_shutdown();
        return -1;
    }

    s_window.surface = wl_compositor_create_surface(s_window.compositor);
    if (!s_window.surface) {
        jw_second_window_shutdown();
        return -1;
    }
    /* No input: a touch on this panel goes to nothing of Leaf's. */
    struct wl_region *empty = wl_compositor_create_region(s_window.compositor);
    if (empty) {
        wl_surface_set_input_region(s_window.surface, empty);
        wl_region_destroy(empty);
    }
    s_window.xdg_surface = xdg_wm_base_get_xdg_surface(s_window.wm_base, s_window.surface);
    s_window.toplevel = xdg_surface_get_toplevel(s_window.xdg_surface);
    xdg_surface_add_listener(s_window.xdg_surface, &s_surface_listener, NULL);
    xdg_toplevel_add_listener(s_window.toplevel, &s_toplevel_listener, NULL);
    /* The app id before any commit: see window.h. */
    xdg_toplevel_set_app_id(s_window.toplevel, JW_SECOND_SCREEN_APP_ID);
    xdg_toplevel_set_title(s_window.toplevel, JW_WINDOW_TITLE);
    xdg_toplevel_set_fullscreen(s_window.toplevel, NULL);
    wl_surface_commit(s_window.surface);
    wl_display_roundtrip(s_window.display);
    if (!s_window.configured) {
        jw_log_error("second screen: the compositor never configured the window");
        jw_second_window_shutdown();
        return -1;
    }
    return 0;
}

void jw_second_window_size(int *w, int *h) {
    if (w) *w = s_window.width;
    if (h) *h = s_window.height;
}

bool jw_second_window_resized(void) {
    bool resized = s_window.resized;
    s_window.resized = false;
    return resized;
}

static long long jw__window_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* A buffer the compositor has let go of. It may have said so since the last
   look, or is about to: drawing into one it still shows would be seen. */
static int jw__buffer_pick(void) {
    long long until = jw__window_now_ms() + JW_WINDOW_RELEASE_WAIT_MS;
    for (bool looked = false;; looked = true) {
        int oldest = 0;
        for (int i = 0; i < JW_WINDOW_BUFFERS; i++) {
            if (!s_window.buffers[i].busy) return i;
            if (s_window.buffers[i].shown < s_window.buffers[oldest].shown) oldest = i;
        }
        long long left = until - jw__window_now_ms();
        if (left <= 0 || jw_second_window_lost()) return oldest;
        if (looked) {
            struct pollfd pfd = { .fd = wl_display_get_fd(s_window.display), .events = POLLIN };
            (void)poll(&pfd, 1, (int)left);
        }
        jw_second_window_tick();
    }
}

uint32_t *jw_second_window_begin(int w, int h) {
    s_window.drawing = -1;
    if (!s_window.surface || jw_second_window_lost()) return NULL;
    int pick = jw__buffer_pick();
    /* Looked at only now: the wait may have brought another size. */
    if (w != s_window.width || h != s_window.height) return NULL;
    jw_window_buffer *slot = &s_window.buffers[pick];
    if (!slot->buffer && jw__buffer_create(slot, w, h) != 0) {
        jw_log_warn("second screen: no buffer for %dx%d: %s", w, h, strerror(errno));
        return NULL;
    }
    s_window.drawing = pick;
    jw__buffer_writes(slot, true);
    return slot->pixels;
}

/* Show the buffer handed out last; only the given part of it is new. */
static int jw__commit(int x, int y, int w, int h) {
    int pick = s_window.drawing;
    s_window.drawing = -1;
    if (pick < 0 || !s_window.surface || !s_window.buffers[pick].buffer ||
        jw_second_window_lost()) {
        return -1;
    }
    jw_window_buffer *slot = &s_window.buffers[pick];
    jw__buffer_writes(slot, false);
    /* Ask to be told when this one has been shown: a fade draws its next
       frame then, and none that nobody would see. */
    if (s_window.frame) wl_callback_destroy(s_window.frame);
    s_window.frame = wl_surface_frame(s_window.surface);
    if (s_window.frame) wl_callback_add_listener(s_window.frame, &s_frame_listener, NULL);
    wl_surface_attach(s_window.surface, slot->buffer, 0, 0);
    wl_surface_damage_buffer(s_window.surface, x, y, w, h);
    wl_surface_commit(s_window.surface);
    slot->busy = true;
    slot->shown = ++s_window.commits;
    s_window.mapped = true;
    wl_display_flush(s_window.display);
    return 0;
}

int jw_second_window_commit(void) {
    /* Whatever was drawn into it, it is no picture this file knows. */
    if (s_window.drawing >= 0) s_window.held[s_window.drawing] = 0;
    return jw__commit(0, 0, s_window.width, s_window.height);
}

int jw_second_window_show_area(const uint32_t *picture, int w, int h, unsigned long which,
                               int x, int y, int area_w, int area_h) {
    uint32_t *pixels = picture ? jw_second_window_begin(w, h) : NULL;
    if (!pixels) return -1;
    if (x < 0) { area_w += x; x = 0; }
    if (y < 0) { area_h += y; y = 0; }
    if (area_w > w - x) area_w = w - x;
    if (area_h > h - y) area_h = h - y;
    /* A buffer that holds this picture already needs only the part. */
    bool whole = s_window.held[s_window.drawing] != which || !which || area_w <= 0 || area_h <= 0;
    if (whole) {
        x = y = 0;
        area_w = w;
        area_h = h;
    }
    /* As they are: the buffer's format has no use for a pixel's top byte. */
    for (int row = y; row < y + area_h; row++) {
        memcpy(pixels + (size_t)row * (size_t)w + (size_t)x,
               picture + (size_t)row * (size_t)w + (size_t)x, (size_t)area_w * sizeof(*pixels));
    }
    int pick = s_window.drawing;
    int rc = jw__commit(x, y, area_w, area_h);
    s_window.held[pick] = rc == 0 ? which : 0;
    return rc;
}

int jw_second_window_show(const uint32_t *picture, int w, int h) {
    uint32_t *pixels = picture ? jw_second_window_begin(w, h) : NULL;
    if (!pixels) return -1;
    for (size_t i = 0; i < (size_t)w * (size_t)h; i++) {
        pixels[i] = 0xFF000000u | (picture[i] & 0xFFFFFFu);
    }
    return jw_second_window_commit();
}

bool jw_second_window_frame_ready(void) {
    /* A compositor that has never answered (a headless one in a test) is
       not waited for: the caller's own clock paces the frames then. */
    return s_window.frame == NULL || !s_window.frames_answered;
}

int jw_second_window_event_fd(void) {
    /* A dead connection polls readable forever; stop watching it. */
    if (!s_window.display || jw_second_window_lost()) return -1;
    return wl_display_get_fd(s_window.display);
}

void jw_second_window_tick(void) {
    struct wl_display *display = s_window.display;
    if (!display || wl_display_get_error(display) != 0) return;
    while (wl_display_prepare_read(display) != 0) {
        if (wl_display_dispatch_pending(display) < 0) return;
    }
    struct pollfd pfd = { .fd = wl_display_get_fd(display), .events = POLLIN };
    if (poll(&pfd, 1, 0) > 0) {
        (void)wl_display_read_events(display);
    } else {
        wl_display_cancel_read(display);
    }
    wl_display_dispatch_pending(display);
    wl_display_flush(display);
}

bool jw_second_window_lost(void) {
    if (s_window.lost) return true;
    if (!s_window.display) return false;
    int error = wl_display_get_error(s_window.display);
    if (error == 0) return false;
    jw_log_warn("second screen: lost the compositor connection: %s", strerror(error));
    s_window.lost = true;
    return true;
}

bool jw_second_window_closed(void) {
    return s_window.closed;
}

void jw_second_window_shutdown(void) {
    jw__buffers_destroy();
    if (s_window.frame) wl_callback_destroy(s_window.frame);
    if (s_window.toplevel) xdg_toplevel_destroy(s_window.toplevel);
    if (s_window.xdg_surface) xdg_surface_destroy(s_window.xdg_surface);
    if (s_window.surface) wl_surface_destroy(s_window.surface);
    if (s_window.wm_base) xdg_wm_base_destroy(s_window.wm_base);
    if (s_window.dmabuf) zwp_linux_dmabuf_v1_destroy(s_window.dmabuf);
    if (s_window.shm) wl_shm_destroy(s_window.shm);
    if (s_window.compositor) wl_compositor_destroy(s_window.compositor);
    if (s_window.registry) wl_registry_destroy(s_window.registry);
    if (s_window.display) wl_display_disconnect(s_window.display);
    bool lost = s_window.lost;
    jw__window_clear();
    s_window.lost = lost;
}

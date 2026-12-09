/* Box art for the second screen; see art.h. */
#include "cmd/jawaka-second-screen/art.h"

#include "internal/core/log.h"

/* PNG and JPEG, which is what box art comes as. The OSD's copy of stb_image
   is PNG only and private to its file, so this is a second one. Vendored
   code: its unused helpers are silenced here rather than edited there. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wsign-compare"
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#define STBI_MAX_DIMENSIONS 8192
#include "stb_image.h"
#pragma GCC diagnostic pop

#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define JW_ART_PATH_MAX   1024
#define JW_ART_KEPT       4                       /* scaled pictures kept */
#define JW_ART_FILE_MAX   (32L * 1024L * 1024L)   /* bytes */
#define JW_ART_PIXELS_MAX (16L * 1000L * 1000L)   /* decoded, before scaling */
#define JW_ART_UPSCALE    4.0

typedef struct {
    char path[JW_ART_PATH_MAX];
    int box_w, box_h;
    jw_second_art_state state;
    bool used;
    unsigned long stamp;      /* when it was last asked for */
    jw_second_art art;
} jw_art_slot;

static jw_art_slot s_slots[JW_ART_KEPT];
static unsigned long s_stamp;
static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_wanted = PTHREAD_COND_INITIALIZER;
static pthread_t s_thread;
static bool s_async;
static bool s_stopping;
static int s_notify_fd = -1;

void jw_second_art_fit(int w, int h, int box_w, int box_h, int *out_w, int *out_h) {
    int fit_w = 0, fit_h = 0;
    if (w > 0 && h > 0 && box_w > 0 && box_h > 0) {
        double scale = (double)box_w / w;
        if ((double)box_h / h < scale) scale = (double)box_h / h;
        if (scale > JW_ART_UPSCALE) scale = JW_ART_UPSCALE;
        fit_w = (int)(w * scale + 0.5);
        fit_h = (int)(h * scale + 0.5);
        if (fit_w < 1) fit_w = 1;
        if (fit_h < 1) fit_h = 1;
        if (fit_w > box_w) fit_w = box_w;
        if (fit_h > box_h) fit_h = box_h;
    }
    if (out_w) *out_w = fit_w;
    if (out_h) *out_h = fit_h;
}

/* The whole file, or NULL with `*why` saying what stopped it. */
static unsigned char *jw__read_file(const char *path, long *out_len, const char **why) {
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        *why = strerror(errno);
        return NULL;
    }
    unsigned char *data = NULL;
    long len = 0;
    *why = "could not be read";
    if (fseek(fp, 0, SEEK_END) == 0 && (len = ftell(fp)) >= 0 && fseek(fp, 0, SEEK_SET) == 0) {
        if (len == 0) {
            *why = "empty";
        } else if (len > JW_ART_FILE_MAX) {
            *why = "too large";
        } else {
            data = malloc((size_t)len);
            if (data && fread(data, 1, (size_t)len, fp) != (size_t)len) {
                free(data);
                data = NULL;
            }
        }
    }
    fclose(fp);
    *out_len = len;
    return data;
}

/* One axis of the scaling: for every output position, the input positions
   that count and by how much. A tent as wide as the step from one output
   pixel to the next when shrinking (so every input pixel counts, and nothing
   shimmers), and two input pixels wide when growing (plain bilinear). */
typedef struct {
    int *first;       /* per output: its first input position */
    int *count;       /* per output: how many inputs */
    float *weights;   /* per output: `taps` weights, summing to 1 */
    int taps;
} jw_art_axis;

static void jw__axis_free(jw_art_axis *axis) {
    free(axis->first);
    free(axis->count);
    free(axis->weights);
    memset(axis, 0, sizeof(*axis));
}

static bool jw__axis_make(jw_art_axis *axis, int in_size, int out_size) {
    memset(axis, 0, sizeof(*axis));
    double step = (double)in_size / out_size;
    double support = step > 1.0 ? step : 1.0;
    axis->taps = (int)ceil(support * 2.0) + 3;
    axis->first = malloc(sizeof(int) * (size_t)out_size);
    axis->count = malloc(sizeof(int) * (size_t)out_size);
    axis->weights = malloc(sizeof(float) * (size_t)out_size * (size_t)axis->taps);
    if (!axis->first || !axis->count || !axis->weights) {
        jw__axis_free(axis);
        return false;
    }
    for (int at = 0; at < out_size; at++) {
        double center = (at + 0.5) * step - 0.5;
        int first = (int)floor(center - support);
        int last = (int)ceil(center + support);
        if (first < 0) first = 0;
        if (last > in_size - 1) last = in_size - 1;
        if (last - first + 1 > axis->taps) last = first + axis->taps - 1;
        float *weights = axis->weights + (size_t)at * (size_t)axis->taps;
        double sum = 0.0;
        for (int i = first; i <= last; i++) {
            double weight = 1.0 - fabs(i - center) / support;
            if (weight < 0.0) weight = 0.0;
            weights[i - first] = (float)weight;
            sum += weight;
        }
        if (sum <= 0.0) {
            /* Past the picture's edge: the nearest pixel. */
            first = last = center < 0 ? 0 : in_size - 1;
            weights[0] = 1.0f;
            sum = 1.0;
        }
        for (int i = 0; i <= last - first; i++) weights[i] = (float)(weights[i] / sum);
        axis->first[at] = first;
        axis->count[at] = last - first + 1;
    }
    return true;
}

/* w x h straight RGBA to out_w x out_h premultiplied RGBA. Color is scaled
   premultiplied, so a transparent edge doesn't bleed its hidden color in. */
static uint8_t *jw__scale(const unsigned char *pixels, int w, int h, int out_w, int out_h) {
    jw_art_axis across, down;
    if (!jw__axis_make(&across, w, out_w)) return NULL;
    if (!jw__axis_make(&down, h, out_h)) {
        jw__axis_free(&across);
        return NULL;
    }
    float *rows = malloc(sizeof(float) * (size_t)out_w * (size_t)h * 4u);
    uint8_t *out = malloc((size_t)out_w * (size_t)out_h * 4u);
    if (!rows || !out) {
        free(rows);
        free(out);
        jw__axis_free(&across);
        jw__axis_free(&down);
        return NULL;
    }
    for (int y = 0; y < h; y++) {
        const unsigned char *src_row = pixels + (size_t)y * (size_t)w * 4u;
        float *dst = rows + (size_t)y * (size_t)out_w * 4u;
        for (int x = 0; x < out_w; x++, dst += 4) {
            const float *weights = across.weights + (size_t)x * (size_t)across.taps;
            const unsigned char *src = src_row + (size_t)across.first[x] * 4u;
            float red = 0, green = 0, blue = 0, alpha = 0;
            for (int i = 0; i < across.count[x]; i++, src += 4) {
                float share = weights[i] * src[3];
                red += share * src[0];
                green += share * src[1];
                blue += share * src[2];
                alpha += share;
            }
            dst[0] = red / 255.0f;
            dst[1] = green / 255.0f;
            dst[2] = blue / 255.0f;
            dst[3] = alpha;
        }
    }
    for (int y = 0; y < out_h; y++) {
        const float *weights = down.weights + (size_t)y * (size_t)down.taps;
        uint8_t *dst = out + (size_t)y * (size_t)out_w * 4u;
        for (int x = 0; x < out_w; x++, dst += 4) {
            float sum[4] = { 0, 0, 0, 0 };
            for (int i = 0; i < down.count[y]; i++) {
                const float *src = rows + ((size_t)(down.first[y] + i) * (size_t)out_w +
                                           (size_t)x) * 4u;
                for (int channel = 0; channel < 4; channel++) {
                    sum[channel] += weights[i] * src[channel];
                }
            }
            for (int channel = 0; channel < 4; channel++) {
                float value = sum[channel] + 0.5f;
                dst[channel] = value <= 0.0f ? 0 : value >= 255.0f ? 255 : (uint8_t)value;
            }
            /* Premultiplied color never exceeds its alpha. */
            for (int channel = 0; channel < 3; channel++) {
                if (dst[channel] > dst[3]) dst[channel] = dst[3];
            }
        }
    }
    free(rows);
    jw__axis_free(&across);
    jw__axis_free(&down);
    return out;
}

static bool jw__load(const char *path, int box_w, int box_h, jw_second_art *out) {
    memset(out, 0, sizeof(*out));
    long len = 0;
    const char *why = "";
    unsigned char *file = jw__read_file(path, &len, &why);
    if (!file) {
        jw_log_warn("second screen: no art from %s: %s", path, why);
        return false;
    }
    int w = 0, h = 0, channels = 0;
    unsigned char *pixels = NULL;
    if (stbi_info_from_memory(file, (int)len, &w, &h, &channels) && w > 0 && h > 0 &&
        (long)w * (long)h <= JW_ART_PIXELS_MAX) {
        pixels = stbi_load_from_memory(file, (int)len, &w, &h, &channels, 4);
    }
    free(file);
    if (!pixels) {
        jw_log_warn("second screen: %s isn't a picture this draws", path);
        return false;
    }
    jw_second_art_fit(w, h, box_w, box_h, &out->w, &out->h);
    if (out->w > 0 && out->h > 0) {
        out->rgba = jw__scale(pixels, w, h, out->w, out->h);
    }
    stbi_image_free(pixels);
    if (!out->rgba) {
        memset(out, 0, sizeof(*out));
        return false;
    }
    return true;
}

static void jw__slot_clear(jw_art_slot *slot) {
    free(slot->art.rgba);
    memset(slot, 0, sizeof(*slot));
}

static jw_art_slot *jw__slot_find(const char *path, int box_w, int box_h) {
    for (int i = 0; i < JW_ART_KEPT; i++) {
        jw_art_slot *slot = &s_slots[i];
        if (slot->used && slot->box_w == box_w && slot->box_h == box_h &&
            strcmp(slot->path, path) == 0) {
            return slot;
        }
    }
    return NULL;
}

/* A free slot, else the one asked for longest ago. */
static jw_art_slot *jw__slot_take(void) {
    jw_art_slot *oldest = &s_slots[0];
    for (int i = 0; i < JW_ART_KEPT; i++) {
        if (!s_slots[i].used) return &s_slots[i];
        if (s_slots[i].stamp < oldest->stamp) oldest = &s_slots[i];
    }
    jw__slot_clear(oldest);
    return oldest;
}

static void jw__notify(void) {
    if (s_notify_fd < 0) return;
    ssize_t n;
    do {
        n = write(s_notify_fd, "a", 1);
    } while (n < 0 && errno == EINTR);
}

/* The pending picture asked for last: the one on screen now, while a list
   scrolls past the others. */
static void *jw__worker(void *arg) {
    (void)arg;
    pthread_mutex_lock(&s_lock);
    while (!s_stopping) {
        jw_art_slot *next = NULL;
        for (int i = 0; i < JW_ART_KEPT; i++) {
            jw_art_slot *slot = &s_slots[i];
            if (slot->used && slot->state == JW_SECOND_ART_PENDING &&
                (!next || slot->stamp > next->stamp)) {
                next = slot;
            }
        }
        if (!next) {
            pthread_cond_wait(&s_wanted, &s_lock);
            continue;
        }
        char path[JW_ART_PATH_MAX];
        snprintf(path, sizeof(path), "%s", next->path);
        int box_w = next->box_w, box_h = next->box_h;
        pthread_mutex_unlock(&s_lock);

        jw_second_art art;
        bool loaded = jw__load(path, box_w, box_h, &art);

        pthread_mutex_lock(&s_lock);
        /* The slot may have gone to another picture meanwhile. */
        jw_art_slot *slot = jw__slot_find(path, box_w, box_h);
        if (slot && slot->state == JW_SECOND_ART_PENDING) {
            slot->art = art;
            slot->state = loaded ? JW_SECOND_ART_READY : JW_SECOND_ART_NONE;
            jw__notify();
        } else {
            free(art.rgba);
        }
    }
    pthread_mutex_unlock(&s_lock);
    return NULL;
}

jw_second_art_state jw_second_art_get(const char *path, int box_w, int box_h,
                                      const jw_second_art **out) {
    if (out) *out = NULL;
    if (!path || !path[0] || strlen(path) >= JW_ART_PATH_MAX || box_w <= 0 || box_h <= 0) {
        return JW_SECOND_ART_NONE;
    }
    pthread_mutex_lock(&s_lock);
    jw_art_slot *slot = jw__slot_find(path, box_w, box_h);
    if (!slot) {
        slot = jw__slot_take();
        slot->used = true;
        snprintf(slot->path, sizeof(slot->path), "%s", path);
        slot->box_w = box_w;
        slot->box_h = box_h;
        if (s_async) {
            slot->state = JW_SECOND_ART_PENDING;
            pthread_cond_signal(&s_wanted);
        } else {
            slot->state = jw__load(path, box_w, box_h, &slot->art) ? JW_SECOND_ART_READY
                                                                   : JW_SECOND_ART_NONE;
        }
    }
    slot->stamp = ++s_stamp;
    jw_second_art_state state = slot->state;
    if (state == JW_SECOND_ART_READY && out) *out = &slot->art;
    pthread_mutex_unlock(&s_lock);
    return state;
}

int jw_second_art_async_start(int notify_fd) {
    if (s_async) return 0;
    s_notify_fd = notify_fd;
    s_stopping = false;
    if (pthread_create(&s_thread, NULL, jw__worker, NULL) != 0) {
        s_notify_fd = -1;
        return -1;
    }
    s_async = true;
    return 0;
}

void jw_second_art_shutdown(void) {
    if (s_async) {
        pthread_mutex_lock(&s_lock);
        s_stopping = true;
        pthread_cond_signal(&s_wanted);
        pthread_mutex_unlock(&s_lock);
        pthread_join(s_thread, NULL);
        s_async = false;
        s_notify_fd = -1;
    }
    for (int i = 0; i < JW_ART_KEPT; i++) jw__slot_clear(&s_slots[i]);
    s_stamp = 0;
}

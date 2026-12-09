/* The status view's icons; see icons.h. Each is a function over the unit
   square, which paint.c turns into pixels. */
#include "cmd/jawaka-second-screen/icons.h"

#include <math.h>
#include <stdbool.h>

#define JW_PI 3.14159265358979323846

typedef struct {
    int level;   /* 0..100, or -1 */
    int steps;   /* of three */
} jw_icon_ctx;

int jw_second_icon_steps(int level) {
    if (level < 0) return 3;
    if (level == 0) return 0;
    if (level <= 33) return 1;
    return level <= 66 ? 2 : 3;
}

static bool jw__in_box(double u, double v, double x0, double y0, double x1, double y1,
                       double radius) {
    if (u < x0 || u > x1 || v < y0 || v > y1) return false;
    double cx = u < x0 + radius ? x0 + radius : u > x1 - radius ? x1 - radius : u;
    double cy = v < y0 + radius ? y0 + radius : v > y1 - radius ? y1 - radius : v;
    double dx = u - cx, dy = v - cy;
    return dx * dx + dy * dy <= radius * radius;
}

/* Within `half` of the line from (ax, ay) to (bx, by): a stroke with round
   ends. */
static bool jw__on_line(double u, double v, double ax, double ay, double bx, double by,
                        double half) {
    double dx = bx - ax, dy = by - ay;
    double along = ((u - ax) * dx + (v - ay) * dy) / (dx * dx + dy * dy);
    if (along < 0.0) along = 0.0;
    if (along > 1.0) along = 1.0;
    double px = u - (ax + along * dx), py = v - (ay + along * dy);
    return px * px + py * py <= half * half;
}

/* On the part of a ring around (cx, cy) that opens `spread` radians either
   side of the direction (toward_x, toward_y). */
static bool jw__on_arc(double u, double v, double cx, double cy, double radius, double half,
                       double toward_x, double toward_y, double spread) {
    double dx = u - cx, dy = v - cy;
    double dist = sqrt(dx * dx + dy * dy);
    if (dist < radius - half || dist > radius + half || dist <= 0.0) return false;
    double cosine = (dx * toward_x + dy * toward_y) / dist;
    return cosine >= cos(spread);
}

/* Even-odd: inside when a ray to the right crosses the outline an odd number
   of times. */
static bool jw__in_polygon(double u, double v, const double (*points)[2], int count) {
    bool inside = false;
    for (int i = 0, j = count - 1; i < count; j = i++) {
        double xi = points[i][0], yi = points[i][1];
        double xj = points[j][0], yj = points[j][1];
        if ((yi > v) != (yj > v) && u < (xj - xi) * (v - yi) / (yj - yi) + xi) {
            inside = !inside;
        }
    }
    return inside;
}

/* The battery's case: an outline and the nub at its positive end. */
static bool jw__battery_case(double u, double v) {
    if (jw__in_box(u, v, 0.89, 0.39, 0.98, 0.61, 0.03)) return true;
    return jw__in_box(u, v, 0.02, 0.21, 0.86, 0.79, 0.11) &&
           !jw__in_box(u, v, 0.09, 0.28, 0.79, 0.72, 0.05);
}

static jw_second_shape_part jw__battery(double u, double v, const void *ctx) {
    const jw_icon_ctx *icon = ctx;
    if (jw__battery_case(u, v)) return JW_SECOND_SHAPE_LIT;
    if (icon->level <= 0) return JW_SECOND_SHAPE_OUT;
    /* The charge, from the left: a sliver even at 1%, so it never reads as
       an empty case while there is some left. */
    double span = 0.745 - 0.135;
    double reach = 0.135 + span * (icon->level > 100 ? 100 : icon->level) / 100.0;
    if (reach < 0.135 + 0.07) reach = 0.135 + 0.07;
    return jw__in_box(u, v, 0.135, 0.325, reach, 0.675, 0.025) ? JW_SECOND_SHAPE_LIT
                                                               : JW_SECOND_SHAPE_OUT;
}

static jw_second_shape_part jw__charging(double u, double v, const void *ctx) {
    (void)ctx;
    static const double bolt[][2] = {
        { 0.50, 0.30 }, { 0.29, 0.53 }, { 0.43, 0.53 },
        { 0.38, 0.70 }, { 0.59, 0.47 }, { 0.45, 0.47 },
    };
    if (jw__battery_case(u, v) || jw__in_polygon(u, v, bolt, 6)) return JW_SECOND_SHAPE_LIT;
    return JW_SECOND_SHAPE_OUT;
}

static jw_second_shape_part jw__wifi(double u, double v, const void *ctx) {
    const jw_icon_ctx *icon = ctx;
    const double cx = 0.5, cy = 0.80;
    double dx = u - cx, dy = v - cy;
    if (dx * dx + dy * dy <= 0.085 * 0.085) {
        return icon->steps > 0 ? JW_SECOND_SHAPE_LIT : JW_SECOND_SHAPE_DIM;
    }
    static const double radii[] = { 0.27, 0.47, 0.67 };
    for (int bar = 0; bar < 3; bar++) {
        if (jw__on_arc(u, v, cx, cy, radii[bar], 0.055, 0.0, -1.0, 47.0 * JW_PI / 180.0)) {
            return bar < icon->steps ? JW_SECOND_SHAPE_LIT : JW_SECOND_SHAPE_DIM;
        }
    }
    return JW_SECOND_SHAPE_OUT;
}

static jw_second_shape_part jw__bluetooth(double u, double v, const void *ctx) {
    (void)ctx;
    const double half = 0.045;
    bool on = jw__on_line(u, v, 0.50, 0.06, 0.50, 0.94, half) ||
              jw__on_line(u, v, 0.50, 0.06, 0.73, 0.29, half) ||
              jw__on_line(u, v, 0.73, 0.29, 0.27, 0.71, half) ||
              jw__on_line(u, v, 0.50, 0.94, 0.73, 0.71, half) ||
              jw__on_line(u, v, 0.73, 0.71, 0.27, 0.29, half);
    return on ? JW_SECOND_SHAPE_LIT : JW_SECOND_SHAPE_OUT;
}

static jw_second_shape_part jw__volume(double u, double v, const void *ctx) {
    const jw_icon_ctx *icon = ctx;
    static const double cone[][2] = {
        { 0.26, 0.37 }, { 0.50, 0.15 }, { 0.50, 0.85 }, { 0.26, 0.63 },
    };
    if (jw__in_box(u, v, 0.06, 0.37, 0.27, 0.63, 0.03) || jw__in_polygon(u, v, cone, 4)) {
        return JW_SECOND_SHAPE_LIT;
    }
    static const double radii[] = { 0.17, 0.31, 0.45 };
    for (int wave = 0; wave < 3; wave++) {
        if (jw__on_arc(u, v, 0.50, 0.50, radii[wave], 0.045, 1.0, 0.0, 42.0 * JW_PI / 180.0)) {
            return wave < icon->steps ? JW_SECOND_SHAPE_LIT : JW_SECOND_SHAPE_DIM;
        }
    }
    return JW_SECOND_SHAPE_OUT;
}

static jw_second_shape_part jw__brightness(double u, double v, const void *ctx) {
    (void)ctx;
    double dx = u - 0.5, dy = v - 0.5;
    if (dx * dx + dy * dy <= 0.19 * 0.19) return JW_SECOND_SHAPE_LIT;
    for (int ray = 0; ray < 8; ray++) {
        double angle = ray * JW_PI / 4.0;
        double x = cos(angle), y = sin(angle);
        if (jw__on_line(u, v, 0.5 + 0.31 * x, 0.5 + 0.31 * y,
                        0.5 + 0.44 * x, 0.5 + 0.44 * y, 0.04)) {
            return JW_SECOND_SHAPE_LIT;
        }
    }
    return JW_SECOND_SHAPE_OUT;
}

void jw_second_icon_draw(jw_second_canvas *canvas, jw_second_icon icon, int level,
                         int x, int y, int size, uint32_t lit_rgb, uint32_t dim_rgb) {
    jw_second_shape_fn shape = NULL;
    switch (icon) {
        case JW_SECOND_ICON_BATTERY:    shape = jw__battery; break;
        case JW_SECOND_ICON_CHARGING:   shape = jw__charging; break;
        case JW_SECOND_ICON_WIFI:       shape = jw__wifi; break;
        case JW_SECOND_ICON_BLUETOOTH:  shape = jw__bluetooth; break;
        case JW_SECOND_ICON_VOLUME:     shape = jw__volume; break;
        case JW_SECOND_ICON_BRIGHTNESS: shape = jw__brightness; break;
        case JW_SECOND_ICON_NONE:       break;
    }
    if (!shape) return;
    jw_icon_ctx ctx = { .level = level, .steps = jw_second_icon_steps(level) };
    jw_second_paint_shape(canvas, x, y, size, shape, &ctx, lit_rgb, dim_rgb);
}

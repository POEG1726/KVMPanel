/* kchart: the Dashboard's line and area charts drawn straight into an ARGB8888 frame, shared by the
 * LVGL and Qt front ends.
 *
 * A chart is drawn in place, inside a clip rectangle the framework hands over while it renders (LVGL's
 * draw event layer, Qt's QSGRenderNode painter target), so there is no per-chart image to repaint and
 * copy. Drawing any split of a chart into clip rectangles gives exactly the pixels of one full draw.
 *
 * Geometry follows the design's SVG: a viewBox (vw x vh) stretched onto the box inside its 1 px border
 * (preserveAspectRatio="none"), the newest sample at x0, the n_max-th at x1. The box itself (rounded
 * fill and border) and the horizontal grid are drawn too, so a front end only places the box. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define KC_MAX_SAMPLES 120
#define KC_MAX_SERIES 4

typedef struct {
    int x, y, w, h;
} kc_rect;

typedef struct {
    uint32_t * px;      /* ARGB8888: 0xAARRGGBB words (B, G, R, A bytes on little-endian) */
    int stride;         /* in pixels */
    int w, h;           /* the frame's size, for bounds */
    bool premultiplied; /* colour channels premultiplied by alpha (Qt's ARGB32_Premultiplied) */
} kc_target;

typedef struct {
    const float * v;     /* samples, newest first; NAN = no sample (a gap) */
    int n;               /* <= KC_MAX_SAMPLES */
    float lo, hi;        /* value range: lo at y_bottom, hi at y_top; values outside are clamped */
    uint32_t color;      /* 0xRRGGBB */
    uint8_t fill_top;    /* fill alpha under the line at the series' highest point */
    uint8_t fill_bottom; /* fill alpha at the floor (== fill_top for a flat fill), like an SVG
                            objectBoundingBox gradient from the line's top to the floor */
} kc_series;

typedef struct {
    kc_rect box;          /* outer box, in frame pixels */
    int radius;           /* outer corner radius in px */
    uint32_t bg;          /* box fill 0xRRGGBB ... */
    uint8_t bg_a;         /* ... and alpha (0 = none) */
    uint32_t border;      /* 1 px border inside the box 0xRRGGBB ... */
    uint8_t border_a;     /* ... and alpha (0 = none) */
    int grid;             /* horizontal lines splitting the inner box into this many bands (0 = none) */
    uint8_t grid_a;       /* white grid line alpha */
    float vw, vh;         /* viewBox mapped onto the inner box */
    float x0, x1;         /* viewBox x of the newest sample and of sample n_max - 1 */
    int n_max;            /* samples from x0 to x1 */
    float y_top, y_bottom;/* viewBox y of hi and of lo */
    float y_floor;        /* viewBox y the fill reaches down to */
    float line_w;         /* line width in px (the design's non-scaling stroke) */
    uint8_t opa;          /* opacity of the whole chart, 255 = opaque */
} kc_chart;

/* The design's three looks for a box of w x h px (pages.html): the row sparkline (svg 84x18), the big
 * chart (svg 200x58, three grid lines) and the AI decode chart (600x300, gradient fill, grid). The
 * series fill alphas to use with them are in the comments in kc.c. */
kc_chart kc_spark(kc_rect box);
kc_chart kc_big(kc_rect box);
kc_chart kc_decode(kc_rect box);

/* Draw the chart and its series (in order: box, grid, all fills, all lines) into t, touching only the
 * pixels inside clip (frame coordinates) and the box. Boxes are drawn up to 2048 x 2048 px. Uses static
 * scratch buffers: call it from one thread only. */
void kc_draw(const kc_target * t, kc_rect clip, const kc_chart * c, const kc_series * s, int ns);

#ifdef __cplusplus
}
#endif

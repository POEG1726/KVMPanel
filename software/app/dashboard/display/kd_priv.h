/* kdisp internals shared by the core and the backends. */
#ifndef KD_PRIV_H
#define KD_PRIV_H

#include "kd.h"
#include <stddef.h>

#ifndef KD_DS
#define KD_DS 8          /* background samples are KD_DS x KD_DS screen pixels; -DKD_DS=16 quarters the work */
#endif
#define KD_GLASS_MAX 32
#define KD_REGION_MAX 16

typedef struct {
    uint32_t * px;       /* CPU mapping */
    int w, h, stride;    /* stride in pixels */
    int fd;              /* dma-buf fd (disp2), -1 for plain memory */
    size_t size;
} kd_buffer;

typedef struct {
    kd_rect r[KD_REGION_MAX];
    int n;
} kd_region;

typedef struct {
    float r, g, b;
} kd_rgbf;

typedef struct {
    int lw, lh;                    /* sample grid with a one-sample margin on each side */
    float lut[1024];
#define A2_N 2048
    float a2[3][2][A2_N];          /* per disc and blur: alpha by squared distance (bg.c) */
    kd_rgbf col[3], col_from[3], col_to[3];
    int64_t col_t0, last_ms;
    float inten, inten_target;
    bool phase_set;
    int64_t phase_ms, phase_t0;
    kd_rect glass[KD_GLASS_MAX];   /* UI coordinates */
    int nglass;
    uint8_t * gmask;               /* samples under glass */
    uint32_t * last;               /* the previous picture, to skip identical frames */
    bool have_last;
} kd_bg;

typedef struct kd_backend_ops kd_backend_ops;

struct kd_display {
    const kd_backend_ops * ops;
    void * be;                     /* backend state */
    kd_config cfg;
    int pw, ph, uw, uh;            /* panel and UI size */
    uint32_t * canvas;             /* UI orientation, stride uw */
    kd_region pending;             /* canvas damage not yet moved to any panel buffer */
    kd_buffer fg[2], bgb[2];
    kd_region fg_missing[2];       /* damage each fg buffer has not received yet */
    int fg_front, bg_front;        /* buffer index on screen; -1 none yet */
    bool fg_shown, bg_shown;       /* layer enabled on screen */
    bool asleep, repaint;
    kd_bg bg;
    kd_stats stats;
};

struct kd_backend_ops {
    const char * name;
    /* Sets d->pw, d->ph (the panel); 0 or -1. */
    int (*open)(kd_display * d);
    int (*alloc)(kd_display * d, kd_buffer * b, int w, int h);
    void (*release)(kd_display * d, kd_buffer * b);
    /* Show buffer bg_idx / fg_idx (-1: layer off); either may be unchanged. Takes effect at the next
     * vsync; the buffers shown before stay untouched until wait_vsync returns. */
    int (*commit)(kd_display * d, int bg_idx, int fg_idx);
    int (*wait_vsync)(kd_display * d);
    void (*close)(kd_display * d);
    /* Optional: around CPU writes to a buffer (dma-buf cache maintenance). */
    void (*cpu_begin)(kd_display * d, kd_buffer * b);
    void (*cpu_end)(kd_display * d, kd_buffer * b);
};

extern const kd_backend_ops kd_disp2_ops;  /* NULL-safe: absent when built without the disp2 header */
extern const kd_backend_ops kd_soft_ops;
extern const bool kd_have_disp2;

/* bg.c */
void kd_bg_init(kd_display * d);
void kd_bg_free(kd_display * d);
/* Computes the picture for now_ms into out (lw x lh); false when it equals the previous one. */
bool kd_bg_render(kd_display * d, int64_t now_ms, uint32_t * out, int out_stride);

/* fg.c */
void kd_region_add(kd_region * g, kd_rect r);
void kd_ui_to_panel_rect(const kd_display * d, kd_rect ui, kd_rect * panel);
void kd_ui_to_panel_pt(const kd_display * d, float ux, float uy, float * px, float * py);
/* Copies or rotates the UI rectangle r of the canvas into a panel buffer; returns the pixel count. */
uint64_t kd_transfer(const kd_display * d, kd_rect r, kd_buffer * dst);

/* soft.c: the DE model (bilinear upscale of the background, foreground over it), panel orientation */
void kd_soft_compose(const kd_display * d, const kd_buffer * bg, const kd_buffer * fg, bool fg_on,
                     uint32_t * out, int out_stride);

#endif

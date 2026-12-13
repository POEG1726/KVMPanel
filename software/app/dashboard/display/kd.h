/* kdisp: the Dashboard's display layer, shared by the LVGL and Qt front ends.
 *
 * The T113 display engine (DE2, vendor disp2 driver) composites hardware layers while it scans out, so
 * the picture is split in two layers and neither framework draws the background:
 *
 *   background  VI channel, a small XRGB8888 image (one sample per 8x8 screen pixels) of the three
 *               blurred glows, recomputed by the CPU on every frame and upscaled by the DE scaler;
 *   foreground  UI channel, the framework's ARGB8888 picture at full resolution over a transparent
 *               screen. Only the rectangles the framework reports as damaged are copied, or rotated
 *               for the landscape UI on the portrait panel, into the layer's back buffer.
 *
 * The framework draws into a canvas in UI orientation (kd_canvas) and reports damage; kd_frame()
 * recomputes the background, moves the damage into the panel's back buffers, commits both layers and
 * waits for the next vsync, after which the previous buffers are free again. Asleep, nothing is
 * computed and both layers are off, so the DE does not read memory either.
 *
 * Backends: "disp2" (the board: /dev/disp layers, dma-heap buffers, /dev/fb0 vsync) and "soft" (a PC:
 * plain memory and a software model of the DE blend, for previews, screenshots and tests). */
#ifndef KD_H
#define KD_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct kd_display kd_display;

/* How the UI is turned onto the panel, clockwise. The panel is portrait (1080x1920); the landscape UI
 * uses KD_ROT_90 or KD_ROT_270 depending on how the panel sits in the case. */
typedef enum { KD_ROT_0 = 0, KD_ROT_90 = 90, KD_ROT_180 = 180, KD_ROT_270 = 270 } kd_rotation;

typedef struct {
    int x, y, w, h;
} kd_rect;

typedef struct {
    const char * backend;   /* "disp2", "soft" or NULL: KD_BACKEND, else disp2 when /dev/disp exists */
    kd_rotation rotation;   /* UI to panel */
    bool premultiplied;     /* the canvas holds premultiplied alpha (Qt) rather than straight (LVGL) */
    int panel_w, panel_h;   /* soft backend only; disp2 asks the driver. 0: 1080 x 1920 */
    int soft_vsync_hz;      /* soft backend: pace kd_frame like a panel; 0 returns at once */
} kd_config;

typedef enum { KD_PAL_HOME, KD_PAL_AI, KD_PAL_MEDIA, KD_PAL_CALM, KD_PAL_COUNT } kd_palette;

kd_display * kd_open(const kd_config * cfg);   /* NULL on failure, with the reason on stderr */
void kd_close(kd_display * d);
const char * kd_backend(const kd_display * d);

/* The UI size: panel size with width and height swapped for 90 and 270. */
int kd_ui_width(const kd_display * d);
int kd_ui_height(const kd_display * d);

/* The canvas: ARGB8888 in UI orientation, stride in pixels. Transparent pixels show the background.
 * The framework draws here at any time between frames and reports what it touched. */
uint32_t * kd_canvas(kd_display * d, int * stride);
void kd_damage(kd_display * d, kd_rect r);     /* UI coordinates, clipped */
void kd_damage_all(kd_display * d);

/* Background (the E2 design's .bg). Palette changes fade over 1.2 s, intensity is the CSS --int. */
void kd_bg_palette(kd_display * d, kd_palette p);
void kd_bg_intensity(kd_display * d, float opacity);
/* Translucent panels (cards, dock) in UI coordinates: the glows under them get the extra
 * backdrop-filter blur(14px). Replaces the previous list; n <= 32. */
void kd_bg_glass(kd_display * d, const kd_rect * r, int n);
void kd_bg_phase(kd_display * d, int64_t ms);  /* fix the drift clock (screenshots); <0 frees it */
void kd_bg_snap(kd_display * d);               /* finish fades now */

/* One frame: recompute the background for now_ms (a monotonic clock in ms), move the canvas damage to
 * the panel, commit and wait for vsync. Returns 0, or -1 on a driver error. Asleep it returns 1 at
 * once without touching anything. */
int kd_frame(kd_display * d, int64_t now_ms);

/* Asleep both layers are off and kd_frame does nothing; waking repaints everything. */
void kd_sleep(kd_display * d, bool asleep);
bool kd_asleep(const kd_display * d);

/* The composited picture in UI orientation (XRGB8888, ui_w x ui_h, stride ui_w): the soft backend's
 * model of what the DE shows. Returns false on disp2. */
bool kd_snapshot(kd_display * d, uint32_t * out);

typedef struct {
    uint64_t frames, bg_us, fg_us, commit_us, fg_pixels;
} kd_stats;
void kd_get_stats(kd_display * d, kd_stats * s, bool reset);

int64_t kd_now_ms(void);                        /* CLOCK_MONOTONIC in ms */

#ifdef __cplusplus
}
#endif
#endif

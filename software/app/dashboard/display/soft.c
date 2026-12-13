/* The soft backend: buffers in plain memory and a software model of what DE2 shows (the background
 * upscaled bilinearly, the foreground blended over it), for PC previews, screenshots and tests. */
#include "kd_priv.h"
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct {
    int64_t next_vsync_us;
} soft_state;

static int64_t mono_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

static int soft_open(kd_display * d)
{
    d->pw = d->cfg.panel_w > 0 ? d->cfg.panel_w : 1080;
    d->ph = d->cfg.panel_h > 0 ? d->cfg.panel_h : 1920;
    d->be = calloc(1, sizeof(soft_state));
    return d->be ? 0 : -1;
}

static int soft_alloc(kd_display * d, kd_buffer * b, int w, int h)
{
    (void)d;
    b->px = calloc((size_t)w * h, 4);
    b->w = w;
    b->h = h;
    b->stride = w;
    b->fd = -1;
    b->size = (size_t)w * h * 4;
    return b->px ? 0 : -1;
}

static void soft_release(kd_display * d, kd_buffer * b)
{
    (void)d;
    free(b->px);
    b->px = NULL;
}

static int soft_commit(kd_display * d, int bg_idx, int fg_idx)
{
    (void)d;
    (void)bg_idx;
    (void)fg_idx;
    return 0;
}

static int soft_wait(kd_display * d)
{
    soft_state * s = d->be;
    if(d->cfg.soft_vsync_hz <= 0) return 0;
    const int64_t period = 1000000 / d->cfg.soft_vsync_hz, now = mono_us();
    if(s->next_vsync_us <= now) s->next_vsync_us = now + period;
    struct timespec t = {(time_t)((s->next_vsync_us - now) / 1000000), (long)((s->next_vsync_us - now) % 1000000) * 1000};
    nanosleep(&t, NULL);
    s->next_vsync_us += period;
    return 0;
}

static void soft_close(kd_display * d)
{
    free(d->be);
    d->be = NULL;
}

const kd_backend_ops kd_soft_ops = {"soft", soft_open, soft_alloc, soft_release, soft_commit, soft_wait, soft_close, 0, 0};

static inline uint32_t lerp_px(uint32_t a, uint32_t b, uint32_t w) /* w in 0..256 */
{
    uint32_t rb = (((a & 0xff00ff) * (256 - w) + (b & 0xff00ff) * w) >> 8) & 0xff00ff;
    uint32_t g = (((a & 0x00ff00) * (256 - w) + (b & 0x00ff00) * w) >> 8) & 0x00ff00;
    return rb | g;
}

/* Screen x maps to sample coordinate (x + .5) / DS + 1 (sample k centred at k + .5): the layer is shown
 * with crop (1, 1, PW / DS, PH / DS), which is what the disp2 backend asks the DE scaler for. */
void kd_soft_compose(const kd_display * d, const kd_buffer * bg, const kd_buffer * fg, bool fg_on,
                     uint32_t * out, int out_stride)
{
    const bool pm = d->cfg.premultiplied;
    for(int y = 0; y < d->ph; y++) {
        uint32_t * o = out + (size_t)y * out_stride;
        uint32_t row[4096];
        if(bg->px) {
            const int fy = (y * 256 + 128) / KD_DS - 128 + 256, i = fy >> 8;
            const uint32_t vw = (uint32_t)(fy & 255);
            const uint32_t * r0 = bg->px + (size_t)i * bg->stride, * r1 = r0 + bg->stride;
            for(int x = 0; x < d->pw && x < 4096; x++) {
                const int fx = (x * 256 + 128) / KD_DS - 128 + 256, j = fx >> 8;
                const uint32_t hw = (uint32_t)(fx & 255);
                row[x] = lerp_px(lerp_px(r0[j], r0[j + 1], hw), lerp_px(r1[j], r1[j + 1], hw), vw);
            }
        }
        else memset(row, 0, sizeof row);
        const uint32_t * f = fg_on && fg->px ? fg->px + (size_t)y * fg->stride : NULL;
        for(int x = 0; x < d->pw && x < 4096; x++) {
            const uint32_t c = row[x];
            if(!f) {
                o[x] = c & 0xffffff;
                continue;
            }
            const uint32_t p = f[x], al = p >> 24, na = 255 - al;
            /* straight: p * a + c * (1 - a); premultiplied: p + c * (1 - a) */
            const uint32_t ka = pm ? 255 : al;
            uint32_t rb = (p & 0xff00ff) * ka + (c & 0xff00ff) * na + 0x800080;
            rb = ((rb + ((rb >> 8) & 0xff00ff)) >> 8) & 0xff00ff;
            uint32_t g = (p & 0x00ff00) * ka + (c & 0x00ff00) * na + 0x008000;
            g = ((g + ((g >> 8) & 0x00ff00)) >> 8) & 0x00ff00;
            o[x] = rb | g;
        }
    }
}

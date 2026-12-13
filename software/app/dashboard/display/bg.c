/* The E2 background (pages.html .bg): three discs, 55 % of a box 1.4x the UI, mix-blend screen, the group
 * blurred by 90 px and shown at opacity --int over #07090d. The discs drift with the CSS keyframes
 * (translate + scale, ease-in-out, alternate, 18/22/26 s).
 *
 * The picture is computed analytically rather than by blending pre-blurred images: a blurred disc is
 * 0.5 erfc((r - R) / (sigma sqrt 2)) radially, combined with the screen blend of premultiplied colours.
 * It has no detail finer than the 90 px blur, so one sample per 8x8 pixels upscaled bilinearly (the DE
 * scaler on the board) is exact to well under one 8-bit level. The samples are laid out in the panel's
 * orientation with the disc centres placed in UI coordinates and turned, so the landscape design shows
 * on the portrait panel while nothing is rotated per frame.
 *
 * backdrop-filter: blur(14px) under the cards and the dock: a Gaussian blur of a Gaussian blur is one
 * Gaussian with the variances added, so under a glass panel the discs use sigma = sqrt(90^2 + 14^2).
 *
 * Ported from the LVGL prototype (feat/panel-lvgl-e2, prototypes/lvgl/bg.c) without the LVGL types. */
#include "kd_priv.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define SIGMA 90.0f
#define SIGMA_GLASS 91.08f /* sqrt(90^2 + 14^2) */
#define LUT_N 1024
#define LUT_U 4.0f         /* the LUT covers u = (r - R) / sigma in [-4, 4] */
#define FADE_MS 1200

static const uint32_t palettes[KD_PAL_COUNT][3] = {
    [KD_PAL_HOME] = {0x1e6fd9, 0x1fa36b, 0x8a4fd8},
    [KD_PAL_AI] = {0xc2541f, 0x1e6fd9, 0x8a4fd8},
    [KD_PAL_MEDIA] = {0xe0702a, 0x2e64c8, 0x6d3aa0},
    [KD_PAL_CALM] = {0x1e5fa8, 0x1a8f86, 0x3f3a86},
};

static kd_rgbf hex(uint32_t c)
{
    return (kd_rgbf){((c >> 16) & 255) / 255.f, ((c >> 8) & 255) / 255.f, (c & 255) / 255.f};
}

static float ease_in_out(float p) /* cubic-bezier(.42,0,.58,1), solved numerically */
{
    float lo = 0, hi = 1, t = p;
    for(int i = 0; i < 18; i++) {
        t = (lo + hi) / 2;
        float x = 3 * (1 - t) * (1 - t) * t * .42f + 3 * (1 - t) * t * t * .58f + t * t * t;
        if(x < p) lo = t;
        else hi = t;
    }
    return 3 * (1 - t) * t * t + t * t * t;
}

void kd_bg_init(kd_display * d)
{
    kd_bg * b = &d->bg;
    b->lw = (d->pw + KD_DS - 1) / KD_DS + 2;
    b->lh = (d->ph + KD_DS - 1) / KD_DS + 2;
    for(int i = 0; i < LUT_N; i++) {
        float u = (i / (float)(LUT_N - 1) * 2 - 1) * LUT_U;
        b->lut[i] = .5f * erfcf(u / sqrtf(2.f));
    }
    for(int i = 0; i < 3; i++) b->col[i] = b->col_from[i] = b->col_to[i] = hex(palettes[KD_PAL_HOME][i]);
    b->inten = b->inten_target = .4f;
    b->col_t0 = b->last_ms = -1;
    b->gmask = calloc((size_t)b->lw * b->lh, 1);
    b->last = calloc((size_t)b->lw * b->lh, 4);
}

void kd_bg_free(kd_display * d)
{
    free(d->bg.gmask);
    free(d->bg.last);
    d->bg.gmask = NULL;
    d->bg.last = NULL;
}

void kd_bg_palette(kd_display * d, kd_palette p)
{
    kd_bg * b = &d->bg;
    if((unsigned)p >= KD_PAL_COUNT) return;
    kd_rgbf want[3];
    for(int i = 0; i < 3; i++) want[i] = hex(palettes[p][i]);
    if(!memcmp(want, b->col_to, sizeof want)) return;
    memcpy(b->col_from, b->col, sizeof b->col);
    memcpy(b->col_to, want, sizeof want);
    b->col_t0 = -1; /* starts at the next frame */
}

void kd_bg_intensity(kd_display * d, float v)
{
    if(!isfinite(v)) return;
    d->bg.inten_target = v < 0 ? 0 : v > 1 ? 1 : v;
}

void kd_bg_glass(kd_display * d, const kd_rect * r, int n)
{
    if(n < 0) n = 0;
    if(n > KD_GLASS_MAX) n = KD_GLASS_MAX;
    if(n) memcpy(d->bg.glass, r, sizeof *r * (size_t)n);
    d->bg.nglass = n;
}

void kd_bg_phase(kd_display * d, int64_t ms)
{
    d->bg.phase_set = ms >= 0;
    d->bg.phase_ms = ms;
    d->bg.phase_t0 = -1;
}

void kd_bg_snap(kd_display * d)
{
    kd_bg * b = &d->bg;
    b->inten = b->inten_target;
    memcpy(b->col, b->col_to, sizeof b->col);
    memcpy(b->col_from, b->col_to, sizeof b->col);
    b->col_t0 = 0;
}

/* Samples whose centre lies under a glass panel. Rounded corners are ignored: there the two pictures
 * differ by a level or two, as they do across the edge, where the upscale blends them over 8 px. */
static void glass_mask(kd_display * d)
{
    kd_bg * b = &d->bg;
    memset(b->gmask, 0, (size_t)b->lw * b->lh);
    for(int i = 0; i < b->nglass; i++) {
        kd_rect a;
        kd_ui_to_panel_rect(d, b->glass[i], &a);
        if(a.w <= 0 || a.h <= 0) continue;
        /* sample k (with the margin) has its centre at screen (k - 1 + .5) * DS */
        int lx1 = (int)ceilf(a.x / (float)KD_DS - .5f) + 1, lx2 = (int)floorf((a.x + a.w) / (float)KD_DS - .5f) + 1;
        int ly1 = (int)ceilf(a.y / (float)KD_DS - .5f) + 1, ly2 = (int)floorf((a.y + a.h) / (float)KD_DS - .5f) + 1;
        if(lx1 < 0) lx1 = 0;
        if(ly1 < 0) ly1 = 0;
        if(lx2 >= b->lw) lx2 = b->lw - 1;
        if(ly2 >= b->lh) ly2 = b->lh - 1;
        for(int y = ly1; y <= ly2; y++)
            if(lx2 >= lx1) memset(b->gmask + (size_t)y * b->lw + lx1, 1, (size_t)(lx2 - lx1 + 1));
    }
}

bool kd_bg_render(kd_display * d, int64_t now_ms, uint32_t * out, int out_stride)
{
    kd_bg * b = &d->bg;
    if(b->col_t0 < 0) b->col_t0 = now_ms;
    float t = (float)(now_ms - b->col_t0) / FADE_MS;
    if(t > 1) t = 1;
    if(t < 0) t = 0;
    for(int i = 0; i < 3; i++) {
        b->col[i].r = b->col_from[i].r + (b->col_to[i].r - b->col_from[i].r) * t;
        b->col[i].g = b->col_from[i].g + (b->col_to[i].g - b->col_from[i].g) * t;
        b->col[i].b = b->col_from[i].b + (b->col_to[i].b - b->col_from[i].b) * t;
    }
    /* opacity transition: an exponential approach, about 1.2 s to settle like the CSS */
    float dt = b->last_ms < 0 ? 1e9f : (float)(now_ms - b->last_ms);
    b->inten += (b->inten_target - b->inten) * fminf(1.f, fmaxf(dt, 0) / 400.f);
    b->last_ms = now_ms;
    int64_t drift = now_ms;
    if(b->phase_set) {
        if(b->phase_t0 < 0) b->phase_t0 = now_ms;
        drift = now_ms - b->phase_t0 + b->phase_ms;
        if(drift < 0) drift = 0;
    }
    glass_mask(d);

    /* CSS geometry in UI px; the centres are turned into the panel orientation */
    const float UW = (float)d->uw, UH = (float)d->uh;
    const float bw = 1.4f * UW, bh = 1.4f * UH, bx = -.2f * UW, by = -.2f * UH, dd = .55f * bw;
    static const float tx[3] = {.30f, -.36f, .22f}, ty[3] = {.40f, -.26f, -.46f}, sc[3] = {1.15f, .85f, 1.2f};
    static const float period[3] = {18000, 22000, 26000};
    const float left[3] = {.04f * bw, bw - dd, .16f * bw};
    const float top[3] = {.04f * bh, .38f * bh, bh + .04f * bh - dd};
    float cx[3], cy[3], R[3];
    for(int i = 0; i < 3; i++) {
        float p = (float)fmod((double)drift / period[i], 2.0);
        if(p > 1) p = 2 - p;
        float e = ease_in_out(p);
        float ux = bx + left[i] + dd / 2 + tx[i] * dd * e, uy = by + top[i] + dd / 2 + ty[i] * dd * e, px, py;
        kd_ui_to_panel_pt(d, ux, uy, &px, &py);
        cx[i] = px / KD_DS;
        cy[i] = py / KD_DS;
        R[i] = dd / 2 * (1 + (sc[i] - 1) * e) / KD_DS;
    }
    /* alpha as a function of the squared distance, one table per disc and blur: no square root per
     * sample. 2048 steps over r^2 in [0, (R + 4 sigma)^2] resolve r to about 0.05 samples at the edge. */
    const float inv_s[2] = {KD_DS / SIGMA, KD_DS / SIGMA_GLASS}, op = b->inten;
    const float lut_k = .5f * (LUT_N - 1) / LUT_U;
    const int nsig = b->nglass ? 2 : 1;
    float r2max[3][2], r2k[3][2];
    for(int i = 0; i < 3; i++)
        for(int g = 0; g < nsig; g++) {
            const float rmax = R[i] + LUT_U / inv_s[g];
            r2max[i][g] = rmax * rmax;
            r2k[i][g] = (A2_N - 1) / r2max[i][g];
            float * t = b->a2[i][g];
            for(int k = 0; k < A2_N; k++) {
                const float u = (sqrtf(k / r2k[i][g]) - R[i]) * inv_s[g];
                t[k] = u <= -LUT_U ? 1.f : u >= LUT_U ? 0.f : b->lut[(int)((u + LUT_U) * lut_k)];
            }
        }
    const kd_rgbf base = hex(0x07090d);
    const kd_rgbf col[3] = {b->col[0], b->col[1], b->col[2]};
    const uint32_t base_px = 0xff000000u | ((uint32_t)(base.r * 255.f + .5f) << 16) |
                             ((uint32_t)(base.g * 255.f + .5f) << 8) | (uint32_t)(base.b * 255.f + .5f);
    bool changed = !b->have_last;
    for(int y = 0; y < b->lh; y++) {
        uint32_t * o = out + (size_t)y * out_stride, * last = b->last + (size_t)y * b->lw;
        const uint8_t * gm = b->gmask + (size_t)y * b->lw;
        const float py = (y - 1) + .5f;
        float dy2[3];
        for(int i = 0; i < 3; i++) dy2[i] = (py - cy[i]) * (py - cy[i]);
        for(int x = 0; x < b->lw; x++) {
            const float px = (x - 1) + .5f;
            const int g = gm[x];
            float ir = 1, ig = 1, ib = 1, ia = 1; /* products of (1 - premultiplied) */
            for(int i = 0; i < 3; i++) {
                const float dx = px - cx[i], r2 = dx * dx + dy2[i];
                if(r2 >= r2max[i][g]) continue;
                const float a = b->a2[i][g][(int)(r2 * r2k[i][g])];
                ir *= 1 - a * col[i].r;
                ig *= 1 - a * col[i].g;
                ib *= 1 - a * col[i].b;
                ia *= 1 - a;
            }
            uint32_t v = base_px;
            if(ia < 1) {
                const float A = 1 - ia;
                const float r = base.r * (1 - op * A) + op * (1 - ir);
                const float gg = base.g * (1 - op * A) + op * (1 - ig);
                const float bb = base.b * (1 - op * A) + op * (1 - ib);
                v = 0xff000000u | ((uint32_t)(r * 255.f + .5f) << 16) | ((uint32_t)(gg * 255.f + .5f) << 8) |
                    (uint32_t)(bb * 255.f + .5f);
            }
            changed |= v != last[x];
            last[x] = v;
            o[x] = v;
        }
    }
    b->have_last = true;
    return changed;
}

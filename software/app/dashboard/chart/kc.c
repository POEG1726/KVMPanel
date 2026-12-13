#include "kc.h"

#include <math.h>
#include <string.h>

/* ---------- presets (pages.html) ---------- */

/* row sparkline: svg 84x18, line 1.4, fill #rrggbb2e under it; series: fill_top = fill_bottom = 0x2e */
kc_chart kc_spark(kc_rect box)
{
    kc_chart c = {.box = box, .radius = 5, .bg = 0x000000, .bg_a = 89, .border = 0xffffff, .border_a = 33,
                  .vw = 84, .vh = 18, .x0 = 1, .x1 = 83, .n_max = 60, .y_top = 2, .y_bottom = 16, .y_floor = 17,
                  .line_w = 1.4f, .opa = 255};
    return c;
}

/* big chart: svg 200x58, grid at quarters (rgba 255,255,255,.07), line 2; series fill 0x1f flat */
kc_chart kc_big(kc_rect box)
{
    kc_chart c = {.box = box, .radius = 8, .bg = 0x000000, .bg_a = 89, .border = 0xffffff, .border_a = 33,
                  .grid = 4, .grid_a = 18, .vw = 200, .vh = 58, .x0 = 0, .x1 = 200, .n_max = 60, .y_top = 3,
                  .y_bottom = 55, .y_floor = 58, .line_w = 2, .opa = 255};
    return c;
}

/* AI decode chart: 600x300, y = 300 - v/300*292 - 4, line 2.5; series fill .45 -> .03 (115 -> 8) */
kc_chart kc_decode(kc_rect box)
{
    kc_chart c = {.box = box, .radius = 8, .bg = 0x000000, .bg_a = 89, .border = 0xffffff, .border_a = 33,
                  .grid = 4, .grid_a = 18, .vw = 600, .vh = 300, .x0 = 0, .x1 = 600, .n_max = 60, .y_top = 4,
                  .y_bottom = 296, .y_floor = 300, .line_w = 2.5f, .opa = 255};
    return c;
}

/* ---------- pixel arithmetic ---------- */

static inline uint32_t div255(uint32_t x) { return (x + 1 + (x >> 8)) >> 8; }

static inline int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
static inline float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }
static inline uint32_t a8(float cov) { return (uint32_t)(clampf(cov, 0, 1) * 255.f + .5f); }

/* premultiplied source being built for one pixel: 0..255 per channel */
typedef struct {
    uint32_t r, g, b, a;
} px_t;

/* layer (colour c, alpha a) over p */
static inline void over(px_t * p, uint32_t c, uint32_t a)
{
    if(!a) return;
    const uint32_t k = 255 - a;
    p->r = div255(((c >> 16) & 255) * a + p->r * k);
    p->g = div255(((c >> 8) & 255) * a + p->g * k);
    p->b = div255((c & 255) * a + p->b * k);
    p->a = a + div255(p->a * k);
}

static uint32_t recip[256]; /* (255 << 16) / a: un-premultiply without a division per pixel */

static void recip_init(void)
{
    if(recip[1]) return;
    for(uint32_t a = 1; a < 256; a++) recip[a] = (255u * 65536u + a / 2) / a;
}

static inline uint32_t pack(const px_t * s) { return s->a << 24 | s->r << 16 | s->g << 8 | s->b; }

/* v * k / 255 on the four 8-bit channels at once */
static inline uint32_t scale4(uint32_t v, uint32_t k)
{
    uint32_t rb = (v & 0xff00ff) * k, ag = ((v >> 8) & 0xff00ff) * k;
    rb = ((rb + ((rb >> 8) & 0xff00ff) + 0x800080) >> 8) & 0xff00ff;
    ag = (ag + ((ag >> 8) & 0xff00ff) + 0x800080) & 0xff00ff00;
    return rb | ag;
}

/* premultiplied source src (alpha sa > 0) over the frame pixel v */
static inline uint32_t blend1(uint32_t v, uint32_t src, uint32_t sa, bool premul)
{
    const uint32_t k = 255 - sa;
    if(premul) return src + scale4(v, k);
    const uint32_t dk = div255((v >> 24) * k); /* the destination's remaining weight */
    const uint32_t oa = sa + dk;
    const uint32_t m = (src & 0xffffff) + scale4(v & 0xffffff, dk), q = recip[oa];
    const uint32_t r = ((m >> 16) & 255) * q >> 16, g = ((m >> 8) & 255) * q >> 16, b = (m & 255) * q >> 16;
    return oa << 24 | (r > 255 ? 255 : r) << 16 | (g > 255 ? 255 : g) << 8 | (b > 255 ? 255 : b);
}

static inline void put(uint32_t * d, const px_t * s, bool premul)
{
    if(s->a) *d = blend1(*d, pack(s), s->a, premul);
}

/* one source over a run of pixels; a card's uniform background repeats the same result */
static void put_span(uint32_t * d, int n, const px_t * s, bool premul)
{
    if(!s->a || n <= 0) return;
    const uint32_t src = pack(s), sa = s->a;
    uint32_t last_v = ~d[0], last_o = 0;
    for(int i = 0; i < n; i++) {
        const uint32_t v = d[i];
        if(v != last_v) {
            last_v = v;
            last_o = blend1(v, src, sa, premul);
        }
        d[i] = last_o;
    }
}

/* coverage of a rounded rectangle [l, r) x [t, b) with corner radius rad at the point (x, y) */
static float rrect_cov(float x, float y, float l, float t, float r, float b, float rad)
{
    if(rad < 0) rad = 0;
    const float dx = fmaxf(fmaxf(l + rad - x, x - (r - rad)), 0);
    const float dy = fmaxf(fmaxf(t + rad - y, y - (b - rad)), 0);
    if(dx > 0 && dy > 0) return clampf(rad - sqrtf(dx * dx + dy * dy) + .5f, 0, 1);
    return clampf(fminf(fminf(x - l, r - x), fminf(y - t, b - y)) + .5f, 0, 1);
}

/* ---------- drawing ---------- */

#define KC_MAX_DIM 2048 /* box width / height handled (the panel is 1920 x 1080) */

typedef struct {
    float x[KC_MAX_SAMPLES], y[KC_MAX_SAMPLES];
    float vx[KC_MAX_SAMPLES], vy[KC_MAX_SAMPLES], il2[KC_MAX_SAMPLES]; /* segment i -> i + 1 */
    bool ok[KC_MAX_SAMPLES];
    int n;
    float top; /* highest point of the line (smallest y), for the fill gradient */
} pts_t;

/* per series and column: the line's y for the fill (NAN = none) and the rows the line can touch */
typedef struct {
    float fill_y[KC_MAX_DIM];
    float ly0[KC_MAX_DIM], ly1[KC_MAX_DIM]; /* ly0 > ly1: no line near this column */
    int16_t seg_a[KC_MAX_DIM], seg_b[KC_MAX_DIM];
    /* the same as rows, for classifying a whole row at once: rows >= full are fully under the line,
     * row edge is cut by it, rows lr0..lr1 may touch the line */
    int16_t full[KC_MAX_DIM], edge[KC_MAX_DIM], lr0[KC_MAX_DIM], lr1[KC_MAX_DIM];
} cols_t;

static inline int16_t row16(float v) { return (int16_t)clampf(v, -30000, 30000); }

static pts_t P[KC_MAX_SERIES]; /* not reentrant: the frameworks draw on one thread */
static cols_t C[KC_MAX_SERIES];

void kc_draw(const kc_target * t, kc_rect clip, const kc_chart * c, const kc_series * s, int ns)
{
    if(!t || !t->px || !c || c->box.w < 3 || c->box.h < 3 || c->vw <= 0 || c->vh <= 0) return;
    recip_init();
    if(ns > KC_MAX_SERIES) ns = KC_MAX_SERIES;
    if(ns < 0) ns = 0;

    /* pixels to touch: clip, box (at most KC_MAX_DIM square) and frame */
    const int bx1 = c->box.x + (c->box.w < KC_MAX_DIM ? c->box.w : KC_MAX_DIM);
    const int by1 = c->box.y + (c->box.h < KC_MAX_DIM ? c->box.h : KC_MAX_DIM);
    const int x0 = clampi(clip.x > c->box.x ? clip.x : c->box.x, 0, t->w);
    const int y0 = clampi(clip.y > c->box.y ? clip.y : c->box.y, 0, t->h);
    const int x1 = clampi(clip.x + clip.w < bx1 ? clip.x + clip.w : bx1, 0, t->w);
    const int y1 = clampi(clip.y + clip.h < by1 ? clip.y + clip.h : by1, 0, t->h);
    if(x0 >= x1 || y0 >= y1) return;

    /* outer and inner (inside the 1 px border) boxes */
    const float ol = c->box.x, ot = c->box.y, orr = ol + c->box.w, ob = ot + c->box.h;
    const float il = ol + 1, it = ot + 1, ir = orr - 1, ib = ob - 1;
    const float rad = (float)c->radius;
    const float sx = (ir - il) / c->vw, sy = (ib - it) / c->vh;
    const float floor_y = it + c->y_floor * sy;
    const float hw = c->line_w * .5f;
    const int corner = c->radius + 2; /* rows / columns this close to an edge need the exact coverage */

    const float step = c->n_max > 1 ? (c->x1 - c->x0) / (float)(c->n_max - 1) : 0;
    const float dxs = step * sx; /* px between samples */
    for(int k = 0; k < ns; k++) {
        pts_t * p = &P[k];
        const kc_series * q = &s[k];
        p->n = q->v ? (q->n < KC_MAX_SAMPLES ? q->n : KC_MAX_SAMPLES) : 0;
        if(p->n < 0) p->n = 0;
        const float range = q->hi - q->lo > 0 ? q->hi - q->lo : 1;
        p->top = floor_y;
        for(int i = 0; i < p->n; i++) {
            const float v = q->v[i];
            p->ok[i] = !isnan(v);
            p->x[i] = il + (c->x0 + i * step) * sx;
            if(!p->ok[i]) continue;
            const float f = clampf((v - q->lo) / range, 0, 1);
            p->y[i] = it + (c->y_bottom + (c->y_top - c->y_bottom) * f) * sy;
            if(p->y[i] < p->top) p->top = p->y[i];
        }
        for(int i = 0; i + 1 < p->n; i++) {
            p->vx[i] = p->x[i + 1] - p->x[i];
            p->vy[i] = p->ok[i] && p->ok[i + 1] ? p->y[i + 1] - p->y[i] : 0;
            const float l2 = p->vx[i] * p->vx[i] + p->vy[i] * p->vy[i];
            p->il2[i] = l2 > 0 ? 1 / l2 : 0;
        }
        /* columns */
        cols_t * cc = &C[k];
        for(int x = x0; x < x1; x++) {
            const int ci = x - c->box.x;
            const float xc = x + .5f;
            cc->fill_y[ci] = NAN;
            cc->ly0[ci] = 1;
            cc->ly1[ci] = 0;
            cc->full[ci] = cc->lr0[ci] = INT16_MAX;
            cc->edge[ci] = cc->lr1[ci] = INT16_MIN;
            if(p->n < 2 || dxs <= 0) continue;
            const int i = (int)floorf((xc - p->x[0]) / dxs);
            if(i >= 0 && i + 1 < p->n && p->ok[i] && p->ok[i + 1]) {
                const float u = (xc - p->x[i]) / (p->x[i + 1] - p->x[i]);
                cc->fill_y[ci] = p->y[i] + (p->y[i + 1] - p->y[i]) * u;
            }
            int a = (int)floorf((xc - hw - 1 - p->x[0]) / dxs) - 1, b = (int)floorf((xc + hw + 1 - p->x[0]) / dxs) + 1;
            if(a < 0) a = 0;
            if(b > p->n - 2) b = p->n - 2;
            /* rows the line can reach: each nearby segment clipped to this column's window */
            const float wl = xc - hw - 1, wr = xc + hw + 1;
            float mn = 1e9f, mx = -1e9f;
            for(int j = a; j <= b; j++) {
                if(!p->ok[j] || !p->ok[j + 1]) continue;
                const float xa = p->x[j], xb = p->x[j + 1];
                if(xb < wl || xa > wr) continue;
                const float ua = clampf((wl - xa) / (xb - xa), 0, 1), ub = clampf((wr - xa) / (xb - xa), 0, 1);
                const float ya = p->y[j] + (p->y[j + 1] - p->y[j]) * ua, yb = p->y[j] + (p->y[j + 1] - p->y[j]) * ub;
                mn = fminf(mn, fminf(ya, yb));
                mx = fmaxf(mx, fmaxf(ya, yb));
            }
            if(mn <= mx) {
                cc->seg_a[ci] = (int16_t)a;
                cc->seg_b[ci] = (int16_t)b;
                cc->ly0[ci] = mn - hw - 1;
                cc->ly1[ci] = mx + hw + 1;
            }
            /* row y is fully under the line when y >= f, cut by it when y < f < y + 1, near the line when
             * ly0 <= y + .5 <= ly1 */
            const float f = cc->fill_y[ci];
            cc->full[ci] = isnan(f) ? INT16_MAX : row16(ceilf(f));
            cc->edge[ci] = isnan(f) || f == floorf(f) ? INT16_MIN : row16(floorf(f));
            cc->lr0[ci] = cc->ly0[ci] <= cc->ly1[ci] ? row16(ceilf(cc->ly0[ci] - .5f)) : INT16_MAX;
            cc->lr1[ci] = cc->ly0[ci] <= cc->ly1[ci] ? row16(floorf(cc->ly1[ci] - .5f)) : INT16_MIN;
        }
    }

    /* grid rows (the design's lines at the inner box's quarters) */
    int grid_y[8];
    int ng = 0;
    for(int g = 1; g < c->grid && ng < 8; g++) grid_y[ng++] = (int)floorf(it + (ib - it) * g / c->grid);

    const uint32_t opa = c->opa;
    px_t base = {0, 0, 0, 0}; /* bg alone, inside the box */
    over(&base, c->bg, c->bg_a);

    /* interior columns: no rounded corner or border coverage to work out */
    const int xi0 = clampi((int)ceilf(ol + corner), x0, x1), xi1 = clampi((int)floorf(orr - corner), xi0, x1);
    const int bxl = c->box.x, bxr = c->box.x + c->box.w - 1, byt = c->box.y, byb = c->box.y + c->box.h - 1;
    px_t ring = {0, 0, 0, 0}; /* the straight 1 px border: bg and border, no content */
    over(&ring, c->bg, c->bg_a);
    over(&ring, c->border, c->border_a);
    if(opa != 255) {
        ring.r = div255(ring.r * opa);
        ring.g = div255(ring.g * opa);
        ring.b = div255(ring.b * opa);
        ring.a = div255(ring.a * opa);
    }

    for(int y = y0; y < y1; y++) {
        const float yc = y + .5f;
        const bool edge_row = y < ot + corner || y >= ob - corner;
        bool grid_row = false;
        for(int g = 0; g < ng; g++) grid_row |= y == grid_y[g];
        px_t row_base = base;
        if(grid_row) over(&row_base, 0xffffff, c->grid_a);
        /* fill alpha of each series on this row where the pixel is fully under the line */
        uint32_t frow[KC_MAX_SERIES];
        const float fcov = clampf(floor_y - y, 0, 1);
        for(int k = 0; k < ns; k++) {
            const float span = floor_y - P[k].top;
            const float g = span > 0 ? clampf((yc - P[k].top) / span, 0, 1) : 0;
            frow[k] = a8((s[k].fill_top + (s[k].fill_bottom - s[k].fill_top) * g) / 255.f * fcov);
        }
        /* the interior source for each set of fills fully covering a pixel, made when first needed */
        px_t mpx[1 << KC_MAX_SERIES];
        uint32_t made = 0;

        uint32_t * const drow = t->px + (size_t)y * t->stride;
        /* state of each column on this row: bits 0..3 fills fully covering it, bit 7 exact path */
        static uint8_t st[KC_MAX_DIM];
        const int cx0 = x0 - c->box.x, cx1 = x1 - c->box.x;
        memset(st + cx0, 0, (size_t)(cx1 - cx0));
        for(int k = 0; k < ns; k++) {
            const cols_t * cc = &C[k];
            const int16_t yy = (int16_t)y;
            if(frow[k]) {
                const uint8_t bit = (uint8_t)(1u << k);
                for(int i = cx0; i < cx1; i++)
                    st[i] |= (uint8_t)((yy >= cc->full[i] ? bit : 0) | (yy == cc->edge[i] ? 0x80 : 0));
            }
            for(int i = cx0; i < cx1; i++) st[i] |= (uint8_t)(yy >= cc->lr0[i] && yy <= cc->lr1[i] ? 0x80 : 0);
        }
        int x = x0;
        while(x < x1) {
            const int ci = x - c->box.x;
            const bool in_corner = edge_row && (x < xi0 || x >= xi1);
            if(!in_corner && (x == bxl || x == bxr || y == byt || y == byb)) {
                put(drow + x, &ring, t->premultiplied);
                x++;
                continue;
            }
            const bool interior = !in_corner;
            const uint8_t mask = st[ci];
            if(interior && !(mask & 0x80)) {
                /* a run of plain pixels with the same fills */
                const int run_end = (edge_row ? xi1 : (bxr < x1 ? bxr : x1)) - c->box.x;
                int cj = ci + 1;
                while(cj < run_end && st[cj] == mask) cj++;
                if(!(made >> mask & 1)) {
                    px_t q = row_base;
                    for(int k = 0; k < ns; k++)
                        if(mask >> k & 1) over(&q, s[k].color, frow[k]);
                    if(opa != 255) {
                        q.r = div255(q.r * opa);
                        q.g = div255(q.g * opa);
                        q.b = div255(q.b * opa);
                        q.a = div255(q.a * opa);
                    }
                    mpx[mask] = q;
                    made |= 1u << mask;
                }
                put_span(drow + x, cj - ci, &mpx[mask], t->premultiplied);
                x = c->box.x + cj;
                continue;
            }

            /* exact path: corners and border, fill edges, lines */
            const float xc = x + .5f;
            px_t px;
            uint32_t mi = 255;
            if(!interior) {
                const float co = rrect_cov(xc, yc, ol, ot, orr, ob, rad);
                const float cin = rrect_cov(xc, yc, il, it, ir, ib, rad - 1);
                px = (px_t){0, 0, 0, 0};
                over(&px, c->bg, div255(c->bg_a * a8(co)));
                over(&px, c->border, div255(c->border_a * a8(co - cin)));
                mi = a8(cin);
                if(grid_row) over(&px, 0xffffff, div255(c->grid_a * mi));
            }
            else px = row_base;
            if(mi) {
                for(int k = 0; k < ns; k++) {
                    const float f = C[k].fill_y[ci];
                    if(!(y + 1 > f) || !frow[k]) continue; /* NAN or above the line */
                    uint32_t al = frow[k];
                    if(y < f) al = (uint32_t)(al * (y + 1 - f) + .5f);
                    over(&px, s[k].color, mi == 255 ? al : div255(al * mi));
                }
                for(int k = 0; k < ns; k++) {
                    const cols_t * cc = &C[k];
                    if(yc < cc->ly0[ci] || yc > cc->ly1[ci]) continue;
                    const pts_t * p = &P[k];
                    const float reach = hw + .5f;
                    float d2 = reach * reach;
                    for(int j = cc->seg_a[ci]; j <= cc->seg_b[ci]; j++) {
                        if(!p->ok[j] || !p->ok[j + 1]) continue;
                        const float wx = xc - p->x[j], wy = yc - p->y[j];
                        if(wx < -reach || wx > p->vx[j] + reach) continue;
                        float u = (wx * p->vx[j] + wy * p->vy[j]) * p->il2[j];
                        u = u < 0 ? 0 : u > 1 ? 1 : u;
                        const float ex = wx - u * p->vx[j], ey = wy - u * p->vy[j];
                        const float e2 = ex * ex + ey * ey;
                        if(e2 < d2) d2 = e2;
                    }
                    const float cov = reach - sqrtf(d2);
                    if(cov > 0) over(&px, s[k].color, div255(a8(cov) * mi));
                }
            }
            if(opa != 255) {
                px.r = div255(px.r * opa);
                px.g = div255(px.g * opa);
                px.b = div255(px.b * opa);
                px.a = div255(px.a * opa);
            }
            put(drow + x, &px, t->premultiplied);
            x++;
        }
    }
}

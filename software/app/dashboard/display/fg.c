/* Foreground: damage regions, the UI-to-panel mapping and the copy (or rotation) of canvas damage into
 * a panel buffer. KD_ROT_90 turns the UI clockwise: UI (x, y) shows at panel (PW - 1 - y, x). */
#include "kd_priv.h"
#include <stdint.h>
#include <string.h>

static int imin(int a, int b) { return a < b ? a : b; }
static int imax(int a, int b) { return a > b ? a : b; }

static bool touch(kd_rect a, kd_rect b)
{
    return a.x <= b.x + b.w && b.x <= a.x + a.w && a.y <= b.y + b.h && b.y <= a.y + a.h;
}

static kd_rect join(kd_rect a, kd_rect b)
{
    int x1 = imin(a.x, b.x), y1 = imin(a.y, b.y);
    int x2 = imax(a.x + a.w, b.x + b.w), y2 = imax(a.y + a.h, b.y + b.h);
    return (kd_rect){x1, y1, x2 - x1, y2 - y1};
}

static int64_t area(kd_rect r) { return (int64_t)r.w * r.h; }

/* Keeps at most KD_REGION_MAX rectangles: touching ones are merged; when the list is full, the two
 * (the new one included) whose bounding box adds the least area are merged. A page that changes in
 * many small places (Home's values and sparklines: 60+ areas a second) stays close to what changed
 * instead of collapsing into one box over the whole page. */
void kd_region_add(kd_region * g, kd_rect r)
{
    if(r.w <= 0 || r.h <= 0) return;
    for(int i = 0; i < g->n;) {
        if(touch(g->r[i], r)) {
            r = join(r, g->r[i]);
            g->r[i] = g->r[--g->n];
            i = 0; /* the bigger rectangle may touch earlier ones now */
        }
        else i++;
    }
    if(g->n < KD_REGION_MAX) {
        g->r[g->n++] = r;
        return;
    }
    kd_rect c[KD_REGION_MAX + 1];
    memcpy(c, g->r, sizeof g->r);
    c[KD_REGION_MAX] = r;
    int bi = 0, bj = 1;
    int64_t best = INT64_MAX;
    for(int i = 0; i <= KD_REGION_MAX; i++)
        for(int j = i + 1; j <= KD_REGION_MAX; j++) {
            const int64_t extra = area(join(c[i], c[j])) - area(c[i]) - area(c[j]);
            if(extra < best) best = extra, bi = i, bj = j;
        }
    /* keep the others (compacting in place: the write index never passes the read index), then add
     * the merged box, which may touch others now */
    const kd_rect m = join(c[bi], c[bj]);
    g->n = 0;
    for(int k = 0; k <= KD_REGION_MAX; k++)
        if(k != bi && k != bj) g->r[g->n++] = c[k];
    kd_region_add(g, m);
}

void kd_ui_to_panel_pt(const kd_display * d, float ux, float uy, float * px, float * py)
{
    switch(d->cfg.rotation) {
        case KD_ROT_90: *px = d->pw - uy; *py = ux; break;
        case KD_ROT_180: *px = d->pw - ux; *py = d->ph - uy; break;
        case KD_ROT_270: *px = uy; *py = d->ph - ux; break;
        default: *px = ux; *py = uy; break;
    }
}

void kd_ui_to_panel_rect(const kd_display * d, kd_rect u, kd_rect * p)
{
    switch(d->cfg.rotation) {
        case KD_ROT_90: *p = (kd_rect){d->pw - (u.y + u.h), u.x, u.h, u.w}; break;
        case KD_ROT_180: *p = (kd_rect){d->pw - (u.x + u.w), d->ph - (u.y + u.h), u.w, u.h}; break;
        case KD_ROT_270: *p = (kd_rect){u.y, d->ph - (u.x + u.w), u.h, u.w}; break;
        default: *p = u; break;
    }
}

#define TILE 16

uint64_t kd_transfer(const kd_display * d, kd_rect r, kd_buffer * dst)
{
    kd_rect p;
    kd_ui_to_panel_rect(d, r, &p);
    const uint32_t * s = d->canvas;
    const int ss = d->uw, ds = dst->stride, pw = d->pw, ph = d->ph;
    uint32_t * o = dst->px;
    const int x0 = p.x, y0 = p.y, x1 = p.x + p.w, y1 = p.y + p.h;
    switch(d->cfg.rotation) {
        case KD_ROT_0:
            for(int y = y0; y < y1; y++) {
                const uint32_t * a = s + (size_t)y * ss + x0;
                uint32_t * b = o + (size_t)y * ds + x0;
                for(int x = 0; x < p.w; x++) b[x] = a[x];
            }
            break;
        case KD_ROT_180:
            for(int y = y0; y < y1; y++) {
                const uint32_t * a = s + (size_t)(ph - 1 - y) * ss + (pw - 1);
                uint32_t * b = o + (size_t)y * ds;
                for(int x = x0; x < x1; x++) b[x] = a[-x];
            }
            break;
        case KD_ROT_90: /* panel (x, y) shows UI (y, PW - 1 - x) */
            for(int ty = y0; ty < y1; ty += TILE)
                for(int tx = x0; tx < x1; tx += TILE) {
                    const int ey = imin(ty + TILE, y1), ex = imin(tx + TILE, x1);
                    for(int y = ty; y < ey; y++) {
                        uint32_t * b = o + (size_t)y * ds;
                        const uint32_t * a = s + y;
                        for(int x = tx; x < ex; x++) b[x] = a[(size_t)(pw - 1 - x) * ss];
                    }
                }
            break;
        case KD_ROT_270: /* panel (x, y) shows UI (PH - 1 - y, x) */
            for(int ty = y0; ty < y1; ty += TILE)
                for(int tx = x0; tx < x1; tx += TILE) {
                    const int ey = imin(ty + TILE, y1), ex = imin(tx + TILE, x1);
                    for(int y = ty; y < ey; y++) {
                        uint32_t * b = o + (size_t)y * ds;
                        const uint32_t * a = s + (ph - 1 - y);
                        for(int x = tx; x < ex; x++) b[x] = a[(size_t)x * ss];
                    }
                }
            break;
    }
    return (uint64_t)p.w * (uint64_t)p.h;
}

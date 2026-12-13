/* kdisp core: buffers, the frame sequence and sleep. See kd.h. */
#include "kd_priv.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

int64_t kd_now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static int64_t now_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

static const kd_backend_ops * pick(const char * name)
{
    if(!name || !*name) name = getenv("KD_BACKEND");
    if(name && *name) {
        if(!strcmp(name, "soft")) return &kd_soft_ops;
        if(!strcmp(name, "disp2")) {
            if(kd_have_disp2) return &kd_disp2_ops;
            fprintf(stderr, "kdisp: built without the disp2 backend\n");
            return NULL;
        }
        fprintf(stderr, "kdisp: unknown backend %s\n", name);
        return NULL;
    }
    return kd_have_disp2 && access("/dev/disp", R_OK | W_OK) == 0 ? &kd_disp2_ops : &kd_soft_ops;
}

kd_display * kd_open(const kd_config * cfg)
{
    const kd_backend_ops * ops = pick(cfg ? cfg->backend : NULL);
    if(!ops) return NULL;
    kd_display * d = calloc(1, sizeof *d);
    if(!d) return NULL;
    if(cfg) d->cfg = *cfg;
    if(d->cfg.rotation != KD_ROT_0 && d->cfg.rotation != KD_ROT_90 && d->cfg.rotation != KD_ROT_180 &&
       d->cfg.rotation != KD_ROT_270) {
        fprintf(stderr, "kdisp: rotation must be 0, 90, 180 or 270\n");
        free(d);
        return NULL;
    }
    d->ops = ops;
    d->fg_front = d->bg_front = -1;
    for(int i = 0; i < 2; i++) d->fg[i].fd = d->bgb[i].fd = -1;
    if(ops->open(d) != 0) {
        free(d);
        return NULL;
    }
    const bool turned = d->cfg.rotation == KD_ROT_90 || d->cfg.rotation == KD_ROT_270;
    d->uw = turned ? d->ph : d->pw;
    d->uh = turned ? d->pw : d->ph;
    kd_bg_init(d);
    d->canvas = calloc((size_t)d->uw * d->uh, 4);
    bool ok = d->canvas && d->bg.gmask && d->bg.last;
    for(int i = 0; ok && i < 2; i++)
        ok = ops->alloc(d, &d->fg[i], d->pw, d->ph) == 0 && ops->alloc(d, &d->bgb[i], d->bg.lw, d->bg.lh) == 0;
    if(!ok) {
        fprintf(stderr, "kdisp: out of memory for the layer buffers\n");
        kd_close(d);
        return NULL;
    }
    kd_damage_all(d);
    d->repaint = true;
    return d;
}

void kd_close(kd_display * d)
{
    if(!d) return;
    if(d->fg_shown || d->bg_shown) {
        d->ops->commit(d, -1, -1);
        d->ops->wait_vsync(d);
    }
    for(int i = 0; i < 2; i++) {
        d->ops->release(d, &d->fg[i]);
        d->ops->release(d, &d->bgb[i]);
    }
    d->ops->close(d);
    kd_bg_free(d);
    free(d->canvas);
    free(d);
}

const char * kd_backend(const kd_display * d) { return d->ops->name; }
int kd_ui_width(const kd_display * d) { return d->uw; }
int kd_ui_height(const kd_display * d) { return d->uh; }

uint32_t * kd_canvas(kd_display * d, int * stride)
{
    if(stride) *stride = d->uw;
    return d->canvas;
}

void kd_damage(kd_display * d, kd_rect r)
{
    int x1 = r.x < 0 ? 0 : r.x, y1 = r.y < 0 ? 0 : r.y;
    int x2 = r.x + r.w > d->uw ? d->uw : r.x + r.w, y2 = r.y + r.h > d->uh ? d->uh : r.y + r.h;
    if(x2 > x1 && y2 > y1) kd_region_add(&d->pending, (kd_rect){x1, y1, x2 - x1, y2 - y1});
}

void kd_damage_all(kd_display * d)
{
    d->pending.n = 0;
    kd_region_add(&d->pending, (kd_rect){0, 0, d->uw, d->uh});
}

int kd_frame(kd_display * d, int64_t now_ms)
{
    if(d->asleep) return 1;
    int64_t t0 = now_us();
    const int b = d->bg_front < 0 ? 0 : 1 - d->bg_front;
    if(d->ops->cpu_begin) d->ops->cpu_begin(d, &d->bgb[b]);
    const bool bg_new = kd_bg_render(d, now_ms, d->bgb[b].px, d->bgb[b].stride) || d->bg_front < 0;
    if(d->ops->cpu_end) d->ops->cpu_end(d, &d->bgb[b]);
    const int bg_idx = bg_new ? b : d->bg_front;
    int64_t t1 = now_us();

    for(int k = 0; k < d->pending.n; k++)
        for(int i = 0; i < 2; i++) kd_region_add(&d->fg_missing[i], d->pending.r[k]);
    d->pending.n = 0;
    const int f = d->fg_front < 0 ? 0 : 1 - d->fg_front;
    const bool fg_new = d->fg_missing[f].n > 0 || d->fg_front < 0;
    if(d->fg_missing[f].n && d->ops->cpu_begin) d->ops->cpu_begin(d, &d->fg[f]);
    for(int k = 0; k < d->fg_missing[f].n; k++) d->stats.fg_pixels += kd_transfer(d, d->fg_missing[f].r[k], &d->fg[f]);
    if(d->fg_missing[f].n && d->ops->cpu_end) d->ops->cpu_end(d, &d->fg[f]);
    d->fg_missing[f].n = 0;
    const int fg_idx = fg_new ? f : d->fg_front;
    int64_t t2 = now_us();

    int rc = 0;
    if(bg_idx != d->bg_front || fg_idx != d->fg_front || !d->bg_shown || !d->fg_shown)
        rc = d->ops->commit(d, bg_idx, fg_idx);
    int64_t t3 = now_us();
    if(rc == 0) {
        d->bg_front = bg_idx;
        d->fg_front = fg_idx;
        d->bg_shown = d->fg_shown = true;
    }
    if(d->ops->wait_vsync(d) != 0) rc = -1;
    d->repaint = false;
    d->stats.frames++;
    d->stats.bg_us += (uint64_t)(t1 - t0);
    d->stats.fg_us += (uint64_t)(t2 - t1);
    d->stats.commit_us += (uint64_t)(t3 - t2);
    return rc;
}

void kd_sleep(kd_display * d, bool asleep)
{
    if(asleep == d->asleep) return;
    d->asleep = asleep;
    if(asleep) {
        /* both layers off: the DE stops fetching, and the buffers are free after the next vsync */
        if(d->ops->commit(d, -1, -1) == 0) {
            d->bg_shown = d->fg_shown = false;
            d->bg_front = d->fg_front = -1;
        }
        d->ops->wait_vsync(d);
    }
    else d->repaint = true;
}

bool kd_asleep(const kd_display * d) { return d->asleep; }

bool kd_snapshot(kd_display * d, uint32_t * out)
{
    if(d->ops != &kd_soft_ops) return false;
    uint32_t * panel = malloc((size_t)d->pw * d->ph * 4);
    if(!panel) return false;
    const bool on = d->fg_shown && d->fg_front >= 0;
    static const kd_buffer none;
    kd_soft_compose(d, d->bg_shown && d->bg_front >= 0 ? &d->bgb[d->bg_front] : &none, on ? &d->fg[d->fg_front] : &none,
                    on, panel, d->pw);
    for(int uy = 0; uy < d->uh; uy++)
        for(int ux = 0; ux < d->uw; ux++) {
            float px, py;
            kd_ui_to_panel_pt(d, ux + .5f, uy + .5f, &px, &py);
            out[(size_t)uy * d->uw + ux] = panel[(size_t)(int)py * d->pw + (int)px];
        }
    free(panel);
    return true;
}

void kd_get_stats(kd_display * d, kd_stats * s, bool reset)
{
    *s = d->stats;
    if(reset) memset(&d->stats, 0, sizeof d->stats);
}

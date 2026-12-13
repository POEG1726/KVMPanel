/* kdisp checks on the soft backend: rotation, double-buffer damage, regions, the background and the
 * blend model. `kd_test --bench` also times the per-frame work at the panel's size. */
#include "../kd_priv.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int failures;
#define CHECK(c, ...)                                                                                                  \
    do {                                                                                                               \
        if(!(c)) {                                                                                                     \
            failures++;                                                                                                \
            fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);                                                       \
            fprintf(stderr, __VA_ARGS__);                                                                              \
            fputc('\n', stderr);                                                                                       \
        }                                                                                                              \
    } while(0)

static uint32_t rng = 12345;
static uint32_t rnd(void)
{
    rng ^= rng << 13;
    rng ^= rng >> 17;
    rng ^= rng << 5;
    return rng;
}

static kd_display * open_soft(kd_rotation rot, int pw, int ph, bool pm)
{
    kd_config c = {.backend = "soft", .rotation = rot, .panel_w = pw, .panel_h = ph, .premultiplied = pm};
    kd_display * d = kd_open(&c);
    if(!d) {
        fprintf(stderr, "kd_open failed\n");
        exit(1);
    }
    kd_bg_phase(d, 0);
    return d;
}

/* The front foreground buffer must equal the whole canvas moved to the panel. */
static bool front_matches(kd_display * d)
{
    kd_buffer ref = {.px = calloc((size_t)d->pw * d->ph, 4), .w = d->pw, .h = d->ph, .stride = d->pw, .fd = -1};
    kd_transfer(d, (kd_rect){0, 0, d->uw, d->uh}, &ref);
    bool ok = d->fg_front >= 0 && !memcmp(ref.px, d->fg[d->fg_front].px, (size_t)d->pw * d->ph * 4);
    free(ref.px);
    return ok;
}

static void test_rotation(void)
{
    const kd_rotation rots[] = {KD_ROT_0, KD_ROT_90, KD_ROT_180, KD_ROT_270};
    for(int k = 0; k < 4; k++) {
        kd_display * d = open_soft(rots[k], 72, 40, false);
        int stride;
        uint32_t * c = kd_canvas(d, &stride);
        CHECK(stride == d->uw, "stride");
        const bool turned = rots[k] == KD_ROT_90 || rots[k] == KD_ROT_270;
        CHECK(d->uw == (turned ? 40 : 72) && d->uh == (turned ? 72 : 40), "ui size for %d", rots[k]);
        for(int i = 0; i < d->uw * d->uh; i++) c[i] = 0xff000000u | (rnd() & 0xffffff);
        kd_damage_all(d);
        CHECK(kd_frame(d, 0) == 0, "frame");
        uint32_t * shot = malloc((size_t)d->uw * d->uh * 4);
        CHECK(kd_snapshot(d, shot), "snapshot");
        bool same = true;
        for(int i = 0; i < d->uw * d->uh; i++) same &= shot[i] == (c[i] & 0xffffff);
        CHECK(same, "opaque canvas round trip at %d", rots[k]);
        /* where the UI's top-left pixel lands on the panel */
        const uint32_t * f = d->fg[d->fg_front].px;
        const int at = rots[k] == KD_ROT_0 ? 0 : rots[k] == KD_ROT_90 ? d->pw - 1
                     : rots[k] == KD_ROT_180 ? d->pw * d->ph - 1 : (d->ph - 1) * d->pw;
        CHECK(f[at] == c[0], "UI (0,0) at panel index %d for %d", at, rots[k]);
        free(shot);
        kd_close(d);
    }
}

static void test_damage(void)
{
    const kd_rotation rots[] = {KD_ROT_0, KD_ROT_90, KD_ROT_270};
    for(int k = 0; k < 3; k++) {
        kd_display * d = open_soft(rots[k], 96, 64, false);
        int stride;
        uint32_t * c = kd_canvas(d, &stride);
        kd_frame(d, 0);
        bool ok = front_matches(d);
        for(int frame = 1; frame <= 60; frame++) {
            int n = (int)(rnd() % 4); /* some frames change nothing */
            for(int j = 0; j < n; j++) {
                kd_rect r = {(int)(rnd() % d->uw) - 4, (int)(rnd() % d->uh) - 4, 1 + (int)(rnd() % 20), 1 + (int)(rnd() % 20)};
                for(int y = r.y; y < r.y + r.h; y++)
                    for(int x = r.x; x < r.x + r.w; x++)
                        if(x >= 0 && y >= 0 && x < d->uw && y < d->uh) c[y * stride + x] = rnd();
                kd_damage(d, r);
            }
            kd_frame(d, frame * 33);
            ok &= front_matches(d);
        }
        CHECK(ok, "front buffer follows the canvas through 60 frames at %d", rots[k]);
        kd_stats s;
        kd_get_stats(d, &s, false);
        CHECK(s.fg_pixels < (uint64_t)61 * d->uw * d->uh / 2, "damage copies less than the screen (%llu)",
              (unsigned long long)s.fg_pixels);
        kd_close(d);
    }
}

static void test_region(void)
{
    kd_region g = {0};
    kd_region_add(&g, (kd_rect){0, 0, 10, 10});
    kd_region_add(&g, (kd_rect){10, 0, 5, 5}); /* touches: merged */
    CHECK(g.n == 1 && g.r[0].w == 15 && g.r[0].h == 10, "touching rectangles merge");
    kd_region_add(&g, (kd_rect){0, 0, 0, 5});
    CHECK(g.n == 1, "empty rectangles are ignored");
    g.n = 0;
    for(int i = 0; i < KD_REGION_MAX + 3; i++) kd_region_add(&g, (kd_rect){i * 20, 0, 5, 5});
    CHECK(g.n >= 1 && g.n <= KD_REGION_MAX, "region stays bounded (%d)", g.n);
    int x2 = 0;
    for(int i = 0; i < g.n; i++)
        if(g.r[i].x + g.r[i].w > x2) x2 = g.r[i].x + g.r[i].w;
    CHECK(x2 == (KD_REGION_MAX + 2) * 20 + 5, "bounded region still covers everything");

    /* a page changing in many small places (Home: values and sparklines in 4 columns): past the limit
     * the list merges neighbours, never collapsing into one box over the page */
    g.n = 0;
    kd_rect in[100];
    for(int i = 0; i < 100; i++) {
        in[i] = (kd_rect){60 + (i % 4) * 470, 40 + (i / 4) * 40, 120, 18};
        kd_region_add(&g, in[i]);
    }
    int64_t total = 0;
    for(int i = 0; i < g.n; i++) total += (int64_t)g.r[i].w * g.r[i].h;
    int covered = 0;
    for(int i = 0; i < 100; i++)
        for(int k = 0; k < g.n; k++)
            if(in[i].x >= g.r[k].x && in[i].y >= g.r[k].y && in[i].x + in[i].w <= g.r[k].x + g.r[k].w &&
               in[i].y + in[i].h <= g.r[k].y + g.r[k].h) {
                covered++;
                break;
            }
    CHECK(covered == 100, "every scattered rectangle is covered (%d)", covered);
    CHECK(g.n <= KD_REGION_MAX && total < 1920 * 1080 / 5, "scattered damage stays small: %d rects, %.1f%% of the screen",
          g.n, total * 100.0 / (1920 * 1080));
}

static void test_background(void)
{
    kd_display * d = open_soft(KD_ROT_90, 1080, 1920, false);
    uint32_t * a = malloc((size_t)d->bg.lw * d->bg.lh * 4), * b = malloc((size_t)d->bg.lw * d->bg.lh * 4);
    kd_bg_render(d, 5000, a, d->bg.lw);
    kd_display * e = open_soft(KD_ROT_90, 1080, 1920, false);
    kd_bg_render(e, 5000, b, e->bg.lw);
    CHECK(!memcmp(a, b, (size_t)d->bg.lw * d->bg.lh * 4), "the picture depends only on the clock");
    CHECK(d->bg.lw == 1080 / KD_DS + 2 && d->bg.lh == 1920 / KD_DS + 2, "sample grid %dx%d", d->bg.lw, d->bg.lh);
    kd_rect glass = {0, 0, 1920, 1080};
    kd_bg_glass(e, &glass, 1);
    e->bg.have_last = false;
    kd_bg_render(e, 5000, b, e->bg.lw);
    int diff = 0;
    for(int i = 0; i < d->bg.lw * d->bg.lh; i++)
        for(int s = 0; s < 24; s += 8) {
            int v = abs((int)((a[i] >> s) & 255) - (int)((b[i] >> s) & 255));
            if(v > diff) diff = v;
        }
    CHECK(diff >= 1 && diff <= 3, "glass blur changes the picture slightly (%d levels)", diff);
    kd_bg_intensity(e, 0);
    kd_bg_snap(e);
    kd_bg_render(e, 6000, b, e->bg.lw);
    CHECK((b[500] & 0xffffff) == 0x07090d, "intensity 0 is the base colour (%06x)", b[500] & 0xffffff);
    CHECK(!kd_bg_render(e, 7000, b, e->bg.lw), "an unchanged picture is reported unchanged");
    /* drift: consecutive 33 ms frames differ by at most a level or two per channel */
    int step = 0;
    kd_bg_render(d, 10000, a, d->bg.lw);
    kd_bg_render(d, 10033, b, d->bg.lw);
    for(int i = 0; i < d->bg.lw * d->bg.lh; i++)
        for(int s = 0; s < 24; s += 8) {
            int v = abs((int)((a[i] >> s) & 255) - (int)((b[i] >> s) & 255));
            if(v > step) step = v;
        }
    CHECK(step <= 2, "drift is smooth at 30 Hz (%d levels per frame)", step);
    free(a);
    free(b);
    kd_close(d);
    kd_close(e);
}

static void test_blend(void)
{
    for(int pm = 0; pm < 2; pm++) {
        kd_display * d = open_soft(KD_ROT_0, 64, 64, pm);
        kd_bg_intensity(d, 0);
        kd_bg_snap(d);
        int stride;
        uint32_t * c = kd_canvas(d, &stride);
        c[0] = pm ? 0 : 0x00ffffff;                        /* transparent: background */
        c[1] = pm ? 0x80808080u : 0x80ffffffu;             /* half white */
        kd_damage_all(d);
        kd_frame(d, 0);
        uint32_t shot[64 * 64];
        kd_snapshot(d, shot);
        CHECK(shot[0] == 0x07090d, "transparent shows the background (%06x)", shot[0]);
        const uint32_t want = (pm ? 0x80 : (0xff * 0x80 + 127) / 255) + ((0x07 * 0x7f + 127) / 255);
        CHECK((shot[1] >> 16) == want || (shot[1] >> 16) == want + 1, "half white over base, %s (%x, want %x)",
              pm ? "premultiplied" : "straight", shot[1] >> 16, want);
        kd_close(d);
    }
}

static void test_sleep(void)
{
    kd_display * d = open_soft(KD_ROT_90, 64, 96, false);
    kd_frame(d, 0);
    kd_sleep(d, true);
    CHECK(kd_asleep(d) && !d->fg_shown && !d->bg_shown, "asleep: both layers off");
    kd_stats s;
    kd_get_stats(d, &s, true);
    CHECK(kd_frame(d, 33) == 1, "asleep: kd_frame does nothing");
    kd_get_stats(d, &s, false);
    CHECK(s.frames == 0 && s.bg_us == 0, "asleep: nothing computed");
    kd_sleep(d, false);
    CHECK(kd_frame(d, 66) == 0 && d->fg_shown && d->bg_shown && front_matches(d), "awake: layers back");
    kd_close(d);
}

static double ms_since(struct timespec t0)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (t.tv_sec - t0.tv_sec) * 1e3 + (t.tv_nsec - t0.tv_nsec) / 1e6;
}

static void bench(void)
{
    kd_display * d = open_soft(KD_ROT_90, 1080, 1920, false);
    kd_frame(d, 0);
    struct timespec t0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    const int n = 300;
    for(int i = 1; i <= n; i++) kd_frame(d, i * 33);
    printf("background only: %.3f ms per frame\n", ms_since(t0) / n);
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for(int i = 1; i <= 30; i++) {
        kd_damage_all(d);
        kd_frame(d, 10000 + i * 33);
    }
    printf("background + full-screen rotate: %.3f ms per frame\n", ms_since(t0) / 30);
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for(int i = 1; i <= n; i++) {
        kd_damage(d, (kd_rect){100, 100, 400, 200}); /* a card's numbers */
        kd_frame(d, 20000 + i * 33);
    }
    printf("background + 400x200 card: %.3f ms per frame\n", ms_since(t0) / n);
    kd_close(d);
}

int main(int argc, char ** argv)
{
    if(argc > 1 && !strcmp(argv[1], "--bench")) {
        bench();
        return 0;
    }
    test_region();
    test_rotation();
    test_damage();
    test_background();
    test_blend();
    test_sleep();
    if(failures) {
        fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    printf("kd_test: all checks passed\n");
    return 0;
}

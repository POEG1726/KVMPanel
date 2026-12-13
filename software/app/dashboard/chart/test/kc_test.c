/* kchart checks: split draws equal one full draw, clip and box are respected, gaps, clamping, the
 * newest sample at x0, premultiplied output stays valid; then a timing run. */
#include "kc.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define W 700
#define H 400

static int fails;
#define CHECK(c, ...)                                                                                              \
    do {                                                                                                           \
        if(!(c)) {                                                                                                 \
            fails++;                                                                                               \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                                                            \
            printf(__VA_ARGS__);                                                                                   \
            printf("\n");                                                                                          \
        }                                                                                                          \
    } while(0)

static uint32_t rng = 12345;
static uint32_t rnd(void) { return rng = rng * 1664525u + 1013904223u; }

/* a translucent, uneven background like cards on the UI layer */
static void fill_bg(uint32_t * px, bool premul)
{
    for(int i = 0; i < W * H; i++) {
        uint32_t a = 120 + rnd() % 136, r = rnd() % 256, g = rnd() % 256, b = rnd() % 256;
        if(premul) {
            r = r * a / 255;
            g = g * a / 255;
            b = b * a / 255;
        }
        px[i] = a << 24 | r << 16 | g << 8 | b;
    }
}

static float va[60], vb[60];

static void series(kc_series * s)
{
    for(int i = 0; i < 60; i++) {
        va[i] = 50 + 40 * sinf(i * .21f) + (float)(rnd() % 7);
        vb[i] = 30 + 25 * cosf(i * .13f);
    }
    va[20] = va[21] = NAN; /* a gap */
    vb[5] = 1000;          /* clamped to the top */
    s[0] = (kc_series){.v = va, .n = 60, .lo = 0, .hi = 100, .color = 0x5ec4ff, .fill_top = 115, .fill_bottom = 8};
    s[1] = (kc_series){.v = vb, .n = 60, .lo = 0, .hi = 100, .color = 0xffb454, .fill_top = 0x1f, .fill_bottom = 0x1f};
}

static void split_equals_full(bool premul)
{
    static uint32_t a[W * H], b[W * H], base[W * H];
    kc_series s[2];
    series(s);
    kc_chart cs[3] = {kc_spark((kc_rect){13, 9, 221, 28}), kc_big((kc_rect){40, 60, 607, 210}),
                      kc_decode((kc_rect){3, 280, 690, 117})};
    cs[1].opa = 180;
    fill_bg(base, premul);
    kc_target ta = {a, W, W, H, premul}, tb = {b, W, W, H, premul};
    for(int k = 0; k < 3; k++) {
        memcpy(a, base, sizeof a);
        memcpy(b, base, sizeof b);
        kc_draw(&ta, (kc_rect){0, 0, W, H}, &cs[k], s, 2);
        for(int y = 0; y < H; y += 23)
            for(int x = 0; x < W; x += 37) kc_draw(&tb, (kc_rect){x, y, 37, 23}, &cs[k], s, 2);
        CHECK(!memcmp(a, b, sizeof a), "split != full (chart %d, premul %d)", k, premul);
        /* outside the box nothing changes */
        int out = 0;
        for(int y = 0; y < H; y++)
            for(int x = 0; x < W; x++) {
                const kc_rect r = cs[k].box;
                if(x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h) continue;
                out += a[y * W + x] != base[y * W + x];
            }
        CHECK(out == 0, "%d pixels changed outside the box (chart %d)", out, k);
        if(premul) {
            int bad = 0;
            for(int i = 0; i < W * H; i++) {
                const uint32_t v = a[i], al = v >> 24;
                bad += ((v >> 16) & 255) > al || ((v >> 8) & 255) > al || (v & 255) > al;
            }
            CHECK(bad == 0, "%d premultiplied pixels with colour > alpha (chart %d)", bad, k);
        }
    }
}

static void clip_respected(void)
{
    static uint32_t a[W * H], base[W * H];
    kc_series s[2];
    series(s);
    kc_chart c = kc_big((kc_rect){40, 60, 607, 210});
    fill_bg(base, false);
    memcpy(a, base, sizeof a);
    kc_target t = {a, W, W, H, false};
    const kc_rect clip = {100, 100, 50, 40};
    kc_draw(&t, clip, &c, s, 2);
    int out = 0, in = 0;
    for(int y = 0; y < H; y++)
        for(int x = 0; x < W; x++) {
            const bool inside = x >= clip.x && x < clip.x + clip.w && y >= clip.y && y < clip.y + clip.h;
            if(a[y * W + x] != base[y * W + x]) ++*(inside ? &in : &out);
        }
    CHECK(out == 0, "%d pixels changed outside the clip", out);
    CHECK(in > 0, "nothing drawn inside the clip");
    /* a clip outside the frame or empty is harmless */
    kc_draw(&t, (kc_rect){-50, -50, 10, 10}, &c, s, 2);
    kc_draw(&t, (kc_rect){10, 10, 0, 0}, &c, s, 2);
    kc_draw(&t, (kc_rect){650, 380, 500, 500}, &c, s, 2);
}

/* opaque black frame, so colours can be read back directly */
static void black(uint32_t * px)
{
    for(int i = 0; i < W * H; i++) px[i] = 0xff000000;
}

static int green(uint32_t v) { return (v >> 8) & 255; }

static void shapes(void)
{
    static uint32_t a[W * H], z[W * H];
    kc_target t = {a, W, W, H, false}, tz = {z, W, W, H, false};
    kc_chart c = kc_big((kc_rect){0, 0, 601, 300});
    c.bg_a = c.border_a = c.grid_a = 0;
    static float v[60];
    /* newest at x0: only the newest sample high */
    for(int i = 0; i < 60; i++) v[i] = i < 5 ? 100 : 0;
    kc_series s = {.v = v, .n = 60, .lo = 0, .hi = 100, .color = 0x00ff00};
    black(a);
    kc_draw(&t, (kc_rect){0, 0, W, H}, &c, &s, 1);
    const int ytop = (int)(1 + 3 * (298 / 58.f)); /* y_top in px */
    int left = 0, right = 0;
    for(int y = ytop - 2; y <= ytop + 2; y++) {
        left += green(a[y * W + 20]) > 128;
        right += green(a[y * W + 590]) > 128;
    }
    CHECK(left > 0 && right == 0, "newest sample not at the left (left %d, right %d)", left, right);

    /* clamping: a value far above hi sits on the top line, not outside the plot */
    for(int i = 0; i < 60; i++) v[i] = 1e6f;
    black(a);
    kc_draw(&t, (kc_rect){0, 0, W, H}, &c, &s, 1);
    int top_hit = 0, above = 0;
    for(int x = 50; x < 550; x += 50) {
        top_hit += green(a[ytop * W + x]) > 200;
        for(int y = 1; y < ytop - 3; y++) above += green(a[y * W + x]) > 0;
    }
    CHECK(top_hit == 10 && above == 0, "clamped line not on y_top (hit %d, above %d)", top_hit, above);

    /* a gap: no line or fill between two missing samples */
    for(int i = 0; i < 60; i++) v[i] = 50;
    v[30] = v[31] = NAN;
    black(a);
    black(z);
    kc_draw(&t, (kc_rect){0, 0, W, H}, &c, &s, 1);
    kc_draw(&tz, (kc_rect){0, 0, W, H}, &c, &s, 0);
    const int xg = (int)(1 + 30.5f * 200 / 59 * (599 / 200.f));
    int diff = 0;
    for(int y = 0; y < 300; y++) diff += a[y * W + xg] != z[y * W + xg];
    CHECK(diff == 0, "%d pixels drawn inside a gap", diff);
    const int xf = (int)(1 + 10.5f * 200 / 59 * (599 / 200.f));
    int line = 0;
    for(int y = 0; y < 300; y++) line += green(a[y * W + xf]) > 200;
    CHECK(line >= 1 && line <= 3, "a 2 px line is %d rows thick", line);

    /* opacity 0 draws nothing */
    black(a);
    black(z);
    c.opa = 0;
    kc_draw(&t, (kc_rect){0, 0, W, H}, &c, &s, 1);
    CHECK(!memcmp(a, z, sizeof a), "opa 0 changed pixels");
}

static double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e3 + ts.tv_nsec / 1e6;
}

static double run(bool premul, int ns)
{
    static uint32_t a[W * H];
    kc_series s[2];
    series(s);
    kc_target t = {a, W, W, H, premul};
    /* under a chart lies a card's uniform glass: 74 % of #0c0f15 */
    for(int i = 0; i < W * H; i++) a[i] = premul ? 0xbd090b0f : 0xbd0c0f15;
    /* Home landscape: 21 row sparklines 220x28 and three big charts ~600x320, all once (1 Hz) */
    kc_chart sp = kc_spark((kc_rect){10, 10, 220, 28}), big = kc_big((kc_rect){10, 50, 600, 320});
    const int rounds = 50;
    double t0 = now_ms();
    for(int r = 0; r < rounds; r++) {
        for(int i = 0; i < 21; i++) kc_draw(&t, (kc_rect){0, 0, W, H}, &sp, s, ns < 1 ? ns : 1);
        for(int i = 0; i < 3; i++) kc_draw(&t, (kc_rect){0, 0, W, H}, &big, s, ns);
    }
    return (now_ms() - t0) / rounds;
}

static void timing(void)
{
    printf("timing, 21 sparklines + 3 big charts per update: on a card: box only %.2f ms, straight %.2f ms, premultiplied %.2f ms\n",
           run(false, 0), run(false, 2), run(true, 2));
}

int main(void)
{
    split_equals_full(false);
    split_equals_full(true);
    clip_respected();
    shapes();
    timing();
    if(fails) {
        printf("%d check(s) failed\n", fails);
        return 1;
    }
    printf("all checks passed\n");
    return 0;
}

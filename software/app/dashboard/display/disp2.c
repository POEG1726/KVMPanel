/* The disp2 backend (the board): Allwinner's vendor display driver, kernel patch 0016.
 *
 * Buffers come from /dev/dma_heap/system (scattered pages; the DE sits behind the IOMMU, which maps them
 * as one range) and are handed to /dev/disp by dma-buf fd in DISP_LAYER_SET_CONFIG2. A commit takes
 * effect at the next vsync, when the driver also unmaps the buffer it replaced, so after
 * FBIO_WAITFORVSYNC on /dev/fb0 that buffer is free to draw into again. Only layers whose buffer
 * changes are submitted, so the 8 MiB foreground is not remapped while just the background moves.
 *
 * Layers (DISP0, sun8iw20: channel 0 is VI, channel 1 UI, 4 layers each, both with a scaler):
 *   background  VI channel, layer 0, zorder 0, XRGB8888 lw x lh, crop (1, 1, PW / 8, PH / 8) upscaled to
 *               the panel (the sample grid has a one-sample margin; see bg.c and soft.c);
 *   foreground  UI channel, layer 0, zorder 1, ARGB8888 at panel size, pixel alpha. This is the slot
 *               fbdev uses for /dev/fb0, so the console framebuffer is replaced while kdisp runs.
 * KD_DISP_BG_CHANNEL and KD_DISP_FG_CHANNEL override the channels until the board confirms them. */
#include "kd_priv.h"

#ifdef KD_WITH_DISP2

#include <errno.h>
#include <fcntl.h>
#include <linux/dma-buf.h>
#if __has_include(<linux/dma-heap.h>)
#include <linux/dma-heap.h>
#else /* toolchains with pre-5.6 kernel headers (Buildroot's); the uAPI is fixed */
#include <linux/types.h>
struct dma_heap_allocation_data {
    __u64 len;
    __u32 fd;
    __u32 fd_flags;
    __u64 heap_flags;
};
#define DMA_HEAP_IOCTL_ALLOC _IOWR('H', 0x0, struct dma_heap_allocation_data)
#endif
#include <linux/fb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <video/sunxi_display2.h>

typedef struct {
    int disp, fb, heap;
    unsigned screen, bg_ch, fg_ch;
    int bg_shown, fg_shown;        /* buffer index on screen, -1 off */
    bool warned_vsync;
} disp2_state;

static int env_int(const char * name, int def)
{
    const char * v = getenv(name);
    return v && *v ? atoi(v) : def;
}

static int d2_open(kd_display * d)
{
    disp2_state * s = calloc(1, sizeof *s);
    if(!s) return -1;
    s->disp = open("/dev/disp", O_RDWR | O_CLOEXEC);
    s->fb = open("/dev/fb0", O_RDWR | O_CLOEXEC);
    s->heap = open("/dev/dma_heap/system", O_RDWR | O_CLOEXEC);
    if(s->disp < 0 || s->heap < 0) {
        fprintf(stderr, "kdisp: open %s: %s\n", s->disp < 0 ? "/dev/disp" : "/dev/dma_heap/system", strerror(errno));
        goto fail;
    }
    if(s->fb < 0) fprintf(stderr, "kdisp: /dev/fb0: %s; pacing by timer\n", strerror(errno));
    s->screen = (unsigned)env_int("KD_DISP_SCREEN", 0);
    s->bg_ch = (unsigned)env_int("KD_DISP_BG_CHANNEL", 0);
    s->fg_ch = (unsigned)env_int("KD_DISP_FG_CHANNEL", 1);
    s->bg_shown = s->fg_shown = -1;
    unsigned long args[4] = {s->screen, 0, 0, 0};
    int w = ioctl(s->disp, DISP_GET_SCN_WIDTH, args), h = ioctl(s->disp, DISP_GET_SCN_HEIGHT, args);
    if(w <= 0 || h <= 0) {
        fprintf(stderr, "kdisp: screen %u has no size (LCD not enabled?)\n", s->screen);
        goto fail;
    }
    if(w % KD_DS || h % KD_DS) {
        fprintf(stderr, "kdisp: screen %dx%d is not a multiple of %d\n", w, h, KD_DS);
        goto fail;
    }
    d->pw = w;
    d->ph = h;
    d->be = s;
    return 0;
fail:
    if(s->disp >= 0) close(s->disp);
    if(s->fb >= 0) close(s->fb);
    if(s->heap >= 0) close(s->heap);
    free(s);
    return -1;
}

static int d2_alloc(kd_display * d, kd_buffer * b, int w, int h)
{
    disp2_state * s = d->be;
    struct dma_heap_allocation_data a = {.len = (uint64_t)w * h * 4, .fd_flags = O_RDWR | O_CLOEXEC};
    if(ioctl(s->heap, DMA_HEAP_IOCTL_ALLOC, &a) < 0) {
        fprintf(stderr, "kdisp: dma-heap alloc %dx%d: %s\n", w, h, strerror(errno));
        return -1;
    }
    void * p = mmap(NULL, (size_t)a.len, PROT_READ | PROT_WRITE, MAP_SHARED, (int)a.fd, 0);
    if(p == MAP_FAILED) {
        fprintf(stderr, "kdisp: mmap dma-buf: %s\n", strerror(errno));
        close((int)a.fd);
        return -1;
    }
    memset(p, 0, (size_t)a.len);
    b->px = p;
    b->w = w;
    b->h = h;
    b->stride = w;
    b->fd = (int)a.fd;
    b->size = (size_t)a.len;
    return 0;
}

static void d2_release(kd_display * d, kd_buffer * b)
{
    (void)d;
    if(b->px) munmap(b->px, b->size);
    if(b->fd >= 0) close(b->fd);
    b->px = NULL;
    b->fd = -1;
}

static void cpu_sync(const kd_buffer * b, uint64_t flags)
{
    struct dma_buf_sync s = {.flags = flags | DMA_BUF_SYNC_WRITE};
    if(b->fd >= 0) ioctl(b->fd, DMA_BUF_IOCTL_SYNC, &s);
}

static void d2_cpu_begin(kd_display * d, kd_buffer * b) { (void)d; cpu_sync(b, DMA_BUF_SYNC_START); }
static void d2_cpu_end(kd_display * d, kd_buffer * b) { (void)d; cpu_sync(b, DMA_BUF_SYNC_END); }

static void layer(struct disp_layer_config2 * c, unsigned ch, unsigned z, const kd_buffer * b, bool argb, bool pm,
                  long long cx, long long cy, long long cw, long long ch_, int pw, int ph)
{
    memset(c, 0, sizeof *c);
    c->channel = ch;
    c->layer_id = 0;
    c->enable = b != NULL;
    if(!b) return;
    c->info.mode = LAYER_MODE_BUFFER;
    c->info.zorder = (unsigned char)z;
    c->info.alpha_mode = argb ? 0 : 1; /* pixel alpha, or global 255 */
    c->info.alpha_value = 0xff;
    c->info.screen_win = (struct disp_rect){0, 0, (unsigned)pw, (unsigned)ph};
    c->info.fb.fd = b->fd;
    c->info.fb.size[0] = (struct disp_rectsz){(unsigned)b->w, (unsigned)b->h};
    c->info.fb.format = argb ? DISP_FORMAT_ARGB_8888 : DISP_FORMAT_XRGB_8888;
    c->info.fb.color_space = DISP_BT601;
    c->info.fb.pre_multiply = argb && pm;
    c->info.fb.crop = (struct disp_rect64){cx << 32, cy << 32, cw << 32, ch_ << 32};
    c->info.fb.flags = DISP_BF_NORMAL;
    c->info.fb.scan = DISP_SCAN_PROGRESSIVE;
    c->info.fb.metadata_fd = -1;
    c->info.fb.trd_right_fd = -1;
}

static int d2_commit(kd_display * d, int bg_idx, int fg_idx)
{
    disp2_state * s = d->be;
    struct disp_layer_config2 cfg[2];
    unsigned n = 0;
    if(bg_idx != s->bg_shown)
        layer(&cfg[n++], s->bg_ch, 0, bg_idx >= 0 ? &d->bgb[bg_idx] : NULL, false, false, 1, 1, d->pw / KD_DS,
              d->ph / KD_DS, d->pw, d->ph);
    if(fg_idx != s->fg_shown)
        layer(&cfg[n++], s->fg_ch, 1, fg_idx >= 0 ? &d->fg[fg_idx] : NULL, true, d->cfg.premultiplied, 0, 0, d->pw,
              d->ph, d->pw, d->ph);
    if(!n) return 0;
    unsigned long args[4] = {s->screen, (unsigned long)cfg, n, 0};
    if(ioctl(s->disp, DISP_LAYER_SET_CONFIG2, args) < 0) {
        fprintf(stderr, "kdisp: DISP_LAYER_SET_CONFIG2: %s\n", strerror(errno));
        return -1;
    }
    s->bg_shown = bg_idx;
    s->fg_shown = fg_idx;
    return 0;
}

static int64_t mono_us(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000000 + t.tv_nsec / 1000;
}

/* FBIO_WAITFORVSYNC returns at the next vsync, or after 50 ms with ETIMEDOUT. With the LCD off it
 * returns at once; then pace by a 55 Hz timer so a frame loop never spins. */
static int d2_wait(kd_display * d)
{
    disp2_state * s = d->be;
    const int64_t t0 = mono_us();
    int rc = -1;
    if(s->fb >= 0) {
        uint32_t zero = 0;
        rc = ioctl(s->fb, FBIO_WAITFORVSYNC, &zero);
        if(rc < 0 && errno != ETIMEDOUT && !s->warned_vsync) {
            fprintf(stderr, "kdisp: FBIO_WAITFORVSYNC: %s\n", strerror(errno));
            s->warned_vsync = true;
        }
    }
    const int64_t spent = mono_us() - t0, frame = 1000000 / 55;
    if(rc != 0 || spent < 2000) {
        struct timespec t = {0, (long)(frame - (spent < frame ? spent : frame)) * 1000};
        nanosleep(&t, NULL);
    }
    return 0;
}

static void d2_close(kd_display * d)
{
    disp2_state * s = d->be;
    if(!s) return;
    close(s->disp);
    if(s->fb >= 0) close(s->fb);
    close(s->heap);
    free(s);
    d->be = NULL;
}

const kd_backend_ops kd_disp2_ops = {"disp2", d2_open, d2_alloc, d2_release, d2_commit, d2_wait, d2_close,
                                     d2_cpu_begin, d2_cpu_end};
const bool kd_have_disp2 = true;

#else

const kd_backend_ops kd_disp2_ops = {"disp2", 0, 0, 0, 0, 0, 0, 0, 0};
const bool kd_have_disp2 = false;

#endif

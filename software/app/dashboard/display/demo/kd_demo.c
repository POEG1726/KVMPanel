/* kd_demo: the background with a few glass cards whose bars change once a second, as the Dashboard's
 * data does. On the board it shows on the panel (disp2); on a PC (soft) it can save the last frame.
 *
 *   kd_demo [--seconds N] [--rotation 0|90|180|270] [--shot out.ppm]
 * Every 5 s it prints the frame rate and the CPU time of the process, user + system. */
#include "../kd.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>

static double cpu_s(void)
{
    struct rusage u;
    getrusage(RUSAGE_SELF, &u);
    return u.ru_utime.tv_sec + u.ru_stime.tv_sec + (u.ru_utime.tv_usec + u.ru_stime.tv_usec) / 1e6;
}

static void fill(uint32_t * c, int stride, kd_rect r, uint32_t argb)
{
    for(int y = r.y; y < r.y + r.h; y++)
        for(int x = r.x; x < r.x + r.w; x++) c[(size_t)y * stride + x] = argb;
}

int main(int argc, char ** argv)
{
    int seconds = 20, rotation = 90;
    const char * shot = NULL;
    for(int i = 1; i + 1 < argc; i += 2) {
        if(!strcmp(argv[i], "--seconds")) seconds = atoi(argv[i + 1]);
        else if(!strcmp(argv[i], "--rotation")) rotation = atoi(argv[i + 1]);
        else if(!strcmp(argv[i], "--shot")) shot = argv[i + 1];
    }
    kd_config cfg = {.rotation = (kd_rotation)rotation};
    kd_display * d = kd_open(&cfg);
    if(!d) return 1;
    const int W = kd_ui_width(d), H = kd_ui_height(d);
    int stride;
    uint32_t * c = kd_canvas(d, &stride);
    kd_rect cards[3];
    for(int i = 0; i < 3; i++) cards[i] = (kd_rect){40 + i * (W - 80) / 3, H / 4, (W - 80) / 3 - 30, H / 2};
    kd_bg_glass(d, cards, 3);
    for(int i = 0; i < 3; i++) {
        fill(c, stride, cards[i], 0x2effffff); /* translucent white glass */
        kd_damage(d, cards[i]);
    }
    printf("kdisp %s, UI %dx%d\n", kd_backend(d), W, H);
    const int64_t t0 = kd_now_ms();
    int64_t last_tick = -1, report = t0 + 5000;
    double cpu0 = cpu_s();
    int frames = 0;
    for(int64_t now = t0; now - t0 < seconds * 1000LL; now = kd_now_ms()) {
        int64_t tick = (now - t0) / 1000;
        if(tick != last_tick) { /* new data once a second: redraw the bars inside the cards */
            last_tick = tick;
            for(int i = 0; i < 3; i++) {
                kd_rect bar = {cards[i].x + 20, cards[i].y + 40, cards[i].w - 40, 30};
                int filled = (int)((bar.w * ((tick * 37 + i * 23) % 100)) / 100);
                fill(c, stride, bar, 0x40ffffff);
                fill(c, stride, (kd_rect){bar.x, bar.y, filled, bar.h}, 0xe0f0f4ff);
                kd_damage(d, bar);
            }
        }
        if(kd_frame(d, now) < 0) break;
        frames++;
        if(now >= report) {
            double cpu = cpu_s();
            printf("%.1f fps, CPU %.1f %%\n", frames / 5.0, (cpu - cpu0) / 5.0 * 100);
            cpu0 = cpu;
            frames = 0;
            report += 5000;
        }
    }
    if(shot) {
        uint32_t * px = malloc((size_t)W * H * 4);
        if(px && kd_snapshot(d, px)) {
            FILE * f = fopen(shot, "wb");
            if(f) {
                fprintf(f, "P6\n%d %d\n255\n", W, H);
                for(int i = 0; i < W * H; i++) {
                    unsigned char rgb[3] = {(unsigned char)(px[i] >> 16), (unsigned char)(px[i] >> 8), (unsigned char)px[i]};
                    fwrite(rgb, 1, 3, f);
                }
                fclose(f);
            }
        }
        free(px);
    }
    kd_close(d);
    return 0;
}

/* Partial redraw must give the exact pixels of a full draw.
 * Two buffers swap at random like Wayland slots; every step changes the data
 * (sometimes theme, view, game, window size) and both results are compared.
 * Build: make test-partial   Run: tests/partial-redraw [steps] */
#include "../monitor/data.h"
#include "../monitor/gfx.h"
#include "../monitor/render.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static double rnd(void) { return rand() / (double)RAND_MAX; }

static void push_hist(Telemetry *tm) {
    HistRow hr = {0};
    hr.t = tm->t;
    hr.ram_gib = tm->ram_used_kb / 1048576.0;
    hr.vram_gib = tm->vram_mib / 1024.0;
    hr.gpu_pct = tm->gpu_uso;
    hr.cpu_pct = tm->cpu_uso;
    hr.ping_ms = rnd() < 0.03 ? -1 : tm->net_ping;
    hr.rx_mbit = tm->net_rx_mbit;
    hr.tx_mbit = tm->net_tx_mbit;
    hr.cpu_temp = tm->cpu_temp;
    hr.gpu_temp = tm->gpu_temp;
    hr.gw_ms = tm->net_gw;
    hr.fps = tm->game_active ? 140 + rnd() * 100 : NAN;
    hr.ft_max = tm->game_active ? 8 + rnd() * 10 : NAN;
    hr.ft_avg = tm->game_active ? 5 + rnd() * 3 : NAN;
    hr.cpu_w = tm->pot_cpu;
    hr.gpu_w = tm->pot_gpu;
    hr.tot_w = tm->pot_tot;
    if (tm->nhist >= MAX_HIST) {
        memmove(tm->hist, tm->hist + 1, (MAX_HIST - 1) * sizeof(HistRow));
        tm->hist[MAX_HIST - 1] = hr;
    } else tm->hist[tm->nhist++] = hr;
}

static void wobble(Telemetry *tm, int step) {
    tm->t += 5;
    tm->seq++;
    /* Most steps change only a few numbers, like real idle readings */
    if (rnd() < 0.7) tm->cpu_uso = fmax(0, fmin(100, tm->cpu_uso + (rnd() - 0.5) * 20));
    if (rnd() < 0.5) tm->gpu_uso = fmax(0, fmin(100, tm->gpu_uso + (rnd() - 0.5) * 30));
    if (rnd() < 0.3) tm->cpu_temp = round(40 + rnd() * 50);
    if (rnd() < 0.3) tm->gpu_temp = round(35 + rnd() * 50);
    if (rnd() < 0.4) tm->net_ping = 10 + rnd() * 40;
    if (rnd() < 0.4) tm->net_rx_mbit = rnd() * 50;
    if (rnd() < 0.2) tm->ram_used_kb = 4e6 + rnd() * 2.6e7;
    if (rnd() < 0.2) tm->vram_mib = 500 + rnd() * 7600;
    if (rnd() < 0.5) { tm->pot_cpu = 20 + rnd() * 100; tm->pot_gpu = 15 + rnd() * 190; tm->pot_tot = tm->pot_cpu + tm->pot_gpu; }
    for (int i = 0; i < tm->ncores; i++) if (rnd() < 0.3) tm->cores[i] = rnd() * 100;
    for (int i = 0; i < tm->ntemps; i++) if (rnd() < 0.2) { tm->temps[i].c = round(30 + rnd() * 60); tm->temps[i].nv = rnd() < 0.1 ? 2 : 0; }
    for (int i = 0; i < tm->nprog_ram; i++) if (rnd() < 0.2) tm->prog_ram[i].val = 1e5 + rnd() * 2e6;
    if (rnd() < 0.1) tm->nprog_cpu = (int)(rnd() * 4);
    if (rnd() < 0.1) tm->worst_nv = (int)(rnd() * 4);
    if (rnd() < 0.08) tm->game_active = !tm->game_active;
    if (rnd() < 0.05) tm->uptime += 60;
    (void)step;
    push_hist(tm);
}

int main(int argc, char **argv) {
    int steps = argc > 1 ? atoi(argv[1]) : 400;
    srand(12345);
    gfx_fonts_init();
    static Telemetry tm;
    data_fill_demo(&tm, false);
    tm.ncores = 16;
    for (int i = 0; i < 130; i++) wobble(&tm, i);

    int sizes[][2] = {{1600, 900}, {1920, 1080}, {960, 1080}};
    int si = 0;
    int W = sizes[si][0], H = sizes[si][1];
    RenderState rs = {0};
    uint32_t *slot[2], *full;
    GfxRegions have[2], now;
    bool valid[2] = {false, false};
    size_t cap = (size_t)1920 * 1080;
    slot[0] = malloc(cap * 4); slot[1] = malloc(cap * 4); full = malloc(cap * 4);

    int bad = 0, partial = 0, fulls = 0, skipped = 0, boxes = 0;
    double share_redrawn = 0.0;   /* sum over partial steps of redrawn share of the window */
    for (int st = 0; st < steps; st++) {
        wobble(&tm, st);
        if (rnd() < 0.04) rs.theme = (rs.theme + 1) % NUM_THEMES;
        if (rnd() < 0.03) rs.mode = (DisplayMode)((rs.mode + 1) % 3);
        if (rnd() < 0.05) rs.zen_reveal = !rs.zen_reveal;
        if (rnd() < 0.02) {
            si = (si + 1) % 3; W = sizes[si][0]; H = sizes[si][1];
            valid[0] = valid[1] = false;
        }
        int k = rnd() < 0.7 ? st & 1 : (int)(rnd() * 2);

        render_record(W, H, &tm, &rs, &now);
        GfxBox red[GFX_MAX_REG];
        int nred = valid[k] ? render_diff(&have[k], &now, red) : -1;
        for (int i = 0; i < nred; i++)
            share_redrawn += (double)(red[i].x1 - red[i].x0) * (red[i].y1 - red[i].y0) / ((double)W * H);
        int r = render_update(slot[k], W, H, &tm, &rs, valid[k] ? &have[k] : NULL, &now);
        if (r < 0) fulls++; else if (r == 0) skipped++; else { partial++; boxes += r; }
        have[k] = now;
        valid[k] = true;

        Gfx g;
        gfx_init(&g, full, W, H);
        render_frame(&g, &tm, &rs);
        if (memcmp(full, slot[k], (size_t)W * H * 4) != 0) {
            int diff = 0, fx = -1, fy = -1;
            for (int i = 0; i < W * H; i++) if (full[i] != slot[k][i]) { if (fx < 0) { fx = i % W; fy = i / W; } diff++; }
            printf("MISMATCH step %d slot %d: %d pixels, first at %d,%d (theme %d mode %d)\n",
                   st, k, diff, fx, fy, rs.theme, rs.mode);
            bad++;
            memcpy(slot[k], full, (size_t)W * H * 4);
        }
    }
    printf("%d steps: %d full, %d partial (%d boxes, %.1f%% of pixels each on average), %d unchanged, %d mismatches\n",
           steps, fulls, partial, boxes,
           partial ? 100.0 * share_redrawn / partial : 0.0, skipped, bad);
    free(slot[0]); free(slot[1]); free(full);
    gfx_fonts_free();
    return bad ? 1 : 0;
}

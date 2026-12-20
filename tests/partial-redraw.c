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
    tm->t += DATA_PERIOD_S;
    tm->seq++;
    /* Now and then the background reader lags: stale labels on GPU and processes */
    tm->bg_age = rnd() < 0.05 ? 5 + rnd() * 20 : rnd();
    tm->procs_age = rnd() < 0.05 ? 12 + rnd() * 30 : rnd() * PROCS_PERIOD_S;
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
    tm->swap_file_kb = (step % 45 < 15) ? 8192 : 0;
    /* Disk saturation comes and goes: tinted row, badges, header culprit, narrow swap */
    if (rnd() < 0.1) {
        int k = (int)(rnd() * tm->ndisks);
        tm->disks[k].busy_avg = rnd() < 0.5 ? rnd() * 60 : 88 + rnd() * 12;
        tm->disks[k].wait_ms = rnd() * 700;
    }
    if (rnd() < 0.1) tm->io_psi = rnd() < 0.6 ? 0 : rnd() * 70;
    if (rnd() < 0.1) {
        if (rnd() < 0.5) tm->io_top_name[0] = 0;
        else { snprintf(tm->io_top_name, sizeof(tm->io_top_name), "qemu-system-x86"); tm->io_top_mbs = rnd() * 400; }
    }
    data_evaluate_alerts(tm);
    if (rnd() < 0.08) tm->game_active = !tm->game_active;
    if (rnd() < 0.05) tm->uptime += 60;
    push_hist(tm);
}

static bool check_alert_navigation(void) {
    Telemetry tm = {0};
    tm.nalerts = 1;
    tm.alerts[0] = (AlertItem){.text = "RAM 94%", .nv = 3, .limit = ">= 94%", .since = 100};
    tm.t = 200;
    GfxRegions record;
    const int widths[] = {480, 960, 1920};
    for (size_t i = 0; i < sizeof(widths) / sizeof(widths[0]); i++) {
        for (int mode = MODE_MONOLITH; mode <= MODE_ZEN; mode++) {
            RenderState rs = {.mode = mode};
            render_record(widths[i], 900, &tm, &rs, &record);
            bool clickable = false;
            for (int k = 0; k < rs.nzones; k++) {
                const ClickZone *z = &rs.zones[k];
                if (z->action == ACT_TOGGLE_ALERTS &&
                    render_hit_test(&rs, z->x + z->w / 2, z->y + z->h / 2) == ACT_TOGGLE_ALERTS)
                    clickable = true;
            }
            if (!clickable) return false;
            if (mode == MODE_ZEN && render_hit_test(&rs, widths[i] / 2, 885) != ACT_TOGGLE_ALERTS)
                return false;
            rs.alert_details = true;
            render_record(widths[i], 900, &tm, &rs, &record);
            if (rs.nzones != 3 || rs.zones[2].action != ACT_TOGGLE_ALERTS) return false;
        }
    }
    RenderState rs = {.mode = MODE_ZEN};
    tm.nalerts = 0;
    render_record(960, 900, &tm, &rs, &record);
    return render_hit_test(&rs, 480, 885) == ACT_NONE;
}

int main(int argc, char **argv) {
    int steps = argc > 1 ? atoi(argv[1]) : 400;
    srand(12345);
    gfx_fonts_init();
    if (!check_alert_navigation()) { fputs("Alert navigation failed\n", stderr); return 1; }
    static Telemetry tm;
    data_fill_demo(&tm, false);
    tm.ncores = 16;
    for (int i = 0; i < MAX_HIST + 40; i++) wobble(&tm, i);

    int sizes[][2] = {{1600, 900}, {1920, 1080}, {960, 1080}, {1080, 1920}, {480, 480}, {320, 300}, {1366, 768}};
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
        rs.alert_details = st % 27 < 4;
        if (rnd() < 0.04) rs.theme = (rs.theme + 1) % NUM_THEMES;
        if (rnd() < 0.03) rs.mode = (DisplayMode)((rs.mode + 1) % 4);
        if (rnd() < 0.05) rs.zen_reveal = !rs.zen_reveal;
        if (rnd() < 0.02) {
            si = (si + 1) % 7; W = sizes[si][0]; H = sizes[si][1];
            valid[0] = valid[1] = false;
        }
        rs.pointer = st % 7 != 0;
        rs.mouse_x = 220 + st%90;
        rs.mouse_y = st%2 ? 280 : 11;
        rs.scroll = st%17 < 4 ? 352 : 0;
        rs.power_details = st%49 == 0;
        rs.clean_confirm = st%55 == 0;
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

#define _GNU_SOURCE
#include "render.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

typedef struct {
    const char *name;
    bool light;
    Color bg;        /* main canvas */
    Color rail;      /* top 36px bar */
    Color bay;       /* subtle recessed bay */
    Color well;      /* plot/meter track well */
    Color line;      /* 1px architectural hairline */
    Color grid;      /* oscilloscope grid */
    Color ink;       /* hero numerals */
    Color ink2;      /* primary labels */
    Color muted;     /* micro-labels & axes */
    Color cpu;       /* CPU trace */
    Color gpu;       /* GPU trace */
    Color vram;      /* VRAM trace */
    Color ram;       /* RAM trace */
    Color cache;     /* RAM cache segment */
    Color pot;       /* Power total */
    Color net_rx;    /* Download / Internet ping */
    Color net_tx;    /* Upload / Router ping */
    Color fps;       /* FPS / Gaming */
    Color temp_ov;   /* Temperature overlay trace */
    Color ok;
    Color warn;
    Color high;
    Color crit;
} Palette;

#define H(c) { (uint8_t)(((c) >> 16) & 0xFF), (uint8_t)(((c) >> 8) & 0xFF), (uint8_t)((c) & 0xFF) }

static const Palette PALETTES[NUM_THEMES] = {
    /* 0: STEALTH OBSIDIAN */
    {
        "STEALTH", false,
        H(0x07090D), H(0x0A0E15), H(0x0B0F17), H(0x131A26),
        H(0x1B2433), H(0x141C28),
        H(0xF3F6FA), H(0xBAC6D6), H(0x6D7E94),
        H(0x38BDF8), H(0x2DD4BF), H(0xC084FC), H(0x818CF8), H(0x3B4D7A),
        H(0xFBBF24), H(0x38BDF8), H(0xFB7185), H(0x34D399), H(0xFB923C),
        H(0x22C55E), H(0xF59E0B), H(0xF97316), H(0xEF4444)
    },
    /* 1: PURE WHITE (Crisp Apple/Braun pure studio white) */
    {
        "PURE WHITE", true,
        H(0xFFFFFF), H(0xF8FAFC), H(0xF4F7FA), H(0xE2E8F0),
        H(0xCBD5E1), H(0xE6ECF2),
        H(0x090D16), H(0x2B3748), H(0x64748B),
        H(0x0284C7), H(0x0D9488), H(0x9333EA), H(0x4F46E5), H(0xA5B4FC),
        H(0xD97706), H(0x0284C7), H(0xE11D48), H(0x059669), H(0xEA580C),
        H(0x16A34A), H(0xD97706), H(0xEA580C), H(0xDC2626)
    },
    /* 2: PAPER LAB (Soft low-glare daylight studio) */
    {
        "PAPER LAB", true,
        H(0xEDF1F6), H(0xF8FAFC), H(0xFFFFFF), H(0xDCE4EE),
        H(0xC6D1DF), H(0xE2E8F0),
        H(0x0F172A), H(0x334155), H(0x64748B),
        H(0x0369A1), H(0x0F766E), H(0x7E22CE), H(0x4338CA), H(0xA5B4FC),
        H(0xB45309), H(0x0284C7), H(0xBE123C), H(0x047857), H(0xC2410C),
        H(0x15803D), H(0xD97706), H(0xEA580C), H(0xDC2626)
    },
    /* 3: WARM IVORY (Editorial warm white, zero harsh blue glare) */
    {
        "WARM IVORY", true,
        H(0xFAF7F2), H(0xF3EEE6), H(0xF4EFE7), H(0xE5DDD0),
        H(0xD4C9B8), H(0xE8E0D4),
        H(0x1C1917), H(0x44403C), H(0x78716C),
        H(0x0369A1), H(0x0F766E), H(0x9333EA), H(0x4F46E5), H(0xC4B5FD),
        H(0xC2410C), H(0x0284C7), H(0xBE123C), H(0x15803D), H(0xEA580C),
        H(0x16A34A), H(0xD97706), H(0xEA580C), H(0xDC2626)
    },
    /* 4: OLED ZERO (True 0-nit black) */
    {
        "OLED ZERO", false,
        H(0x000000), H(0x030406), H(0x05070B), H(0x0E131B),
        H(0x18202C), H(0x111720),
        H(0xFFFFFF), H(0xC2CDD9), H(0x707F93),
        H(0x38BDF8), H(0x2DD4BF), H(0xD8B4FE), H(0x818CF8), H(0x37436B),
        H(0xFACC15), H(0x38BDF8), H(0xFB7185), H(0x4ADE80), H(0xFB923C),
        H(0x22C55E), H(0xFACC15), H(0xFB923C), H(0xF87171)
    },
    /* 5: AVIONICS AMBER */
    {
        "AVIONICS", false,
        H(0x0B0A09), H(0x100E0C), H(0x12100E), H(0x1E1A16),
        H(0x29231D), H(0x1D1915),
        H(0xF7F2E8), H(0xC9BFA9), H(0x857B69),
        H(0xF59E0B), H(0x2DD4BF), H(0xE879F9), H(0xA78BFA), H(0x4F4368),
        H(0xFBBF24), H(0xF59E0B), H(0xFB7185), H(0x4ADE80), H(0xF97316),
        H(0x4ADE80), H(0xF59E0B), H(0xF97316), H(0xEF4444)
    },
    /* 6: PHOSPHOR TACTICAL */
    {
        "PHOSPHOR", false,
        H(0x040A08), H(0x06100D), H(0x07120E), H(0x0F211A),
        H(0x153127), H(0x0E221B),
        H(0xEAFBF3), H(0xA4D4C0), H(0x5E8C79),
        H(0x34D399), H(0x22D3EE), H(0xA78BFA), H(0x6EE7B7), H(0x255B4A),
        H(0xFBBF24), H(0x34D399), H(0xFB923C), H(0x4ADE80), H(0xF59E0B),
        H(0x34D399), H(0xF59E0B), H(0xF97316), H(0xF87171)
    },
    /* 7: NORDIC FROST */
    {
        "NORDIC", false,
        H(0x161B24), H(0x1C222D), H(0x1D2430), H(0x283141),
        H(0x333F52), H(0x263040),
        H(0xECEFF4), H(0xC8D3E4), H(0x7B8AA2),
        H(0x88C0D0), H(0x8FBCBB), H(0xB48EAD), H(0x81A1C1), H(0x435470),
        H(0xEBCB8B), H(0x88C0D0), H(0xBF616A), H(0xA3BE8C), H(0xD08770),
        H(0xA3BE8C), H(0xEBCB8B), H(0xD08770), H(0xBF616A)
    },
    /* 8: CARBON RED (Motorsport telemetry) */
    {
        "CARBON RED", false,
        H(0x0A0A0D), H(0x101014), H(0x121218), H(0x1F1F27),
        H(0x2B2B36), H(0x1E1E26),
        H(0xF8FAFC), H(0xC5CBD6), H(0x788090),
        H(0xF43F5E), H(0x38BDF8), H(0xC084FC), H(0x94A3B8), H(0x475569),
        H(0xF59E0B), H(0xF43F5E), H(0x38BDF8), H(0x22C55E), H(0xFB923C),
        H(0x22C55E), H(0xF59E0B), H(0xF97316), H(0xEF4444)
    },
    /* 9: CYBER VIOLET */
    {
        "CYBER VIO", false,
        H(0x090714), H(0x0F0B20), H(0x110D24), H(0x1E183B),
        H(0x2C2454), H(0x1D1738),
        H(0xF5F3FF), H(0xC4B5FD), H(0x7C6EA8),
        H(0xA855F7), H(0x22D3EE), H(0xF472B6), H(0x818CF8), H(0x433878),
        H(0xFBBF24), H(0x22D3EE), H(0xF472B6), H(0x34D399), H(0xFB923C),
        H(0x34D399), H(0xFBBF24), H(0xFB923C), H(0xFB7185)
    }
};

const char *render_theme_name(int idx) {
    if (idx < 0 || idx >= NUM_THEMES) idx = 0;
    return PALETTES[idx].name;
}

static Color nv_color(const Palette *p, int nv, Color fallback) {
    if (nv == 3) return p->crit;
    if (nv == 2) return p->high;
    if (nv == 1) return p->warn;
    return fallback;
}

static Color thermal_color(const Palette *p, double pct, int nv) {
    if (nv >= 1) return nv_color(p, nv, p->gpu);
    if (pct >= 84) return p->high;
    if (pct >= 68) return p->warn;
    return p->gpu;
}

static void add_zone(RenderState *rs, double x, double y, double w, double h, ClickAction act) {
    if (rs->nzones < 16) rs->zones[rs->nzones++] = (ClickZone){x, y, w, h, act};
}

static void fmt_dur(double sec, char *out, size_t sz) {
    int s = (int)fmax(0, sec);
    int d = s / 86400, h = (s % 86400) / 3600, m = (s % 3600) / 60;
    if (d > 0) snprintf(out, sz, "%dd %dh", d, h);
    else if (h > 0) snprintf(out, sz, "%dh %02dm", h, m);
    else if (m > 0) snprintf(out, sz, "%dm", m);
    else snprintf(out, sz, "%ds", s);
}

static void fmt_bytes_short(double b, char *out, size_t sz) {
    if (b >= 1073741824.0 * 100.0) snprintf(out, sz, "%.0fG", b / 1073741824.0);
    else if (b >= 1073741824.0) snprintf(out, sz, "%.1fG", b / 1073741824.0);
    else if (b >= 1048576.0) snprintf(out, sz, "%.0fM", b / 1048576.0);
    else snprintf(out, sz, "%.0fK", b / 1024.0);
}

static void fmt_kb(double kb, char *out, size_t sz) {
    if (kb >= 1048576.0) snprintf(out, sz, "%.1f GiB", kb / 1048576.0);
    else snprintf(out, sz, "%.0f MiB", kb / 1024.0);
}

static void fmt_mib(double mib, char *out, size_t sz) {
    if (mib >= 1024.0) snprintf(out, sz, "%.1f GiB", mib / 1024.0);
    else snprintf(out, sz, "%.0f MiB", mib);
}

/* Text whose value changes gets its own small region: a new reading repaints
   only the number, not the whole panel around it */
static void text_r(Gfx *g, int fidx, Color c, double a, double x, double y, double max_w, int align, const char *utf8) {
    if (gfx_region_begin(g)) gfx_text(g, fidx, c, a, x, y, max_w, align, utf8);
    gfx_region_end(g);
}

/* ---------------- Instrument Primitives ---------------- */

static void draw_bay_header_body(Gfx *g, const Palette *p, double x, double y, double w,
                            Color accent, const char *title, const char *hw, const char *status, int nv) {
    gfx_rect(g, floor(x), floor(y + 1), 3, 13, nv >= 1 ? nv_color(p, nv, accent) : accent, 1.0);
    double tw = gfx_text(g, F_TITLE, p->ink, 0.96, x + 10, y + 1, 0, 0, title);
    if (hw && *hw) {
        text_r(g, F_SUB, p->muted, 0.95, x + 18 + tw, y + 2, w - tw - 120, 0, hw);
    }
    if (status && *status) {
        Color sc = nv >= 1 ? nv_color(p, nv, p->ok) : p->ok;
        if (nv >= 1) {
            double bw = gfx_text_width(F_MICRO, status) + 16;
            gfx_round_rect(g, x + w - bw, y - 1, bw, 17, 3, sc, 0.95);
            text_r(g, F_MICRO, p->light ? p->ink : (Color){10, 12, 14}, 1.0,
                     x + w - bw, y + 2, bw, 1, status);
        } else {
            double sw = gfx_text_width(F_MICRO_MONO, status);
            gfx_circle(g, x + w - sw - 10, y + 7.5, 3.0, sc, 0.95);
            text_r(g, F_MICRO_MONO, p->ink2, 0.9, x + w - 96, y + 2, 96, 2, status);
        }
    }
}
/* Every call is its own region, so a change repaints only this piece */
#define draw_bay_header(g_, ...) do { Gfx *rg_ = (g_); if (gfx_region_begin(rg_)) draw_bay_header_body(rg_, __VA_ARGS__); gfx_region_end(rg_); } while (0)

/* Graduated 260-degree Precision Instrument Dial */
static void draw_dial_body(Gfx *g, const Palette *p, double cx, double cy, double rad,
                      double pct, Color accent, int nv, const char *center_num, const char *sub_lbl, bool big) {
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    const double start_a = 140.0 * M_PI / 180.0;
    const double sweep_a = 260.0 * M_PI / 180.0;
    const double end_a   = start_a + sweep_a;
    const double val_a   = start_a + sweep_a * (pct / 100.0);
    const double sw = big ? 9.0 : 7.5;
    Color col = nv >= 1 ? nv_color(p, nv, accent) : accent;

    /* Outer graduation tick ring (21 precision ticks) */
    for (int i = 0; i <= 20; i++) {
        double a = start_a + sweep_a * (i / 20.0);
        bool major = (i % 5 == 0);
        double r1 = rad + sw * 0.5 + 3.0;
        double r2 = r1 + (major ? 6.0 : 3.0);
        gfx_line(g, cx + cos(a) * r1, cy + sin(a) * r1,
                    cx + cos(a) * r2, cy + sin(a) * r2,
                    major ? 1.4 : 1.0, major ? p->muted : p->line, major ? 0.85 : 0.9);
    }

    /* Track arc + Active arc */
    gfx_arc_round(g, cx, cy, rad, sw, start_a, end_a, p->well, 1.0);
    if (pct > 0.3) {
        gfx_arc_round(g, cx, cy, rad, sw, start_a, val_a, col, 1.0);
        double tx = cx + cos(val_a) * rad, ty = cy + sin(val_a) * rad;
        gfx_circle(g, tx, ty, sw * 0.28, p->ink, 0.92);
    }

    /* Center Hero Numeral */
    if (gfx_region_begin(g)) {
        text_r(g, big ? F_DIAL_BIG : F_DIAL_NUM, nv >= 1 ? col : p->ink, 1.0,
                 cx - rad, cy - (big ? 26 : 20), rad * 2, 1, center_num);
        text_r(g, F_MICRO, p->muted, 0.95,
                 cx - rad, cy + (big ? 20 : 12), rad * 2, 1, sub_lbl);
    }
    gfx_region_end(g);
}
/* Every call is its own region, so a change repaints only this piece */
#define draw_dial(g_, ...) do { Gfx *rg_ = (g_); if (gfx_region_begin(rg_)) draw_dial_body(rg_, __VA_ARGS__); gfx_region_end(rg_); } while (0)

static void draw_bar_body(Gfx *g, const Palette *p, double x, double y, double w, double h,
                     double pct, Color col, double tick_pct) {
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    gfx_round_rect(g, x, y, w, h, h * 0.5, p->well, 1.0);
    double fw = w * (pct / 100.0);
    if (fw > 1.5) gfx_round_rect(g, x, y, fw, h, h * 0.5, col, 1.0);
    if (tick_pct > 0 && tick_pct < 100) {
        double tx = x + w * (tick_pct / 100.0);
        gfx_rect(g, floor(tx) - 0.5, y - 2.0, 2.0, h + 4.0, p->ink, 0.85);
    }
}
/* HH:MM of the reading being drawn, not of the moment of drawing: the same data always gives
   the same frame, so a partial redraw never disagrees with a full one across a minute change */
static void fmt_clock(const Telemetry *tm, char *out, size_t n) {
    time_t now = tm->t > 0 ? (time_t)tm->t : time(NULL);
    struct tm ltm;
    localtime_r(&now, &ltm);
    snprintf(out, n, "%02d:%02d", ltm.tm_hour, ltm.tm_min);
}

/* Every call is its own region, so a change repaints only this piece */
#define draw_bar(g_, ...) do { Gfx *rg_ = (g_); if (gfx_region_begin(rg_)) draw_bar_body(rg_, __VA_ARGS__); gfx_region_end(rg_); } while (0)

static void draw_kv_body(Gfx *g, const Palette *p, double x, double y, double w,
                    const char *lbl, const char *val, Color val_col) {
    text_r(g, F_MICRO, p->muted, 0.95, x, y, w, 0, lbl);
    text_r(g, F_MONO_B, val_col, 1.0, x, y + 14, w, 0, val);
}
/* Every call is its own region, so a change repaints only this piece */
#define draw_kv(g_, ...) do { Gfx *rg_ = (g_); if (gfx_region_begin(rg_)) draw_kv_body(rg_, __VA_ARGS__); gfx_region_end(rg_); } while (0)

/* ---------------- Dual-Channel Oscilloscope Engine ---------------- */

typedef double (*HistGetter)(const HistRow *r);
static double g_cpu(const HistRow *r) { return r->cpu_pct; }
static double g_cpu_t(const HistRow *r) { return r->cpu_temp; }
static double g_gpu(const HistRow *r) { return r->gpu_pct; }
static double g_gpu_t(const HistRow *r) { return r->gpu_temp; }
static double g_tot_w(const HistRow *r) { return r->tot_w; }
static double g_gpu_w(const HistRow *r) { return r->gpu_w; }
static double g_cpu_w(const HistRow *r) { return r->cpu_w; }
static double g_ping(const HistRow *r) { return r->ping_ms; }
static double g_gw(const HistRow *r) { return r->gw_ms; }
static double g_rx(const HistRow *r) { return r->rx_mbit; }
static double g_tx(const HistRow *r) { return r->tx_mbit; }
static double g_ftmax(const HistRow *r) { return r->ft_max; }
static double g_fps(const HistRow *r) { return r->fps; }

static double nice_ceil(double v, double floor_min) {
    static const double steps[] = {1, 2, 5, 10, 20, 25, 40, 50, 80, 100, 150, 200, 250, 300, 400, 500, 750, 1000, 2000};
    double m = fmax(v, floor_min);
    for (size_t i = 0; i < sizeof(steps)/sizeof(steps[0]); i++) {
        if (m <= steps[i]) return steps[i];
    }
    return ceil(m / 100.0) * 100.0;
}

typedef struct {
    HistGetter fn;
    Color col;
    bool fill;
    bool dashed;
    bool right_axis;
    double width;
} Trace;

static void draw_scope_body(Gfx *g, const Palette *p, const Telemetry *tm,
                       double x, double y, double w, double h,
                       const Trace *traces, int ntraces,
                       double y_min, double y_max, bool auto_max, double floor_max,
                       double r_min, double r_max,
                       double ref_val, const char *ref_lbl,
                       const char *unit, bool show_stats, bool lost_ticks) {
    if (w < 80 || h < 44) return;
    const double pad_l = 34.0;
    const double pad_r = (r_max > r_min) ? 32.0 : 8.0;
    const double pad_t = show_stats ? 16.0 : 8.0;
    const double pad_b = 15.0;
    const double pw = w - pad_l - pad_r;
    const double ph = h - pad_t - pad_b;
    if (pw < 30 || ph < 20) return;
    const double px0 = x + pad_l, py0 = y + pad_t;
    const double t1 = tm->t > 0 ? tm->t : (double)time(NULL);
    const double jan = 600.0;
    const double t0 = t1 - jan;

    double p_min = 1e18, p_max = -1e18, p_sum = 0;
    int p_cnt = 0;
    double data_max = 0;
    for (int i = 0; i < tm->nhist; i++) {
        if (tm->hist[i].t < t0) continue;
        for (int k = 0; k < ntraces; k++) {
            if (traces[k].right_axis) continue;
            double v = traces[k].fn(&tm->hist[i]);
            if (isnan(v) || v < 0) continue;
            if (v > data_max) data_max = v;
            if (k == 0) {
                if (v < p_min) p_min = v;
                if (v > p_max) p_max = v;
                p_sum += v; p_cnt++;
            }
        }
    }
    if (auto_max) {
        if (!isnan(ref_val) && ref_val > data_max && ref_val < data_max * 1.6) data_max = ref_val;
        y_max = nice_ceil(data_max * 1.12, floor_max);
    }
    if (y_max <= y_min) y_max = y_min + 10;

    /* Subtle plot well */
    gfx_rect(g, px0, py0, pw, ph, p->bay, 0.55);

    /* Horizontal gridlines + Left/Right labels */
    for (int gi = 0; gi <= 2; gi++) {
        double frac = gi / 2.0;
        double yy = py0 + ph - frac * ph;
        double val = y_min + frac * (y_max - y_min);
        gfx_hline(g, px0, px0 + pw, yy, gi == 0 ? p->line : p->grid, gi == 0 ? 1.0 : 0.85);
        char buf[24];
        if (fabs(val - round(val)) < 0.05) snprintf(buf, sizeof(buf), "%.0f", val);
        else snprintf(buf, sizeof(buf), "%.1f", val);
        text_r(g, F_MICRO_MONO, p->muted, 0.9, x, yy - 6, pad_l - 6, 2, buf);
        if (r_max > r_min && (gi == 0 || gi == 2)) {
            double rval = r_min + frac * (r_max - r_min);
            snprintf(buf, sizeof(buf), "%.0f°", rval);
            text_r(g, F_MICRO_MONO, p->temp_ov, 0.8, px0 + pw + 5, yy - 6, pad_r - 5, 0, buf);
        }
    }

    /* Time ticks */
    gfx_vline(g, px0 + pw * 0.5, py0, py0 + ph, p->grid, 0.5);
    gfx_text(g, F_MICRO_MONO, p->muted, 0.78, px0, py0 + ph + 3, 50, 0, "-10m");
    gfx_text(g, F_MICRO_MONO, p->muted, 0.78, px0 + pw * 0.5 - 20, py0 + ph + 3, 40, 1, "-5m");
    gfx_text(g, F_MICRO_MONO, p->muted, 0.78, px0 + pw - 36, py0 + ph + 3, 36, 2, "NOW");

    if (show_stats && p_cnt > 0) {
        char st[96];
        const char *u = unit ? unit : "";
        /* Dual axis charts (processor, graphics card) carry a "LOAD % / TEMP °C" legend on the left
           of this line; keep the stats clear of it */
        const double avail = pw - (r_max > r_min ? 145.0 : 0.0);
        /* Longest form that fits; a narrow chart drops labels instead of cutting the numbers */
        snprintf(st, sizeof(st), "MIN %.0f  ·  AVG %.0f  ·  MAX %.0f%s", p_min, p_sum / p_cnt, p_max, u);
        if (gfx_text_width(F_MICRO_MONO, st) > avail)
            snprintf(st, sizeof(st), "%.0f / %.0f / %.0f%s", p_min, p_sum / p_cnt, p_max, u);
        if (gfx_text_width(F_MICRO_MONO, st) > avail)
            snprintf(st, sizeof(st), "MAX %.0f%s", p_max, u);
        text_r(g, F_MICRO_MONO, p->muted, 0.9, px0, y + 1, pw, 2, st);
    }

    /* Dashed reference line */
    if (!isnan(ref_val) && ref_val > y_min && ref_val < y_max) {
        double ry = py0 + ph - (ref_val - y_min) / (y_max - y_min) * ph;
        gfx_dashed_hline(g, px0, px0 + pw, ry, 4.0, 4.0, p->ink2, 0.65);
        if (ref_lbl) {
            double rw = gfx_text_width(F_MICRO_MONO, ref_lbl) + 8;
            gfx_round_rect(g, px0 + 3, ry - 14, rw, 13, 2, p->bg, 0.85);
            text_r(g, F_MICRO_MONO, p->ink2, 0.92, px0 + 6, ry - 13, 120, 0, ref_lbl);
        }
    }

    /* Clip to plot area and render traces back-to-front */
    gfx_clip(g, (int)floor(px0), (int)floor(py0), (int)ceil(pw), (int)ceil(ph));
    for (int k = ntraces - 1; k >= 0; k--) {
        const Trace *tr = &traces[k];
        double lo = tr->right_axis ? r_min : y_min;
        double hi = tr->right_axis ? r_max : y_max;
        if (hi <= lo) continue;

        double pts_x[MAX_HIST], pts_y[MAX_HIST];
        int npts = 0;
        int bcol = -1, bn = 0;      /* 2 px column of the last kept points and how many */
        double prev_t = -1;

        for (int i = 0; i <= tm->nhist; i++) {
            bool brk = (i == tm->nhist);
            if (!brk) {
                double tt = tm->hist[i].t;
                if (tt < t0) continue;
                double v = tr->fn(&tm->hist[i]);
                if (isnan(v) || v < 0) brk = true;
                else {
                    if (prev_t > 0 && tt - prev_t > 45.0) brk = true;
                    double cl = fmax(lo, fmin(hi, v));
                    double xx = px0 + (tt - t0) / jan * pw;
                    double yy = py0 + ph - (cl - lo) / (hi - lo) * ph;
                    if (!brk) {
                        /* One reading a second gives ~1.5 points per pixel. Within each 2 px
                           column keep only the lowest and highest point (in time order) and
                           the newest one, so every peak stays and the line costs a third */
                        int col = (int)floor((xx - px0) * 0.5);
                        if (npts >= 2 && col == bcol && bn >= 2) {
                            int lo_i = npts - 2, hi_i = npts - 1;   /* the column's two kept points */
                            double ylo = fmax(pts_y[lo_i], pts_y[hi_i]), yhi = fmin(pts_y[lo_i], pts_y[hi_i]);
                            if (yy > ylo || yy < yhi) {
                                /* new extreme: drop whichever kept point is now inside the range */
                                bool drop_first = yy > ylo ? pts_y[lo_i] < pts_y[hi_i] ? false : true
                                                           : pts_y[lo_i] > pts_y[hi_i] ? false : true;
                                if (drop_first) { pts_x[lo_i] = pts_x[hi_i]; pts_y[lo_i] = pts_y[hi_i]; }
                                pts_x[hi_i] = xx; pts_y[hi_i] = yy;
                            } else if (i + 1 == tm->nhist) {
                                pts_x[npts] = xx; pts_y[npts] = yy; npts++;   /* newest point, for the dot */
                            }
                        } else {
                            if (col != bcol) { bcol = col; bn = 0; }
                            pts_x[npts] = xx; pts_y[npts] = yy; npts++;
                            bn++;
                        }
                        prev_t = tt;
                    }
                }
            }
            if (brk && npts > 0) {
                if (npts > 1) {
                    if (tr->fill) {
                        gfx_area_grad(g, pts_x, pts_y, npts, py0, py0 + ph, tr->col,
                                      p->light ? 0.22 : 0.28, 0.01);
                    }
                    gfx_polyline(g, pts_x, pts_y, npts, tr->width > 0 ? tr->width : 1.8,
                                 tr->dashed, tr->col, tr->dashed ? 0.88 : 1.0);
                }
                if (i == tm->nhist && !tr->dashed) {
                    double lx = pts_x[npts - 1], ly = pts_y[npts - 1];
                    gfx_circle(g, lx, ly, 3.2, tr->col, 1.0);
                    gfx_ring(g, lx, ly, 3.2, 1.2, p->bg, 1.0);
                }
                npts = 0;
                prev_t = -1;
                bcol = -1; bn = 0;
                if (i < tm->nhist) {
                    double v = tr->fn(&tm->hist[i]);
                    if (!isnan(v) && v >= 0 && tm->hist[i].t >= t0) {
                        double cl = fmax(lo, fmin(hi, v));
                        pts_x[0] = px0 + (tm->hist[i].t - t0) / jan * pw;
                        pts_y[0] = py0 + ph - (cl - lo) / (hi - lo) * ph;
                        npts = 1; prev_t = tm->hist[i].t;
                    }
                }
            }
        }
    }

    if (lost_ticks) {
        for (int i = 0; i < tm->nhist; i++) {
            if (tm->hist[i].t >= t0 && tm->hist[i].ping_ms < 0) {
                double lx = px0 + (tm->hist[i].t - t0) / jan * pw;
                gfx_rect(g, lx - 1, py0, 2, 10, p->crit, 0.95);
            }
        }
    }
    gfx_unclip(g);
}
/* Every call is its own region, so a change repaints only this piece */
#define draw_scope(g_, ...) do { Gfx *rg_ = (g_); if (gfx_region_begin(rg_)) draw_scope_body(rg_, __VA_ARGS__); gfx_region_end(rg_); } while (0)

/* ---------------- Section Renderers ---------------- */

/* Headset (or other wireless device) battery chip for the top rail. Returns its width. */
static double draw_hs_chip(Gfx *g, const Palette *p, const Telemetry *tm, double rx, double H) {
    if (!tm->hs_ok) return 0;
    char hs[40];
    snprintf(hs, sizeof(hs), "%s %d%%%s", tm->hs_name, tm->hs_pct, tm->hs_charging ? " +" : "");
    double tw = gfx_text_width(F_MICRO_MONO, hs);
    double cw = tw + 46;
    double x = rx - cw;
    Color lc = tm->hs_charging ? p->ok : tm->nv_hs >= 1 ? nv_color(p, tm->nv_hs, p->warn) : p->ink2;
    if (gfx_region_begin(g)) {
        gfx_round_rect(g, x, 7, cw - 8, 22, 4, p->well, 0.9);
        /* small battery glyph: body, tip, fill by level */
        double bx = x + 8, by = H * 0.5 - 4;
        gfx_rect(g, bx, by, 15, 8, lc, 0.55);
        gfx_rect(g, bx + 1, by + 1, 13, 6, p->well, 1.0);
        gfx_rect(g, bx + 15, by + 2, 2, 4, lc, 0.55);
        double fw = 13.0 * tm->hs_pct / 100.0;
        if (fw > 0.5) gfx_rect(g, bx + 1, by + 1, fw, 6, lc, 1.0);
        gfx_text(g, F_MICRO_MONO, lc, 1.0, x + 31, 13, tw + 2, 0, hs);
    }
    gfx_region_end(g);
    return cw;
}

static const char *alert_level(int nv) {
    return nv == 3 ? "CRITICAL" : nv == 2 ? "HIGH" : "WARN";
}

static void draw_alert_badge(Gfx *g, const Palette *p, const Telemetry *tm, RenderState *rs,
                             double x, double y, double w) {
    const AlertItem *first = &tm->alerts[0];
    Color color = nv_color(p, first->nv, p->warn);
    char title[144], more[16] = "";
    if (tm->nalerts > 1) snprintf(more, sizeof(more), "  +%d", tm->nalerts - 1);
    snprintf(title, sizeof(title), "%s · %s%s", alert_level(first->nv), first->text, more);
    gfx_round_rect(g, x, y, w, 24, 4, p->rail, 1);
    gfx_round_rect(g, x, y, w, 24, 4, color, 0.18);
    gfx_rect(g, x, y + 3, 3, 18, color, 1);
    text_r(g, F_MICRO_MONO, color, 1, x + 9, y + 6, w - 30, 0, title);
    gfx_text(g, F_MONO_B, color, 1, x + w - 18, y + 5, 14, 0, ">");
    add_zone(rs, x, y, w, 24, ACT_TOGGLE_ALERTS);
}

static void draw_alert_details(Gfx *g, const Palette *p, const Telemetry *tm, RenderState *rs) {
    /* A dedicated view gives each live condition room even on a half-width monitor. */
    double w = fmin(720, g->w - 20), x = floor((g->w - w) / 2), y = 12;
    bool compact = w < 440;
    int row_h = compact ? 46 : 34;
    int per_page = (g->h - 100) / row_h;
    if (per_page < 1) per_page = 1;
    int pages = (tm->nalerts + per_page - 1) / per_page;
    int page = rs->alert_page % pages;
    int start = page * per_page;
    int end = start + per_page < tm->nalerts ? start + per_page : tm->nalerts;
    double reading_w = (w - 24) * 0.45, limit_w = (w - 24) * 0.37;
    gfx_text(g, F_TITLE, p->ink, 1, x, y + 5, w - 88, 0, "ACTIVE ALERTS");
    gfx_round_rect(g, x + w - 86, y, 86, 24, 4, p->well, 1);
    gfx_text(g, F_MICRO_MONO, p->ink2, 1, x + w - 86, y + 6, 86, 1, "[Esc] BACK");
    add_zone(rs, x + w - 86, y, 86, 24, ACT_TOGGLE_ALERTS);
    y += 38;
    if (!compact) {
        gfx_text(g, F_MICRO, p->muted, 1, x + 12, y, reading_w, 0, "CURRENT READING");
        gfx_text(g, F_MICRO, p->muted, 1, x + 12 + reading_w, y, limit_w, 0, "THRESHOLD");
        gfx_text(g, F_MICRO, p->muted, 1, x + w - 94, y, 82, 2, "AT THIS LEVEL");
        y += 18;
    }
    for (int i = start; i < end; i++, y += row_h) {
        const AlertItem *item = &tm->alerts[i];
        Color color = nv_color(p, item->nv, p->ink);
        gfx_rect(g, x, y, w, row_h - 2, p->bay, 1);
        gfx_rect(g, x, y, 3, row_h - 2, color, 1);
        char age[32], limit[96];
        snprintf(limit, sizeof(limit), "%s · %s", alert_level(item->nv), item->limit);
        fmt_dur(tm->t - item->since, age, sizeof(age));
        text_r(g, F_MONO_B, color, 1, x + 12, y + 8, compact ? w - 60 : reading_w - 6, 0, item->text);
        text_r(g, F_MICRO_MONO, p->ink2, 1, x + 12 + (compact ? 0 : reading_w),
               y + (compact ? 26 : 10), compact ? w - 24 : limit_w, 0, limit);
        text_r(g, F_MICRO_MONO, p->ink2, 1, x + w - 77, y + 10, 65, 2, age);
    }
    if (pages > 1) {
        char next[48];
        snprintf(next, sizeof(next), "PAGE %d/%d  ·  NEXT >", page + 1, pages);
        gfx_round_rect(g, x, y, w, 22, 4, p->well, 1);
        gfx_text(g, F_MICRO_MONO, p->ink2, 1, x, y + 4, w, 1, next);
        add_zone(rs, x, y, w, 22, ACT_NEXT_ALERT_PAGE);
    }
}

static void draw_top_rail(Gfx *g, const Palette *p, const Telemetry *tm, RenderState *rs, int W, double H) {
    /* Narrow window (half of a 1080p screen and below): only the essentials */
    const bool narrow = W < 1280;
    gfx_rect(g, 0, 0, W, H, p->rail, 1.0);
    gfx_hline(g, 0, W, H - 1, p->line, 1.0);

    if (W < 660 && tm->nalerts > 0) {
        draw_alert_badge(g, p, tm, rs, 8, 6, fmin(320, W - 16));
        return;
    }

    gfx_rect(g, 14, 11, 4, 14, p->cpu, 1.0);
    gfx_rect(g, 20, 15, 4, 10, p->gpu, 1.0);
    gfx_text(g, F_TITLE, p->ink, 1.0, 31, 11, 0, 0, "PC PANEL");
    double sep = narrow ? 112 : 286;
    if (!narrow) gfx_text(g, F_MICRO_MONO, p->muted, 0.88, 104, 13, 0, 0, "PURE C · 0 GPU · 0 PYTHON");

    gfx_vline(g, sep, 9, H - 9, p->line, 1.0);

    /* Right side first, so the alert line knows how much room is left */
    double rx = W - 14;
    char clk[16];
    fmt_clock(tm, clk, sizeof(clk));
    rx -= 52;
    text_r(g, F_MONO_B, p->ink, 1.0, rx, 11, 52, 2, clk);

    rx -= 8;
    rx -= draw_hs_chip(g, p, tm, rx, H);

    rx -= 72;
    gfx_round_rect(g, rx, 7, 64, 22, 4, p->well, 0.9);
    text_r(g, F_MICRO_MONO, rs->fullscreen ? p->cpu : p->ink2, 1.0, rx, 13, 64, 1, rs->fullscreen ? "[F] EXIT" : "[F] FULL");
    add_zone(rs, rx, 5, 64, 26, ACT_TOGGLE_FS);

    rx -= 136;
    gfx_round_rect(g, rx, 7, 128, 22, 4, p->well, 0.9);
    gfx_circle(g, rx + 12, H * 0.5, 4.0, p->cpu, 1.0);
    char tbuf[32];
    snprintf(tbuf, sizeof(tbuf), "[T] %s", p->name);
    text_r(g, F_MICRO_MONO, p->ink2, 1.0, rx + 21, 13, 104, 0, tbuf);
    add_zone(rs, rx, 5, 128, 26, ACT_NEXT_THEME);

    if (!narrow || W >= 1000) {
        /* Quick 1-click Pure White / Dark toggle */
        rx -= 76;
        gfx_round_rect(g, rx, 7, 68, 22, 4, p->well, 0.9);
        text_r(g, F_MICRO_MONO, p->light ? p->ink : p->ink2, 1.0, rx, 13, 68, 1, p->light ? "[W] DARK" : "[W] WHITE");
        add_zone(rs, rx, 5, 68, 26, ACT_TOGGLE_WHITE);

        if (rs->noutputs > 1) {
            rx -= 116;
            gfx_round_rect(g, rx, 7, 108, 22, 4, p->well, 0.9);
            char obuf[40];
            snprintf(obuf, sizeof(obuf), "[M] %s", rs->output_label[0] ? rs->output_label : "DISPLAY");
            text_r(g, F_MICRO_MONO, p->ink2, 1.0, rx + 6, 13, 96, 1, obuf);
            add_zone(rs, rx, 5, 108, 26, ACT_NEXT_OUTPUT);
        }
    }

    /* Status between the title and the buttons */
    double sx = sep + 12, sw = rx - 10 - sx;
    if (tm->nalerts > 0) {
        double bw = fmin(320, sw);
        if (bw > 40) draw_alert_badge(g, p, tm, rs, sx, 6, bw);
    } else if (sw > 30) {
        gfx_circle(g, sx + 8, H * 0.5, 3.5, p->ok, 1.0);
        gfx_text(g, F_MICRO_MONO, p->ink2, 0.95, sx + 18, 13, fmin(160, sw - 20), 0, narrow ? "OK" : "ALL NOMINAL");
    }

    if (narrow) {
        /* Short layout buttons when there is room for them (a portrait 1080p screen) */
        const char *sm[3] = {"1 MON", "2 FOC", "3 ZEN"};
        const ClickAction sa[3] = {ACT_MODE_MONOLITH, ACT_MODE_FOCUS, ACT_MODE_ZEN};
        double left_end = sx + (tm->nalerts > 0 ? fmin(320, sw) : 40) + 16;
        double bw = 52, tot = bw * 3 + 8;
        double mx = fmax(left_end, (left_end + rx - 8 - tot) * 0.5);
        if (mx + tot <= rx - 8) {
            for (int i = 0; i < 3; i++) {
                bool active = (rs->mode == (DisplayMode)i);
                if (active) {
                    gfx_round_rect(g, mx, 6, bw, H - 12, 4, p->well, 1.0);
                    gfx_rect(g, mx + 6, H - 7, bw - 12, 2, p->cpu, 0.9);
                }
                text_r(g, F_MICRO_MONO, active ? p->ink : p->muted, 1.0, mx, 12, bw, 1, sm[i]);
                add_zone(rs, mx, 4, bw, H - 8, sa[i]);
                mx += bw + 4;
            }
        }
        return;
    }

    /* Layout buttons in the middle, only when they clear the status line and the right side */
    const char *modes[3] = {"1  MONOLITH", "2  FOCO", "3  ZEN"};
    const ClickAction macts[3] = {ACT_MODE_MONOLITH, ACT_MODE_FOCUS, ACT_MODE_ZEN};
    double mx = W * 0.5 - 160;
    double left_end = sx + (tm->nalerts > 0 ? fmin(320, sw) : 120) + 12;
    double self_w = 176;
    bool show_self = rx - self_w - 8 > W * 0.5 + 160;
    if (mx >= left_end && mx + 300 <= rx - 8) {
        for (int i = 0; i < 3; i++) {
            double bw = i == 0 ? 112 : 84;
            bool active = (rs->mode == (DisplayMode)i);
            if (active) {
                gfx_round_rect(g, mx, 6, bw, H - 12, 4, p->well, 1.0);
                gfx_rect(g, mx + 8, H - 7, bw - 16, 2, p->cpu, 0.9);
            }
            text_r(g, F_MICRO_MONO, active ? p->ink : p->muted, 1.0, mx, 12, bw, 1, modes[i]);
            add_zone(rs, mx, 4, bw, H - 8, macts[i]);
            mx += bw + 6;
        }
    } else {
        show_self = false;
    }

    if (show_self) {
        char self_s[64];
        snprintf(self_s, sizeof(self_s), "RAM %.1f MiB · %.2fms", tm->self_mib, tm->draw_ms);
        text_r(g, F_MICRO_MONO, p->muted, 0.9, rx - self_w - 8, 13, self_w, 2, self_s);
    }
}

static void draw_headroom(Gfx *g, const Palette *p, double x, double y, double w,
                          double temp, int critical) {
    if (!isfinite(temp)) return;
    double margin = critical - temp;
    char text[48];
    if (margin <= 0) snprintf(text, sizeof(text), "CRITICAL AT %d°C", critical);
    else if (margin < 1) snprintf(text, sizeof(text), "<1°C TO CRITICAL");
    else snprintf(text, sizeof(text), "%.0f°C TO CRITICAL", floor(margin));
    text_r(g, F_MICRO_MONO, margin <= 0 ? p->crit : p->ink2, 1, x, y, w, 0, text);
}

/* Small Focus cards give their remaining height to the chart. */
static void draw_compact_focus(Gfx *g, const Palette *p, const Telemetry *tm,
                               double x, double y, double w, double h, bool gpu) {
    double temp = gpu && !tm->gpu_ok ? NAN : gpu ? tm->gpu_temp : tm->cpu_temp;
    char reading[24] = "—";
    if (isfinite(temp)) snprintf(reading, sizeof(reading), "%.0f°C", temp);
    int nv = gpu ? tm->nv_gpu : tm->nv_cpu;
    text_r(g, w < 180 ? F_BIG_NUM : F_HERO_NUM, nv_color(p, nv, p->ink), 1, x, y, w, 0, reading);
    if (h < 60) return;
    draw_headroom(g, p, x, y + 47, w, temp, gpu ? GPU_CRIT_C : CPU_CRIT_C);
    if (h < 120) return;
    Trace traces[2] = {
        {gpu ? g_gpu : g_cpu, gpu ? p->gpu : p->cpu, true, false, false, 1.9},
        {gpu ? g_gpu_t : g_cpu_t, p->temp_ov, false, true, true, 1.3}
    };
    draw_scope(g, p, tm, x, y + 68, w, h - 68, traces, 2, 0, 100, false, 100,
               30, gpu ? 90 : 95, NAN, NULL, "%", true, false);
}

static void draw_cpu_bay(Gfx *g, const Palette *p, const Telemetry *tm,
                         double x, double y, double w, double h, bool focus) {
    const double pad = 16.0;
    double ix = x + pad, iy = y + 12, iw = w - pad * 2;
    const char *st = tm->nv_cpu == 3 ? "CRIT" : tm->nv_cpu == 2 ? "HIGH" : tm->nv_cpu == 1 ? "WARN" : "OK";
    draw_bay_header(g, p, ix, iy, iw, p->cpu, "PROCESSOR", tm->cpu_name, st, tm->nv_cpu);

    double top_y = iy + 26;
    if (focus && (w < 420 || h < 270)) {
        draw_compact_focus(g, p, tm, ix, top_y, iw, y + h - top_y - 8, false);
        return;
    }
    double dial_r = focus ? 58.0 : 46.0;
    double dial_cx = ix + dial_r + 14;
    double dial_cy = top_y + dial_r + 10;

    char pct_s[16];
    snprintf(pct_s, sizeof(pct_s), "%.0f%%", tm->cpu_uso);
    draw_dial(g, p, dial_cx, dial_cy, dial_r, tm->cpu_uso, p->cpu, tm->nv_cpu, pct_s, "CPU LOAD", focus);

    double sx = dial_cx + dial_r + 28;
    double sw = ix + iw - sx;
    char tmp_s[24], clk_s[24], pwr_s[24], load_s[24], psi_s[24];
    if (!isnan(tm->cpu_temp)) snprintf(tmp_s, sizeof(tmp_s), "%.0f°C", tm->cpu_temp); else snprintf(tmp_s, sizeof(tmp_s), "—");
    if (!isnan(tm->cpu_ghz)) snprintf(clk_s, sizeof(clk_s), "%.2f GHz", tm->cpu_ghz); else snprintf(clk_s, sizeof(clk_s), "—");
    if (!isnan(tm->cpu_w)) snprintf(pwr_s, sizeof(pwr_s), "%.0f W", tm->cpu_w); else snprintf(pwr_s, sizeof(pwr_s), "—");
    snprintf(load_s, sizeof(load_s), "%.1f", tm->cpu_load);
    snprintf(psi_s, sizeof(psi_s), "%.1f%%", tm->cpu_psi);

    gfx_text(g, F_MICRO, p->muted, 0.95, sx, top_y + 4, 80, 0, "TEMP");
    text_r(g, focus ? F_HERO_NUM : F_BIG_NUM, thermal_color(p, (tm->cpu_temp - 25) / 60.0 * 100.0, tm->nv_cpu),
             1.0, sx, top_y + 18, 120, 0, tmp_s);
    gfx_text(g, F_MICRO, p->muted, 0.95, sx + (focus ? 124 : 102), top_y + 4, 100, 0, "PEAK CLOCK");
    text_r(g, focus ? F_BIG_NUM : F_MED_NUM, p->ink, 1.0, sx + (focus ? 124 : 102), top_y + (focus ? 22 : 24), sw - 102, 0, clk_s);

    if (focus) draw_headroom(g, p, sx, top_y + 60, sw, tm->cpu_temp, CPU_CRIT_C);
    double ky = top_y + (focus ? 84 : 60);
    double colw = sw / 3.0;
    draw_kv(g, p, sx, ky, colw - 6, "PACKAGE", pwr_s, p->pot);
    draw_kv(g, p, sx + colw, ky, colw - 6, "LOAD 1M", load_s, p->ink);
    draw_kv(g, p, sx + colw * 2, ky, colw, "PSI WAIT", psi_s, tm->cpu_psi > 5 ? p->warn : p->ink2);

    double eq_y = dial_cy + dial_r + 14;
    double eq_h = focus ? 44.0 : 34.0;
    if (tm->ncores > 0) {
        int nc = tm->ncores;
        int top_i = 0; double top_v = -1;
        for (int i = 0; i < nc; i++) if (tm->cores[i] > top_v) { top_v = tm->cores[i]; top_i = i; }
        gfx_text(g, F_MICRO, p->muted, 0.9, ix, eq_y, 140, 0, "PER-CORE LOAD");
        char pk[40];
        snprintf(pk, sizeof(pk), "PEAK #%d · %.0f%%", top_i + 1, top_v);
        text_r(g, F_MICRO_MONO, top_v >= 85 ? p->warn : p->ink2, 1.0, ix + iw - 120, eq_y, 120, 2, pk);

        double by = eq_y + 14, bh = eq_h - 14;
        double gap = 3.0;
        double bw = (iw - gap * (nc - 1)) / nc;
        if (bw > 32.0) bw = 32.0;
        bool strip = gfx_region_begin(g);
        for (int i = 0; strip && i < nc; i++) {
            double bx = ix + i * (bw + gap);
            gfx_rect(g, bx, by, bw, bh, p->well, 1.0);
            double v = fmax(0.0, fmin(100.0, tm->cores[i]));
            double fh = fmax(2.0, bh * (v / 100.0));
            Color bc = v >= 92 ? p->crit : v >= 80 ? p->warn : p->cpu;
            gfx_rect(g, bx, by + bh - fh, bw, fh, bc, 0.95);
        }
        gfx_region_end(g);
    }

    double sc_y = eq_y + eq_h + 10;
    double sc_h = y + h - sc_y - 10;
    Trace trs[2] = {
        {g_cpu, p->cpu, true, false, false, 1.9},
        {g_cpu_t, p->temp_ov, false, true, true, 1.3}
    };
    gfx_rect(g, ix + 34, sc_y + 5, 10, 2.5, p->cpu, 1.0);
    gfx_text(g, F_MICRO_MONO, p->muted, 0.9, ix + 48, sc_y + 1, 50, 0, "LOAD %");
    gfx_rect(g, ix + 102, sc_y + 5, 10, 2.0, p->temp_ov, 0.9);
    gfx_text(g, F_MICRO_MONO, p->temp_ov, 0.85, ix + 116, sc_y + 1, 60, 0, "TEMP °C");

    draw_scope(g, p, tm, ix, sc_y, iw, sc_h, trs, 2, 0, 100, false, 100, 30, 95, NAN, NULL, "%", true, false);
}

static void draw_gpu_bay(Gfx *g, const Palette *p, const Telemetry *tm,
                         double x, double y, double w, double h, bool focus) {
    const double pad = 16.0;
    double ix = x + pad, iy = y + 12, iw = w - pad * 2;
    const char *st = !tm->gpu_ok ? "ECO" : tm->nv_gpu == 3 ? "CRIT" : tm->nv_gpu == 2 ? "HIGH" : tm->nv_gpu == 1 ? "WARN" : "OK";
    int snv = tm->nv_gpu;
    char stale[24];
    /* The graphics card is read by the background thread: say so when its values lag */
    if (tm->gpu_ok && tm->bg_age > 4.0 && tm->nv_gpu < 2) {
        snprintf(stale, sizeof(stale), "%.0fs OLD", tm->bg_age);
        st = stale;
        snv = 1;
    }
    draw_bay_header(g, p, ix, iy, iw, p->gpu, "GRAPHICS", tm->gpu_name[0] ? tm->gpu_name : "GPU OFF (--no-gpu)", st, snv);

    double top_y = iy + 26;
    if (focus && (w < 420 || h < 270)) {
        draw_compact_focus(g, p, tm, ix, top_y, iw, y + h - top_y - 8, true);
        return;
    }
    double dial_r = focus ? 58.0 : 46.0;
    double dial_cx = ix + dial_r + 14;
    double dial_cy = top_y + dial_r + 10;

    char pct_s[16];
    if (tm->gpu_ok) snprintf(pct_s, sizeof(pct_s), "%.0f%%", tm->gpu_uso);
    else snprintf(pct_s, sizeof(pct_s), "—");
    draw_dial(g, p, dial_cx, dial_cy, dial_r, tm->gpu_ok ? tm->gpu_uso : 0, p->gpu, tm->nv_gpu, pct_s, "GPU CORE", focus);

    double sx = dial_cx + dial_r + 28;
    double sw = ix + iw - sx;
    char tmp_s[24], clk_s[24], pwr_s[24], fan_s[32], enc_s[24];
    if (tm->gpu_ok && !isnan(tm->gpu_temp)) snprintf(tmp_s, sizeof(tmp_s), "%.0f°C", tm->gpu_temp); else snprintf(tmp_s, sizeof(tmp_s), "—");
    if (tm->gpu_ok && tm->gpu_mhz > 0) snprintf(clk_s, sizeof(clk_s), "%d MHz", tm->gpu_mhz); else snprintf(clk_s, sizeof(clk_s), "—");
    if (tm->gpu_ok && !isnan(tm->gpu_w)) {
        if (tm->gpu_w_max > 0) snprintf(pwr_s, sizeof(pwr_s), "%.0f/%.0fW", tm->gpu_w, tm->gpu_w_max);
        else snprintf(pwr_s, sizeof(pwr_s), "%.0f W", tm->gpu_w);
    } else snprintf(pwr_s, sizeof(pwr_s), "—");
    if (tm->gpu_fan_pct >= 0) {
        if (tm->gpu_rpm > 0) snprintf(fan_s, sizeof(fan_s), "%d%% · %drpm", tm->gpu_fan_pct, tm->gpu_rpm);
        else snprintf(fan_s, sizeof(fan_s), "%d%%", tm->gpu_fan_pct);
    } else snprintf(fan_s, sizeof(fan_s), "—");
    if (tm->gpu_enc >= 0) snprintf(enc_s, sizeof(enc_s), "%d%%", tm->gpu_enc); else snprintf(enc_s, sizeof(enc_s), "—");

    gfx_text(g, F_MICRO, p->muted, 0.95, sx, top_y + 4, 80, 0, "TEMP");
    text_r(g, focus ? F_HERO_NUM : F_BIG_NUM, thermal_color(p, (tm->gpu_temp - 25) / 58.0 * 100.0, tm->nv_gpu),
             1.0, sx, top_y + 18, 120, 0, tmp_s);
    gfx_text(g, F_MICRO, p->muted, 0.95, sx + (focus ? 124 : 102), top_y + 4, 100, 0, "CORE CLOCK");
    text_r(g, focus ? F_BIG_NUM : F_MED_NUM, p->ink, 1.0, sx + (focus ? 124 : 102), top_y + (focus ? 22 : 24), sw - 102, 0, clk_s);

    if (focus) draw_headroom(g, p, sx, top_y + 60, sw, tm->gpu_ok ? tm->gpu_temp : NAN, GPU_CRIT_C);
    double ky = top_y + (focus ? 84 : 60);
    double colw = sw / 3.0;
    draw_kv(g, p, sx, ky, colw - 6, gfx_text_width(F_MICRO, "BOARD PWR") > colw - 6 ? "POWER" : "BOARD PWR", pwr_s, p->pot);
    if (tm->gpu_rpm > 0 && gfx_text_width(F_MONO_B, fan_s) > colw - 4)
        snprintf(fan_s, sizeof(fan_s), "%d%%", tm->gpu_fan_pct);   /* rpm still shows in Thermals */
    draw_kv(g, p, sx + colw, ky, colw - 4, "COOLER", fan_s, p->ink);
    const char *lim_lbl = (tm->fr_temp >= 10 || tm->fr_hw >= 10 || tm->fr_pwr >= 10) ? "LIMIT" : "ENCODER";
    char lim_val[24];
    Color lim_col = p->ink2;
    if (tm->fr_temp >= 10) { snprintf(lim_val, sizeof(lim_val), "HEAT"); lim_col = p->warn; }
    else if (tm->fr_hw >= 10) { snprintf(lim_val, sizeof(lim_val), "HW"); lim_col = p->high; }
    else if (tm->fr_pwr >= 10) { snprintf(lim_val, sizeof(lim_val), "PWR CAP"); lim_col = p->pot; }
    else snprintf(lim_val, sizeof(lim_val), "%s", enc_s);
    draw_kv(g, p, sx + colw * 2, ky, colw, lim_lbl, lim_val, lim_col);

    double my = dial_cy + dial_r + 14;
    double mh = focus ? 44.0 : 34.0;
    double half = (iw - 18) * 0.5;
    double vpct = tm->vram_tot_mib > 0 ? 100.0 * tm->vram_mib / tm->vram_tot_mib : 0;
    char vs[48], ps[48];
    if (tm->vram_tot_mib <= 0 && tm->gpu_shared) snprintf(vs, sizeof(vs), "VRAM  SHARED WITH RAM");
    else snprintf(vs, sizeof(vs), "VRAM  %.1f / %.1f GiB", tm->vram_mib / 1024.0, tm->vram_tot_mib / 1024.0);
    text_r(g, F_MICRO_MONO, p->ink2, 0.95, ix, my, half, 0, vs);
    draw_bar(g, p, ix, my + 16, half, 6.0, vpct, nv_color(p, tm->nv_vram, p->vram), 0);

    double ppct = (tm->gpu_w_max > 0 && !isnan(tm->gpu_w)) ? 100.0 * tm->gpu_w / tm->gpu_w_max : 0;
    if (tm->pcie_gen > 0) snprintf(ps, sizeof(ps), "TDP %.0f%% · PCIe %d.0 x%d", ppct, tm->pcie_gen, tm->pcie_w);
    else if (tm->gpu_w_max > 0) snprintf(ps, sizeof(ps), "POWER LIMIT  %.0f%%", ppct);
    else snprintf(ps, sizeof(ps), "POWER LIMIT  —");
    text_r(g, F_MICRO_MONO, p->ink2, 0.95, ix + half + 18, my, half, 0, ps);
    draw_bar(g, p, ix + half + 18, my + 16, half, 6.0, ppct, p->pot, 0);

    double sc_y = my + mh + 10;
    double sc_h = y + h - sc_y - 10;
    Trace trs[2] = {
        {g_gpu, p->gpu, true, false, false, 1.9},
        {g_gpu_t, p->temp_ov, false, true, true, 1.3}
    };
    gfx_rect(g, ix + 34, sc_y + 5, 10, 2.5, p->gpu, 1.0);
    gfx_text(g, F_MICRO_MONO, p->muted, 0.9, ix + 48, sc_y + 1, 50, 0, "CORE %");
    gfx_rect(g, ix + 102, sc_y + 5, 10, 2.0, p->temp_ov, 0.9);
    gfx_text(g, F_MICRO_MONO, p->temp_ov, 0.85, ix + 116, sc_y + 1, 60, 0, "TEMP °C");

    draw_scope(g, p, tm, ix, sc_y, iw, sc_h, trs, 2, 0, 100, false, 100, 30, 90, NAN, NULL, "%", true, false);
}

static void draw_game_bay(Gfx *g, const Palette *p, const Telemetry *tm,
                          double x, double y, double w, double h, bool big) {
    const double pad = 16.0;
    double ix = x + pad, iy = y + 10, iw = w - pad * 2;
    gfx_rect(g, x + 1, y + 1, w - 2, h - 2, p->fps, p->light ? 0.06 : 0.05);

    char dur_s[32]; fmt_dur(tm->game_dur, dur_s, sizeof(dur_s));
    draw_bay_header(g, p, ix, iy, iw, p->fps, tm->game_name, dur_s, "LIVE", 0);

    double cy = iy + 24;
    char fps_s[24], low_s[24], ft_s[24], max_s[24], avg_s[24];
    if (tm->has_fps) {
        snprintf(fps_s, sizeof(fps_s), "%.0f", tm->fps);
        snprintf(ft_s, sizeof(ft_s), "%.1f ms", tm->ft_ms);
        snprintf(max_s, sizeof(max_s), "%.1f ms", tm->ft_max_ms);
    } else {
        snprintf(fps_s, sizeof(fps_s), "—");
        snprintf(ft_s, sizeof(ft_s), "—"); snprintf(max_s, sizeof(max_s), "—");
    }
    if (!isnan(tm->fps_low)) snprintf(low_s, sizeof(low_s), "%.0f", tm->fps_low); else snprintf(low_s, sizeof(low_s), "—");
    if (!isnan(tm->fps_avg)) snprintf(avg_s, sizeof(avg_s), "%.0f", tm->fps_avg); else snprintf(avg_s, sizeof(avg_s), "—");

    double left_w = big ? iw * 0.42 : iw * 0.48;
    double fw = gfx_text(g, big ? F_GIANT_NUM : F_HERO_NUM, p->fps, 1.0, ix, cy, 135, 0, fps_s);
    gfx_text(g, F_TITLE, p->muted, 0.9, ix + fw + 6, cy + (big ? 36 : 22), 40, 0, "FPS");

    double kx = ix + fw + 46;
    double kw = (ix + left_w - kx) / 2.0;
    if (kw > 45) {
        draw_kv(g, p, kx, cy + 2, kw, "1% LOW", low_s, p->ink);
        draw_kv(g, p, kx + kw, cy + 2, kw, "WORST FT", max_s, tm->ft_max_ms > 20 ? p->warn : p->ink);
        if (big) {
            draw_kv(g, p, kx, cy + 40, kw, "FRAMETIME", ft_s, p->ink2);
            draw_kv(g, p, kx + kw, cy + 40, kw, "AVG FPS", avg_s, p->ink2);
        }
    }

    double by = cy + (big ? 86 : 48);
    if (tm->garg_type[0]) {
        char gb[64];
        Color gc = p->ink2;
        if (strcmp(tm->garg_type, "gpu") == 0) { snprintf(gb, sizeof(gb), "GPU BOUND · %d%%", (int)tm->gpu_uso); gc = p->gpu; }
        else if (strcmp(tm->garg_type, "cpu") == 0) { snprintf(gb, sizeof(gb), "CPU BOUND · %s %d%%", tm->garg_thread, tm->garg_pct); gc = p->cpu; }
        else if (strcmp(tm->garg_type, "limite") == 0) { snprintf(gb, sizeof(gb), "FPS CAP · GPU %d%%", (int)tm->gpu_uso); gc = p->fps; }
        else snprintf(gb, sizeof(gb), "BALANCED · GPU %d%%", (int)tm->gpu_uso);
        gfx_round_rect(g, ix, by, fmin(left_w - 8, 220), 20, 3, gc, 0.16);
        text_r(g, F_MICRO_MONO, gc, 1.0, ix + 8, by + 5, left_w - 20, 0, gb);
    }

    double gx = ix + left_w + 10, gw = iw - left_w - 10, gh = y + h - cy - 8;
    if (big && gw > 360) {
        double half = (gw - 16) * 0.5;
        Trace tf[1] = {{g_fps, p->fps, true, false, false, 1.9}};
        draw_scope(g, p, tm, gx, cy, half, gh, tf, 1, 0, 240, true, 60, 0, 0, NAN, NULL, " FPS", true, false);
        Trace tt[1] = {{g_ftmax, p->warn, true, false, false, 1.7}};
        draw_scope(g, p, tm, gx + half + 16, cy, half, gh, tt, 1, 0, 30, true, 16, 0, 0, NAN, NULL, "ms", true, false);
    } else {
        Trace tt[1] = {{g_ftmax, p->warn, true, false, false, 1.7}};
        draw_scope(g, p, tm, gx, cy, gw, gh, tt, 1, 0, 30, true, 16, 0, 0, NAN, NULL, "ms", true, false);
    }
}

static void draw_power_bay(Gfx *g, const Palette *p, const Telemetry *tm,
                           double x, double y, double w, double h) {
    const double pad = 16.0;
    double ix = x + pad, iy = y + 10, iw = w - pad * 2;
    const char *st = "LIVE";
    if (!isnan(tm->pot_normal) && !isnan(tm->pot_tot)) {
        if (tm->pot_peak24 > 0 && tm->pot_tot >= tm->pot_peak24 * 0.95 && tm->pot_tot > 160) st = "NEAR PEAK";
        else if (tm->pot_tot <= tm->pot_normal * 1.15) st = "NORMAL";
        else st = "HIGH";
    }
    draw_bay_header(g, p, ix, iy, iw, p->pot, "POWER", "CPU + GPU", st, tm->nv_pot);

    double cy = iy + 22;
    char wt[24], wc[20], wg[20], wn[20], wh[24];
    if (!isnan(tm->pot_tot)) snprintf(wt, sizeof(wt), "%.0f", tm->pot_tot); else snprintf(wt, sizeof(wt), "—");
    if (!isnan(tm->pot_cpu)) snprintf(wc, sizeof(wc), "%.0f W", tm->pot_cpu); else snprintf(wc, sizeof(wc), "—");
    if (!isnan(tm->pot_gpu)) snprintf(wg, sizeof(wg), "%.0f W", tm->pot_gpu); else snprintf(wg, sizeof(wg), "—");
    if (!isnan(tm->pot_normal)) snprintf(wn, sizeof(wn), "%.0f W", tm->pot_normal); else snprintf(wn, sizeof(wn), "—");
    if (tm->pot_today_wh >= 1000) snprintf(wh, sizeof(wh), "%.2f kWh", tm->pot_today_wh / 1000.0);
    else snprintf(wh, sizeof(wh), "%.1f Wh", tm->pot_today_wh);

    double nw = gfx_text(g, F_BIG_NUM, nv_color(p, tm->nv_pot, p->ink), 1.0, ix, cy, 100, 0, wt);
    gfx_text(g, F_TITLE, p->muted, 0.9, ix + nw + 4, cy + 14, 24, 0, "W");

    double kx = ix + nw + 34, kw = (ix + iw - kx) / 4.0;
    draw_kv(g, p, kx, cy, kw - 4, "CPU", wc, p->cpu);
    draw_kv(g, p, kx + kw, cy, kw - 4, "GPU", wg, p->gpu);
    draw_kv(g, p, kx + kw * 2, cy, kw - 4, "AVG", wn, p->ink2);
    draw_kv(g, p, kx + kw * 3, cy, kw, "SESSION", wh, p->ink);

    double by = cy + 40;
    double ptop = fmax(50.0, fmax(isnan(tm->pot_tot) ? 0 : tm->pot_tot, isnan(tm->pot_peak24) ? 200 : tm->pot_peak24));
    double ppct = isnan(tm->pot_tot) ? 0 : 100.0 * tm->pot_tot / ptop;
    double ntick = isnan(tm->pot_normal) ? 0 : 100.0 * tm->pot_normal / ptop;
    draw_bar(g, p, ix, by, iw, 5.0, ppct, nv_color(p, tm->nv_pot, p->pot), ntick);

    double sc_y = by + 9, sc_h = y + h - sc_y - 8;
    if (sc_h >= 46) {
        Trace trs[3] = {
            {g_tot_w, p->pot, true, false, false, 1.8},
            {g_gpu_w, p->gpu, false, false, false, 1.3},
            {g_cpu_w, p->cpu, false, false, false, 1.2}
        };
        char rlbl[32];
        if (!isnan(tm->pot_normal)) snprintf(rlbl, sizeof(rlbl), "AVG %.0fW", tm->pot_normal);
        draw_scope(g, p, tm, ix, sc_y, iw, sc_h, trs, 3, 0, 350, true, 60, 0, 0,
                   tm->pot_normal, isnan(tm->pot_normal) ? NULL : rlbl, "W", true, false);
    }
}

static void draw_net_bay(Gfx *g, const Palette *p, const Telemetry *tm,
                         double x, double y, double w, double h) {
    const double pad = 16.0;
    double ix = x + pad, iy = y + 10, iw = w - pad * 2;
    char hw[96];
    snprintf(hw, sizeof(hw), "%s%s%s", tm->net_iface, tm->net_ip[0] ? " · " : "", tm->net_ip);
    const char *st = tm->nv_net == 3 ? "OFFLINE" : tm->nv_net == 2 ? "HIGH" : tm->nv_net == 1 ? "WARN" : "OK";
    draw_bay_header(g, p, ix, iy, iw, p->net_rx, "NETWORK", hw, st, tm->nv_net);

    double cy = iy + 22;
    char ps[24], gws[20], ls[20], js[20], rx_s[24], tx_s[24];
    if (isnan(tm->net_ping)) snprintf(ps, sizeof(ps), "—");
    else if (tm->net_ping < 0) snprintf(ps, sizeof(ps), "LOST");
    else snprintf(ps, sizeof(ps), "%.0f", tm->net_ping);
    if (isnan(tm->net_gw) || tm->net_gw < 0) snprintf(gws, sizeof(gws), "—"); else snprintf(gws, sizeof(gws), "%.1fms", tm->net_gw);
    snprintf(ls, sizeof(ls), "%.0f%%", tm->net_loss);
    if (isnan(tm->net_jit)) snprintf(js, sizeof(js), "—"); else snprintf(js, sizeof(js), "%.1fms", tm->net_jit);
    snprintf(rx_s, sizeof(rx_s), "↓ %.1fM", tm->net_rx_mbit);
    snprintf(tx_s, sizeof(tx_s), "↑ %.1fM", tm->net_tx_mbit);

    double nw = gfx_text(g, F_BIG_NUM, nv_color(p, tm->nv_net, p->ink), 1.0, ix, cy, 95, 0, ps);
    gfx_text(g, F_TITLE, p->muted, 0.9, ix + nw + 4, cy + 14, 26, 0, "ms");

    double kx = ix + nw + 36, kw = (ix + iw - kx) / 5.0;
    draw_kv(g, p, kx, cy, kw - 2, "ROUTER", gws, p->ink);
    draw_kv(g, p, kx + kw, cy, kw - 2, "LOSS", ls, tm->net_loss > 0.5 ? p->crit : p->ink);
    draw_kv(g, p, kx + kw * 2, cy, kw - 2, "JITTER", js, p->ink2);
    draw_kv(g, p, kx + kw * 3, cy, kw - 2, "DOWN", rx_s, p->net_rx);
    draw_kv(g, p, kx + kw * 4, cy, kw, "UP", tx_s, p->net_tx);

    double sc_y = cy + 38, sc_h = y + h - sc_y - 8;
    if (sc_h >= 46) {
        double half = (iw - 14) * 0.5;
        Trace tp[2] = {
            {g_ping, p->net_rx, true, false, false, 1.7},
            {g_gw, p->net_tx, false, false, false, 1.2}
        };
        draw_scope(g, p, tm, ix, sc_y, half, sc_h, tp, 2, 0, 50, true, 30, 0, 0, NAN, NULL, "ms", true, true);
        Trace tt[2] = {
            {g_rx, p->net_rx, true, false, false, 1.7},
            {g_tx, p->net_tx, true, false, false, 1.3}
        };
        draw_scope(g, p, tm, ix + half + 14, sc_y, half, sc_h, tt, 2, 0, 20, true, 2, 0, 0, NAN, NULL, "M", true, false);
    }
}

static void draw_memory_ribbon(Gfx *g, const Palette *p, const Telemetry *tm,
                               double x, double y, double w, double h) {
    gfx_rect(g, x, y, w, h, p->bay, 1.0);

    const double pad = 16.0;
    double ram_w = (w - pad * 3) * 0.62;
    double vram_x = x + pad * 2 + ram_w;
    double vram_w = w - pad * 3 - ram_w;

    double rx = x + pad, ry = y + 10;
    double tot_g = tm->ram_tot_kb / 1048576.0;
    double used_g = tm->ram_used_kb / 1048576.0;
    double cache_g = tm->ram_cache_kb / 1048576.0;
    double free_g = tm->ram_disp_kb / 1048576.0;
    double used_f = tot_g > 0 ? fmin(1.0, used_g / tot_g) : 0;
    double cache_f = tot_g > 0 ? fmin(1.0 - used_f, cache_g / tot_g) : 0;

    gfx_rect(g, rx, ry + 2, 3, 13, p->ram, 1.0);
    gfx_text(g, F_TITLE, p->ink, 1.0, rx + 10, ry + 2, 70, 0, "MEMORY");
    char rmain[64], rdet[128];
    snprintf(rmain, sizeof(rmain), "%.1f / %.1f GiB  (%.0f%%)", used_g, tot_g, used_f * 100.0);
    text_r(g, F_MONO_B, nv_color(p, tm->nv_ram, p->ink), 1.0, rx + 82, ry + 2, 240, 0, rmain);
    /* Longest detail line that fits the room left of the bar title */
    snprintf(rdet, sizeof(rdet), "CACHE %.1fG  ·  AVAIL %.1fG  ·  SWAP %.0fM  ·  PSI %.1f%%",
             cache_g, free_g, tm->ram_swap_kb / 1024.0, tm->ram_psi);
    if (gfx_text_width(F_MICRO_MONO, rdet) > ram_w - 320)
        snprintf(rdet, sizeof(rdet), "CACHE %.1fG · AVAIL %.1fG · SWAP %.0fM · PSI %.1f%%",
                 cache_g, free_g, tm->ram_swap_kb / 1024.0, tm->ram_psi);
    if (gfx_text_width(F_MICRO_MONO, rdet) > ram_w - 320)
        snprintf(rdet, sizeof(rdet), "CACHE %.1fG · AVAIL %.1fG · SWAP %.0fM",
                 cache_g, free_g, tm->ram_swap_kb / 1024.0);
    if (gfx_text_width(F_MICRO_MONO, rdet) > ram_w - 320)
        snprintf(rdet, sizeof(rdet), "CACHE %.1fG · AVAIL %.1fG", cache_g, free_g);
    text_r(g, F_MICRO_MONO, p->muted, 0.95, rx + 320, ry + 4, ram_w - 320, 2, rdet);

    double by = y + 36, bh = 12.0;
    if (gfx_region_begin(g)) {
        gfx_round_rect(g, rx, by, ram_w, bh, 3, p->well, 1.0);
        double uw = ram_w * used_f;
        double cw = ram_w * cache_f;
        if (uw > 2) gfx_round_rect(g, rx, by, uw, bh, 3, nv_color(p, tm->nv_ram, p->ram), 1.0);
        if (cw > 2) gfx_rect(g, rx + uw + 2, by, fmax(0, cw - 2), bh, p->cache, 0.9);
        for (int t = 1; t <= 3; t++) gfx_vline(g, rx + ram_w * (t * 0.25), by, by + bh, p->bg, 0.7);
    }
    gfx_region_end(g);

    double ly = by + bh + 6;
    if (tm->swap_file_kb <= 0 || !isfinite(tm->swap_file_kb) || ram_w >= 430) {
        gfx_rect(g, rx, ly + 3, 8, 5, p->ram, 1.0);
        gfx_text(g, F_MICRO_MONO, p->muted, 0.9, rx + 12, ly + 1, 75, 0, "ACTIVE");
        gfx_rect(g, rx + 80, ly + 3, 8, 5, p->cache, 1.0);
        gfx_text(g, F_MICRO_MONO, p->muted, 0.9, rx + 92, ly + 1, 90, 0, "PAGE CACHE");
        gfx_rect(g, rx + 188, ly + 3, 8, 5, p->well, 1.0);
        gfx_text(g, F_MICRO_MONO, p->muted, 0.9, rx + 200, ly + 1, 75, 0, "FREE");
    }
    if (tm->swap_file_kb > 0) {
        char swap[48], amount[24];
        if (tm->swap_file_kb < 1024) snprintf(amount, sizeof(amount), "%.0f KiB", tm->swap_file_kb);
        else fmt_kb(tm->swap_file_kb, amount, sizeof(amount));
        snprintf(swap, sizeof(swap), "SWAP FILE %s", amount);
        text_r(g, F_MICRO_MONO, p->warn, 1, rx, ly + 1, ram_w, 2, swap);
    }

    gfx_vline(g, vram_x - pad * 0.5, y + 8, y + h - 8, p->line, 1.0);

    double vtot = tm->vram_tot_mib / 1024.0, vused = tm->vram_mib / 1024.0;
    double vf = vtot > 0 ? fmin(1.0, vused / vtot) : 0;
    gfx_rect(g, vram_x, ry + 2, 3, 13, p->vram, 1.0);
    gfx_text(g, F_TITLE, p->ink, 1.0, vram_x + 10, ry + 2, 56, 0, "VRAM");
    char vmain[64], vdet[96];
    if (vtot > 0) snprintf(vmain, sizeof(vmain), "%.1f / %.1f GiB  (%.0f%%)", vused, vtot, vf * 100.0);
    else if (tm->gpu_shared) snprintf(vmain, sizeof(vmain), "SHARED WITH RAM");
    else snprintf(vmain, sizeof(vmain), "ECO MODE (NVML OFF)");
    text_r(g, F_MONO_B, nv_color(p, tm->nv_vram, p->ink), 1.0, vram_x + 68, ry + 2, 220, 0, vmain);
    if (tm->nprog_vram > 0) {
        char tv[24]; fmt_mib(tm->prog_vram[0].val, tv, sizeof(tv));
        snprintf(vdet, sizeof(vdet), "TOP: %.18s %s", tm->prog_vram[0].name, tv);
    } else if (vtot > 0) snprintf(vdet, sizeof(vdet), "FREE %.1f GiB", fmax(0, vtot - vused));
    else if (tm->gpu_shared) snprintf(vdet, sizeof(vdet), "INTEGRATED GRAPHICS");
    else snprintf(vdet, sizeof(vdet), "0 B NVML");
    if (vram_w - 280 >= 120) text_r(g, F_MICRO_MONO, p->muted, 0.95, vram_x + 280, ry + 4, vram_w - 280, 2, vdet);

    draw_bar(g, p, vram_x, by, vram_w, bh, vf * 100.0, nv_color(p, tm->nv_vram, p->vram), 85.0);
    char vsub[64];
    if (vtot > 0) snprintf(vsub, sizeof(vsub), "FREE %.1f GiB · ALERT TICK 85%%", fmax(0, vtot - vused));
    else if (tm->gpu_shared) snprintf(vsub, sizeof(vsub), "THE GRAPHICS USE PART OF THE SYSTEM RAM");
    else snprintf(vsub, sizeof(vsub), "ULTRA-LOW RAM MODE · ZERO NVML/CUDA");
    text_r(g, F_MICRO_MONO, p->muted, 0.85, vram_x, ly + 1, vram_w, 0, vsub);
}

static void draw_thermals_bay(Gfx *g, const Palette *p, const Telemetry *tm,
                              double x, double y, double w, double h) {
    const double pad = 16.0;
    double ix = x + pad, iy = y + 12, iw = w - pad * 2;
    draw_bay_header(g, p, ix, iy, iw, p->temp_ov, "THERMALS & COOLING", NULL, NULL, 0);

    double ry = iy + 28;
    double avail_h = y + h - ry - 8;

    if (w > 640.0 && tm->nfans > 0) {
        double gap = 24.0;
        double cw = (iw - gap) * 0.5;
        double t_rh = fmin(27.0, fmax(20.0, avail_h / fmax(1, tm->ntemps)));
        double f_rh = fmin(27.0, fmax(20.0, avail_h / fmax(1, tm->nfans)));
        double ty = ry;
        for (int i = 0; i < tm->ntemps && ty + t_rh <= y + h - 4; i++) {
            const TempItem *t = &tm->temps[i];
            double lim = t->lim > 30 ? t->lim : 85.0;
            double pct = (t->c - 20.0) / (lim - 20.0) * 100.0;
            Color col = thermal_color(p, pct, t->nv);
            text_r(g, F_BODY, p->ink2, 0.95, ix, ty + 2, 108, 0, t->label);
            double bx = ix + 112, bw = cw - 112 - 96;
            draw_bar(g, p, bx, ty + 8, bw, 5.0, pct, col, 90.0);
            char cv[20], mx[20];
            snprintf(cv, sizeof(cv), "%.0f°C", t->c);
            text_r(g, F_MONO_B, t->nv >= 1 ? col : p->ink, 1.0, bx + bw + 8, ty + 2, 46, 2, cv);
            if (t->has_max24) {
                snprintf(mx, sizeof(mx), "↑%.0f°", t->max24);
                text_r(g, F_MICRO_MONO, p->muted, 0.85, bx + bw + 56, ty + 4, 40, 2, mx);
            }
            ty += t_rh;
        }
        double fx = ix + cw + gap;
        gfx_vline(g, ix + cw + gap * 0.5, ry, y + h - 12, p->grid, 0.9);
        double fy = ry;
        for (int i = 0; i < tm->nfans && fy + f_rh <= y + h - 4; i++) {
            const FanItem *f = &tm->fans[i];
            double pct = f->pct >= 0 ? f->pct : fmin(100.0, f->rpm / 25.0);
            Color col = f->nv >= 1 ? nv_color(p, f->nv, p->cpu) : p->cpu;
            text_r(g, F_BODY, p->ink2, 0.95, fx, fy + 2, 108, 0, f->label);
            double bx = fx + 112, bw = cw - 112 - 114;
            draw_bar(g, p, bx, fy + 8, bw, 5.0, pct, col, 0);
            char rv[24], pv[16];
            snprintf(rv, sizeof(rv), "%d rpm", f->rpm);
            text_r(g, F_MONO_B, p->ink, 1.0, bx + bw + 8, fy + 2, 68, 2, rv);
            if (f->pct >= 0) {
                snprintf(pv, sizeof(pv), "%d%%", f->pct);
                text_r(g, F_MICRO_MONO, p->muted, 0.9, bx + bw + 78, fy + 4, 36, 2, pv);
            }
            fy += f_rh;
        }
        return;
    }

    int total_rows = tm->ntemps + tm->nfans;
    double row_h = fmin(30.0, fmax(22.0, (avail_h - (tm->nfans > 0 ? 14.0 : 0.0)) / fmax(1, total_rows)));
    int max_rows = (int)(avail_h / row_h);
    int drawn = 0;

    for (int i = 0; i < tm->ntemps && drawn < max_rows; i++, drawn++) {
        const TempItem *t = &tm->temps[i];
        double lim = t->lim > 30 ? t->lim : 85.0;
        double pct = (t->c - 20.0) / (lim - 20.0) * 100.0;
        Color col = thermal_color(p, pct, t->nv);
        text_r(g, F_BODY, p->ink2, 0.95, ix, ry + 2, 108, 0, t->label);
        double bx = ix + 112, bw = iw - 112 - 96;
        draw_bar(g, p, bx, ry + 8, bw, 5.0, pct, col, 90.0);
        char cv[20], mx[20];
        snprintf(cv, sizeof(cv), "%.0f°C", t->c);
        text_r(g, F_MONO_B, t->nv >= 1 ? col : p->ink, 1.0, bx + bw + 8, ry + 2, 46, 2, cv);
        if (t->has_max24) {
            snprintf(mx, sizeof(mx), "↑%.0f°", t->max24);
            text_r(g, F_MICRO_MONO, p->muted, 0.85, bx + bw + 56, ry + 4, 40, 2, mx);
        }
        ry += row_h;
    }

    if (tm->nfans > 0 && drawn < max_rows) {
        gfx_hline(g, ix, ix + iw, ry + 4, p->line, 0.9);
        ry += 12;
        for (int i = 0; i < tm->nfans && ry + row_h <= y + h - 4; i++) {
            const FanItem *f = &tm->fans[i];
            double pct = f->pct >= 0 ? f->pct : fmin(100.0, f->rpm / 25.0);
            Color col = f->nv >= 1 ? nv_color(p, f->nv, p->cpu) : p->cpu;
            text_r(g, F_BODY, p->ink2, 0.95, ix, ry + 2, 108, 0, f->label);
            double bx = ix + 112, bw = iw - 112 - 114;
            draw_bar(g, p, bx, ry + 8, bw, 5.0, pct, col, 0);
            char rv[24], pv[16];
            snprintf(rv, sizeof(rv), "%d rpm", f->rpm);
            text_r(g, F_MONO_B, p->ink, 1.0, bx + bw + 8, ry + 2, 68, 2, rv);
            if (f->pct >= 0) {
                snprintf(pv, sizeof(pv), "%d%%", f->pct);
                text_r(g, F_MICRO_MONO, p->muted, 0.9, bx + bw + 78, ry + 4, 36, 2, pv);
            }
            ry += row_h;
        }
    }
}

static void draw_one_disk_body(Gfx *g, const Palette *p, const DiskItem *d,
                          double dx, double dy, double dw, double item_h, bool sep) {
    Color col = nv_color(p, d->nv, p->cpu);
    if (d->io_nv >= 1) {
        /* Tinted row with a level colored edge, readable on light and dark themes */
        Color ac = nv_color(p, d->io_nv, p->warn);
        gfx_rect(g, dx - 8, dy - 5, dw + 14, item_h - 4, ac, p->light ? 0.14 : 0.12);
        gfx_rect(g, dx - 11, dy - 5, 3, item_h - 4, ac, 1.0);
    }
    char fb[20], tb[20], cap[48];
    fmt_bytes_short(d->free_b, fb, sizeof(fb));
    fmt_bytes_short(d->total_b, tb, sizeof(tb));
    snprintf(cap, sizeof(cap), "%s free / %s", fb, tb);

    double cap_w = 168.0;
    text_r(g, F_BODY_B, p->ink, 1.0, dx, dy, dw - cap_w - 4, 0, d->name);
    text_r(g, F_MONO, p->ink2, 0.95, dx + dw - cap_w, dy + 1, cap_w, 2, cap);
    draw_bar(g, p, dx, dy + 21, dw, 5.0, d->used_pct, col, 90.0);

    char det[128] = "";
    if (d->io_nv >= 1) {
        /* Saturated: a filled badge in the alert color with the busy share and the request
           time, the speed stays next to it so a slow 100 % is obvious */
        Color ac = nv_color(p, d->io_nv, p->warn);
        char badge[48];
        if (d->wait_ms >= 10) snprintf(badge, sizeof(badge), "BUSY %.0f%% · %.0f ms", d->busy_avg, d->wait_ms);
        else snprintf(badge, sizeof(badge), "BUSY %.0f%%", d->busy_avg);
        double bw = gfx_text_width(F_MICRO, badge) + 14;
        if (bw > dw) bw = dw;
        gfx_round_rect(g, dx + dw - bw, dy + 30, bw, 16, 3, ac, 1.0);
        text_r(g, F_MICRO, p->light ? p->ink : (Color){10, 12, 14}, 1.0, dx + dw - bw, dy + 32, bw, 1, badge);
        snprintf(det, sizeof(det), "R/W %.1f/%.1f MB/s", d->read_mbs, d->write_mbs);
        text_r(g, F_MICRO_MONO, ac, 1.0, dx, dy + 32, dw - bw - 8, 0, det);
    } else {
        int off = 0;
        if (d->smart_pct >= 0) off += snprintf(det + off, sizeof(det) - (size_t)off, "SMART %d%%  ·  ", d->smart_pct);
        if (d->temp_c > 0) off += snprintf(det + off, sizeof(det) - (size_t)off, "%.0f°C  ·  ", d->temp_c);
        snprintf(det + off, sizeof(det) - (size_t)off, "R/W %.1f/%.1f MB/s  ·  %.0f%% busy",
                 d->read_mbs, d->write_mbs, d->busy_pct);
        text_r(g, F_MICRO_MONO, p->muted, 0.95, dx, dy + 32, dw, 0, det);
    }

    if (sep) gfx_hline(g, dx, dx + dw, dy + item_h - 8, p->grid, 0.8);
}
/* Every call is its own region, so a change repaints only this piece */
#define draw_one_disk(g_, ...) do { Gfx *rg_ = (g_); if (gfx_region_begin(rg_)) draw_one_disk_body(rg_, __VA_ARGS__); gfx_region_end(rg_); } while (0)

static void draw_disks_bay(Gfx *g, const Palette *p, const Telemetry *tm,
                           double x, double y, double w, double h) {
    const double pad = 16.0;
    double ix = x + pad, iy = y + 12, iw = w - pad * 2;
    if (tm->nv_io >= 1) {
        /* Header badge: the saturated disk, or the whole PC waiting on storage. The program
           moving the most data (when we can see it) goes next to the title. */
        char st[32], who[64] = "";
        const DiskItem *bd = tm->io_disk >= 0 && tm->io_disk < tm->ndisks ? &tm->disks[tm->io_disk] : NULL;
        if (bd && bd->io_nv >= 1) snprintf(st, sizeof(st), "DISK %.0f%%", bd->busy_avg);
        else snprintf(st, sizeof(st), "PC WAITS %.0f%%", tm->io_psi);
        if (tm->io_top_name[0] && tm->io_top_mbs >= 0.05)
            snprintf(who, sizeof(who), "%.30s %.1f MB/s", tm->io_top_name, tm->io_top_mbs);
        draw_bay_header(g, p, ix, iy, iw, p->cpu, "STORAGE & IO", who, st, tm->nv_io);
    } else {
        draw_bay_header(g, p, ix, iy, iw, p->cpu, "STORAGE & IO", NULL, NULL, 0);
    }

    double ry = iy + 28;
    double avail_h = y + h - ry - 4;
    if (w > 640.0 && tm->ndisks >= 2 && avail_h < tm->ndisks * 60.0) {
        double gap = 24.0;
        double cw = (iw - gap) * 0.5;
        int rows = (tm->ndisks + 1) / 2;
        double item_h = fmin(68.0, fmax(50.0, avail_h / fmax(1, rows)));
        gfx_vline(g, ix + cw + gap * 0.5, ry, y + h - 12, p->grid, 0.9);
        for (int i = 0; i < tm->ndisks; i++) {
            int col = i % 2, row = i / 2;
            double dy = ry + row * item_h;
            if (dy + 48 > y + h) break;
            draw_one_disk(g, p, &tm->disks[i], ix + col * (cw + gap), dy, cw, item_h, i + 2 < tm->ndisks);
        }
        return;
    }

    double item_h = fmin(76.0, fmax(54.0, avail_h / fmax(1, tm->ndisks)));
    for (int i = 0; i < tm->ndisks && ry + 48 <= y + h; i++) {
        draw_one_disk(g, p, &tm->disks[i], ix, ry, iw, item_h, i + 1 < tm->ndisks);
        ry += item_h;
    }
}

static void draw_progs_bay(Gfx *g, const Palette *p, const Telemetry *tm,
                           double x, double y, double w, double h) {
    const double pad = 16.0;
    double ix = x + pad, iy = y + 12, iw = w - pad * 2;
    char age[24] = "";
    if (tm->procs_age > PROCS_PERIOD_S * 3 + 1)
        snprintf(age, sizeof(age), "%.0fs OLD", tm->procs_age);
    draw_bay_header(g, p, ix, iy, iw, p->ram, "TOP PROCESSES", NULL, age, age[0] ? 1 : 0);

    double cy = iy + 28;
    double gap = 16.0;
    double cw = (iw - gap * 2) / 3.0;
    const char *hdrs[3] = {"RAM", "CPU", "VRAM"};
    const Color cols[3] = {p->ram, p->cpu, p->vram};
    const ProgItem *lists[3] = {tm->prog_ram, tm->prog_cpu, tm->prog_vram};
    const int counts[3] = {tm->nprog_ram, tm->nprog_cpu, tm->nprog_vram};
    double row_h = (h > 340.0) ? 31.0 : 26.0;
    int max_r = (int)((y + h - cy - 24) / row_h);

    for (int c = 0; c < 3; c++) {
        double cx = ix + c * (cw + gap);
        if (c > 0) gfx_vline(g, cx - gap * 0.5, cy, y + h - 14, p->grid, 0.8);
        text_r(g, F_MICRO, cols[c], 0.95, cx, cy, cw, 0, hdrs[c]);
        double ry = cy + 18;
        double mx = counts[c] > 0 ? fmax(0.001, lists[c][0].val) : 1.0;
        if (counts[c] == 0) {
            gfx_text(g, F_MICRO_MONO, p->muted, 0.75, cx, ry + 4, cw, 0, "idle");
            continue;
        }
        for (int i = 0; i < counts[c] && i < max_r; i++) {
            const ProgItem *it = &lists[c][i];
            char val_s[24];
            if (c == 0) fmt_kb(it->val, val_s, sizeof(val_s));
            else if (c == 1) snprintf(val_s, sizeof(val_s), "%.1f%%", it->val);
            else fmt_mib(it->val, val_s, sizeof(val_s));

            text_r(g, F_BODY, p->ink, 0.94, cx, ry, cw - 62, 0, it->name);
            text_r(g, F_MICRO_MONO, p->ink2, 0.95, cx + cw - 60, ry + 2, 60, 2, val_s);
            draw_bar(g, p, cx, ry + 19, cw, 2.5, 100.0 * it->val / mx, cols[c], 0);
            ry += row_h;
        }
    }
}

static void draw_system_bay(Gfx *g, const Palette *p, const Telemetry *tm,
                            double x, double y, double w, double h, RenderState *rs) {
    bool show_clock = rs->mode == MODE_ZEN;
    const double pad = 16.0;
    double ix = x + pad, iy = y + 12, iw = w - pad * 2;
    char clk[16] = "";
    if (show_clock) fmt_clock(tm, clk, sizeof(clk));
    draw_bay_header(g, p, ix, iy, iw, p->ok, "SYSTEM & ENGINE", show_clock ? clk : NULL, NULL, 0);

    double ry = iy + 28;
    char up_s[32], net_s[48], ram_s[32], draw_s[32], smp_s[32];
    fmt_dur(tm->uptime, up_s, sizeof(up_s));
    char rxb[16], txb[16];
    fmt_bytes_short(tm->net_today_rx, rxb, sizeof(rxb));
    fmt_bytes_short(tm->net_today_tx, txb, sizeof(txb));
    snprintf(net_s, sizeof(net_s), "↓%s  ↑%s", rxb, txb);
    snprintf(ram_s, sizeof(ram_s), "%.1f MiB PSS", tm->self_mib);
    snprintf(draw_s, sizeof(draw_s), "%.2f ms / frame", tm->draw_ms);
    snprintf(smp_s, sizeof(smp_s), "%d pts · %.0fs", tm->nhist, tm->passo);

    struct { const char *k; const char *v; Color c; } rows[] = {
        {"UPTIME",          up_s,                         p->ink},
        {"KERNEL",          tm->kernel,                   p->ink2},
        {"NVIDIA DRIVER",   tm->driver[0] ? tm->driver : "—", p->ink2},
        {"RENDER ENGINE",   "Pure C 2D · wl_shm",         p->cpu},
        {"GPU CONTEXT",     "0 MiB (CPU only)",           p->ok},
        {"PYTHON / WEB",    "NONE (0 B)",                 p->ok},
        {"SCHEDULER",       "1 s · NICE 5 · BG 19",       p->ink2},
        {"NET SESSION",     net_s,                        p->net_rx},
        {"FRAME TIME",      draw_s,                       p->ink},
        {"TOTAL FOOTPRINT", ram_s,                        p->ok}
    };
    int nrows = (int)(sizeof(rows) / sizeof(rows[0]));
    double avail_h = (y + h - 46) - ry;
    double rh = fmin(32.0, fmax(21.0, avail_h / nrows));
    for (int i = 0; i < nrows && ry + rh <= y + h - 42; i++) {
        text_r(g, F_MICRO_MONO, p->muted, 0.95, ix, ry + (rh - 11) * 0.5, 130, 0, rows[i].k);
        text_r(g, F_MONO_B, rows[i].c, 1.0, ix + 132, ry + (rh - 14) * 0.5, iw - 132, 2, rows[i].v);
        if (i + 1 < nrows) gfx_hline(g, ix, ix + iw, ry + rh - 1, p->grid, 0.55);
        ry += rh;
    }

    double sy = y + h - 38;
    if (tm->nalerts > 0) {
        if (!show_clock) draw_alert_badge(g, p, tm, rs, ix, sy, iw);
    } else {
        gfx_round_rect(g, ix, sy, iw, 26, 4, p->well, 0.7);
        gfx_circle(g, ix + 14, sy + 13, 3.5, p->ok, 1.0);
        gfx_text(g, F_MICRO_MONO, p->ink2, 0.95, ix + 25, sy + 8, iw - 35, 0, "ALL NOMINAL · ZERO BROWSER · ZERO PYTHON");
    }
    (void)smp_s;
}

/* ---------------- Top-Level 1920x1080 Monolithic Compositor ---------------- */

void render_frame(Gfx *g, const Telemetry *tm, RenderState *rs) {
    int W = g->w, H = g->h;
    if (W < 200 || H < 200) return;
    rs->nzones = 0;
    const Palette *p = &PALETTES[rs->theme % NUM_THEMES];

    gfx_clear(g, p->bg);

    if (rs->alert_details && tm->nalerts > 0) {
        if (gfx_region_begin(g)) draw_alert_details(g, p, tm, rs);
        gfx_region_end(g);
        return;
    }

    bool zen_alert = rs->mode == MODE_ZEN && tm->nalerts > 0;
    if (zen_alert) {
        /* Keep the target below the top-edge reveal zone while the pointer approaches it. */
        double bw = fmin(320, W - 16);
        if (gfx_region_begin(g)) draw_alert_badge(g, p, tm, rs, (W - bw) * 0.5, H - 27, bw);
        gfx_region_end(g);
    }
    double top_h = (rs->mode == MODE_ZEN) ? 0.0 : 36.0;
    if (top_h > 0) { if (gfx_region_begin(g)) draw_top_rail(g, p, tm, rs, W, top_h); gfx_region_end(g); }

    double y0 = top_h;
    double body_h = H - y0 - (zen_alert ? 30 : 0);

    /* Portrait screen (for example a 1080p monitor turned on its side, 1080x1920): every bay
       of the wide layout stacked in two columns, so nothing is hidden and the charts keep a
       normal shape instead of being stretched to the full height. */
    if (W >= 760 && H >= 1100 && H > W * 1.25) {
        bool focus = rs->mode == MODE_FOCUS;
        double cw = floor(W * 0.5), cw2 = W - cw;
        double mem_h = 74.0;
        double game_h = tm->game_active ? floor(body_h * 0.13) : 0.0;
        /* The lower rows get what their lists need (temperatures and fans, disks, up to 8
           programs, the system table), the charts on top get the rest */
        int trows = tm->ntemps + tm->nfans;
        double need_t = 48 + trows * 30.0 + (tm->nfans > 0 ? 14 : 0);
        double need_d = 48 + tm->ndisks * 76.0;
        double r3 = floor(fmin(fmax(fmax(need_t, need_d), 220.0), body_h * 0.30));
        double r4 = floor(fmin(430.0, body_h * 0.24));
        double top = body_h - game_h - mem_h - r3 - r4;
        double r1 = floor(top * 0.62), r2 = top - r1;
        double y = y0;
        if (game_h > 0) {
            { if (gfx_region_begin(g)) draw_game_bay(g, p, tm, 0, y, W, game_h, true); gfx_region_end(g); }
            y += game_h;
            gfx_hline(g, 0, W, y, p->line, 1.0);
        }
        { if (gfx_region_begin(g)) draw_cpu_bay(g, p, tm, 0, y, cw, r1, focus); gfx_region_end(g); }
        gfx_vline(g, cw, y, y + r1, p->line, 1.0);
        { if (gfx_region_begin(g)) draw_gpu_bay(g, p, tm, cw, y, cw2, r1, focus); gfx_region_end(g); }
        y += r1;
        gfx_hline(g, 0, W, y, p->line, 1.0);
        { if (gfx_region_begin(g)) draw_power_bay(g, p, tm, 0, y, cw, r2); gfx_region_end(g); }
        gfx_vline(g, cw, y, y + r2, p->line, 1.0);
        { if (gfx_region_begin(g)) draw_net_bay(g, p, tm, cw, y, cw2, r2); gfx_region_end(g); }
        y += r2;
        gfx_hline(g, 0, W, y, p->line, 1.0);
        { if (gfx_region_begin(g)) draw_memory_ribbon(g, p, tm, 0, y, W, mem_h); gfx_region_end(g); }
        y += mem_h;
        gfx_hline(g, 0, W, y, p->line, 1.0);
        { if (gfx_region_begin(g)) draw_thermals_bay(g, p, tm, 0, y, cw, r3); gfx_region_end(g); }
        gfx_vline(g, cw, y, y + r3, p->line, 1.0);
        { if (gfx_region_begin(g)) draw_disks_bay(g, p, tm, cw, y, cw2, r3); gfx_region_end(g); }
        y += r3;
        gfx_hline(g, 0, W, y, p->line, 1.0);
        { if (gfx_region_begin(g)) draw_progs_bay(g, p, tm, 0, y, cw, r4); gfx_region_end(g); }
        gfx_vline(g, cw, y, y + r4, p->line, 1.0);
        { if (gfx_region_begin(g)) draw_system_bay(g, p, tm, cw, y, cw2, r4, rs); gfx_region_end(g); }
        if (rs->mode == MODE_ZEN && rs->zen_reveal) {
            { if (gfx_region_begin(g)) draw_top_rail(g, p, tm, rs, W, 36.0); gfx_region_end(g); }
        }
        return;
    }

    /* Narrow window (for example half of a 1080p screen): two columns with only what matters,
       processor and graphics card, power (or the game) and network, memory, temperatures and
       the programs using the most. Disks and the system panel come back on a wider window. */
    if (W < 1280) {
        double cw = floor(W * 0.5), cw2 = W - cw;
        double r1 = floor(body_h * 0.40);
        double r2 = floor(body_h * 0.24);
        double mem_h = 74.0;
        double r3 = body_h - r1 - r2 - mem_h;
        { if (gfx_region_begin(g)) draw_cpu_bay(g, p, tm, 0, y0, cw, r1, rs->mode == MODE_FOCUS); gfx_region_end(g); }
        gfx_vline(g, cw, y0, y0 + r1, p->line, 1.0);
        { if (gfx_region_begin(g)) draw_gpu_bay(g, p, tm, cw, y0, cw2, r1, rs->mode == MODE_FOCUS); gfx_region_end(g); }
        double y2 = y0 + r1;
        gfx_hline(g, 0, W, y2, p->line, 1.0);
        if (tm->game_active) {
            { if (gfx_region_begin(g)) draw_game_bay(g, p, tm, 0, y2, cw, r2, false); gfx_region_end(g); }
        } else {
            { if (gfx_region_begin(g)) draw_power_bay(g, p, tm, 0, y2, cw, r2); gfx_region_end(g); }
        }
        gfx_vline(g, cw, y2, y2 + r2, p->line, 1.0);
        { if (gfx_region_begin(g)) draw_net_bay(g, p, tm, cw, y2, cw2, r2); gfx_region_end(g); }
        double my = y2 + r2;
        gfx_hline(g, 0, W, my, p->line, 1.0);
        { if (gfx_region_begin(g)) draw_memory_ribbon(g, p, tm, 0, my, W, mem_h); gfx_region_end(g); }
        gfx_hline(g, 0, W, my + mem_h, p->line, 1.0);
        double ly = my + mem_h;
        if (r3 > 60) {
            { if (gfx_region_begin(g)) draw_thermals_bay(g, p, tm, 0, ly, cw, r3); gfx_region_end(g); }
            gfx_vline(g, cw, ly, ly + r3, p->line, 1.0);
            /* Disks are hidden on a narrow window, unless one is saturated: then they take the
               place of the program list until it calms down */
            if (tm->nv_io >= 1) { if (gfx_region_begin(g)) draw_disks_bay(g, p, tm, cw, ly, cw2, r3); gfx_region_end(g); }
            else { if (gfx_region_begin(g)) draw_progs_bay(g, p, tm, cw, ly, cw2, r3); gfx_region_end(g); }
        }
        if (rs->mode == MODE_ZEN && rs->zen_reveal) {
            { if (gfx_region_begin(g)) draw_top_rail(g, p, tm, rs, W, 36.0); gfx_region_end(g); }
        }
        return;
    }

    if (rs->mode == MODE_FOCUS) {
        double top_band = tm->game_active ? body_h * 0.25 : 0.0;
        if (tm->game_active) {
            { if (gfx_region_begin(g)) draw_game_bay(g, p, tm, 0, y0, W, top_band, true); gfx_region_end(g); }
            gfx_hline(g, 0, W, y0 + top_band, p->line, 1.0);
        }
        double mid_y = y0 + top_band;
        double mem_h = 74.0;
        double bot_h = body_h * 0.19;
        double mid_h = body_h - top_band - mem_h - bot_h;
        double col_cpu = floor(W * 0.34), col_gpu = floor(W * 0.34), col_r = W - col_cpu - col_gpu;

        { if (gfx_region_begin(g)) draw_cpu_bay(g, p, tm, 0, mid_y, col_cpu, mid_h, true); gfx_region_end(g); }
        gfx_vline(g, col_cpu, mid_y, mid_y + mid_h, p->line, 1.0);
        { if (gfx_region_begin(g)) draw_gpu_bay(g, p, tm, col_cpu, mid_y, col_gpu, mid_h, true); gfx_region_end(g); }
        gfx_vline(g, col_cpu + col_gpu, mid_y, mid_y + mid_h, p->line, 1.0);

        double pw_h = floor(mid_h * 0.5);
        { if (gfx_region_begin(g)) draw_power_bay(g, p, tm, col_cpu + col_gpu, mid_y, col_r, pw_h); gfx_region_end(g); }
        gfx_hline(g, col_cpu + col_gpu, W, mid_y + pw_h, p->line, 1.0);
        { if (gfx_region_begin(g)) draw_net_bay(g, p, tm, col_cpu + col_gpu, mid_y + pw_h, col_r, mid_h - pw_h); gfx_region_end(g); }

        double ry = mid_y + mid_h;
        gfx_hline(g, 0, W, ry, p->line, 1.0);
        { if (gfx_region_begin(g)) draw_memory_ribbon(g, p, tm, 0, ry, W, mem_h); gfx_region_end(g); }
        gfx_hline(g, 0, W, ry + mem_h, p->line, 1.0);

        double by = ry + mem_h;
        double bw1 = floor(W * 0.50), bw2 = W - bw1;
        { if (gfx_region_begin(g)) draw_thermals_bay(g, p, tm, 0, by, bw1, bot_h); gfx_region_end(g); }
        gfx_vline(g, bw1, by, H, p->line, 1.0);
        { if (gfx_region_begin(g)) draw_disks_bay(g, p, tm, bw1, by, bw2, bot_h); gfx_region_end(g); }
        return;
    }

    double upper_h = floor(body_h * 0.53);
    double mem_h   = 74.0;
    double lower_h = body_h - upper_h - mem_h;

    double left_w  = floor(W * 0.60);
    double right_w = W - left_w;
    double half_l  = floor(left_w * 0.5);

    { if (gfx_region_begin(g)) draw_cpu_bay(g, p, tm, 0, y0, half_l, upper_h, false); gfx_region_end(g); }
    gfx_vline(g, half_l, y0, y0 + upper_h, p->line, 1.0);
    { if (gfx_region_begin(g)) draw_gpu_bay(g, p, tm, half_l, y0, left_w - half_l, upper_h, false); gfx_region_end(g); }
    gfx_vline(g, left_w, y0, y0 + upper_h, p->line, 1.0);

    double ry = y0, rem_h = upper_h;
    if (tm->game_active) {
        double gh = floor(upper_h * 0.30);
        { if (gfx_region_begin(g)) draw_game_bay(g, p, tm, left_w, ry, right_w, gh, false); gfx_region_end(g); }
        gfx_hline(g, left_w, W, ry + gh, p->line, 1.0);
        ry += gh; rem_h -= gh;
    }
    double pot_h = floor(rem_h * 0.50);
    { if (gfx_region_begin(g)) draw_power_bay(g, p, tm, left_w, ry, right_w, pot_h); gfx_region_end(g); }
    gfx_hline(g, left_w, W, ry + pot_h, p->line, 1.0);
    { if (gfx_region_begin(g)) draw_net_bay(g, p, tm, left_w, ry + pot_h, right_w, rem_h - pot_h); gfx_region_end(g); }

    double my = y0 + upper_h;
    gfx_hline(g, 0, W, my, p->line, 1.0);
    { if (gfx_region_begin(g)) draw_memory_ribbon(g, p, tm, 0, my, W, mem_h); gfx_region_end(g); }
    gfx_hline(g, 0, W, my + mem_h, p->line, 1.0);

    double ly = my + mem_h;
    double w1 = floor(W * 0.24);
    double w2 = floor(W * 0.24);
    double w3 = floor(W * 0.30);
    double w4 = W - w1 - w2 - w3;

    { if (gfx_region_begin(g)) draw_thermals_bay(g, p, tm, 0, ly, w1, lower_h); gfx_region_end(g); }
    gfx_vline(g, w1, ly, ly + lower_h, p->line, 1.0);
    { if (gfx_region_begin(g)) draw_disks_bay(g, p, tm, w1, ly, w2, lower_h); gfx_region_end(g); }
    gfx_vline(g, w1 + w2, ly, ly + lower_h, p->line, 1.0);
    { if (gfx_region_begin(g)) draw_progs_bay(g, p, tm, w1 + w2, ly, w3, lower_h); gfx_region_end(g); }
    gfx_vline(g, w1 + w2 + w3, ly, ly + lower_h, p->line, 1.0);
    { if (gfx_region_begin(g)) draw_system_bay(g, p, tm, w1 + w2 + w3, ly, w4, lower_h, rs); gfx_region_end(g); }

    /* In Zen mode, hovering the top edge (or right-clicking) overlays the full command rail */
    if (rs->mode == MODE_ZEN && rs->zen_reveal) {
        { if (gfx_region_begin(g)) draw_top_rail(g, p, tm, rs, W, 36.0); gfx_region_end(g); }
    }
}

ClickAction render_hit_test(const RenderState *rs, double x, double y) {
    for (int i = 0; i < rs->nzones; i++) {
        const ClickZone *z = &rs->zones[i];
        if (x >= z->x && x <= z->x + z->w && y >= z->y && y <= z->y + z->h) return z->action;
    }
    return ACT_NONE;
}

/* ---------------- Partial redraw ---------------- */

static bool box_empty(GfxBox b) { return b.x0 >= b.x1 || b.y0 >= b.y1; }

static GfxBox box_union(GfxBox a, GfxBox b) {
    if (box_empty(a)) return b;
    if (box_empty(b)) return a;
    GfxBox r = { a.x0 < b.x0 ? a.x0 : b.x0, a.y0 < b.y0 ? a.y0 : b.y0,
                 a.x1 > b.x1 ? a.x1 : b.x1, a.y1 > b.y1 ? a.y1 : b.y1 };
    return r;
}

static bool box_meet(GfxBox a, GfxBox b) {
    return !box_empty(a) && !box_empty(b) && a.x0 < b.x1 && b.x0 < a.x1 && a.y0 < b.y1 && b.y0 < a.y1;
}

static GfxBox reg_box(const GfxRegions *r, int i) {
    GfxBox b = { r->x0[i], r->y0[i], r->x1[i], r->y1[i] };
    return b;
}

static GfxBox sub_box(const GfxRegions *r, int i) {
    return (GfxBox){ r->sx0[i], r->sy0[i], r->sx1[i], r->sy1[i] };
}

static long box_area(GfxBox b) { return box_empty(b) ? 0 : (long)(b.x1 - b.x0) * (b.y1 - b.y0); }

void render_record(int w, int h, const Telemetry *tm, RenderState *rs, GfxRegions *out) {
    Gfx g;
    gfx_init(&g, NULL, w, h);
    memset(out, 0, sizeof(*out));
    out->n = 1;
    g.rec = out;
    render_frame(&g, tm, rs);
}

int render_diff(const GfxRegions *old, const GfxRegions *now, GfxBox *out) {
    if (old->overflow || now->overflow || old->n != now->n || old->hash[0] != now->hash[0]) return -1;
    int nd = 0;
    for (int i = 1; i < now->n; i++) {
        if (old->hash[i] == now->hash[i]) continue;
        GfxBox r = box_union(reg_box(old, i), reg_box(now, i));
        if (box_empty(r)) continue;
        out[nd++] = r;
    }
    /* Fold boxes together only when the union costs little more than the two apart.
       Overlap is fine otherwise: each pass still leaves exact pixels in its box. */
    for (bool again = true; again; ) {
        again = false;
        for (int a = 0; a < nd && !again; a++)
            for (int b = a + 1; b < nd && !again; b++) {
                GfxBox u = box_union(out[a], out[b]);
                if (box_area(u) <= box_area(out[a]) + box_area(out[b]) + 6000) {
                    out[a] = u;
                    out[b] = out[--nd];
                    again = true;
                }
            }
    }
    return nd;
}

int render_update(uint32_t *px, int w, int h, const Telemetry *tm, RenderState *rs,
                  const GfxRegions *have, const GfxRegions *now) {
    int nzones = rs->nzones;
    ClickZone zones[16];
    memcpy(zones, rs->zones, sizeof(zones));
    Gfx g;
    GfxBox red[GFX_MAX_REG];
    int nred = have ? render_diff(have, now, red) : -1;
    if (nred < 0) {
        gfx_init(&g, px, w, h);
        render_frame(&g, tm, rs);
    } else {
        /* Replay the whole frame clipped to each changed box, skipping panels
           that do not reach into it: pixels come out exactly as a full draw */
        for (int k = 0; k < nred; k++) {
            uint8_t play[GFX_MAX_REG];
            play[0] = 1;
            for (int i = 1; i < GFX_MAX_REG; i++) play[i] = i < now->n && box_meet(sub_box(now, i), red[k]);
            gfx_init(&g, px, w, h);
            gfx_set_base_clip(&g, red[k].x0, red[k].y0, red[k].x1, red[k].y1);
            g.play = play;
            g.ref = now;
            render_frame(&g, tm, rs);
        }
    }
    rs->nzones = nzones;
    memcpy(rs->zones, zones, sizeof(zones));
    return nred;
}

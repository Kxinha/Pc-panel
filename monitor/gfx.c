#define _GNU_SOURCE
#include "gfx.h"

#include <dlfcn.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <string.h>
#include <unistd.h>
#include <limits.h>
#include <strings.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static inline uint32_t pack_xrgb(uint8_t r, uint8_t g, uint8_t b) {
    return 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}

static inline uint32_t blend_u32(uint32_t dst, Color c, uint8_t sa) {
    if (sa == 0) return dst;
    if (sa == 255) return pack_xrgb(c.r, c.g, c.b);
    uint32_t inv = 255u - sa;
    uint32_t dr = (dst >> 16) & 0xFFu;
    uint32_t dg = (dst >> 8) & 0xFFu;
    uint32_t db = dst & 0xFFu;
    uint32_t r = ((uint32_t)c.r * sa + dr * inv + 127u) / 255u;
    uint32_t g = ((uint32_t)c.g * sa + dg * inv + 127u) / 255u;
    uint32_t b = ((uint32_t)c.b * sa + db * inv + 127u) / 255u;
    return 0xFF000000u | (r << 16) | (g << 8) | b;
}

static inline uint8_t clamp_alpha(double a) {
    if (a <= 0.0) return 0;
    if (a >= 1.0) return 255;
    return (uint8_t)(a * 255.0 + 0.5);
}

/* ---------------- Record mode (hash + touched box per region, no pixels) ---------------- */

static inline uint64_t mix64(uint64_t h, uint64_t v) {
    h ^= v + 0x9E3779B97F4A7C15ULL + (h << 6) + (h >> 2);
    h *= 0xFF51AFD7ED558CCDULL;
    return h ^ (h >> 33);
}

static inline uint64_t dbits(double d) {
    uint64_t u;
    memcpy(&u, &d, sizeof(u));
    return u;
}

/* Returns true in record mode (caller must then return without drawing) */
static inline void box_grow(int *x0, int *y0, int *x1, int *y1, int bx0, int by0, int bx1, int by1) {
    if (bx0 >= bx1 || by0 >= by1) return;
    if (*x0 >= *x1 || *y0 >= *y1) { *x0 = bx0; *y0 = by0; *x1 = bx1; *y1 = by1; return; }
    if (bx0 < *x0) *x0 = bx0;
    if (by0 < *y0) *y0 = by0;
    if (bx1 > *x1) *x1 = bx1;
    if (by1 > *y1) *y1 = by1;
}

/* Record mode: hash the call and grow the region box, return true (draw nothing).
   Replay mode: return true when the call cannot reach the clip, so it is skipped.
   Both use the same padded box, which keeps partial redraws pixel exact. */
static bool rec_prim(Gfx *g, int tag, Color c, double a, const double *v, int nv,
                     double bx0, double by0, double bx1, double by1) {
    GfxRegions *r = g->rec;
    if (!r) {
        if (!g->play) return false;
        return floor(bx0) - 3 >= g->clip_x1 || ceil(bx1) + 3 <= g->clip_x0 ||
               floor(by0) - 3 >= g->clip_y1 || ceil(by1) + 3 <= g->clip_y0;
    }
    int i = g->cur;
    uint64_t h = r->hash[i];
    h = mix64(h, (uint64_t)tag);
    h = mix64(h, ((uint64_t)c.r << 16) | ((uint64_t)c.g << 8) | c.b);
    h = mix64(h, dbits(a));
    for (int k = 0; k < nv; k++) h = mix64(h, dbits(v[k]));
    h = mix64(h, ((uint64_t)(uint32_t)g->clip_x0 << 32) | (uint32_t)g->clip_y0);
    h = mix64(h, ((uint64_t)(uint32_t)g->clip_x1 << 32) | (uint32_t)g->clip_y1);
    r->hash[i] = h;

    /* Touched box, padded for anti-aliasing and glyph overhang, cut to the clip */
    int x0 = (int)floor(bx0) - 3, y0 = (int)floor(by0) - 3;
    int x1 = (int)ceil(bx1) + 3, y1 = (int)ceil(by1) + 3;
    if (x0 < g->clip_x0) x0 = g->clip_x0;
    if (y0 < g->clip_y0) y0 = g->clip_y0;
    if (x1 > g->clip_x1) x1 = g->clip_x1;
    if (y1 > g->clip_y1) y1 = g->clip_y1;
    box_grow(&r->x0[i], &r->y0[i], &r->x1[i], &r->y1[i], x0, y0, x1, y1);
    return true;
}

bool gfx_region_begin(Gfx *g) {
    int k = ++g->counter;
    if (k >= GFX_MAX_REG) {
        k = g->counter = GFX_MAX_REG - 1;
        if (g->rec) g->rec->overflow = true;
    }
    int parent = g->cur;
    if (g->depth < GFX_MAX_DEPTH) g->stack[g->depth] = parent;
    else if (g->rec) g->rec->overflow = true;
    g->depth++;
    g->cur = k;
    if (g->rec) {
        GfxRegions *r = g->rec;
        if (r->n < k + 1) r->n = k + 1;
        /* The parent's hash notes where this child sits in its drawing order */
        r->hash[parent] = mix64(r->hash[parent], 0xC4D3ULL + (uint64_t)k);
        r->hash[k] = 0;
        r->x0[k] = r->y0[k] = r->x1[k] = r->y1[k] = 0;
        r->sx0[k] = r->sy0[k] = r->sx1[k] = r->sy1[k] = 0;
        r->last[k] = (int16_t)k;
        return true;
    }
    if (g->play && !g->play[k]) {
        /* Skip the whole subtree: its regions are never begun in this pass */
        if (g->ref && g->ref->last[k] > k) g->counter = g->ref->last[k];
        return false;
    }
    return true;
}

void gfx_region_end(Gfx *g) {
    int k = g->cur;
    g->depth--;
    int parent = (g->depth >= 0 && g->depth < GFX_MAX_DEPTH) ? g->stack[g->depth] : 0;
    if (g->depth < 0) g->depth = 0;
    if (g->rec) {
        GfxRegions *r = g->rec;
        r->last[k] = (int16_t)g->counter;
        box_grow(&r->sx0[k], &r->sy0[k], &r->sx1[k], &r->sy1[k], r->x0[k], r->y0[k], r->x1[k], r->y1[k]);
        box_grow(&r->sx0[parent], &r->sy0[parent], &r->sx1[parent], &r->sy1[parent],
                 r->sx0[k], r->sy0[k], r->sx1[k], r->sy1[k]);
    }
    g->cur = parent;
}

void gfx_init(Gfx *g, uint32_t *px, int w, int h) {
    memset(g, 0, sizeof(*g));
    g->px = px;
    g->w = w;
    g->h = h;
    g->stride = w;
    g->clip_x0 = g->base_x0 = 0;
    g->clip_y0 = g->base_y0 = 0;
    g->clip_x1 = g->base_x1 = w;
    g->clip_y1 = g->base_y1 = h;
}

void gfx_set_base_clip(Gfx *g, int x0, int y0, int x1, int y1) {
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > g->w) x1 = g->w;
    if (y1 > g->h) y1 = g->h;
    if (x1 < x0) x1 = x0;
    if (y1 < y0) y1 = y0;
    g->clip_x0 = g->base_x0 = x0;
    g->clip_y0 = g->base_y0 = y0;
    g->clip_x1 = g->base_x1 = x1;
    g->clip_y1 = g->base_y1 = y1;
}

void gfx_clip(Gfx *g, int x, int y, int w, int h) {
    int x0 = x < g->base_x0 ? g->base_x0 : x;
    int y0 = y < g->base_y0 ? g->base_y0 : y;
    int x1 = x + w > g->base_x1 ? g->base_x1 : x + w;
    int y1 = y + h > g->base_y1 ? g->base_y1 : y + h;
    g->clip_x0 = x0;
    g->clip_y0 = y0;
    g->clip_x1 = x1 < x0 ? x0 : x1;
    g->clip_y1 = y1 < y0 ? y0 : y1;
}

void gfx_unclip(Gfx *g) {
    g->clip_x0 = g->base_x0;
    g->clip_y0 = g->base_y0;
    g->clip_x1 = g->base_x1;
    g->clip_y1 = g->base_y1;
}

void gfx_clear(Gfx *g, Color c) {
    if (rec_prim(g, 1, c, 1.0, NULL, 0, g->clip_x0, g->clip_y0, g->clip_x1, g->clip_y1)) return;
    uint32_t v = pack_xrgb(c.r, c.g, c.b);
    for (int y = g->clip_y0; y < g->clip_y1; y++) {
        uint32_t *row = g->px + (size_t)y * (size_t)g->stride;
        for (int x = g->clip_x0; x < g->clip_x1; x++) row[x] = v;
    }
}

void gfx_rect(Gfx *g, double x, double y, double w, double h, Color c, double a) {
    if (w <= 0 || h <= 0 || a <= 0) return;
    {
        const double v[4] = {x, y, w, h};
        if (rec_prim(g, 2, c, a, v, 4, x, y, x + w, y + h)) return;
    }
    int x0 = (int)floor(x);
    int y0 = (int)floor(y);
    int x1 = (int)ceil(x + w);
    int y1 = (int)ceil(y + h);
    if (x0 < g->clip_x0) x0 = g->clip_x0;
    if (y0 < g->clip_y0) y0 = g->clip_y0;
    if (x1 > g->clip_x1) x1 = g->clip_x1;
    if (y1 > g->clip_y1) y1 = g->clip_y1;
    if (x0 >= x1 || y0 >= y1) return;
    uint8_t sa = clamp_alpha(a);
    if (sa == 255) {
        uint32_t v = pack_xrgb(c.r, c.g, c.b);
        for (int yy = y0; yy < y1; yy++) {
            uint32_t *row = g->px + (size_t)yy * (size_t)g->stride;
            for (int xx = x0; xx < x1; xx++) row[xx] = v;
        }
    } else {
        /* Panels sit on flat colors: remember the last blend so runs cost a compare */
        uint32_t last_in = 0, last_out = blend_u32(0, c, sa);
        for (int yy = y0; yy < y1; yy++) {
            uint32_t *row = g->px + (size_t)yy * (size_t)g->stride;
            for (int xx = x0; xx < x1; xx++) {
                uint32_t d = row[xx];
                if (d != last_in) { last_in = d; last_out = blend_u32(d, c, sa); }
                row[xx] = last_out;
            }
        }
    }
}

void gfx_round_rect(Gfx *g, double x, double y, double w, double h, double r, Color c, double a) {
    if (w <= 0 || h <= 0 || a <= 0) return;
    {
        const double v[5] = {x, y, w, h, r};
        if (rec_prim(g, 3, c, a, v, 5, x - 1, y - 1, x + w + 1, y + h + 1)) return;
    }
    if (r < 0.5) { gfx_rect(g, x, y, w, h, c, a); return; }
    if (r > h * 0.5) r = h * 0.5;
    if (r > w * 0.5) r = w * 0.5;
    int x0 = (int)floor(x) - 1, y0 = (int)floor(y) - 1;
    int x1 = (int)ceil(x + w) + 1, y1 = (int)ceil(y + h) + 1;
    if (x0 < g->clip_x0) x0 = g->clip_x0;
    if (y0 < g->clip_y0) y0 = g->clip_y0;
    if (x1 > g->clip_x1) x1 = g->clip_x1;
    if (y1 > g->clip_y1) y1 = g->clip_y1;
    if (x0 >= x1 || y0 >= y1) return;

    double cx = x + w * 0.5, cy = y + h * 0.5;
    double bx = w * 0.5 - r, by = h * 0.5 - r;
    int ix0 = (int)ceil(x + r), ix1 = (int)floor(x + w - r);
    int iy0 = (int)ceil(y + r), iy1 = (int)floor(y + h - r);
    uint8_t base_a = clamp_alpha(a);
    uint32_t solid = pack_xrgb(c.r, c.g, c.b);

    for (int yy = y0; yy < y1; yy++) {
        uint32_t *row = g->px + (size_t)yy * (size_t)g->stride;
        double py = (yy + 0.5) - cy;
        double qy = fabs(py) - by;
        bool in_mid_y = (yy >= iy0 && yy < iy1);
        for (int xx = x0; xx < x1; xx++) {
            if (in_mid_y && xx >= ix0 && xx < ix1) {
                row[xx] = (base_a == 255) ? solid : blend_u32(row[xx], c, base_a);
                continue;
            }
            double px = (xx + 0.5) - cx;
            double qx = fabs(px) - bx;
            double ox = qx > 0 ? qx : 0;
            double oy = qy > 0 ? qy : 0;
            double m = qx > qy ? qx : qy;
            double dist = sqrt(ox * ox + oy * oy) + (m < 0 ? m : 0) - r;
            if (dist >= 0.5) continue;
            if (dist <= -0.5) {
                row[xx] = (base_a == 255) ? solid : blend_u32(row[xx], c, base_a);
            } else {
                double cov = 0.5 - dist;
                row[xx] = blend_u32(row[xx], c, clamp_alpha(cov * a));
            }
        }
    }
}

void gfx_hline(Gfx *g, double x1, double x2, double y, Color c, double a) {
    {
        const double v[3] = {x1, x2, y};
        if (rec_prim(g, 4, c, a, v, 3, fmin(x1, x2), y, fmax(x1, x2), y + 1)) return;
    }
    int yy = (int)floor(y);
    if (yy < g->clip_y0 || yy >= g->clip_y1 || a <= 0) return;
    int ix0 = (int)floor(x1 < x2 ? x1 : x2);
    int ix1 = (int)ceil(x1 < x2 ? x2 : x1);
    if (ix0 < g->clip_x0) ix0 = g->clip_x0;
    if (ix1 > g->clip_x1) ix1 = g->clip_x1;
    if (ix0 >= ix1) return;
    uint8_t sa = clamp_alpha(a);
    uint32_t *row = g->px + (size_t)yy * (size_t)g->stride;
    if (sa == 255) {
        uint32_t v = pack_xrgb(c.r, c.g, c.b);
        for (int x = ix0; x < ix1; x++) row[x] = v;
    } else {
        for (int x = ix0; x < ix1; x++) row[x] = blend_u32(row[x], c, sa);
    }
}

void gfx_vline(Gfx *g, double x, double y1, double y2, Color c, double a) {
    {
        const double v[3] = {x, y1, y2};
        if (rec_prim(g, 5, c, a, v, 3, x, fmin(y1, y2), x + 1, fmax(y1, y2))) return;
    }
    int xx = (int)floor(x);
    if (xx < g->clip_x0 || xx >= g->clip_x1 || a <= 0) return;
    int iy0 = (int)floor(y1 < y2 ? y1 : y2);
    int iy1 = (int)ceil(y1 < y2 ? y2 : y1);
    if (iy0 < g->clip_y0) iy0 = g->clip_y0;
    if (iy1 > g->clip_y1) iy1 = g->clip_y1;
    if (iy0 >= iy1) return;
    uint8_t sa = clamp_alpha(a);
    if (sa == 255) {
        uint32_t v = pack_xrgb(c.r, c.g, c.b);
        for (int y = iy0; y < iy1; y++) g->px[(size_t)y * (size_t)g->stride + (size_t)xx] = v;
    } else {
        for (int y = iy0; y < iy1; y++) {
            uint32_t *p = &g->px[(size_t)y * (size_t)g->stride + (size_t)xx];
            *p = blend_u32(*p, c, sa);
        }
    }
}

void gfx_dashed_hline(Gfx *g, double x1, double x2, double y, double dash, double gap, Color c, double a) {
    double step = dash + gap;
    if (step <= 0) return;
    for (double x = x1; x < x2; x += step) {
        double ex = x + dash;
        if (ex > x2) ex = x2;
        gfx_hline(g, x, ex, y, c, a);
    }
}

void gfx_circle(Gfx *g, double cx, double cy, double r, Color c, double a) {
    if (r <= 0 || a <= 0) return;
    {
        const double v[3] = {cx, cy, r};
        if (rec_prim(g, 6, c, a, v, 3, cx - r, cy - r, cx + r, cy + r)) return;
    }
    int x0 = (int)floor(cx - r - 1), x1 = (int)ceil(cx + r + 1);
    int y0 = (int)floor(cy - r - 1), y1 = (int)ceil(cy + r + 1);
    if (x0 < g->clip_x0) x0 = g->clip_x0;
    if (y0 < g->clip_y0) y0 = g->clip_y0;
    if (x1 > g->clip_x1) x1 = g->clip_x1;
    if (y1 > g->clip_y1) y1 = g->clip_y1;
    for (int y = y0; y < y1; y++) {
        double dy = (y + 0.5) - cy;
        uint32_t *row = g->px + (size_t)y * (size_t)g->stride;
        for (int x = x0; x < x1; x++) {
            double dx = (x + 0.5) - cx;
            double d = sqrt(dx * dx + dy * dy) - r;
            if (d >= 0.5) continue;
            double cov = d <= -0.5 ? 1.0 : (0.5 - d);
            row[x] = blend_u32(row[x], c, clamp_alpha(cov * a));
        }
    }
}

void gfx_ring(Gfx *g, double cx, double cy, double r, double width, Color c, double a) {
    if (r <= 0 || width <= 0 || a <= 0) return;
    {
        const double v[4] = {cx, cy, r, width};
        double e = r + width;
        if (rec_prim(g, 7, c, a, v, 4, cx - e, cy - e, cx + e, cy + e)) return;
    }
    double hw = width * 0.5;
    int x0 = (int)floor(cx - r - hw - 1), x1 = (int)ceil(cx + r + hw + 1);
    int y0 = (int)floor(cy - r - hw - 1), y1 = (int)ceil(cy + r + hw + 1);
    if (x0 < g->clip_x0) x0 = g->clip_x0;
    if (y0 < g->clip_y0) y0 = g->clip_y0;
    if (x1 > g->clip_x1) x1 = g->clip_x1;
    if (y1 > g->clip_y1) y1 = g->clip_y1;
    for (int y = y0; y < y1; y++) {
        double dy = (y + 0.5) - cy;
        uint32_t *row = g->px + (size_t)y * (size_t)g->stride;
        for (int x = x0; x < x1; x++) {
            double dx = (x + 0.5) - cx;
            double d = fabs(sqrt(dx * dx + dy * dy) - r) - hw;
            if (d >= 0.5) continue;
            double cov = d <= -0.5 ? 1.0 : (0.5 - d);
            row[x] = blend_u32(row[x], c, clamp_alpha(cov * a));
        }
    }
}

void gfx_arc_round(Gfx *g, double cx, double cy, double r, double width,
                   double a0, double a1, Color c, double a) {
    double sweep = a1 - a0;
    if (sweep <= 0.001 || r <= 0 || width <= 0 || a <= 0) return;
    {
        const double v[6] = {cx, cy, r, width, a0, a1};
        double e = r + width;
        if (rec_prim(g, 8, c, a, v, 6, cx - e, cy - e, cx + e, cy + e)) return;
    }
    double hw = width * 0.5;
    int x0 = (int)floor(cx - r - hw - 1.5), x1 = (int)ceil(cx + r + hw + 1.5);
    int y0 = (int)floor(cy - r - hw - 1.5), y1 = (int)ceil(cy + r + hw + 1.5);
    if (x0 < g->clip_x0) x0 = g->clip_x0;
    if (y0 < g->clip_y0) y0 = g->clip_y0;
    if (x1 > g->clip_x1) x1 = g->clip_x1;
    if (y1 > g->clip_y1) y1 = g->clip_y1;

    double sx0 = cx + cos(a0) * r, sy0 = cy + sin(a0) * r;
    double sx1 = cx + cos(a1) * r, sy1 = cy + sin(a1) * r;
    double r_in_sq = (r - hw - 1.5) > 0 ? (r - hw - 1.5) * (r - hw - 1.5) : 0.0;
    double r_out_sq = (r + hw + 1.5) * (r + hw + 1.5);

    for (int y = y0; y < y1; y++) {
        double dy = (y + 0.5) - cy;
        double dy2 = dy * dy;
        uint32_t *row = g->px + (size_t)y * (size_t)g->stride;
        for (int x = x0; x < x1; x++) {
            double dx = (x + 0.5) - cx;
            double d2 = dx * dx + dy2;
            if (d2 < r_in_sq || d2 > r_out_sq) continue;
            double ang = atan2(dy, dx);
            double rel = ang - a0;
            while (rel < 0.0) rel += 2.0 * M_PI;
            while (rel >= 2.0 * M_PI) rel -= 2.0 * M_PI;
            double dist;
            if (rel <= sweep) {
                dist = fabs(sqrt(d2) - r) - hw;
            } else {
                double ex0 = (x + 0.5) - sx0, ey0 = (y + 0.5) - sy0;
                double ex1 = (x + 0.5) - sx1, ey1 = (y + 0.5) - sy1;
                double e0 = ex0 * ex0 + ey0 * ey0;
                double e1 = ex1 * ex1 + ey1 * ey1;
                dist = sqrt(e0 < e1 ? e0 : e1) - hw;
            }
            if (dist >= 0.5) continue;
            double cov = dist <= -0.5 ? 1.0 : (0.5 - dist);
            row[x] = blend_u32(row[x], c, clamp_alpha(cov * a));
        }
    }
}

void gfx_line(Gfx *g, double x0, double y0, double x1, double y1, double width, Color c, double a) {
    if (width <= 0 || a <= 0) return;
    {
        const double v[5] = {x0, y0, x1, y1, width};
        double e = width;
        if (rec_prim(g, 9, c, a, v, 5, fmin(x0, x1) - e, fmin(y0, y1) - e, fmax(x0, x1) + e, fmax(y0, y1) + e)) return;
    }
    double hw = width * 0.5;
    double pad = hw + 1.5;
    int bx0 = (int)floor(fmin(x0, x1) - pad), bx1 = (int)ceil(fmax(x0, x1) + pad);
    int by0 = (int)floor(fmin(y0, y1) - pad), by1 = (int)ceil(fmax(y0, y1) + pad);
    if (bx0 < g->clip_x0) bx0 = g->clip_x0;
    if (by0 < g->clip_y0) by0 = g->clip_y0;
    if (bx1 > g->clip_x1) bx1 = g->clip_x1;
    if (by1 > g->clip_y1) by1 = g->clip_y1;
    if (bx0 >= bx1 || by0 >= by1) return;

    double vx = x1 - x0, vy = y1 - y0;
    double len2 = vx * vx + vy * vy;
    double inv_len2 = len2 > 1e-9 ? 1.0 / len2 : 0.0;
    const double far2 = (hw + 0.5) * (hw + 0.5);

    for (int y = by0; y < by1; y++) {
        double py = y + 0.5;
        uint32_t *row = g->px + (size_t)y * (size_t)g->stride;
        for (int x = bx0; x < bx1; x++) {
            double px = x + 0.5;
            double wx = px - x0, wy = py - y0;
            double t = (wx * vx + wy * vy) * inv_len2;
            if (t < 0.0) t = 0.0;
            else if (t > 1.0) t = 1.0;
            double dx = wx - t * vx, dy = wy - t * vy;
            double d2 = dx * dx + dy * dy;
            if (d2 >= far2) continue;
            double dist = sqrt(d2) - hw;
            if (dist >= 0.5) continue;
            double cov = dist <= -0.5 ? 1.0 : (0.5 - dist);
            row[x] = blend_u32(row[x], c, clamp_alpha(cov * a));
        }
    }
}

void gfx_polyline(Gfx *g, const double *xs, const double *ys, int n, double width, bool dashed, Color c, double a) {
    if (n < 2) return;
    if (g->rec) {
        double bx0 = xs[0], bx1 = xs[0], by0 = ys[0], by1 = ys[0];
        for (int i = 1; i < n; i++) {
            if (xs[i] < bx0) bx0 = xs[i];
            if (xs[i] > bx1) bx1 = xs[i];
            if (ys[i] < by0) by0 = ys[i];
            if (ys[i] > by1) by1 = ys[i];
        }
        const double v[3] = {width, dashed ? 1.0 : 0.0, (double)n};
        rec_prim(g, 10, c, a, v, 3, bx0 - width, by0 - width, bx1 + width, by1 + width);
        rec_prim(g, 11, c, a, xs, n, bx0, by0, bx0, by0);
        rec_prim(g, 12, c, a, ys, n, bx0, by0, bx0, by0);
        return;
    }
    if (g->play) {
        double bx0 = xs[0], bx1 = xs[0], by0 = ys[0], by1 = ys[0];
        for (int i = 1; i < n; i++) {
            if (xs[i] < bx0) bx0 = xs[i];
            if (xs[i] > bx1) bx1 = xs[i];
            if (ys[i] < by0) by0 = ys[i];
            if (ys[i] > by1) by1 = ys[i];
        }
        if (rec_prim(g, 10, c, a, NULL, 0, bx0 - width, by0 - width, bx1 + width, by1 + width)) return;
    }
    if (!dashed) {
        for (int i = 0; i + 1 < n; i++) {
            gfx_line(g, xs[i], ys[i], xs[i + 1], ys[i + 1], width, c, a);
        }
        return;
    }
    const double dash_on = 4.0, dash_off = 3.0;
    double phase = 0.0;
    bool drawing = true;
    for (int i = 0; i + 1 < n; i++) {
        double x0 = xs[i], y0 = ys[i], x1 = xs[i + 1], y1 = ys[i + 1];
        double dx = x1 - x0, dy = y1 - y0;
        double seg = sqrt(dx * dx + dy * dy);
        if (seg < 1e-6) continue;
        double pos = 0.0;
        while (pos < seg) {
            double lim = drawing ? dash_on : dash_off;
            double rem = lim - phase;
            double take = (pos + rem < seg) ? rem : (seg - pos);
            if (drawing && take > 0.1) {
                double t0 = pos / seg, t1 = (pos + take) / seg;
                gfx_line(g, x0 + dx * t0, y0 + dy * t0, x0 + dx * t1, y0 + dy * t1, width, c, a);
            }
            pos += take;
            phase += take;
            if (phase >= lim - 1e-6) {
                phase = 0.0;
                drawing = !drawing;
            }
        }
    }
}

void gfx_area_grad(Gfx *g, const double *xs, const double *ys, int n,
                   double top_y, double base_y, Color c, double top_a, double bot_a) {
    if (n < 2 || base_y <= top_y) return;
    if (g->rec) {
        double by0 = base_y;
        for (int i = 0; i < n; i++) if (ys[i] < by0) by0 = ys[i];
        const double v[5] = {top_y, base_y, top_a, bot_a, (double)n};
        rec_prim(g, 13, c, 1.0, v, 5, xs[0], by0, xs[n - 1], base_y);
        rec_prim(g, 14, c, 1.0, xs, n, xs[0], by0, xs[0], by0);
        rec_prim(g, 15, c, 1.0, ys, n, xs[0], by0, xs[0], by0);
        return;
    }
    int ix0 = (int)ceil(xs[0]);
    int ix1 = (int)floor(xs[n - 1]);
    if (ix0 < g->clip_x0) ix0 = g->clip_x0;
    if (ix1 >= g->clip_x1) ix1 = g->clip_x1 - 1;
    int iy_bot = (int)floor(base_y);
    if (iy_bot > g->clip_y1) iy_bot = g->clip_y1;
    if (ix0 > ix1 || iy_bot <= g->clip_y0) return;

    /* Curve height per column first, then fill row by row: each row has one alpha,
       so the flat chart background turns most pixels into a cached blend */
    enum { MAXC = 4096 };
    static double ycur[MAXC];
    if (ix1 - ix0 + 1 > MAXC) ix1 = ix0 + MAXC - 1;
    int ncol = ix1 - ix0 + 1;
    int j = 0, row_min = iy_bot;
    for (int k = 0; k < ncol; k++) {
        double x = ix0 + k + 0.5;
        while (j + 1 < n - 1 && xs[j + 1] < x) j++;
        if (x < xs[j] || x > xs[j + 1]) { ycur[k] = NAN; continue; }
        double dx = xs[j + 1] - xs[j];
        double t = dx > 1e-6 ? (x - xs[j]) / dx : 0.0;
        ycur[k] = ys[j] + t * (ys[j + 1] - ys[j]);
        int st = (int)floor(ycur[k]);
        if (st < row_min) row_min = st;
    }
    if (row_min < g->clip_y0) row_min = g->clip_y0;

    double span = base_y - top_y;
    for (int iy = row_min; iy < iy_bot; iy++) {
        double frac = (iy - top_y) / span;
        if (frac < 0.0) frac = 0.0;
        if (frac > 1.0) frac = 1.0;
        double aa = top_a + (bot_a - top_a) * frac;
        uint8_t sa = clamp_alpha(aa);
        uint32_t *row = g->px + (size_t)iy * (size_t)g->stride;
        uint32_t last_in = 0, last_out = sa ? blend_u32(0, c, sa) : 0;
        for (int k = 0; k < ncol; k++) {
            double yc = ycur[k];
            if (!(yc == yc)) continue;              /* NaN: column outside the curve */
            int st = (int)floor(yc);
            if (iy < st) continue;
            uint32_t *p = &row[ix0 + k];
            if ((double)iy < yc) {                  /* anti-aliased top pixel */
                uint8_t ea = clamp_alpha(aa * (1.0 - (yc - iy)));
                if (ea) *p = blend_u32(*p, c, ea);
            } else if (sa) {
                uint32_t d = *p;
                if (d != last_in) { last_in = d; last_out = blend_u32(d, c, sa); }
                *p = last_out;
            }
        }
    }
}

/* ---------------- Compact Pre-Baked FreeType Glyph Atlas (FreeType unloaded after startup!) ---------------- */

typedef struct {
    uint32_t cp;
    int16_t left, top, adv;
    uint16_t w, h;
    uint32_t off;
} GlyphEntry;

typedef struct {
    int ascent;
    int height;
    int count;
    GlyphEntry *glyphs;
    uint8_t *alpha;
    size_t alpha_len;
} BakedFont;

static BakedFont g_fonts[F_COUNT];
static bool g_fonts_ready = false;

static const uint32_t EXTRA_CPS[] = {
    0x00B0, /* ° */ 0x00B7, /* · */ 0x2014, /* — */ 0x2026, /* … */
    0x2191, /* ↑ */ 0x2193, /* ↓ */ 0x25A0, /* ■ */ 0x25B2, /* ▲ */
    0x00C1, 0x00C0, 0x00C2, 0x00C3, 0x00C9, 0x00CA, 0x00CD, 0x00D3, 0x00D4, 0x00D5, 0x00DA, 0x00C7,
    0x00E1, 0x00E0, 0x00E2, 0x00E3, 0x00E9, 0x00EA, 0x00ED, 0x00F3, 0x00F4, 0x00F5, 0x00FA, 0x00E7
};

static const char *find_font_file(const char *const *candidates) {
    for (int i = 0; candidates[i]; i++) {
        if (access(candidates[i], R_OK) == 0) return candidates[i];
    }
    return NULL;
}

/* Fonts not at a known path (Fedora keeps one folder per package, other distros move them
   too): ask fontconfig, loaded only for this and unloaded right after. A family is taken only
   when fontconfig really has it, so the look stays the same wherever Liberation or DejaVu
   exist; the generic sans-serif or monospace is the last resort. */
typedef struct { char path[PATH_MAX]; int index; } FontFile;

static bool fc_lookup(const char *const *patterns, FontFile *out) {
    void *dl = dlopen("libfontconfig.so.1", RTLD_LAZY);
    if (!dl) return false;
    void *(*init)(void) = (void *(*)(void))dlsym(dl, "FcInitLoadConfigAndFonts");
    void *(*parse)(const unsigned char *) = (void *(*)(const unsigned char *))dlsym(dl, "FcNameParse");
    int (*subst)(void *, void *, int) = (int (*)(void *, void *, int))dlsym(dl, "FcConfigSubstitute");
    void (*defsub)(void *) = (void (*)(void *))dlsym(dl, "FcDefaultSubstitute");
    void *(*match)(void *, void *, int *) = (void *(*)(void *, void *, int *))dlsym(dl, "FcFontMatch");
    int (*gets)(const void *, const char *, int, unsigned char **) =
        (int (*)(const void *, const char *, int, unsigned char **))dlsym(dl, "FcPatternGetString");
    int (*geti)(const void *, const char *, int, int *) =
        (int (*)(const void *, const char *, int, int *))dlsym(dl, "FcPatternGetInteger");
    void (*pdestroy)(void *) = (void (*)(void *))dlsym(dl, "FcPatternDestroy");
    void (*cdestroy)(void *) = (void (*)(void *))dlsym(dl, "FcConfigDestroy");
    bool found = false;
    void *cfg = (init && parse && subst && defsub && match && gets && geti && pdestroy && cdestroy) ? init() : NULL;
    for (int i = 0; cfg && patterns[i] && !found; i++) {
        void *pat = parse((const unsigned char *)patterns[i]);
        if (!pat) continue;
        subst(cfg, pat, 0);   /* FcMatchPattern */
        defsub(pat);
        int res = 0;
        void *m = match(cfg, pat, &res);
        unsigned char *file = NULL, *fam = NULL;
        bool generic = strchr(patterns[i], ':') == patterns[i] || !strncmp(patterns[i], "sans-serif", 10) ||
                       !strncmp(patterns[i], "monospace", 9);
        if (m && gets(m, "file", 0, &file) == 0 && file && access((const char *)file, R_OK) == 0) {
            /* the family asked for (pattern before ':') must be the one found */
            char asked[64];
            snprintf(asked, sizeof asked, "%s", patterns[i]);
            char *c = strchr(asked, ':');
            if (c) *c = 0;
            bool same = generic;
            for (int k = 0; !same && gets(m, "family", k, &fam) == 0 && fam; k++)
                same = strcasecmp((const char *)fam, asked) == 0;
            if (same) {
                snprintf(out->path, sizeof out->path, "%s", (const char *)file);
                out->index = 0;
                if (geti(m, "index", 0, &out->index) != 0) out->index = 0;
                found = true;
            }
        }
        if (m) pdestroy(m);
        pdestroy(pat);
    }
    if (cfg) cdestroy(cfg);
    dlclose(dl);
    return found;
}

static char g_font_error[512];

const char *gfx_fonts_error(void) {
    return g_font_error[0] ? g_font_error : NULL;
}

static int cmp_glyph(const void *a, const void *b) {
    uint32_t ca = ((const GlyphEntry *)a)->cp;
    uint32_t cb = ((const GlyphEntry *)b)->cp;
    return (ca > cb) - (ca < cb);
}

static const GlyphEntry *find_glyph(const BakedFont *bf, uint32_t cp) {
    int lo = 0, hi = bf->count - 1;
    while (lo <= hi) {
        int mid = (lo + hi) >> 1;
        uint32_t c = bf->glyphs[mid].cp;
        if (c == cp) return &bf->glyphs[mid];
        if (c < cp) lo = mid + 1; else hi = mid - 1;
    }
    return NULL;
}

typedef FT_Error (*fn_FT_Init_FreeType)(FT_Library *);
typedef FT_Error (*fn_FT_Done_FreeType)(FT_Library);
typedef FT_Error (*fn_FT_New_Face)(FT_Library, const char *, FT_Long, FT_Face *);
typedef FT_Error (*fn_FT_Done_Face)(FT_Face);
typedef FT_Error (*fn_FT_Set_Pixel_Sizes)(FT_Face, FT_UInt, FT_UInt);
typedef FT_Error (*fn_FT_Load_Char)(FT_Face, FT_ULong, FT_Int32);

void gfx_fonts_init(void) {
    if (g_fonts_ready) return;
    g_fonts_ready = true;

    void *dl = dlopen("libfreetype.so.6", RTLD_LAZY);
    if (!dl) dl = dlopen("libfreetype.so", RTLD_LAZY);
    if (!dl) {
        snprintf(g_font_error, sizeof g_font_error, "libfreetype.so.6 not found, install freetype");
        return;
    }

    fn_FT_Init_FreeType p_init = (fn_FT_Init_FreeType)dlsym(dl, "FT_Init_FreeType");
    fn_FT_Done_FreeType p_done = (fn_FT_Done_FreeType)dlsym(dl, "FT_Done_FreeType");
    fn_FT_New_Face p_face = (fn_FT_New_Face)dlsym(dl, "FT_New_Face");
    fn_FT_Done_Face p_done_face = (fn_FT_Done_Face)dlsym(dl, "FT_Done_Face");
    fn_FT_Set_Pixel_Sizes p_size = (fn_FT_Set_Pixel_Sizes)dlsym(dl, "FT_Set_Pixel_Sizes");
    fn_FT_Load_Char p_load = (fn_FT_Load_Char)dlsym(dl, "FT_Load_Char");
    if (!p_init || !p_done || !p_face || !p_done_face || !p_size || !p_load) {
        dlclose(dl);
        return;
    }

    FT_Library ft = NULL;
    if (p_init(&ft) != 0) { dlclose(dl); return; }

    static const char *const SANS_REG[] = {
        "/usr/share/fonts/liberation/LiberationSans-Regular.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
        "/usr/share/fonts/Adwaita/AdwaitaSans-Regular.ttf",
        "/usr/share/fonts/TTF/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        NULL
    };
    static const char *const SANS_BOLD[] = {
        "/usr/share/fonts/liberation/LiberationSans-Bold.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf",
        "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
        "/usr/share/fonts/Adwaita/AdwaitaSans-Regular.ttf",
        NULL
    };
    static const char *const MONO_REG[] = {
        "/usr/share/fonts/liberation/LiberationMono-Regular.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationMono-Regular.ttf",
        "/usr/share/fonts/Adwaita/AdwaitaMono-Regular.ttf",
        "/usr/share/fonts/TTF/DejaVuSansMono.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
        NULL
    };
    static const char *const MONO_BOLD[] = {
        "/usr/share/fonts/liberation/LiberationMono-Bold.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationMono-Bold.ttf",
        "/usr/share/fonts/Adwaita/AdwaitaMono-Bold.ttf",
        "/usr/share/fonts/TTF/DejaVuSansMono-Bold.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSansMono-Bold.ttf",
        NULL
    };

    static const char *const FC_PATTERNS[4][5] = {
        {"Liberation Sans:regular", "DejaVu Sans:regular", "Adwaita Sans:regular", "sans-serif:regular", NULL},
        {"Liberation Sans:bold", "DejaVu Sans:bold", "Adwaita Sans:bold", "sans-serif:bold", NULL},
        {"Liberation Mono:regular", "DejaVu Sans Mono:regular", "Adwaita Mono:regular", "monospace:regular", NULL},
        {"Liberation Mono:bold", "DejaVu Sans Mono:bold", "Adwaita Mono:bold", "monospace:bold", NULL}
    };
    const char *const *LISTS[4] = {SANS_REG, SANS_BOLD, MONO_REG, MONO_BOLD};
    FT_Face faces[4] = {NULL, NULL, NULL, NULL};
    for (int i = 0; i < 4; i++) {
        const char *known = find_font_file(LISTS[i]);
        if (known) p_face(ft, known, 0, &faces[i]);
        if (faces[i]) continue;
        FontFile ff;
        if (fc_lookup(FC_PATTERNS[i], &ff)) p_face(ft, ff.path, ff.index, &faces[i]);
    }
    /* Fallbacks if any face missing */
    for (int i = 0; i < 4; i++) {
        if (!faces[i]) faces[i] = faces[0] ? faces[0] : faces[1] ? faces[1] : faces[2] ? faces[2] : faces[3];
    }
    if (!faces[0]) {
        snprintf(g_font_error, sizeof g_font_error,
                 "no usable font found (tried Liberation Sans, DejaVu Sans, Adwaita Sans at the usual "
                 "paths and through fontconfig); install liberation-fonts or dejavu-sans-fonts");
        p_done(ft);
        dlclose(dl);
        return;
    }

    static const struct { int face_idx; int px; bool nums_only; } SPECS[F_COUNT] = {
        {1, 11, false}, /* F_MICRO */
        {2, 11, false}, /* F_MICRO_MONO */
        {1, 13, false}, /* F_TITLE */
        {2, 12, false}, /* F_SUB */
        {0, 14, false}, /* F_BODY */
        {1, 14, false}, /* F_BODY_B */
        {2, 13, false}, /* F_MONO */
        {3, 14, false}, /* F_MONO_B */
        {1, 20, false}, /* F_MED_NUM */
        {1, 30, true},  /* F_BIG_NUM */
        {1, 40, true},  /* F_HERO_NUM */
        {1, 56, true},  /* F_GIANT_NUM */
        {1, 34, true},  /* F_DIAL_NUM */
        {1, 46, true}   /* F_DIAL_BIG */
    };

    static const char *NUM_SET = " 0123456789.%,-+/°CFGHLMNOSTRWabceghikmnpstuwz";

    for (int f = 0; f < F_COUNT; f++) {
        FT_Face fc = faces[SPECS[f].face_idx];
        if (!fc) continue;
        p_size(fc, 0, (FT_UInt)SPECS[f].px);
        BakedFont *bf = &g_fonts[f];
        bf->ascent = (int)(fc->size->metrics.ascender >> 6);
        bf->height = (int)(fc->size->metrics.height >> 6);
        if (bf->ascent <= 0) bf->ascent = SPECS[f].px;

        uint32_t cps[160];
        int ncp = 0;
        if (SPECS[f].nums_only) {
            for (const char *s = NUM_SET; *s && ncp < 150; s++) {
                uint8_t u = (uint8_t)*s;
                if (u < 0x80) cps[ncp++] = u;
            }
            cps[ncp++] = 0x00B0; /* ° */
            cps[ncp++] = 0x2014; /* — */
        } else {
            for (uint32_t c = 0x20; c <= 0x7E; c++) cps[ncp++] = c;
            for (size_t k = 0; k < sizeof(EXTRA_CPS)/sizeof(EXTRA_CPS[0]); k++) cps[ncp++] = EXTRA_CPS[k];
        }

        /* First pass: compute exact alpha buffer size */
        size_t total_bytes = 0;
        for (int i = 0; i < ncp; i++) {
            if (p_load(fc, cps[i], FT_LOAD_RENDER) == 0) {
                FT_Bitmap *bm = &fc->glyph->bitmap;
                total_bytes += (size_t)bm->width * (size_t)bm->rows;
            }
        }
        bf->glyphs = calloc((size_t)ncp, sizeof(GlyphEntry));
        bf->alpha = malloc(total_bytes > 0 ? total_bytes : 1);
        bf->alpha_len = total_bytes;
        if (!bf->glyphs || !bf->alpha) {
            free(bf->glyphs); free(bf->alpha);
            bf->glyphs = NULL; bf->alpha = NULL;
            bf->count = 0;          /* this size draws nothing instead of crashing */
            continue;
        }
        size_t off = 0;
        int out_n = 0;
        for (int i = 0; i < ncp; i++) {
            if (p_load(fc, cps[i], FT_LOAD_RENDER) != 0) continue;
            FT_GlyphSlot gs = fc->glyph;
            FT_Bitmap *bm = &gs->bitmap;
            GlyphEntry *ge = &bf->glyphs[out_n++];
            ge->cp = cps[i];
            ge->left = (int16_t)gs->bitmap_left;
            ge->top = (int16_t)gs->bitmap_top;
            ge->adv = (int16_t)(gs->advance.x >> 6);
            ge->w = (uint16_t)bm->width;
            ge->h = (uint16_t)bm->rows;
            ge->off = (uint32_t)off;
            for (unsigned r = 0; r < bm->rows; r++) {
                memcpy(bf->alpha + off, bm->buffer + (size_t)r * (size_t)abs(bm->pitch), bm->width);
                off += bm->width;
            }
        }
        bf->count = out_n;
        qsort(bf->glyphs, (size_t)bf->count, sizeof(GlyphEntry), cmp_glyph);
    }

    /* Immediately free FreeType & unload libfreetype.so.6 so 0 KiB stays resident! */
    FT_Face done_set[4] = {NULL};
    for (int i = 0; i < 4; i++) {
        if (!faces[i]) continue;
        bool seen = false;
        for (int j = 0; j < i; j++) if (done_set[j] == faces[i]) seen = true;
        if (!seen) { p_done_face(faces[i]); done_set[i] = faces[i]; }
    }
    p_done(ft);
    dlclose(dl);
}

/* Keep the atlas in RAM (best effort, within RLIMIT_MEMLOCK) so text still draws without
   a page fault when the machine is short of memory and swapping */
void gfx_fonts_lock(void) {
    for (int i = 0; i < F_COUNT; i++) {
        if (g_fonts[i].alpha) (void)mlock(g_fonts[i].alpha, g_fonts[i].alpha_len ? g_fonts[i].alpha_len : 1);
        if (g_fonts[i].glyphs) (void)mlock(g_fonts[i].glyphs, (size_t)g_fonts[i].count * sizeof(GlyphEntry));
    }
}

void gfx_fonts_free(void) {
    for (int i = 0; i < F_COUNT; i++) {
        free(g_fonts[i].glyphs);
        free(g_fonts[i].alpha);
        g_fonts[i].glyphs = NULL;
        g_fonts[i].alpha = NULL;
        g_fonts[i].count = 0;
    }
    g_fonts_ready = false;
}

static uint32_t next_utf8(const char **ps) {
    const unsigned char *s = (const unsigned char *)*ps;
    if (!*s) return 0;
    uint32_t cp;
    if (s[0] < 0x80) { cp = s[0]; *ps += 1; }
    else if ((s[0] & 0xE0) == 0xC0 && s[1]) { cp = ((s[0] & 0x1Fu) << 6) | (s[1] & 0x3Fu); *ps += 2; }
    else if ((s[0] & 0xF0) == 0xE0 && s[1] && s[2]) { cp = ((s[0] & 0x0Fu) << 12) | ((s[1] & 0x3Fu) << 6) | (s[2] & 0x3Fu); *ps += 3; }
    else if ((s[0] & 0xF8) == 0xF0 && s[1] && s[2] && s[3]) { cp = ((s[0] & 0x07u) << 18) | ((s[1] & 0x3Fu) << 12) | ((s[2] & 0x3Fu) << 6) | (s[3] & 0x3Fu); *ps += 4; }
    else { cp = '?'; *ps += 1; }
    return cp;
}

double gfx_text_width(int fidx, const char *utf8) {
    if (!utf8 || !*utf8 || fidx < 0 || fidx >= F_COUNT) return 0;
    const BakedFont *bf = &g_fonts[fidx];
    if (!bf->count) return 0;
    int w = 0;
    const char *p = utf8;
    while (*p) {
        uint32_t cp = next_utf8(&p);
        const GlyphEntry *ge = find_glyph(bf, cp);
        if (!ge) ge = find_glyph(bf, '?');
        if (ge) w += ge->adv;
    }
    return (double)w;
}

static void blit_glyph(Gfx *g, const BakedFont *bf, const GlyphEntry *ge, int pen_x, int base_y, Color c, double a) {
    if (!ge || !ge->w || !ge->h) return;
    int gx0 = pen_x + ge->left;
    int gy0 = base_y - ge->top;
    const uint8_t *src = bf->alpha + ge->off;
    uint32_t alpha_scale = (uint32_t)(fmax(0.0, fmin(1.0, a)) * 256.0 + 0.5);
    for (int r = 0; r < ge->h; r++) {
        int yy = gy0 + r;
        if (yy < g->clip_y0 || yy >= g->clip_y1) continue;
        uint32_t *row = g->px + (size_t)yy * (size_t)g->stride;
        const uint8_t *srow = src + (size_t)r * (size_t)ge->w;
        for (int col = 0; col < ge->w; col++) {
            uint8_t ga = srow[col];
            if (!ga) continue;
            int xx = gx0 + col;
            if (xx < g->clip_x0 || xx >= g->clip_x1) continue;
            uint8_t sa = (uint8_t)((ga * alpha_scale) >> 8);
            if (sa) row[xx] = blend_u32(row[xx], c, sa);
        }
    }
}

double gfx_text(Gfx *g, int fidx, Color c, double a,
                double x, double y, double max_w, int align, const char *utf8) {
    if (!utf8 || !*utf8 || fidx < 0 || fidx >= F_COUNT || a <= 0) return 0;
    const BakedFont *bf = &g_fonts[fidx];
    if (!bf->count) return 0;

    uint32_t cps[256];
    int n = 0;
    const char *p = utf8;
    while (*p && n < 255) cps[n++] = next_utf8(&p);

    int total_w = 0;
    for (int i = 0; i < n; i++) {
        const GlyphEntry *ge = find_glyph(bf, cps[i]);
        if (!ge) ge = find_glyph(bf, '?');
        if (ge) total_w += ge->adv;
    }

    bool ellip = false;
    int draw_n = n;
    if (max_w > 0 && total_w > (int)max_w) {
        const GlyphEntry *dot = find_glyph(bf, '.');
        int ell_w = dot ? dot->adv * 3 : 12;
        int lim = (int)max_w - ell_w;
        int cur = 0;
        draw_n = 0;
        for (int i = 0; i < n; i++) {
            const GlyphEntry *ge = find_glyph(bf, cps[i]);
            if (!ge) ge = find_glyph(bf, '?');
            int adv = ge ? ge->adv : 0;
            if (cur + adv > lim) break;
            cur += adv;
            draw_n++;
        }
        total_w = cur + ell_w;
        ellip = true;
    }

    int pen_x = (int)floor(x);
    if (align == 1) pen_x = max_w > 0 ? (int)floor(x + (max_w - total_w) * 0.5) : (int)floor(x - total_w * 0.5);
    else if (align == 2) pen_x = max_w > 0 ? (int)floor(x + max_w - total_w) : (int)floor(x - total_w);

    int base_y = (int)floor(y) + bf->ascent;
    if (g->rec) {
        uint64_t sh = 0;
        for (const unsigned char *q = (const unsigned char *)utf8; *q; q++) sh = sh * 1099511628211ULL + *q + 1;
        double shd;
        memcpy(&shd, &sh, sizeof(shd));
        const double v[6] = {(double)fidx, x, y, max_w, (double)align, shd};
        rec_prim(g, 16, c, a, v, 6, pen_x, floor(y), pen_x + total_w, floor(y) + bf->height);
        return (double)total_w;
    }
    /* Whole string outside the clip: nothing to draw */
    if (pen_x - 8 >= g->clip_x1 || pen_x + total_w + 8 <= g->clip_x0 ||
        (int)floor(y) - 8 >= g->clip_y1 || (int)floor(y) + bf->height + 8 <= g->clip_y0)
        return (double)total_w;
    for (int i = 0; i < draw_n; i++) {
        const GlyphEntry *ge = find_glyph(bf, cps[i]);
        if (!ge) ge = find_glyph(bf, '?');
        if (ge) {
            blit_glyph(g, bf, ge, pen_x, base_y, c, a);
            pen_x += ge->adv;
        }
    }
    if (ellip) {
        const GlyphEntry *dot = find_glyph(bf, '.');
        if (dot) {
            for (int k = 0; k < 3; k++) {
                blit_glyph(g, bf, dot, pen_x, base_y, c, a);
                pen_x += dot->adv;
            }
        }
    }
    return (double)total_w;
}

bool gfx_write_ppm(const Gfx *g, const char *path) {
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    fprintf(f, "P6\n%d %d\n255\n", g->w, g->h);
    uint8_t *row = malloc((size_t)g->w * 3);
    if (!row) { fclose(f); return false; }
    for (int y = 0; y < g->h; y++) {
        const uint32_t *src = g->px + (size_t)y * (size_t)g->stride;
        for (int x = 0; x < g->w; x++) {
            uint32_t p = src[x];
            row[x * 3 + 0] = (uint8_t)((p >> 16) & 0xFF);
            row[x * 3 + 1] = (uint8_t)((p >> 8) & 0xFF);
            row[x * 3 + 2] = (uint8_t)(p & 0xFF);
        }
        fwrite(row, 1, (size_t)g->w * 3, f);
    }
    free(row);
    fclose(f);
    return true;
}

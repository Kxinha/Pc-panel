#include "icon.h"

#include <math.h>
#include <string.h>
#include "icons.h"

static unsigned char buf[ICON_SIZES][48 * 48 * 4];
static struct {
    int valid, level;
    char badge;
    int pulse_q;
} cache[ICON_SIZES];

/* Alert colors of the static icons: amber, orange, red */
static const unsigned char LV[4][3] = {{56, 189, 248}, {245, 158, 11}, {249, 115, 22}, {239, 68, 68}};

/* 5x7 letters, one byte per row, bit 4 = left column */
static const struct { char c; unsigned char rows[7]; } GLYPH[] = {
    {'C', {0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E}},
    {'R', {0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11}},
    {'V', {0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04}},
    {'G', {0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F}},
    {'D', {0x1E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x1E}},
    {'!', {0x04, 0x04, 0x04, 0x04, 0x04, 0x00, 0x04}},
};

int icon_count(void) { return ICON_SIZES; }
int icon_size(int i) { return ICON_SIZE[i]; }

/* Paints color (r,g,b) with coverage a (0..1) over pixel p, straight alpha */
static void over(unsigned char *p, double r, double g, double b, double a)
{
    if (a <= 0) return;
    if (a > 1) a = 1;
    double da = p[0] / 255.0, oa = a + da * (1 - a);
    if (oa <= 0) return;
    double k = da * (1 - a);
    p[1] = (unsigned char)lround((r * a + p[1] * k) / oa);
    p[2] = (unsigned char)lround((g * a + p[2] * k) / oa);
    p[3] = (unsigned char)lround((b * a + p[3] * k) / oa);
    p[0] = (unsigned char)lround(oa * 255);
}

/* Signed distance from (x,y) to the rim of a rounded square centered in an s x s icon */
static double rim_dist(double x, double y, double s)
{
    double half = s * (29.5 / 64.0), rad = s * (15.0 / 64.0), c = s / 2;
    double qx = fabs(x - c) - (half - rad), qy = fabs(y - c) - (half - rad);
    double ox = qx > 0 ? qx : 0, oy = qy > 0 ? qy : 0;
    double in = (qx > qy ? qx : qy);
    return sqrt(ox * ox + oy * oy) + (in < 0 ? in : 0) - rad;
}

const unsigned char *icon_frame(int i, int level, char badge, double pulse)
{
    int s = ICON_SIZE[i];
    unsigned char *px = buf[i];
    if (level < 0) level = 0;
    if (level > 3) level = 3;
    if (pulse < 0) pulse = 0;
    if (pulse > 1) pulse = 1;
    int pq = level > 0 ? (int)lround(pulse * 1000.0) : 0;
    char bkey = level > 0 ? badge : 0;
    if (cache[i].valid && cache[i].level == level && cache[i].badge == bkey && cache[i].pulse_q == pq)
        return px;
    memcpy(px, ICON_PX[level][i], (size_t)s * s * 4);
    cache[i].valid = 1;
    cache[i].level = level;
    cache[i].badge = bkey;
    cache[i].pulse_q = pq;
    if (level == 0) return px;
    const double r = LV[level][0], g = LV[level][1], b = LV[level][2];

    /* Pulse: the dark face takes on the alert color and a glow runs along the rim */
    if (pulse > 0) {
        double tint = pulse * (level == 3 ? 0.55 : level == 2 ? 0.40 : 0.28);
        double w = s <= 22 ? 1.3 : s / 22.0 * 1.2;
        for (int y = 0; y < s; y++)
            for (int x = 0; x < s; x++) {
                unsigned char *p = px + ((size_t)y * s + x) * 4;
                double lum = 0.3 * p[1] + 0.59 * p[2] + 0.11 * p[3];
                if (p[0] > 0 && lum < 70) over(p, r, g, b, tint * (1 - lum / 70.0) * (p[0] / 255.0));
                double d = fabs(rim_dist(x + 0.5, y + 0.5, s));
                if (d < w + 1) over(p, r, g, b, pulse * (d <= w ? 1 : w + 1 - d) * 0.95);
            }
    }

    /* Badge: which part is in trouble. Below 22 px a letter would be a smudge. */
    if (!badge || s < 22) return px;
    const unsigned char *rows = NULL;
    for (size_t k = 0; k < sizeof GLYPH / sizeof *GLYPH; k++)
        if (GLYPH[k].c == badge) rows = GLYPH[k].rows;
    if (!rows) return px;
    double rad = s * 0.25, cx = s - rad - 0.2, cy = s - rad - 0.2;
    int sc = rad * 2 * 0.62 / 7 >= 2 ? 2 : 1;
    int x0 = (int)floor(cx - rad - 2.0), y0 = (int)floor(cy - rad - 2.0);
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    for (int y = y0; y < s; y++)
        for (int x = x0; x < s; x++) {
            double d = hypot(x + 0.5 - cx, y + 0.5 - cy);
            if (d > rad + 1.2) continue;
            unsigned char *p = px + ((size_t)y * s + x) * 4;
            over(p, 10, 13, 21, rad + 1.2 - d);          /* dark ring keeps it apart from the face */
            over(p, r, g, b, rad + 0.5 - d);
        }
    int gw = 5 * sc, gh = 7 * sc;
    int ox = (int)lround(cx - gw / 2.0), oy = (int)lround(cy - gh / 2.0);
    for (int ry = 0; ry < 7; ry++)
        for (int rx = 0; rx < 5; rx++)
            if (rows[ry] & (0x10 >> rx))
                for (int dy = 0; dy < sc; dy++)
                    for (int dx = 0; dx < sc; dx++) {
                        int x = ox + rx * sc + dx, y = oy + ry * sc + dy;
                        if (x >= 0 && y >= 0 && x < s && y < s) over(px + ((size_t)y * s + x) * 4, 255, 255, 255, 1);
                    }
    return px;
}

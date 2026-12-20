#ifndef PC_PANEL_GFX_H
#define PC_PANEL_GFX_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint8_t r, g, b;
} Color;

static inline Color rgb_hex(uint32_t hex) {
    return (Color){ (uint8_t)((hex >> 16) & 0xFF), (uint8_t)((hex >> 8) & 0xFF), (uint8_t)(hex & 0xFF) };
}

/* Regions: render_frame marks each panel with gfx_region_begin/end. A record pass
 * (Gfx.rec set) draws no pixels; it only hashes every primitive call per region and
 * notes the pixel box it would touch. Comparing two records tells exactly which
 * panels changed, so only those get redrawn and sent to the compositor. */
#define GFX_MAX_REG 512
#define GFX_MAX_DEPTH 16

/* Regions nest: a panel holds its dials, values and charts as child regions. Each
 * region hashes only its own primitives (plus where its children start), so a
 * changed number repaints just that number's box. */
typedef struct {
    int n;                          /* regions used, [0] = root (background, separators) */
    bool overflow;                  /* more regions than fit: always redraw in full */
    uint64_t hash[GFX_MAX_REG];
    int x0[GFX_MAX_REG], y0[GFX_MAX_REG], x1[GFX_MAX_REG], y1[GFX_MAX_REG];       /* own primitives */
    int sx0[GFX_MAX_REG], sy0[GFX_MAX_REG], sx1[GFX_MAX_REG], sy1[GFX_MAX_REG];   /* with children */
    int16_t last[GFX_MAX_REG];      /* last descendant index */
} GfxRegions;

typedef struct {
    uint32_t *px;   /* XRGB8888 pixel buffer */
    int w, h, stride;
    int clip_x0, clip_y0, clip_x1, clip_y1;
    int base_x0, base_y0, base_x1, base_y1;   /* outer clip that gfx_unclip returns to */
    GfxRegions *rec;                          /* record mode: hash only, no pixels */
    const uint8_t *play;                      /* replay mode: which regions to draw */
    const GfxRegions *ref;                    /* replay mode: the record being replayed */
    bool pointer;
    double mouse_x, mouse_y;
    int cur, counter, depth;
    int stack[GFX_MAX_DEPTH];
} Gfx;

enum {
    F_MICRO = 0,     /* 11px bold sans */
    F_MICRO_MONO,    /* 11px mono */
    F_TITLE,         /* 13px bold sans */
    F_SUB,           /* 12px mono */
    F_BODY,          /* 14px sans */
    F_BODY_B,        /* 14px bold sans */
    F_MONO,          /* 13px mono */
    F_MONO_B,        /* 14px bold mono */
    F_MED_NUM,       /* 20px bold sans */
    F_BIG_NUM,       /* 30px bold sans */
    F_HERO_NUM,      /* 40px bold sans */
    F_GIANT_NUM,     /* 56px bold sans */
    F_DIAL_NUM,      /* 34px bold sans */
    F_DIAL_BIG,      /* 46px bold sans */
    F_COUNT
};

/* Bake compact alpha glyph atlas once via dlopen(libfreetype), then unload libfreetype */
void gfx_fonts_init(void);
/* NULL when the fonts loaded, else why no text can be drawn */
const char *gfx_fonts_error(void);
void gfx_fonts_lock(void);
void gfx_fonts_free(void);

void gfx_init(Gfx *g, uint32_t *px, int w, int h);
void gfx_clip(Gfx *g, int x, int y, int w, int h);
void gfx_unclip(Gfx *g);
void gfx_set_base_clip(Gfx *g, int x0, int y0, int x1, int y1);

/* Returns false when replaying and this region can be skipped */
bool gfx_region_begin(Gfx *g);
void gfx_region_end(Gfx *g);

void gfx_clear(Gfx *g, Color c);
void gfx_rect(Gfx *g, double x, double y, double w, double h, Color c, double a);
void gfx_round_rect(Gfx *g, double x, double y, double w, double h, double r, Color c, double a);
void gfx_hline(Gfx *g, double x1, double x2, double y, Color c, double a);
void gfx_vline(Gfx *g, double x, double y1, double y2, Color c, double a);
void gfx_dashed_hline(Gfx *g, double x1, double x2, double y, double dash, double gap, Color c, double a);
void gfx_circle(Gfx *g, double cx, double cy, double r, Color c, double a);
void gfx_ring(Gfx *g, double cx, double cy, double r, double width, Color c, double a);

/* Anti-aliased line segment (solid or dashed, arbitrary width) */
void gfx_line(Gfx *g, double x0, double y0, double x1, double y1, double width, Color c, double a);
void gfx_polyline(Gfx *g, const double *xs, const double *ys, int n, double width, bool dashed, Color c, double a);

/* Smooth vertical gradient area fill under a polyline down to base_y */
void gfx_area_grad(Gfx *g, const double *xs, const double *ys, int n,
                   double top_y, double base_y, Color c, double top_a, double bot_a);

/* Smooth SDF anti-aliased circular arc with rounded endcaps (angles in radians, 0=+X, CW) */
void gfx_arc_round(Gfx *g, double cx, double cy, double r, double width,
                   double a0, double a1, Color c, double a);

/* Text drawing using pre-baked atlas (align: 0=left, 1=center, 2=right). Returns drawn pixel width. */
double gfx_text(Gfx *g, int fidx, Color c, double a,
                double x, double y, double max_w, int align, const char *utf8);
double gfx_text_width(int fidx, const char *utf8);

/* Save framebuffer to raw binary PPM file (zero libpng dependency) */
bool gfx_write_ppm(const Gfx *g, const char *path);

#endif

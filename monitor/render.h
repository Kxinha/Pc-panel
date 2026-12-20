#ifndef PC_PANEL_RENDER_H
#define PC_PANEL_RENDER_H

#include "data.h"
#include "gfx.h"
#include <stdbool.h>

typedef enum {
    MODE_MONOLITH = 0,
    MODE_FOCUS    = 1,
    MODE_ZEN      = 2,
    MODE_NUMBERS  = 3
} DisplayMode;

#define NUM_THEMES 10

typedef enum {
    ACT_NONE = 0,
    ACT_MODE_MONOLITH,
    ACT_MODE_FOCUS,
    ACT_MODE_ZEN,
    ACT_NEXT_THEME,
    ACT_PREV_THEME,
    ACT_TOGGLE_WHITE,
    ACT_TOGGLE_FS,
    ACT_NEXT_OUTPUT,
    ACT_TOGGLE_ALERTS,
    ACT_MODE_NUMBERS,
    ACT_REFRESH,
    ACT_POWER,
    ACT_CLEAN,
    ACT_CONFIRM_CLEAN,
    ACT_CANCEL,
    ACT_LIMIT_UP,
    ACT_LIMIT_DOWN
} ClickAction;

typedef struct {
    double x, y, w, h;
    ClickAction action;
} ClickZone;

typedef struct {
    DisplayMode mode;
    int theme;
    bool fullscreen;
    bool zen_reveal;
    bool alert_details;
    bool power_details, clean_confirm;
    int clean_result;
    int refresh, power_limit;
    int scroll, max_scroll;
    bool pointer;
    double mouse_x, mouse_y;
    int noutputs;
    char output_label[32];
    int nzones;
    ClickZone zones[16];
} RenderState;

typedef struct { int x0, y0, x1, y1; } GfxBox;

const char *render_theme_name(int idx);

/* Record pass of a frame: per panel hash and touched box, no pixels.
   Keeps rs click zones exactly as a normal render leaves them. */
void render_record(int w, int h, const Telemetry *tm, RenderState *rs, GfxRegions *out);

/* Boxes that differ between two records; -1 when the layout itself changed */
int render_diff(const GfxRegions *old, const GfxRegions *now, GfxBox *out);

/* Brings px from the frame recorded in *have (have == NULL: unknown content)
   to the frame recorded in *now by redrawing only changed boxes.
   Returns how many boxes were redrawn, -1 for a full redraw. */
int render_update(uint32_t *px, int w, int h, const Telemetry *tm, RenderState *rs,
                  const GfxRegions *have, const GfxRegions *now);
void render_frame(Gfx *g, const Telemetry *tm, RenderState *rs);
ClickAction render_hit_test(const RenderState *rs, double x, double y);

#endif

#define _GNU_SOURCE
#include "data.h"
#include "gfx.h"
#include "render.h"
#include "proto/xdg-shell-client-protocol.h"
#include "proto/xdg-decoration-client-protocol.h"
#include "proto/xdg-toplevel-icon-client-protocol.h"
#include "../tray/icons.h"

#include <errno.h>
#include <link.h>
#include <sys/eventfd.h>
#include <sys/resource.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/input-event-codes.h>
#include <math.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>

#ifndef VERSION
#define VERSION "dev"
#endif

typedef struct {
    struct wl_buffer *buf;
    uint32_t *px;
    size_t size;
    int w, h;
    bool busy;
    bool valid;          /* px holds exactly the frame described by reg */
    GfxRegions reg;
} ShmSlot;

typedef struct {
    struct wl_display *dpy;
    struct wl_registry *reg;
    struct wl_compositor *comp;
    struct wl_shm *shm;
    struct xdg_wm_base *wm_base;
    struct zxdg_decoration_manager_v1 *deco_mgr;
    struct xdg_toplevel_icon_manager_v1 *icon_mgr;
    struct wl_buffer *icon_buf;
    struct wl_seat *seat;
    struct wl_keyboard *kbd;
    struct wl_pointer *ptr;
    struct wl_output *outputs[8];
    char output_names[8][64];
    int noutputs;

    struct wl_surface *wl_surf;
    struct xdg_surface *xdg_surf;
    struct xdg_toplevel *toplevel;
    struct zxdg_toplevel_decoration_v1 *deco;

    struct xkb_context *xkb_ctx;
    struct xkb_keymap *xkb_map;
    struct xkb_state *xkb_st;

    ShmSlot slots[2];
    int last_slot;              /* slot the compositor got last */
    GfxRegions shown;           /* what the compositor shows now */
    bool shown_valid;
    bool suspended;             /* compositor says the window is not visible */
    double last_draw_ms;
    int width, height;
    int pending_w, pending_h;
    bool configured;
    bool closed;
    bool dirty;
    double clean_until;
    double ptr_x, ptr_y;

    int target_output;
    char target_output_name[64];
    int cur_output_idx;
    bool start_fullscreen;
    bool demo_mode;
    bool demo_gaming;
    bool no_nvml;
    char conf_path[PATH_MAX];
    char pid_path[PATH_MAX];
    char alerts_path[PATH_MAX];
    int lock_fd;

    Telemetry tm;
    RenderState rs;
} App;

static volatile sig_atomic_t g_quit = 0;
static volatile sig_atomic_t g_next_out = 0;
static void on_sig(int s) { (void)s; g_quit = 1; }
static void on_usr1(int s) { (void)s; g_next_out = 1; }

static double mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

/* Nice 5 for the window and the 1 s reader (the reader thread inherits it), normal
   scheduler and the matching best effort disk priority. Until 0.10.0 this was SCHED_IDLE
   plus the idle disk class: those get no time at all while every core or the disk is
   busy, so the panel stopped updating exactly when the machine was under load. Our work
   is about 1 ms a second, so a normal weight costs a game nothing. */
static void set_priority(void) {
    (void)setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), 5);
}

static int lock_segment(struct dl_phdr_info *info, size_t size, void *data) {
    (void)size; (void)data;
    /* The first object is the program itself: its code, constants and globals */
    for (int i = 0; i < info->dlpi_phnum; i++) {
        const ElfW(Phdr) *ph = &info->dlpi_phdr[i];
        if (ph->p_type != PT_LOAD) continue;
        (void)mlock((void *)(info->dlpi_addr + ph->p_vaddr), ph->p_memsz);
    }
    return 1;
}

/* Best effort, within RLIMIT_MEMLOCK (8 MiB on current systemd): the program image
   (~0.4 MiB) and the glyph atlas stay in RAM, so the window can still draw without
   waiting on the disk while the machine swaps. */
static void lock_hot_memory(void) {
    dl_iterate_phdr(lock_segment, NULL);
    gfx_fonts_lock();
}

/* ---------------- SHM Buffer Management (Lazy single-slot XRGB8888, 0 GPU!) ---------------- */

static void slot_destroy(ShmSlot *s) {
    if (s->buf) { wl_buffer_destroy(s->buf); s->buf = NULL; }
    if (s->px && s->size) { munmap(s->px, s->size); s->px = NULL; s->size = 0; }
    s->w = s->h = 0;
    s->busy = false;
    s->valid = false;
}

static void on_buf_release(void *data, struct wl_buffer *buf) {
    (void)buf;
    ((ShmSlot *)data)->busy = false;
}

static const struct wl_buffer_listener buf_listener = { .release = on_buf_release };

static bool has_free_slot(const App *app) {
    return !app->slots[0].busy || !app->slots[1].busy;
}

static ShmSlot *acquire_slot(App *app, int w, int h) {
    for (int n = 0; n < 2; n++) {
        int i = (app->last_slot + n) & 1;   /* the slot shown last is closest to the new frame */
        ShmSlot *s = &app->slots[i];
        if (s->busy) continue;
        if (s->buf && s->w == w && s->h == h) return s;
        slot_destroy(s);
        int stride = w * 4;
        size_t size = (size_t)stride * (size_t)h;
        int fd = memfd_create("pc-panel-shm", MFD_CLOEXEC);
        if (fd < 0) return NULL;
        if (ftruncate(fd, (off_t)size) != 0) { close(fd); return NULL; }
        void *ptr = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (ptr == MAP_FAILED) { close(fd); return NULL; }
        struct wl_shm_pool *pool = wl_shm_create_pool(app->shm, fd, (int32_t)size);
        s->buf = wl_shm_pool_create_buffer(pool, 0, w, h, stride, WL_SHM_FORMAT_XRGB8888);
        wl_shm_pool_destroy(pool);
        close(fd);
        wl_buffer_add_listener(s->buf, &buf_listener, s);
        s->px = (uint32_t *)ptr;
        s->size = size;
        s->w = w;
        s->h = h;
        s->busy = false;
        s->valid = false;
        return s;
    }
    return NULL;
}

static GfxRegions g_rec;   /* record of the frame being built */

/* Draws only what changed since this slot was last drawn, and tells the compositor
   only what changed since the frame it shows now. Nothing changed = no commit. */
static bool draw_and_commit(App *app) {
    if (!app->configured || app->width < 200 || app->height < 200) return false;
    if (app->suspended) { app->dirty = false; return false; }

    render_record(app->width, app->height, &app->tm, &app->rs, &g_rec);

    GfxBox dmg[GFX_MAX_REG];
    int ndmg = app->shown_valid ? render_diff(&app->shown, &g_rec, dmg) : -1;
    if (ndmg == 0) { app->dirty = false; return true; }   /* screen already right */

    ShmSlot *s = acquire_slot(app, app->width, app->height);
    if (!s) return false; /* compositor still holds both buffers: wait for release in poll() */

    double t0 = mono_ms();
    render_update(s->px, app->width, app->height, &app->tm, &app->rs, s->valid ? &s->reg : NULL, &g_rec);
    app->last_draw_ms = mono_ms() - t0;
    s->reg = g_rec;
    s->valid = true;

    if (!app->shown_valid || ndmg < 0) {
        struct wl_region *reg = wl_compositor_create_region(app->comp);
        wl_region_add(reg, 0, 0, app->width, app->height);
        wl_surface_set_opaque_region(app->wl_surf, reg);
        wl_region_destroy(reg);
    }

    s->busy = true;
    app->last_slot = (int)(s - app->slots);
    wl_surface_attach(app->wl_surf, s->buf, 0, 0);
    if (ndmg < 0) {
        wl_surface_damage_buffer(app->wl_surf, 0, 0, app->width, app->height);
    } else {
        for (int k = 0; k < ndmg; k++)
            wl_surface_damage_buffer(app->wl_surf, dmg[k].x0, dmg[k].y0,
                                     dmg[k].x1 - dmg[k].x0, dmg[k].y1 - dmg[k].y0);
    }
    wl_surface_commit(app->wl_surf);
    wl_display_flush(app->dpy);
    app->shown = g_rec;
    app->shown_valid = true;
    app->dirty = false;
    return true;
}

/* ---------------- Config, Single Instance & Actions ---------------- */

static void config_paths(App *app) {
    const char *xdg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    char dir[PATH_MAX];
    if (xdg && *xdg == '/') snprintf(dir, sizeof(dir), "%s/pc-panel", xdg);
    else snprintf(dir, sizeof(dir), "%s/.config/pc-panel", home ? home : "/tmp");
    snprintf(app->conf_path, sizeof(app->conf_path), "%.4060s/monitor.conf", dir);

    const char *run = getenv("XDG_RUNTIME_DIR");
    snprintf(app->pid_path, sizeof(app->pid_path), "%s/pc-panel/monitor.pid",
             (run && *run == '/') ? run : "/tmp");
    snprintf(app->alerts_path, sizeof(app->alerts_path), "%s/pc-panel/alerts",
             (run && *run == '/') ? run : "/tmp");
}

static void load_config(App *app) {
    FILE *f = fopen(app->conf_path, "r");
    if (!f) return;
    char line[160];
    while (fgets(line, sizeof(line), f)) {
        size_t n = strlen(line);
        while (n && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = 0;
        if (strncmp(line, "theme=", 6) == 0) {
            int v = atoi(line + 6);
            if (v >= 0 && v < NUM_THEMES) app->rs.theme = v;
        } else if (strncmp(line, "mode=", 5) == 0) {
            int v = atoi(line + 5);
            if (v >= 0 && v <= MODE_NUMBERS) app->rs.mode = (DisplayMode)v;
        } else if (strncmp(line, "refresh=", 8) == 0) {
            int v = atoi(line+8);
            if (v==1 || v==2 || v==3 || v==5) app->rs.refresh = v;
        } else if (strncmp(line, "power_limit=", 12) == 0) {
            int v = atoi(line+12);
            if (v>=0 && v<=3000) app->rs.power_limit = v;
        } else if (strncmp(line, "fullscreen=", 11) == 0) {
            app->start_fullscreen = atoi(line + 11) != 0;
        } else if (strncmp(line, "output=", 7) == 0 && line[7]) {
            snprintf(app->target_output_name, sizeof(app->target_output_name), "%.63s", line + 7);
        } else if (strncmp(line, "eco=", 4) == 0) {
            app->no_nvml = atoi(line + 4) != 0;
        }
    }
    fclose(f);
}

static void save_config(const App *app) {
    if (!app->conf_path[0] || app->demo_mode) return;
    char dir[PATH_MAX], tmp[PATH_MAX + 8];
    snprintf(dir, sizeof(dir), "%s", app->conf_path);
    char *sl = strrchr(dir, '/');
    if (sl) { *sl = 0; mkdir(dir, 0755); }
    snprintf(tmp, sizeof(tmp), "%.4088s.new", app->conf_path);
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    fprintf(f, "theme=%d\nmode=%d\nfullscreen=%d\noutput=%s\neco=%d\n",
            app->rs.theme, (int)app->rs.mode, app->rs.fullscreen ? 1 : 0,
            app->target_output_name, app->no_nvml ? 1 : 0);
    fprintf(f,"refresh=%d\npower_limit=%d\n",app->rs.refresh,app->rs.power_limit);
    if (fclose(f) == 0) (void)rename(tmp, app->conf_path);
    else unlink(tmp);
}

static bool acquire_instance(App *app, bool toggle_existing) {
    char dir[PATH_MAX];
    snprintf(dir, sizeof(dir), "%s", app->pid_path);
    char *sl = strrchr(dir, '/');
    if (sl) { *sl = 0; mkdir(dir, 0700); }
    int fd = open(app->pid_path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0) return true;
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        if (toggle_existing) {
            char buf[32] = "";
            ssize_t r = read(fd, buf, sizeof(buf) - 1);
            if (r > 0) {
                pid_t other = (pid_t)strtol(buf, NULL, 10);
                if (other > 1 && other != getpid()) kill(other, SIGTERM);
            }
        }
        close(fd);
        return false;
    }
    if (ftruncate(fd, 0) == 0) {
        char buf[32];
        int len = snprintf(buf, sizeof(buf), "%d\n", (int)getpid());
        (void)write(fd, buf, (size_t)len);
    }
    app->lock_fd = fd;
    return true;
}

/* The tray icon animates on the same alerts the window shows: one small file in
   $XDG_RUNTIME_DIR/pc-panel (tmpfs), rewritten when an alert starts, changes or ends, and
   every 3 s while the window runs, so the tray knows the window reads for it (it pauses its
   own readings). Line 1 = worst level, then "kind level text" per alert. */
static void publish_alerts(const App *app, double now_ms) {
    static char last[1200];
    static double t_last;
    if (app->lock_fd < 0 || !app->alerts_path[0]) return;
    char buf[1200];
    int n = snprintf(buf, sizeof(buf), "%d\n", app->tm.worst_nv);
    for (int i = 0; i < app->tm.nalerts && n > 0 && n < (int)sizeof(buf); i++) {
        const AlertItem *a = &app->tm.alerts[i];
        n += snprintf(buf + n, sizeof(buf) - (size_t)n, "%d %d %s\n", a->kind, a->nv, a->text);
    }
    if (n <= 0 || n >= (int)sizeof(buf)) return;
    if (strcmp(buf, last) == 0 && now_ms - t_last < 3000.0) return;
    char tmp[PATH_MAX + 8];
    snprintf(tmp, sizeof(tmp), "%.4090s.new", app->alerts_path);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return;
    bool ok = write(fd, buf, (size_t)n) == n;
    close(fd);
    if (ok && rename(tmp, app->alerts_path) == 0) {
        memcpy(last, buf, (size_t)n + 1);
        t_last = now_ms;
    } else unlink(tmp);
}

static struct wl_output *resolve_output(App *app) {
    if (app->target_output_name[0]) {
        for (int i = 0; i < app->noutputs; i++) {
            if (strcmp(app->output_names[i], app->target_output_name) == 0) {
                app->cur_output_idx = i;
                snprintf(app->rs.output_label, sizeof(app->rs.output_label), "%.31s", app->output_names[i]);
                return app->outputs[i];
            }
        }
    }
    if (app->target_output >= 0 && app->target_output < app->noutputs) {
        app->cur_output_idx = app->target_output;
        snprintf(app->rs.output_label, sizeof(app->rs.output_label), "%.31s", app->output_names[app->cur_output_idx]);
        return app->outputs[app->cur_output_idx];
    }
    /* No explicit output pinned: let compositor open on the active monitor */
    snprintf(app->rs.output_label, sizeof(app->rs.output_label), "AUTO");
    return NULL;
}

static void apply_action(App *app, ClickAction act) {
    RenderState *rs = &app->rs;
    if (rs->clean_confirm && act != ACT_CONFIRM_CLEAN && act != ACT_CANCEL) return;
    if (act == ACT_MODE_MONOLITH || act == ACT_MODE_FOCUS || act == ACT_MODE_ZEN || act == ACT_MODE_NUMBERS) {
        rs->alert_details = rs->power_details = rs->zen_reveal = false;
        rs->scroll = 0;
    }
    app->dirty = true;
    switch (act) {
        case ACT_TOGGLE_ALERTS:
            rs->power_details = false;
            rs->alert_details = !rs->alert_details;
            rs->scroll = 0;
            break;
        case ACT_POWER:
            rs->alert_details = false;
            rs->power_details = !rs->power_details;
            rs->scroll = 0;
            break;
        case ACT_MODE_NUMBERS:
            rs->mode = MODE_NUMBERS;
            save_config(app);
            break;
        case ACT_LIMIT_UP: case ACT_LIMIT_DOWN:
            rs->power_limit = fmax(0, fmin(3000, rs->power_limit + (act == ACT_LIMIT_UP ? 25 : -25)));
            data_set_power_limit(rs->power_limit);
            if (app->demo_mode) {
                app->tm.power_limit = rs->power_limit;
                data_evaluate_alerts(&app->tm);
            }
            save_config(app);
            break;
        case ACT_REFRESH:
            rs->refresh = rs->refresh == 1 ? 2 : rs->refresh == 2 ? 3 : rs->refresh == 3 ? 5 : 1;
            save_config(app);
            break;
        case ACT_CLEAN: rs->clean_confirm = true; break;
        case ACT_CANCEL: rs->clean_confirm = false; break;
        case ACT_CONFIRM_CLEAN:
            if (!rs->clean_confirm) break;
            rs->clean_confirm = false;
            rs->clean_result = app->demo_mode || clean_panel_files() ? 1 : -1;
            app->clean_until = mono_ms()+3500;
            if (!app->demo_mode) data_request_clean();
            app->tm.nhist = app->tm.nevents = 0;
            app->tm.net_today_rx = app->tm.net_today_tx = app->tm.pot_today_wh = 0;
            app->tm.pot_peak24 = app->tm.pot_normal = app->tm.pot_tot;
            for (int i=0; i<app->tm.ntemps; ++i) app->tm.temps[i].max24 = app->tm.temps[i].c;
            break;
        case ACT_MODE_MONOLITH: app->rs.mode = MODE_MONOLITH; app->rs.zen_reveal = false; app->dirty = true; save_config(app); break;
        case ACT_MODE_FOCUS:    app->rs.mode = MODE_FOCUS;    app->rs.zen_reveal = false; app->dirty = true; save_config(app); break;
        case ACT_MODE_ZEN:      app->rs.mode = MODE_ZEN;      app->rs.zen_reveal = false; app->dirty = true; save_config(app); break;
        case ACT_NEXT_THEME:
            app->rs.theme = (app->rs.theme + 1) % NUM_THEMES;
            app->dirty = true;
            save_config(app);
            break;
        case ACT_PREV_THEME:
            app->rs.theme = (app->rs.theme + NUM_THEMES - 1) % NUM_THEMES;
            app->dirty = true;
            save_config(app);
            break;
        case ACT_TOGGLE_WHITE:
            /* Jump instantly between Pure White (1) and Stealth Dark (0) */
            app->rs.theme = (app->rs.theme >= 1 && app->rs.theme <= 3) ? 0 : 1;
            app->dirty = true;
            save_config(app);
            break;
        case ACT_TOGGLE_FS:
            if (app->rs.fullscreen) {
                xdg_toplevel_unset_fullscreen(app->toplevel);
                app->rs.fullscreen = false;
            } else {
                xdg_toplevel_set_fullscreen(app->toplevel, resolve_output(app));
                app->rs.fullscreen = true;
            }
            wl_display_flush(app->dpy);
            save_config(app);
            break;
        case ACT_NEXT_OUTPUT:
            if (app->noutputs > 1) {
                if (app->cur_output_idx < 0 || app->cur_output_idx >= app->noutputs) app->cur_output_idx = 0;
                else app->cur_output_idx = (app->cur_output_idx + 1) % app->noutputs;
                snprintf(app->target_output_name, sizeof(app->target_output_name), "%.63s",
                         app->output_names[app->cur_output_idx]);
                snprintf(app->rs.output_label, sizeof(app->rs.output_label), "%.31s",
                         app->output_names[app->cur_output_idx]);
                if (app->rs.fullscreen) {
                    xdg_toplevel_unset_fullscreen(app->toplevel);
                    wl_display_roundtrip(app->dpy);
                }
                xdg_toplevel_set_fullscreen(app->toplevel, app->outputs[app->cur_output_idx]);
                wl_display_flush(app->dpy);
                app->rs.fullscreen = true;
                app->dirty = true;
                save_config(app);
            }
            break;
        default: break;
    }
}

/* ---------------- Wayland Input & Shell Callbacks ---------------- */

static void scroll_by(App *app, int delta) {
    int next = fmax(0, fmin(app->rs.max_scroll,app->rs.scroll+delta));
    if (app->rs.scroll != next && !app->rs.clean_confirm) {
        app->rs.scroll = next;
        app->dirty = true;
    }
}

static void kbd_keymap(void *d, struct wl_keyboard *k, uint32_t fmt, int32_t fd, uint32_t sz) {
    (void)k;
    App *app = d;
    if (fmt != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1) { close(fd); return; }
    char *map = mmap(NULL, sz, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (map == MAP_FAILED) return;
    if (app->xkb_st) xkb_state_unref(app->xkb_st);
    if (app->xkb_map) xkb_keymap_unref(app->xkb_map);
    app->xkb_map = xkb_keymap_new_from_string(app->xkb_ctx, map, XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
    munmap(map, sz);
    if (app->xkb_map) app->xkb_st = xkb_state_new(app->xkb_map);
}
static void kbd_enter(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *sf, struct wl_array *ks) { (void)d;(void)k;(void)s;(void)sf;(void)ks; }
static void kbd_leave(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *sf) { (void)d;(void)k;(void)s;(void)sf; }
static void kbd_modifiers(void *d, struct wl_keyboard *k, uint32_t s, uint32_t dep, uint32_t lat, uint32_t loc, uint32_t grp) {
    (void)k; (void)s;
    App *app = d;
    if (app->xkb_st) xkb_state_update_mask(app->xkb_st, dep, lat, loc, 0, 0, grp);
}
static void kbd_repeat(void *d, struct wl_keyboard *k, int32_t r, int32_t dl) { (void)d;(void)k;(void)r;(void)dl; }
static void kbd_key(void *d, struct wl_keyboard *k, uint32_t ser, uint32_t tm, uint32_t key, uint32_t state) {
    (void)k; (void)ser; (void)tm;
    if (state != WL_KEYBOARD_KEY_STATE_PRESSED) return;
    App *app = d;
    if (!app->xkb_st) return;
    xkb_keysym_t sym = xkb_state_key_get_one_sym(app->xkb_st, key + 8);
    switch (sym) {
        case XKB_KEY_1: apply_action(app, ACT_MODE_MONOLITH); break;
        case XKB_KEY_2: apply_action(app, ACT_MODE_FOCUS); break;
        case XKB_KEY_3: apply_action(app, ACT_MODE_ZEN); break;
        case XKB_KEY_4: apply_action(app, ACT_MODE_NUMBERS); break;
        case XKB_KEY_r: case XKB_KEY_R: apply_action(app, ACT_REFRESH); break;
        case XKB_KEY_p: case XKB_KEY_P: apply_action(app, ACT_POWER); break;
        case XKB_KEY_c: case XKB_KEY_C: apply_action(app, ACT_CLEAN); break;
        case XKB_KEY_Down: scroll_by(app,48); break;
        case XKB_KEY_Up: scroll_by(app,-48); break;
        case XKB_KEY_Page_Down: scroll_by(app,app->height-110); break;
        case XKB_KEY_Page_Up: scroll_by(app,110-app->height); break;
        case XKB_KEY_Home: scroll_by(app,-app->rs.scroll); break;
        case XKB_KEY_End: scroll_by(app,app->rs.max_scroll); break;
        case XKB_KEY_t: apply_action(app, ACT_NEXT_THEME); break;
        case XKB_KEY_T: apply_action(app, ACT_PREV_THEME); break;
        case XKB_KEY_w: case XKB_KEY_W: apply_action(app, ACT_TOGGLE_WHITE); break;
        case XKB_KEY_m: case XKB_KEY_M: apply_action(app, ACT_NEXT_OUTPUT); break;
        case XKB_KEY_f: case XKB_KEY_F: case XKB_KEY_F11: apply_action(app, ACT_TOGGLE_FS); break;
        case XKB_KEY_a: case XKB_KEY_A: apply_action(app, ACT_TOGGLE_ALERTS); break;
        case XKB_KEY_Escape:
            if (app->rs.clean_confirm) apply_action(app, ACT_CANCEL);
            else if (app->rs.power_details) apply_action(app, ACT_POWER);
            else if (app->rs.alert_details) apply_action(app, ACT_TOGGLE_ALERTS);
            else if (app->rs.fullscreen) apply_action(app, ACT_TOGGLE_FS);
            else app->closed = true;
            break;
        case XKB_KEY_q: case XKB_KEY_Q:
            app->closed = true;
            break;
        default: break;
    }
}
static const struct wl_keyboard_listener kbd_listener = {
    .keymap = kbd_keymap, .enter = kbd_enter, .leave = kbd_leave,
    .key = kbd_key, .modifiers = kbd_modifiers, .repeat_info = kbd_repeat
};

static void update_hover(App *app, bool inside) {
    app->rs.pointer = inside;
    app->rs.mouse_x = floor(app->ptr_x);
    app->rs.mouse_y = floor(app->ptr_y);
    app->dirty = true;
    if (app->rs.mode != MODE_ZEN) return;
    bool want = inside && (app->ptr_y < (app->width < 380 ? 98 : app->width < 800 ? 68 : 42));
    if (want != app->rs.zen_reveal) {
        app->rs.zen_reveal = want;
        app->dirty = true;
    }
}

static void ptr_enter(void *d, struct wl_pointer *p, uint32_t s, struct wl_surface *sf, wl_fixed_t x, wl_fixed_t y) {
    (void)p; (void)s; (void)sf;
    App *app = d;
    app->ptr_x = wl_fixed_to_double(x);
    app->ptr_y = wl_fixed_to_double(y);
    update_hover(app, true);
}
static void ptr_leave(void *d, struct wl_pointer *p, uint32_t s, struct wl_surface *sf) {
    (void)p;(void)s;(void)sf;
    update_hover((App *)d, false);
}
static void ptr_motion(void *d, struct wl_pointer *p, uint32_t t, wl_fixed_t x, wl_fixed_t y) {
    (void)p; (void)t;
    App *app = d;
    app->ptr_x = wl_fixed_to_double(x);
    app->ptr_y = wl_fixed_to_double(y);
    update_hover(app, true);
}
static void ptr_button(void *d, struct wl_pointer *p, uint32_t s, uint32_t t, uint32_t btn, uint32_t st) {
    (void)p; (void)s; (void)t;
    if (st != WL_POINTER_BUTTON_STATE_PRESSED) return;
    App *app = d;
    if (btn == BTN_RIGHT) {
        ClickAction ract = render_hit_test(&app->rs, app->ptr_x, app->ptr_y);
        if (ract == ACT_NEXT_THEME) { apply_action(app, ACT_PREV_THEME); return; }
        if (app->rs.mode == MODE_ZEN) { apply_action(app, ACT_MODE_MONOLITH); return; }
        return;
    }
    if (btn != BTN_LEFT) return;
    ClickAction act = render_hit_test(&app->rs, app->ptr_x, app->ptr_y);
    if (act != ACT_NONE) apply_action(app, act);
}
static void ptr_axis(void *d, struct wl_pointer *p, uint32_t t, uint32_t a, wl_fixed_t v) {
    (void)p; (void)t;
    if (a == WL_POINTER_AXIS_VERTICAL_SCROLL) scroll_by(d,(int)round(wl_fixed_to_double(v)*4));
}
static void ptr_frame(void *d, struct wl_pointer *p) { (void)d;(void)p; }
static void ptr_axis_src(void *d, struct wl_pointer *p, uint32_t s) { (void)d;(void)p;(void)s; }
static void ptr_axis_stop(void *d, struct wl_pointer *p, uint32_t t, uint32_t a) { (void)d;(void)p;(void)t;(void)a; }
static void ptr_axis_disc(void *d, struct wl_pointer *p, uint32_t a, int32_t dsc) { (void)d;(void)p;(void)a;(void)dsc; }
static const struct wl_pointer_listener ptr_listener = {
    .enter = ptr_enter, .leave = ptr_leave, .motion = ptr_motion, .button = ptr_button,
    .axis = ptr_axis, .frame = ptr_frame, .axis_source = ptr_axis_src,
    .axis_stop = ptr_axis_stop, .axis_discrete = ptr_axis_disc
};

static void seat_caps(void *d, struct wl_seat *seat, uint32_t caps) {
    App *app = d;
    if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !app->kbd) {
        app->kbd = wl_seat_get_keyboard(seat);
        wl_keyboard_add_listener(app->kbd, &kbd_listener, app);
    }
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !app->ptr) {
        app->ptr = wl_seat_get_pointer(seat);
        wl_pointer_add_listener(app->ptr, &ptr_listener, app);
    }
}
static void seat_name(void *d, struct wl_seat *s, const char *n) { (void)d;(void)s;(void)n; }
static const struct wl_seat_listener seat_listener = { .capabilities = seat_caps, .name = seat_name };

static void wm_ping(void *d, struct xdg_wm_base *wm, uint32_t ser) { (void)d; xdg_wm_base_pong(wm, ser); }
static const struct xdg_wm_base_listener wm_listener = { .ping = wm_ping };

static void xdg_surf_cfg(void *d, struct xdg_surface *xs, uint32_t ser) {
    App *app = d;
    xdg_surface_ack_configure(xs, ser);
    app->configured = true;
    if (app->pending_w > 0 && app->pending_h > 0) {
        if (app->width != app->pending_w || app->height != app->pending_h) app->shown_valid = false;
        app->width = app->pending_w;
        app->height = app->pending_h;
    }
    app->dirty = true;
}
static const struct xdg_surface_listener xdg_surf_listener = { .configure = xdg_surf_cfg };

static void toplevel_cfg(void *d, struct xdg_toplevel *tl, int32_t w, int32_t h, struct wl_array *states) {
    (void)tl;
    App *app = d;
    bool fs = false, susp = false;
    uint32_t *st;
    wl_array_for_each(st, states) {
        if (*st == XDG_TOPLEVEL_STATE_FULLSCREEN) fs = true;
        if (*st == XDG_TOPLEVEL_STATE_SUSPENDED) susp = true;
    }
    app->rs.fullscreen = fs;
    app->suspended = susp;
    if (w > 0 && h > 0) { app->pending_w = w; app->pending_h = h; }
    else { app->pending_w = app->width; app->pending_h = app->height; }
}
static void toplevel_close(void *d, struct xdg_toplevel *tl) { (void)tl; ((App *)d)->closed = true; }
static void toplevel_bounds(void *d, struct xdg_toplevel *tl, int32_t w, int32_t h) { (void)d;(void)tl;(void)w;(void)h; }
static void toplevel_caps(void *d, struct xdg_toplevel *tl, struct wl_array *c) { (void)d;(void)tl;(void)c; }
static const struct xdg_toplevel_listener toplevel_listener = {
    .configure = toplevel_cfg, .close = toplevel_close,
    .configure_bounds = toplevel_bounds, .wm_capabilities = toplevel_caps
};

static void out_geom(void *d, struct wl_output *o, int32_t x, int32_t y, int32_t pw, int32_t ph, int32_t sp, const char *mk, const char *md, int32_t tr) {
    (void)d;(void)o;(void)x;(void)y;(void)pw;(void)ph;(void)sp;(void)mk;(void)md;(void)tr;
}
static void out_mode(void *d, struct wl_output *o, uint32_t fl, int32_t w, int32_t h, int32_t rf) {
    (void)d;(void)o;(void)fl;(void)w;(void)h;(void)rf;
}
static void out_done(void *d, struct wl_output *o) { (void)d;(void)o; }
static void out_scale(void *d, struct wl_output *o, int32_t f) { (void)d;(void)o;(void)f; }
static void out_name(void *d, struct wl_output *o, const char *name) {
    App *app = d;
    for (int i = 0; i < app->noutputs; i++) {
        if (app->outputs[i] == o && name) {
            snprintf(app->output_names[i], sizeof(app->output_names[i]), "%.63s", name);
            break;
        }
    }
}
static void out_desc(void *d, struct wl_output *o, const char *desc) { (void)d;(void)o;(void)desc; }
static const struct wl_output_listener out_listener = {
    .geometry = out_geom, .mode = out_mode, .done = out_done,
    .scale = out_scale, .name = out_name, .description = out_desc
};

static void reg_global(void *d, struct wl_registry *r, uint32_t id, const char *iface, uint32_t ver) {
    App *app = d;
    if (strcmp(iface, wl_compositor_interface.name) == 0)
        app->comp = wl_registry_bind(r, id, &wl_compositor_interface, ver < 4 ? ver : 4);
    else if (strcmp(iface, wl_shm_interface.name) == 0)
        app->shm = wl_registry_bind(r, id, &wl_shm_interface, 1);
    else if (strcmp(iface, xdg_wm_base_interface.name) == 0) {
        /* v6 brings the "suspended" state: minimized or fully covered windows skip drawing */
        app->wm_base = wl_registry_bind(r, id, &xdg_wm_base_interface, ver < 6 ? ver : 6);
        xdg_wm_base_add_listener(app->wm_base, &wm_listener, app);
    } else if (strcmp(iface, zxdg_decoration_manager_v1_interface.name) == 0) {
        app->deco_mgr = wl_registry_bind(r, id, &zxdg_decoration_manager_v1_interface, 1);
    } else if (strcmp(iface, xdg_toplevel_icon_manager_v1_interface.name) == 0) {
        app->icon_mgr = wl_registry_bind(r, id, &xdg_toplevel_icon_manager_v1_interface, 1);
    } else if (strcmp(iface, wl_seat_interface.name) == 0 && !app->seat) {
        app->seat = wl_registry_bind(r, id, &wl_seat_interface, ver < 5 ? ver : 5);
        wl_seat_add_listener(app->seat, &seat_listener, app);
    } else if (strcmp(iface, wl_output_interface.name) == 0 && app->noutputs < 8) {
        uint32_t ov = ver < 4 ? ver : 4;
        struct wl_output *o = wl_registry_bind(r, id, &wl_output_interface, ov);
        app->outputs[app->noutputs++] = o;
        wl_output_add_listener(o, &out_listener, app);
    }
}
static void reg_remove(void *d, struct wl_registry *r, uint32_t id) { (void)d;(void)r;(void)id; }
static const struct wl_registry_listener reg_listener = { .global = reg_global, .global_remove = reg_remove };

static void set_window_icon(App *app) {
    if (!app->icon_mgr || !app->shm || !app->toplevel) return;
    int idx = ICON_SIZES - 1;
    int s = ICON_SIZE[idx];
    size_t sz = (size_t)s * (size_t)s * 4;
    int fd = memfd_create("pc-panel-icon", MFD_CLOEXEC);
    if (fd < 0) return;
    if (ftruncate(fd, (off_t)sz) != 0) { close(fd); return; }
    uint32_t *dst = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (dst == MAP_FAILED) { close(fd); return; }
    const unsigned char *src = ICON_PX[0][idx];
    for (int i = 0; i < s * s; i++) {
        uint32_t a = src[i * 4 + 0];
        uint32_t r = (src[i * 4 + 1] * a + 127u) / 255u;
        uint32_t g = (src[i * 4 + 2] * a + 127u) / 255u;
        uint32_t b = (src[i * 4 + 3] * a + 127u) / 255u;
        dst[i] = (a << 24) | (r << 16) | (g << 8) | b;
    }
    munmap(dst, sz);
    struct wl_shm_pool *pool = wl_shm_create_pool(app->shm, fd, (int32_t)sz);
    app->icon_buf = wl_shm_pool_create_buffer(pool, 0, s, s, s * 4, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    if (!app->icon_buf) return;
    struct xdg_toplevel_icon_v1 *ic = xdg_toplevel_icon_manager_v1_create_icon(app->icon_mgr);
    xdg_toplevel_icon_v1_add_buffer(ic, app->icon_buf, 1);
    xdg_toplevel_icon_manager_v1_set_icon(app->icon_mgr, app->toplevel, ic);
    xdg_toplevel_icon_v1_destroy(ic);
}

static void set_timer(int tfd, double sec) {
    if (sec < 1.0) sec = 1.0;
    if (sec > 10.0) sec = 10.0;
    long s = (long)sec;
    long ns = (long)((sec - s) * 1e9);
    struct itimerspec it = { .it_interval = {s, ns}, .it_value = {s, ns} };
    timerfd_settime(tfd, 0, &it, NULL);
}

int main(int argc, char **argv) {
    App app;
    memset(&app, 0, sizeof(app));
    app.width = 1600;
    app.height = 900;
    app.target_output = -1;
    app.cur_output_idx = -1;
    app.lock_fd = -1;
    app.start_fullscreen = false;
    const char *shot_path = NULL;
    bool toggle_mode = false;
    double shot_wait = 0;   /* --screenshot after the reader threads ran this many seconds */
    app.rs.refresh = 1;
    config_paths(&app);
    load_config(&app);
    data_set_power_limit(app.rs.power_limit);

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--version") == 0) {
            printf("pc-panel-monitor %s\n", VERSION);
            return 0;
        } else if (strcmp(argv[i], "--fullscreen") == 0 || strcmp(argv[i], "-f") == 0) app.start_fullscreen = true;
        else if (strcmp(argv[i], "--windowed") == 0 || strcmp(argv[i], "-w") == 0) app.start_fullscreen = false;
        else if (strcmp(argv[i], "--toggle") == 0) toggle_mode = true;
        else if (strcmp(argv[i], "--no-gpu") == 0 || strcmp(argv[i], "--eco") == 0) app.no_nvml = true;
        else if (strcmp(argv[i], "--gpu") == 0) app.no_nvml = false;
        else if (strcmp(argv[i], "--output") == 0 && i + 1 < argc) {
            const char *ov = argv[++i];
            if (ov[0] >= '0' && ov[0] <= '9') {
                app.target_output = atoi(ov);
                app.target_output_name[0] = 0;
            } else {
                snprintf(app.target_output_name, sizeof(app.target_output_name), "%.63s", ov);
            }
        }
        else if (strcmp(argv[i], "--theme") == 0 && i + 1 < argc) app.rs.theme = atoi(argv[++i]) % NUM_THEMES;
        else if (strcmp(argv[i], "--mode") == 0 && i + 1 < argc) app.rs.mode = (DisplayMode)((unsigned)atoi(argv[++i]) % 4);
        else if (strcmp(argv[i], "--width") == 0 && i + 1 < argc) app.width = atoi(argv[++i]);
        else if (strcmp(argv[i], "--height") == 0 && i + 1 < argc) app.height = atoi(argv[++i]);
        else if (strcmp(argv[i], "--demo") == 0) app.demo_mode = true;
        else if (strcmp(argv[i], "--gaming") == 0) { app.demo_mode = true; app.demo_gaming = true; }
        else if (strcmp(argv[i], "--screenshot") == 0 && i + 1 < argc) shot_path = argv[++i];
        else if (strcmp(argv[i], "--wait") == 0 && i + 1 < argc) shot_wait = atof(argv[++i]);
        else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            printf("pc-panel-monitor %s (100%% Pure C Wayland wl_shm, 0 GPU, 0 Python, 0 Cairo/Pango)\n"
                   "Usage: pc-panel-monitor [--fullscreen|-f] [--windowed|-w] [--output NAME|N]\n"
                   "                        [--theme 0..9] [--mode 0..3] [--no-gpu|--eco] [--toggle]\n"
                   "                        [--demo] [--gaming] [--screenshot FILE.ppm [--wait SEC]] [--version]\n"
                   "Keys:  1=Monolith  2=Focus  3=Zen  A=Alerts  T=Theme  M=Next Monitor  F/F11=Fullscreen  Q/Esc=Quit\n",
                   VERSION);
            return 0;
        }
    }

    /* Bake compact ~180 KiB glyph atlas once and immediately unload libfreetype */
    gfx_fonts_init();
    if (gfx_fonts_error()) {
        /* a window with no letters and no numbers helps nobody: say why and stop (exit 3,
           the tray shows it as a notification) */
        fprintf(stderr, "pc-panel-monitor: %s\n", gfx_fonts_error());
        return 3;
    }

    /* Headless PPM screenshot mode (same exact pure-C pixel pipeline!) */
    if (shot_path) {
        if (app.width == 1600 && app.height == 900) { app.width = 1920; app.height = 1080; }
        if (app.demo_mode) {
            data_fill_demo(&app.tm, app.demo_gaming);
        } else if (shot_wait > 0) {
            if (!data_start(&app.tm, !app.no_nvml, -1)) return 1;
            usleep((useconds_t)(shot_wait * 1e6));
            data_snapshot(&app.tm);
        } else {
            data_init(&app.tm, !app.no_nvml);
            data_sample(&app.tm);
            usleep(180000);
            data_sample(&app.tm);
        }
        uint32_t *fb = malloc((size_t)app.width * (size_t)app.height * 4);
        if (!fb) return 1;
        Gfx g;
        gfx_init(&g, fb, app.width, app.height);
        double t0 = mono_ms();
        render_frame(&g, &app.tm, &app.rs);
        double cold_ms = mono_ms() - t0;
        if (!app.demo_mode) data_update_self_rss(&app.tm);
        double t1 = mono_ms();
        render_frame(&g, &app.tm, &app.rs);
        double warm_ms = mono_ms() - t1;
        app.tm.draw_ms = warm_ms;
        render_frame(&g, &app.tm, &app.rs);
        gfx_write_ppm(&g, shot_path);
        free(fb);
        if (!app.demo_mode) {
            if (shot_wait > 0) data_stop();
            else data_shutdown();
        }
        gfx_fonts_free();
        printf("Rendered %dx%d PPM -> %s (cold=%.2f ms, warm=%.2f ms, pss=%.1f MiB, theme=%s, mode=%d)\n",
               app.width, app.height, shot_path, cold_ms, warm_ms, app.tm.self_mib, render_theme_name(app.rs.theme), (int)app.rs.mode);
        return 0;
    }

    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);
    struct sigaction sa_u1;
    memset(&sa_u1, 0, sizeof(sa_u1));
    sa_u1.sa_handler = on_usr1; /* no SA_RESTART so poll() wakes instantly */
    sigaction(SIGUSR1, &sa_u1, NULL);
    if (!app.demo_mode && !acquire_instance(&app, toggle_mode)) {
        fprintf(stderr, "pc-panel-monitor: already running%s\n", toggle_mode ? ", asked it to close" : "");
        return 0;
    }
    set_priority();
    lock_hot_memory();

    app.dpy = wl_display_connect(NULL);
    if (!app.dpy) {
        const char *st = getenv("XDG_SESSION_TYPE");
        if (!getenv("WAYLAND_DISPLAY") && st && !strcmp(st, "x11"))
            fprintf(stderr, "pc-panel-monitor: the window needs a Wayland session and this one is X11; "
                            "log in to a Wayland session (Plasma, GNOME, LXQt Wayland and others)\n");
        else
            fprintf(stderr, "pc-panel-monitor: cannot connect to the Wayland display%s%s\n",
                    getenv("WAYLAND_DISPLAY") ? " " : " (WAYLAND_DISPLAY is not set)",
                    getenv("WAYLAND_DISPLAY") ? getenv("WAYLAND_DISPLAY") : "");
        return 4;
    }
    app.xkb_ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    app.reg = wl_display_get_registry(app.dpy);
    wl_registry_add_listener(app.reg, &reg_listener, &app);
    wl_display_roundtrip(app.dpy);
    wl_display_roundtrip(app.dpy);

    if (!app.comp || !app.shm || !app.wm_base) {
        fprintf(stderr, "pc-panel-monitor: missing compositor/shm/xdg_wm_base\n");
        return 1;
    }

    app.wl_surf = wl_compositor_create_surface(app.comp);
    app.xdg_surf = xdg_wm_base_get_xdg_surface(app.wm_base, app.wl_surf);
    xdg_surface_add_listener(app.xdg_surf, &xdg_surf_listener, &app);
    app.toplevel = xdg_surface_get_toplevel(app.xdg_surf);
    xdg_toplevel_add_listener(app.toplevel, &toplevel_listener, &app);
    xdg_toplevel_set_title(app.toplevel, "PC Panel");
    xdg_toplevel_set_app_id(app.toplevel, "pc-panel");
    set_window_icon(&app);
    if (app.deco_mgr) {
        app.deco = zxdg_decoration_manager_v1_get_toplevel_decoration(app.deco_mgr, app.toplevel);
        zxdg_toplevel_decoration_v1_set_mode(app.deco, ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
    }
    app.rs.noutputs = app.noutputs;
    struct wl_output *init_out = resolve_output(&app);
    if (app.start_fullscreen) {
        xdg_toplevel_set_fullscreen(app.toplevel, init_out);
    }
    wl_surface_commit(app.wl_surf);
    wl_display_flush(app.dpy);

    /* Readings come from data.c threads, one a second; each one writes to efd. The demo
       only needs a clock tick. */
    int efd = app.demo_mode ? timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC)
                            : eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (efd < 0) return 1;
    if (app.demo_mode) {
        data_fill_demo(&app.tm, app.demo_gaming);
        set_timer(efd, DATA_PERIOD_S);
    } else if (!data_start(&app.tm, !app.no_nvml, efd)) {
        fprintf(stderr, "pc-panel-monitor: cannot start the reader threads\n");
        return 1;
    }
    double self_mib = 0;
    if (!app.demo_mode) {
        data_update_self_rss(&app.tm);
        self_mib = app.tm.self_mib;
    }
    double draw_ms = 0;
    app.tm.passo = DATA_PERIOD_S;
    int wl_fd = wl_display_get_fd(app.dpy);
    int ticks = 0;
    double t_self = mono_ms();

    while (!app.closed && !g_quit) {
        if (g_next_out) {
            g_next_out = 0;
            apply_action(&app, ACT_NEXT_OUTPUT);
        }
        if (app.dirty && app.configured && has_free_slot(&app)) {
            draw_and_commit(&app);
        }

        while (wl_display_prepare_read(app.dpy) != 0)
            wl_display_dispatch_pending(app.dpy);
        if (wl_display_flush(app.dpy) < 0 && errno != EAGAIN) {
            wl_display_cancel_read(app.dpy);
            break;
        }

        if (app.dirty && app.configured && has_free_slot(&app)) {
            wl_display_cancel_read(app.dpy);
            draw_and_commit(&app);
            continue;
        }

        struct pollfd fds[2] = {
            { .fd = wl_fd, .events = POLLIN },
            { .fd = efd,   .events = POLLIN }
        };
        int r = poll(fds, 2, -1);
        if (r < 0) {
            wl_display_cancel_read(app.dpy);
            if (errno == EINTR) continue;
            break;
        }
        if (fds[0].revents & (POLLERR | POLLHUP)) {
            wl_display_cancel_read(app.dpy);
            break;
        }
        if (fds[0].revents & POLLIN) {
            if (wl_display_read_events(app.dpy) < 0) break;
            wl_display_dispatch_pending(app.dpy);
        } else {
            wl_display_cancel_read(app.dpy);
        }
        if (fds[1].revents & POLLIN) {
            uint64_t exp = 0;
            (void)!read(efd, &exp, sizeof(exp));
            ticks++;
            if (app.rs.clean_result && mono_ms() >= app.clean_until) {
                app.rs.clean_result = 0;
                app.dirty = true;
            }
            bool refresh = ticks % app.rs.refresh == 0;
            if (app.demo_mode) {
                if (!refresh) continue;
                app.tm.t = (double)time(NULL);
                app.dirty = true;
            } else {
                int before = app.tm.worst_nv, n = app.tm.nalerts;
                if (!data_snapshot(&app.tm)) continue;
                /* Own footprint and draw time change every frame; show them once a minute
                   so those two numbers alone never force a redraw */
                if (ticks == 1 || mono_ms() - t_self >= 60000.0) {
                    t_self = mono_ms();
                    data_update_self_rss(&app.tm);
                    self_mib = app.tm.self_mib;
                    draw_ms = app.last_draw_ms;
                }
                app.tm.self_mib = self_mib;
                app.tm.draw_ms = draw_ms;
                app.tm.passo = DATA_PERIOD_S;
                if (refresh || before != app.tm.worst_nv || n != app.tm.nalerts ||
                    app.rs.clean_result || app.rs.alert_details) app.dirty = true;
                publish_alerts(&app, mono_ms());
            }
        }
    }

    if (!app.demo_mode) data_stop();
    close(efd);
    slot_destroy(&app.slots[0]);
    slot_destroy(&app.slots[1]);
    gfx_fonts_free();
    if (app.xkb_st) xkb_state_unref(app.xkb_st);
    if (app.xkb_map) xkb_keymap_unref(app.xkb_map);
    if (app.xkb_ctx) xkb_context_unref(app.xkb_ctx);
    if (app.icon_buf) wl_buffer_destroy(app.icon_buf);
    if (app.icon_mgr) xdg_toplevel_icon_manager_v1_destroy(app.icon_mgr);
    if (app.deco) zxdg_toplevel_decoration_v1_destroy(app.deco);
    if (app.toplevel) xdg_toplevel_destroy(app.toplevel);
    if (app.xdg_surf) xdg_surface_destroy(app.xdg_surf);
    if (app.wl_surf) wl_surface_destroy(app.wl_surf);
    if (app.lock_fd >= 0) {
        if (app.alerts_path[0]) unlink(app.alerts_path);
        unlink(app.pid_path);
        close(app.lock_fd);
    }
    wl_display_disconnect(app.dpy);
    return 0;
}

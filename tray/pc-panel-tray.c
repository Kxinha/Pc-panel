/* pc-panel-tray: ultra-lightweight tray icon for PC Panel (100% Pure C, ZERO Python, ZERO browser).
 *
 * Left click opens or closes the pure C 2D Wayland monitor (pc-panel-monitor).
 * When the monitor is closed, ONLY this ~0.5 MiB tray icon stays resident at 0.00% CPU / 0 MiB GPU.
 *
 * Menu:
 *   Open / Close monitor   launches or closes the native 2D C monitor
 *   Eco mode (no NVML)     switches between full RTX telemetry (~33 MiB) and ultra-low ~7 MiB mode
 *   Start with system      starts this tray icon automatically on login
 *   Quit                   closes the monitor (if open) and exits the tray icon (0 B total)
 *
 * MIT license.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <systemd/sd-bus.h>
#include <systemd/sd-event.h>
#include "icons.h"

#ifndef VERSION
#define VERSION "dev"
#endif
#define APP_ID "io.github.gabrielmf1998.PcPanel"
#define SNI_PATH "/StatusNotifierItem"
#define MENU_PATH "/MenuBar"
#define SNI_IFACE "org.kde.StatusNotifierItem"
#define MENU_IFACE "com.canonical.dbusmenu"

enum { M_ROOT, M_MONITOR, M_SWITCH_OUT, M_ECO, M_SEP1, M_AUTOSTART, M_SEP2, M_QUIT, M_COUNT };

static sd_bus *bus;
static sd_event *ev;
static char self_path[PATH_MAX], self_dir[PATH_MAX], monitor_path[PATH_MAX], icons_dir[PATH_MAX];
static char cfg_dir[PATH_MAX], conf_file[PATH_MAX], autostart_file[PATH_MAX], monitor_pid_file[PATH_MAX];
static int monitor_open;
static uint32_t revision = 1;
static struct stat st_self;
static sd_event_source *settle_timer;

static void reset_child(void)
{
    sigset_t none;
    sigemptyset(&none);
    sigprocmask(SIG_SETMASK, &none, NULL);
}

static void spawn_detached(char *const argv[])
{
    pid_t p = fork();
    if (p == 0) {
        reset_child();
        setsid();
        if (fork() == 0) {
            int n = open("/dev/null", O_RDWR);
            if (n >= 0) { dup2(n, 0); dup2(n, 1); dup2(n, 2); if (n > 2) close(n); }
            execvp(argv[0], argv);
            _exit(127);
        }
        _exit(0);
    }
    if (p > 0)
        while (waitpid(p, NULL, 0) < 0 && errno == EINTR)
            ;
}

static void emit_menu(void)
{
    revision++;
    sd_bus_emit_signal(bus, MENU_PATH, MENU_IFACE, "LayoutUpdated", "ui", revision, (int32_t)0);
}

static pid_t monitor_running_pid(void)
{
    int fd = open(monitor_pid_file, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return 0;
    if (flock(fd, LOCK_EX | LOCK_NB) == 0) {
        flock(fd, LOCK_UN);
        close(fd);
        return 0;
    }
    char buf[32] = "";
    ssize_t r = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (r <= 0)
        return 0;
    pid_t p = (pid_t)strtol(buf, NULL, 10);
    return (p > 1 && kill(p, 0) == 0) ? p : 0;
}

static void close_monitor(void)
{
    pid_t p = monitor_running_pid();
    if (p > 0) {
        kill(p, SIGTERM);
        for (int i = 0; i < 20; i++) {
            if (kill(p, 0) != 0) break;
            nanosleep(&(struct timespec){0, 25000000}, NULL);
        }
    }
    monitor_open = 0;
}

static int eco_mode_on(void)
{
    FILE *f = fopen(conf_file, "r");
    if (!f) return 0;
    char line[128];
    int eco = 0;
    while (fgets(line, sizeof line, f)) {
        if (strncmp(line, "eco=", 4) == 0)
            eco = atoi(line + 4) != 0;
    }
    fclose(f);
    return eco;
}

static void set_eco_mode(int on)
{
    int theme = 0, mode = 0, fs = 1;
    char output[64] = "";
    FILE *f = fopen(conf_file, "r");
    if (f) {
        char line[160];
        while (fgets(line, sizeof line, f)) {
            size_t n = strlen(line);
            while (n && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = 0;
            if (strncmp(line, "theme=", 6) == 0) theme = atoi(line + 6);
            else if (strncmp(line, "mode=", 5) == 0) mode = atoi(line + 5);
            else if (strncmp(line, "fullscreen=", 11) == 0) fs = atoi(line + 11) != 0;
            else if (strncmp(line, "output=", 7) == 0) snprintf(output, sizeof output, "%.63s", line + 7);
        }
        fclose(f);
    }
    mkdir(cfg_dir, 0755);
    char tmp[PATH_MAX + 8];
    snprintf(tmp, sizeof tmp, "%s.new", conf_file);
    f = fopen(tmp, "w");
    if (f) {
        fprintf(f, "theme=%d\nmode=%d\nfullscreen=%d\noutput=%s\neco=%d\n", theme, mode, fs, output, on ? 1 : 0);
        if (fclose(f) == 0) rename(tmp, conf_file);
        else unlink(tmp);
    }
    /* If monitor is open, relaunch so NVML is cleanly loaded/unloaded */
    if (monitor_running_pid() > 0) {
        close_monitor();
        char *argv[] = {monitor_path, NULL};
        spawn_detached(argv);
        monitor_open = 1;
    }
    sd_bus_emit_signal(bus, SNI_PATH, SNI_IFACE, "NewToolTip", "");
    emit_menu();
}

static void open_or_toggle_monitor(int toggle)
{
    if (toggle && monitor_running_pid() > 0) {
        close_monitor();
        sd_bus_emit_signal(bus, SNI_PATH, SNI_IFACE, "NewToolTip", "");
        emit_menu();
        return;
    }
    if (access(monitor_path, X_OK) != 0)
        return;
    char *argv[] = {monitor_path, NULL};
    spawn_detached(argv);
    monitor_open = 1;
    sd_bus_emit_signal(bus, SNI_PATH, SNI_IFACE, "NewToolTip", "");
    emit_menu();
}

static int refresh_state(void)
{
    int mon = monitor_running_pid() > 0;
    if (mon == monitor_open)
        return 0;
    monitor_open = mon;
    sd_bus_emit_signal(bus, SNI_PATH, SNI_IFACE, "NewToolTip", "");
    emit_menu();
    return 1;
}

/* ------------------------------------------------------------------ autostart */

static int autostart_on(void)
{
    char buf[4096];
    FILE *f = fopen(autostart_file, "r");
    if (!f) return 0;
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = 0;
    return !strstr(buf, "Hidden=true") && !strstr(buf, "X-GNOME-Autostart-enabled=false");
}

static void set_autostart(int on)
{
    if (on) {
        char tmp[PATH_MAX + 8], dir[PATH_MAX], exe[2 * PATH_MAX];
        size_t j = 0;
        for (const char *c = self_path; *c && j + 3 < sizeof exe; c++) {
            if (*c == '"' || *c == '\\' || *c == '`' || *c == '$')
                exe[j++] = '\\';
            exe[j++] = *c;
        }
        exe[j] = 0;
        snprintf(dir, sizeof dir, "%s", autostart_file);
        char *sl = strrchr(dir, '/');
        if (sl) { *sl = 0; mkdir(dir, 0755); }
        snprintf(tmp, sizeof tmp, "%s.new", autostart_file);
        FILE *f = fopen(tmp, "w");
        bool ok = false;
        if (f) {
            ok = fprintf(f, "[Desktop Entry]\nType=Application\nName=PC Panel\n"
                            "Comment=Pure C 2D hardware monitor tray icon\nExec=\"%s\"\nIcon=pc-panel\n"
                            "Terminal=false\nNoDisplay=true\nX-GNOME-Autostart-enabled=true\n", exe) >= 0;
            ok = (fclose(f) == 0) && ok;   /* closed exactly once, whatever happened */
        }
        if (ok) rename(tmp, autostart_file);
        else unlink(tmp);
    } else {
        unlink(autostart_file);
    }
    emit_menu();
}

/* ------------------------------------------------------------------ menu actions */

static void quit_app(void)
{
    close_monitor();
    sd_event_exit(ev, 0);
}

static void switch_monitor_output(void)
{
    pid_t p = monitor_running_pid();
    if (p > 0) {
        kill(p, SIGUSR1);
    } else {
        open_or_toggle_monitor(0);
    }
}

static int clicked(sd_event_source *s, void *u)
{
    int id = (int)(intptr_t)u;
    (void)s;
    if (id == M_MONITOR)
        open_or_toggle_monitor(1);
    else if (id == M_SWITCH_OUT)
        switch_monitor_output();
    else if (id == M_ECO)
        set_eco_mode(!eco_mode_on());
    else if (id == M_AUTOSTART)
        set_autostart(!autostart_on());
    else if (id == M_QUIT)
        quit_app();
    return 0;
}

static void schedule_click(int id, const char *event)
{
    if (!strcmp(event, "clicked"))
        sd_event_add_defer(ev, NULL, clicked, (void *)(intptr_t)id);
}

/* ------------------------------------------------------------------ StatusNotifierItem */

static int sni_prop(sd_bus *b, const char *path, const char *iface, const char *prop, sd_bus_message *reply,
                    void *u, sd_bus_error *err)
{
    (void)b; (void)path; (void)iface; (void)u; (void)err;
    if (!strcmp(prop, "Category")) return sd_bus_message_append(reply, "s", "SystemServices");
    if (!strcmp(prop, "Id")) return sd_bus_message_append(reply, "s", "pc-panel");
    if (!strcmp(prop, "Title")) return sd_bus_message_append(reply, "s", "PC Panel");
    if (!strcmp(prop, "Status")) return sd_bus_message_append(reply, "s", "Active");
    if (!strcmp(prop, "IconName") || !strcmp(prop, "AttentionIconName") || !strcmp(prop, "OverlayIconName"))
        return sd_bus_message_append(reply, "s", "");
    if (!strcmp(prop, "IconThemePath")) return sd_bus_message_append(reply, "s", icons_dir);
    if (!strcmp(prop, "IconPixmap") || !strcmp(prop, "AttentionIconPixmap")) {
        int r = sd_bus_message_open_container(reply, 'a', "(iiay)");
        for (int i = 0; r >= 0 && i < ICON_SIZES; i++) {
            int n = ICON_SIZE[i];
            if ((r = sd_bus_message_open_container(reply, 'r', "iiay")) < 0 ||
                (r = sd_bus_message_append(reply, "ii", n, n)) < 0 ||
                (r = sd_bus_message_append_array(reply, 'y', ICON_PX[0][i], (size_t)n * n * 4)) < 0)
                break;
            r = sd_bus_message_close_container(reply);
        }
        return r < 0 ? r : sd_bus_message_close_container(reply);
    }
    if (!strcmp(prop, "OverlayIconPixmap"))
        return sd_bus_message_append(reply, "a(iiay)", 0);
    if (!strcmp(prop, "ItemIsMenu")) return sd_bus_message_append(reply, "b", 0);
    if (!strcmp(prop, "Menu")) return sd_bus_message_append(reply, "o", MENU_PATH);
    if (!strcmp(prop, "WindowId")) return sd_bus_message_append(reply, "i", 0);
    if (!strcmp(prop, "ToolTip")) {
        const char *body = monitor_open
            ? (eco_mode_on() ? "Monitor open (Eco · ~7 MiB, 0 GPU)" : "Monitor open (Pure C 2D · 0 GPU)")
            : "Monitor closed (0% CPU · 0.5 MiB) · click to open";
        return sd_bus_message_append(reply, "(sa(iiay)ss)", "", 0, "PC Panel", body);
    }
    return -ENOENT;
}

static int sni_activate(sd_bus_message *m, void *u, sd_bus_error *err)
{
    (void)u; (void)err;
    open_or_toggle_monitor(1);
    return sd_bus_reply_method_return(m, "");
}

static int sni_ignore(sd_bus_message *m, void *u, sd_bus_error *err)
{
    (void)u; (void)err;
    return sd_bus_reply_method_return(m, "");
}

static const sd_bus_vtable sni_vtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_PROPERTY("Category", "s", sni_prop, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Id", "s", sni_prop, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Title", "s", sni_prop, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Status", "s", sni_prop, 0, SD_BUS_VTABLE_PROPERTY_EMITS_INVALIDATION),
    SD_BUS_PROPERTY("WindowId", "i", sni_prop, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("IconName", "s", sni_prop, 0, SD_BUS_VTABLE_PROPERTY_EMITS_INVALIDATION),
    SD_BUS_PROPERTY("IconThemePath", "s", sni_prop, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("IconPixmap", "a(iiay)", sni_prop, 0, SD_BUS_VTABLE_PROPERTY_EMITS_INVALIDATION),
    SD_BUS_PROPERTY("OverlayIconName", "s", sni_prop, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("OverlayIconPixmap", "a(iiay)", sni_prop, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("AttentionIconName", "s", sni_prop, 0, SD_BUS_VTABLE_PROPERTY_EMITS_INVALIDATION),
    SD_BUS_PROPERTY("AttentionIconPixmap", "a(iiay)", sni_prop, 0, SD_BUS_VTABLE_PROPERTY_EMITS_INVALIDATION),
    SD_BUS_PROPERTY("ToolTip", "(sa(iiay)ss)", sni_prop, 0, SD_BUS_VTABLE_PROPERTY_EMITS_INVALIDATION),
    SD_BUS_PROPERTY("ItemIsMenu", "b", sni_prop, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Menu", "o", sni_prop, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_METHOD("Activate", "ii", "", sni_activate, 0),
    SD_BUS_METHOD("SecondaryActivate", "ii", "", sni_ignore, 0),
    SD_BUS_METHOD("ContextMenu", "ii", "", sni_ignore, 0),
    SD_BUS_METHOD("Scroll", "is", "", sni_ignore, 0),
    SD_BUS_SIGNAL("NewTitle", "", 0),
    SD_BUS_SIGNAL("NewIcon", "", 0),
    SD_BUS_SIGNAL("NewAttentionIcon", "", 0),
    SD_BUS_SIGNAL("NewToolTip", "", 0),
    SD_BUS_SIGNAL("NewStatus", "s", 0),
    SD_BUS_VTABLE_END
};

/* ------------------------------------------------------------------ dbusmenu */

static int put_s(sd_bus_message *m, const char *k, const char *v)
{
    return sd_bus_message_append(m, "{sv}", k, "s", v);
}

static int append_props(sd_bus_message *m, int id)
{
    int r = sd_bus_message_open_container(m, 'a', "{sv}");
    if (r < 0) return r;
    switch (id) {
    case M_ROOT:
        put_s(m, "children-display", "submenu");
        break;
    case M_MONITOR:
        put_s(m, "label", monitor_open ? "Close monitor" : "Open monitor");
        put_s(m, "icon-name", monitor_open ? "window-close" : "video-display");
        break;
    case M_SWITCH_OUT:
        put_s(m, "label", "Switch display (next screen)");
        put_s(m, "icon-name", "preferences-desktop-display");
        break;
    case M_ECO:
        put_s(m, "label", "Eco mode (~7 MiB, no NVML)");
        put_s(m, "toggle-type", "checkmark");
        sd_bus_message_append(m, "{sv}", "toggle-state", "i", (int32_t)eco_mode_on());
        break;
    case M_SEP1:
    case M_SEP2:
        put_s(m, "type", "separator");
        break;
    case M_AUTOSTART:
        put_s(m, "label", "Start with system");
        put_s(m, "toggle-type", "checkmark");
        sd_bus_message_append(m, "{sv}", "toggle-state", "i", (int32_t)autostart_on());
        break;
    case M_QUIT:
        put_s(m, "label", "Quit");
        put_s(m, "icon-name", "application-exit");
        break;
    }
    return sd_bus_message_close_container(m);
}

static int append_node(sd_bus_message *m, int id, int with_children)
{
    sd_bus_message_open_container(m, 'r', "ia{sv}av");
    sd_bus_message_append(m, "i", (int32_t)id);
    append_props(m, id);
    sd_bus_message_open_container(m, 'a', "v");
    if (with_children)
        for (int c = M_MONITOR; c < M_COUNT; c++) {
            sd_bus_message_open_container(m, 'v', "(ia{sv}av)");
            append_node(m, c, 0);
            sd_bus_message_close_container(m);
        }
    sd_bus_message_close_container(m);
    return sd_bus_message_close_container(m);
}

static int send_reply(sd_bus_message *reply, int r)
{
    if (r >= 0) r = sd_bus_message_send(reply);
    sd_bus_message_unref(reply);
    return r;
}

static int menu_get_layout(sd_bus_message *m, void *u, sd_bus_error *err)
{
    (void)u; (void)err;
    int32_t parent = 0, depth = -1;
    sd_bus_message *reply = NULL;
    int r = sd_bus_message_read(m, "ii", &parent, &depth);
    if (r < 0) return r;
    if (parent < 0 || parent >= M_COUNT)
        return sd_bus_reply_method_errorf(m, "com.canonical.dbusmenu.Error", "no item %d", parent);
    refresh_state();
    r = sd_bus_message_new_method_return(m, &reply);
    if (r < 0) return r;
    r = sd_bus_message_append(reply, "u", revision);
    if (r >= 0) r = append_node(reply, parent, parent == M_ROOT && depth != 0);
    return send_reply(reply, r);
}

static int menu_group_props(sd_bus_message *m, void *u, sd_bus_error *err)
{
    (void)u; (void)err;
    const int32_t *ids = NULL;
    size_t size = 0;
    sd_bus_message *reply = NULL;
    int r = sd_bus_message_read_array(m, 'i', (const void **)&ids, &size);
    if (r < 0) return r;
    size /= sizeof(int32_t);
    r = sd_bus_message_new_method_return(m, &reply);
    if (r < 0) return r;
    r = sd_bus_message_open_container(reply, 'a', "(ia{sv})");
    for (int id = M_ROOT; id < M_COUNT && r >= 0; id++) {
        int want = size == 0;
        for (size_t i = 0; i < size; i++) want |= ids[i] == id;
        if (!want) continue;
        sd_bus_message_open_container(reply, 'r', "ia{sv}");
        sd_bus_message_append(reply, "i", (int32_t)id);
        append_props(reply, id);
        r = sd_bus_message_close_container(reply);
    }
    if (r >= 0) r = sd_bus_message_close_container(reply);
    return send_reply(reply, r);
}

static int menu_get_property(sd_bus_message *m, void *u, sd_bus_error *err)
{
    (void)u; (void)err;
    int32_t id;
    const char *name;
    int r = sd_bus_message_read(m, "is", &id, &name);
    if (r < 0) return r;
    if (!strcmp(name, "label") && id == M_MONITOR)
        return sd_bus_reply_method_return(m, "v", "s", monitor_open ? "Close monitor" : "Open monitor");
    if (!strcmp(name, "icon-name") && id == M_MONITOR)
        return sd_bus_reply_method_return(m, "v", "s", monitor_open ? "window-close" : "video-display");
    if (!strcmp(name, "label") && id == M_SWITCH_OUT)
        return sd_bus_reply_method_return(m, "v", "s", "Switch display (next screen)");
    if (!strcmp(name, "icon-name") && id == M_SWITCH_OUT)
        return sd_bus_reply_method_return(m, "v", "s", "preferences-desktop-display");
    if (!strcmp(name, "label") && id == M_ECO)
        return sd_bus_reply_method_return(m, "v", "s", "Eco mode (~7 MiB, no NVML)");
    if (!strcmp(name, "toggle-state") && id == M_ECO)
        return sd_bus_reply_method_return(m, "v", "i", (int32_t)eco_mode_on());
    if (!strcmp(name, "label") && id == M_AUTOSTART)
        return sd_bus_reply_method_return(m, "v", "s", "Start with system");
    if (!strcmp(name, "toggle-state") && id == M_AUTOSTART)
        return sd_bus_reply_method_return(m, "v", "i", (int32_t)autostart_on());
    if (!strcmp(name, "label") && id == M_QUIT)
        return sd_bus_reply_method_return(m, "v", "s", "Quit");
    return sd_bus_reply_method_errorf(m, "com.canonical.dbusmenu.Error", "no property %s", name);
}

static int menu_event(sd_bus_message *m, void *u, sd_bus_error *err)
{
    (void)u; (void)err;
    int32_t id;
    const char *event;
    int r = sd_bus_message_read(m, "is", &id, &event);
    if (r < 0) return r;
    schedule_click(id, event);
    return sd_bus_reply_method_return(m, "");
}

static int menu_event_group(sd_bus_message *m, void *u, sd_bus_error *err)
{
    (void)u; (void)err;
    int r = sd_bus_message_enter_container(m, 'a', "(isvu)");
    if (r < 0) return r;
    while ((r = sd_bus_message_enter_container(m, 'r', "isvu")) > 0) {
        int32_t id;
        const char *event;
        if (sd_bus_message_read(m, "is", &id, &event) >= 0)
            schedule_click(id, event);
        sd_bus_message_skip(m, "vu");
        sd_bus_message_exit_container(m);
    }
    sd_bus_message_exit_container(m);
    return sd_bus_reply_method_return(m, "ai", 0);
}

static int menu_about_to_show(sd_bus_message *m, void *u, sd_bus_error *err)
{
    (void)u; (void)err;
    return sd_bus_reply_method_return(m, "b", refresh_state());
}

static int menu_about_to_show_group(sd_bus_message *m, void *u, sd_bus_error *err)
{
    (void)u; (void)err;
    if (refresh_state())
        return sd_bus_reply_method_return(m, "aiai", 1, (int32_t)0, 0);
    return sd_bus_reply_method_return(m, "aiai", 0, 0);
}

static int menu_prop(sd_bus *b, const char *path, const char *iface, const char *prop, sd_bus_message *reply,
                     void *u, sd_bus_error *err)
{
    (void)b; (void)path; (void)iface; (void)u; (void)err;
    if (!strcmp(prop, "Version")) return sd_bus_message_append(reply, "u", (uint32_t)3);
    if (!strcmp(prop, "TextDirection")) return sd_bus_message_append(reply, "s", "ltr");
    if (!strcmp(prop, "Status")) return sd_bus_message_append(reply, "s", "normal");
    if (!strcmp(prop, "IconThemePath")) return sd_bus_message_append(reply, "as", 0);
    return -ENOENT;
}

static const sd_bus_vtable menu_vtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_PROPERTY("Version", "u", menu_prop, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("TextDirection", "s", menu_prop, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("Status", "s", menu_prop, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_PROPERTY("IconThemePath", "as", menu_prop, 0, SD_BUS_VTABLE_PROPERTY_CONST),
    SD_BUS_METHOD("GetLayout", "iias", "u(ia{sv}av)", menu_get_layout, 0),
    SD_BUS_METHOD("GetGroupProperties", "aias", "a(ia{sv})", menu_group_props, 0),
    SD_BUS_METHOD("GetProperty", "is", "v", menu_get_property, 0),
    SD_BUS_METHOD("Event", "isvu", "", menu_event, 0),
    SD_BUS_METHOD("EventGroup", "a(isvu)", "ai", menu_event_group, 0),
    SD_BUS_METHOD("AboutToShow", "i", "b", menu_about_to_show, 0),
    SD_BUS_METHOD("AboutToShowGroup", "ai", "aiai", menu_about_to_show_group, 0),
    SD_BUS_SIGNAL("LayoutUpdated", "ui", 0),
    SD_BUS_SIGNAL("ItemsPropertiesUpdated", "a(ia{sv})a(ias)", 0),
    SD_BUS_SIGNAL("ItemActivationRequested", "iu", 0),
    SD_BUS_VTABLE_END
};

/* ------------------------------------------------------------------ tray host & self-update watcher */

static void register_item(void)
{
    const char *me = NULL;
    sd_bus_get_unique_name(bus, &me);
    sd_bus_call_method_async(bus, NULL, "org.kde.StatusNotifierWatcher", "/StatusNotifierWatcher",
                             "org.kde.StatusNotifierWatcher", "RegisterStatusNotifierItem", NULL, NULL, "s", me);
}

static int watcher_changed(sd_bus_message *m, void *u, sd_bus_error *err)
{
    (void)u; (void)err;
    const char *name, *old, *now;
    if (sd_bus_message_read(m, "sss", &name, &old, &now) >= 0 && *now)
        register_item();
    return 0;
}

static int same_file(const char *path, const struct stat *old)
{
    struct stat st;
    return stat(path, &st) != 0 || (st.st_ino == old->st_ino && st.st_mtim.tv_sec == old->st_mtim.tv_sec &&
                                    st.st_mtim.tv_nsec == old->st_mtim.tv_nsec);
}

static int files_settled(sd_event_source *s, uint64_t usec, void *u)
{
    (void)s; (void)usec; (void)u;
    if (!same_file(self_path, &st_self) && access(self_path, X_OK) == 0) {
        sd_bus_release_name(bus, APP_ID);
        sd_bus_flush(bus);
        setenv("PC_PANEL_TRAY_REEXEC", "1", 1);
        execl(self_path, self_path, (char *)NULL);
        sd_bus_request_name(bus, APP_ID, 0);
    }
    return 0;
}

static int inotify_ready(sd_event_source *s, int fd, uint32_t revents, void *u)
{
    (void)s; (void)revents; (void)u;
    char buf[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
    const char *self_name = strrchr(self_path, '/') + 1;
    int hit = 0;
    ssize_t n;
    while ((n = read(fd, buf, sizeof buf)) > 0)
        for (char *p = buf; p < buf + n; p += sizeof(struct inotify_event) + ((struct inotify_event *)p)->len) {
            struct inotify_event *e = (struct inotify_event *)p;
            if (e->len && !strcmp(e->name, self_name)) hit = 1;
        }
    if (!hit) return 0;
    if (settle_timer) {
        sd_event_source_set_time_relative(settle_timer, 3000000);
        sd_event_source_set_enabled(settle_timer, SD_EVENT_ONESHOT);
    } else {
        sd_event_add_time_relative(ev, &settle_timer, CLOCK_MONOTONIC, 3000000, 0, files_settled, NULL);
    }
    return 0;
}

static void watch_self(void)
{
    int fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (fd < 0) return;
    inotify_add_watch(fd, self_dir, IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE);
    stat(self_path, &st_self);
    sd_event_add_io(ev, NULL, fd, EPOLLIN, inotify_ready, NULL);
}

static int on_signal(sd_event_source *s, const struct signalfd_siginfo *si, void *u)
{
    (void)s; (void)si; (void)u;
    sd_event_exit(ev, 0);
    return 0;
}

static void setup_paths(void)
{
    const char *home = getenv("HOME"), *xdg = getenv("XDG_CONFIG_HOME");
    char base[PATH_MAX];
    if (!realpath("/proc/self/exe", self_path))
        snprintf(self_path, sizeof self_path, "/usr/bin/pc-panel-tray");
    snprintf(self_dir, sizeof self_dir, "%s", self_path);
    *strrchr(self_dir, '/') = 0;
    snprintf(monitor_path, sizeof monitor_path, "%s/pc-panel-monitor", self_dir);
    snprintf(base, sizeof base, "%s/../share/icons", self_dir);
    if (!realpath(base, icons_dir)) icons_dir[0] = 0;
    if (xdg && *xdg == '/') snprintf(base, sizeof base, "%s", xdg);
    else snprintf(base, sizeof base, "%s/.config", home ? home : "/tmp");
    snprintf(cfg_dir, sizeof cfg_dir, "%s/pc-panel", base);
    snprintf(conf_file, sizeof conf_file, "%s/monitor.conf", cfg_dir);
    snprintf(autostart_file, sizeof autostart_file, "%s/autostart/pc-panel.desktop", base);
    const char *run = getenv("XDG_RUNTIME_DIR");
    snprintf(monitor_pid_file, sizeof monitor_pid_file, "%s/pc-panel/monitor.pid",
             (run && *run == '/') ? run : "/tmp");
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "--version")) {
        puts("pc-panel-tray " VERSION);
        return 0;
    }
    if (argc > 1) {
        fprintf(stderr, "usage: pc-panel-tray [--version]\n");
        return 2;
    }
    setup_paths();
    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGTERM); sigaddset(&mask, SIGINT); sigaddset(&mask, SIGHUP);
    sigprocmask(SIG_BLOCK, &mask, NULL);
    signal(SIGPIPE, SIG_IGN);

    if (sd_event_default(&ev) < 0 || sd_bus_open_user(&bus) < 0) {
        fprintf(stderr, "pc-panel-tray: no D-Bus session bus\n");
        return 1;
    }
    int r = sd_bus_request_name(bus, APP_ID, 0);
    for (int i = 0; r == -EEXIST && getenv("PC_PANEL_TRAY_REEXEC") && i < 20; i++) {
        nanosleep(&(struct timespec){0, 200000000}, NULL);
        r = sd_bus_request_name(bus, APP_ID, 0);
    }
    unsetenv("PC_PANEL_TRAY_REEXEC");
    if (r == -EEXIST) {
        /* already running: open or toggle the native C monitor */
        sd_bus_call_method(bus, APP_ID, SNI_PATH, SNI_IFACE, "Activate", NULL, NULL, "ii", (int32_t)0, (int32_t)0);
        sd_bus_flush_close_unref(bus);
        sd_event_unref(ev);
        return 0;
    }

    monitor_open = monitor_running_pid() > 0;
    sd_bus_add_object_vtable(bus, NULL, SNI_PATH, SNI_IFACE, sni_vtable, NULL);
    sd_bus_add_object_vtable(bus, NULL, MENU_PATH, MENU_IFACE, menu_vtable, NULL);
    sd_bus_add_match(bus, NULL, "type='signal',sender='org.freedesktop.DBus',interface='org.freedesktop.DBus',"
                     "member='NameOwnerChanged',arg0='org.kde.StatusNotifierWatcher'", watcher_changed, NULL);
    sd_bus_attach_event(bus, ev, SD_EVENT_PRIORITY_NORMAL);
    sd_event_add_signal(ev, NULL, SIGTERM, on_signal, NULL);
    sd_event_add_signal(ev, NULL, SIGINT, on_signal, NULL);
    sd_event_add_signal(ev, NULL, SIGHUP, on_signal, NULL);
    register_item();
    watch_self();

    sd_event_loop(ev);

    sd_bus_flush_close_unref(bus);
    sd_event_unref(ev);
    return 0;
}

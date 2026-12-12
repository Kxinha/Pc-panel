/* pc-panel-tray: lightweight tray icon for PC Panel (pure C on sd-bus).
 *
 * Left click opens or closes the pure C 2D Wayland monitor (pc-panel-monitor).
 * With the window closed, the tray keeps watching what can freeze the desktop (CPU, RAM and
 * memory stalls, disks and storage stalls, GPU heat, VRAM) every 2 s (tray/watch.c) and
 * animates its icon on an alert. With the window open it shows the window's own alerts.
 *
 * Menu:
 *   (status)                     worst alert now, or "No freeze risk"
 *   Open / Close monitor         launches or closes the native 2D C monitor
 *   Switch display               moves the monitor to the next screen
 *   Eco mode (no NVML)           no NVIDIA library in the window, no NVIDIA probe in the tray
 *   Fans                         per fan: automatic, curves, fixed, maximum (tray/fans.c)
 *   Keep in tray when closed     closing the window leaves the tray watching; off = closing quits
 *   Animate alerts               pulse the icon while an alert is on
 *   Start with system            starts this tray icon automatically on login
 *   Check for updates            runs pc-panel-update: downloads, checks and installs the release
 *   Check for updates every day  the same script looks on its own, quietly
 *   Quit                         closes the monitor (if open) and exits the tray icon
 *
 * MIT license.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <systemd/sd-bus.h>
#include <systemd/sd-event.h>
#include "fans.h"
#include "icon.h"
#include "watch.h"

#ifndef SYS_pidfd_open
#define SYS_pidfd_open 434
#endif
#ifndef P_PIDFD
#define P_PIDFD 3
#endif

#ifndef VERSION
#define VERSION "dev"
#endif
#define APP_ID "io.github.gabrielmf1998.PcPanel"
#define SNI_PATH "/StatusNotifierItem"
#define MENU_PATH "/MenuBar"
#define SNI_IFACE "org.kde.StatusNotifierItem"
#define MENU_IFACE "com.canonical.dbusmenu"
#define APP_PATH "/io/github/gabrielmf1998/PcPanel"

enum { M_ROOT, M_STATUS, M_SEP0, M_MONITOR, M_SWITCH_OUT, M_ECO, M_SEP1, M_KEEP, M_ANIM, M_AUTOSTART, M_DAILY,
       M_SEP2, M_UPDATE, M_QUIT, M_COUNT };

static sd_bus *bus;
static sd_event *ev;
static char self_path[PATH_MAX], self_dir[PATH_MAX], monitor_path[PATH_MAX], icons_dir[PATH_MAX];
static char cfg_dir[PATH_MAX], conf_file[PATH_MAX], autostart_file[PATH_MAX], monitor_pid_file[PATH_MAX];
static char tray_conf[PATH_MAX], alerts_file[PATH_MAX], monitor_log[PATH_MAX];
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

static void notify(const char *summary, const char *body, int critical);

static void emit_menu(void)
{
    revision++;
    sd_bus_emit_signal(bus, MENU_PATH, MENU_IFACE, "LayoutUpdated", "ui", revision, (int32_t)0);
}

static int children_of(int id, int *out, int max);
static int all_ids(int id, int *out, int n, int max);
static int append_props(sd_bus_message *m, int id);

/* After a fan choice. Plasma keeps the items of a submenu between openings, and Qt has
   already checked the clicked radio item by itself, so the one checked before would stay
   checked too. Every fan item gets its state again (ItemsPropertiesUpdated) and every fan
   submenu is laid out again (LayoutUpdated with that submenu as parent). */
static void emit_fans_changed(void)
{
    int ids[512];
    int n = all_ids(FAN_ID_BASE, ids, 0, 512);
    sd_bus_message *m = NULL;
    if (sd_bus_message_new_signal(bus, &m, MENU_PATH, MENU_IFACE, "ItemsPropertiesUpdated") >= 0) {
        int r = sd_bus_message_open_container(m, 'a', "(ia{sv})");
        for (int i = 0; i < n && r >= 0; i++) {
            r = sd_bus_message_open_container(m, 'r', "ia{sv}");
            if (r >= 0) r = sd_bus_message_append(m, "i", (int32_t)ids[i]);
            if (r >= 0) r = append_props(m, ids[i]);
            if (r >= 0) r = sd_bus_message_close_container(m);
        }
        if (r >= 0) r = sd_bus_message_close_container(m);
        if (r >= 0) r = sd_bus_message_append(m, "a(ias)", 0);
        if (r >= 0) sd_bus_send(bus, m, NULL);
        sd_bus_message_unref(m);
    }
    revision++;
    sd_bus_emit_signal(bus, MENU_PATH, MENU_IFACE, "LayoutUpdated", "ui", revision, (int32_t)0);
    for (int i = 0; i < n; i++) {
        int kids[64];
        if (children_of(ids[i], kids, 64) > 0)
            sd_bus_emit_signal(bus, MENU_PATH, MENU_IFACE, "LayoutUpdated", "ui", revision, (int32_t)ids[i]);
    }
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

/* ------------------------------------------------------------------ tray settings */

static int keep_in_tray = 1, animate = 1, update_daily = 1;

static void load_tray_conf(void)
{
    FILE *f = fopen(tray_conf, "r");
    if (!f) return;
    char line[96];
    while (fgets(line, sizeof line, f)) {
        if (!strncmp(line, "keep_in_tray=", 13)) keep_in_tray = atoi(line + 13) != 0;
        else if (!strncmp(line, "animate=", 8)) animate = atoi(line + 8) != 0;
        else if (!strncmp(line, "update_daily=", 13)) update_daily = atoi(line + 13) != 0;
    }
    fclose(f);
}

static void save_tray_conf(void)
{
    mkdir(cfg_dir, 0755);
    char tmp[PATH_MAX + 8];
    snprintf(tmp, sizeof tmp, "%s.new", tray_conf);
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    fprintf(f, "keep_in_tray=%d\nanimate=%d\nupdate_daily=%d\n", keep_in_tray, animate, update_daily);
    if (fclose(f) == 0) rename(tmp, tray_conf);
    else unlink(tmp);
}

/* ------------------------------------------------------------------ the monitor window */

/* The running window is watched through a pidfd: when it closes by itself (X, Esc, Q) and
   "Keep in tray" is off, the tray quits with it. A close the tray asked for does not count. */
static struct {
    pid_t pid;
    int fd;
    sd_event_source *src;
    int expected;   /* the tray closed it (toggle, Eco relaunch, Quit) */
} mon = {0, -1, NULL, 0};

static void emit_tip(void);

static void unwatch_monitor(void)
{
    if (mon.src) sd_event_source_disable_unref(mon.src);
    if (mon.fd >= 0) close(mon.fd);
    mon.src = NULL;
    mon.fd = -1;
    mon.pid = 0;
    mon.expected = 0;
}

static int monitor_exited(sd_event_source *s, int fd, uint32_t revents, void *u)
{
    (void)s; (void)revents; (void)u;
    siginfo_t si;
    memset(&si, 0, sizeof si);
    /* Reaps it when it is our child; otherwise (started before a re-exec, or by hand) ECHILD */
    int ours = waitid((idtype_t)P_PIDFD, (id_t)fd, &si, WEXITED | WNOHANG) == 0 && si.si_pid != 0;
    int by_user = !mon.expected && (!ours || (si.si_code == CLD_EXITED && si.si_status == 0));
    /* it could not start or it crashed: say why instead of a click that does nothing */
    if (ours && !mon.expected && !(si.si_code == CLD_EXITED && si.si_status == 0)) {
        char msg[400] = "", line[400];
        FILE *f = fopen(monitor_log, "r");
        while (f && fgets(line, sizeof line, f))
            if (line[0] != '\n') snprintf(msg, sizeof msg, "%s", line);
        if (f) fclose(f);
        msg[strcspn(msg, "\n")] = 0;
        const char *body = !strncmp(msg, "pc-panel-monitor: ", 18) ? msg + 18 : msg;
        char fallback[96];
        if (!*body) {
            if (si.si_code == CLD_EXITED) snprintf(fallback, sizeof fallback, "It stopped with code %d.", si.si_status);
            else snprintf(fallback, sizeof fallback, "It was stopped by signal %d.", si.si_status);
            body = fallback;
        }
        notify("PC Panel window could not run", body, 1);
        by_user = 0;   /* the tray stays, so the user can read and act on it */
    }
    unwatch_monitor();
    monitor_open = 0;
    emit_tip();
    emit_menu();
    if (by_user && !keep_in_tray) sd_event_exit(ev, 0);
    return 0;
}

static void watch_monitor(pid_t p)
{
    if (p <= 0 || p == mon.pid) return;
    unwatch_monitor();
    int fd = (int)syscall(SYS_pidfd_open, p, 0);
    if (fd < 0) return;   /* kernel < 5.3: no automatic quit, everything else works */
    mon.pid = p;
    mon.fd = fd;
    if (sd_event_add_io(ev, &mon.src, fd, EPOLLIN, monitor_exited, NULL) < 0) unwatch_monitor();
}

static void spawn_monitor(void)
{
    if (access(monitor_path, X_OK) != 0) return;
    pid_t p = fork();
    if (p == 0) {
        reset_child();
        setsid();
        int n = open("/dev/null", O_RDWR);
        if (n >= 0) { dup2(n, 0); dup2(n, 1); if (n > 2) close(n); }
        /* its error messages, read back if it fails to start */
        int lg = open(monitor_log, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        if (lg >= 0) { dup2(lg, 2); close(lg); }
        else if ((n = open("/dev/null", O_WRONLY)) >= 0) { dup2(n, 2); if (n > 2) close(n); }
        execl(monitor_path, monitor_path, (char *)NULL);
        _exit(127);
    }
    if (p > 0) {
        watch_monitor(p);
        monitor_open = 1;
    }
}

static void close_monitor(void)
{
    pid_t p = monitor_running_pid();
    if (p <= 0 && mon.pid > 0 && kill(mon.pid, 0) == 0) p = mon.pid;
    if (p > 0) {
        if (p == mon.pid) mon.expected = 1;
        kill(p, SIGTERM);
        for (int i = 0; i < 20; i++) {
            /* a child of ours stays a zombie (kill() still works) until reaped */
            pid_t w = waitpid(p, NULL, WNOHANG);
            if (w == p || (w < 0 && kill(p, 0) != 0)) break;
            nanosleep(&(struct timespec){0, 25000000}, NULL);
        }
        if (p == mon.pid && kill(p, 0) != 0) unwatch_monitor();
    }
    monitor_open = 0;
}

static int eco_mode_on(void)
{
    static struct timespec seen;
    static ino_t seen_ino;
    static int cached, have;
    struct stat st;
    if (stat(conf_file, &st) != 0) { have = 0; return 0; }
    if (have && st.st_ino == seen_ino && st.st_mtim.tv_sec == seen.tv_sec && st.st_mtim.tv_nsec == seen.tv_nsec)
        return cached;
    FILE *f = fopen(conf_file, "r");
    if (!f) { have = 0; return 0; }
    char line[128];
    int eco = 0;
    while (fgets(line, sizeof line, f)) {
        if (strncmp(line, "eco=", 4) == 0)
            eco = atoi(line + 4) != 0;
    }
    fclose(f);
    seen = st.st_mtim;
    seen_ino = st.st_ino;
    cached = eco;
    have = 1;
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
    if (on) watch_clear_nvidia();
    /* If monitor is open, relaunch so NVML is cleanly loaded/unloaded */
    if (monitor_running_pid() > 0) {
        close_monitor();
        spawn_monitor();
    }
    emit_tip();
    emit_menu();
}

static void open_or_toggle_monitor(int toggle)
{
    pid_t p = monitor_running_pid();
    if (p <= 0 && mon.pid > 0 && kill(mon.pid, 0) == 0) p = mon.pid;
    if (p > 0) {
        if (toggle) close_monitor();
    } else {
        spawn_monitor();
    }
    emit_tip();
    emit_menu();
}

static int refresh_state(void)
{
    pid_t p = monitor_running_pid();
    if (p > 0) watch_monitor(p);
    int mon_on = p > 0;
    if (mon_on == monitor_open)
        return 0;
    monitor_open = mon_on;
    emit_tip();
    emit_menu();
    return 1;
}

/* ------------------------------------------------------------------ alerts and animation */

static Telemetry tm;               /* the tray's own readings (only the fields watch.c fills) */
static struct {
    int level;                     /* worst of the freeze alerts, 0..3 */
    char badge;                    /* part of the worst one: C R V G D */
    char tip[640];                 /* one alert per line */
    char status[100];              /* first menu line */
    double onset;                  /* when level or badge last changed */
    int from_window;               /* readings come from the open window */
} cur;
static char menu_status_sent[100];
static int frame;                  /* animation frame */
static sd_event_source *tick_src, *anim_src, *probe_src;
static int probe_fd = -1;
static double probe_started, next_probe;
static int used_window;

static double mono_now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + t.tv_nsec / 1e9;
}

/* Network and headset battery are in the window; they cannot freeze the desktop */
static char badge_of(int kind)
{
    switch (kind) {
    case ALERT_CPU_TEMP: case ALERT_CPU_LOAD: case ALERT_CPU_STALL: return 'C';
    case ALERT_GPU_TEMP: return 'G';
    case ALERT_VRAM: return 'V';
    case ALERT_RAM: case ALERT_RAM_STALL: case ALERT_SWAP_FILE: return 'R';
    case ALERT_DISK_BUSY: case ALERT_IO_STALL: return 'D';
    default: return 0;
    }
}

/* Animation speed: frames per cycle and frame time. Warnings pulse for a few seconds and then
   hold still; serious and critical ones pulse for as long as they last. */
#define ANIM_FRAMES 6
static uint64_t frame_usec(int level) { return level >= 3 ? 200000 : 330000; }
static int anim_running(void)
{
    return animate && cur.level > 0 && (cur.level >= 2 || mono_now() - cur.onset < 8.0);
}

static double pulse_now(void)
{
    if (!anim_running()) return 0;
    return (1 - cos(2 * M_PI * frame / ANIM_FRAMES)) / 2;
}

static int anim_tick(sd_event_source *s, uint64_t usec, void *u)
{
    (void)usec; (void)u;
    if (!anim_running()) {
        frame = 0;
        sd_event_source_set_enabled(s, SD_EVENT_OFF);
        sd_bus_emit_signal(bus, SNI_PATH, SNI_IFACE, "NewIcon", "");   /* settle on the still icon */
        return 0;
    }
    frame = (frame + 1) % ANIM_FRAMES;
    sd_event_source_set_time_relative(s, frame_usec(cur.level));
    sd_event_source_set_enabled(s, SD_EVENT_ONESHOT);
    sd_bus_emit_signal(bus, SNI_PATH, SNI_IFACE, "NewIcon", "");
    if (cur.level >= 3) sd_bus_emit_signal(bus, SNI_PATH, SNI_IFACE, "NewAttentionIcon", "");
    return 0;
}

static void anim_update(void)
{
    if (!anim_running()) {
        if (anim_src) sd_event_source_set_enabled(anim_src, SD_EVENT_OFF);
        frame = 0;
        return;
    }
    if (!anim_src) {
        /* 20 ms slack: the kernel may batch the wakeup with others */
        sd_event_add_time_relative(ev, &anim_src, CLOCK_MONOTONIC, frame_usec(cur.level), 20000, anim_tick, NULL);
        return;
    }
    int on = SD_EVENT_OFF;
    sd_event_source_get_enabled(anim_src, &on);
    if (on == SD_EVENT_OFF) {
        sd_event_source_set_time_relative(anim_src, frame_usec(cur.level));
        sd_event_source_set_enabled(anim_src, SD_EVENT_ONESHOT);
    }
}

static void emit_tip(void)
{
    sd_bus_emit_signal(bus, SNI_PATH, SNI_IFACE, "NewToolTip", "");
}

/* New alert list: kinds[], levels[] and texts[] of n alerts, worst first */
static void apply_alerts(int n, const int *kinds, const int *levels, char texts[][96])
{
    int level = 0;
    char badge = 0, tip[sizeof cur.tip] = "", status[sizeof cur.status] = "No freeze risk";
    size_t used = 0;
    for (int i = 0; i < n; i++) {
        char b = badge_of(kinds[i]);
        if (!b || levels[i] <= 0) continue;
        if (levels[i] > level) {
            level = levels[i];
            badge = b;
            snprintf(status, sizeof status, "%s %.88s", level >= 3 ? "Critical:" : level == 2 ? "High:" : "Warning:", texts[i]);
        }
        if (used + 4 < sizeof tip) {
            int w = snprintf(tip + used, sizeof tip - used, "%s%s", used ? "\n" : "", texts[i]);
            if (w > 0) used += (size_t)w < sizeof tip - used ? (size_t)w : sizeof tip - used - 1;
        }
    }
    if (used >= sizeof tip) used = sizeof tip - 1;
    int changed = level != cur.level || badge != cur.badge;
    int old_level = cur.level;
    if (changed) {
        cur.level = level;
        cur.badge = badge;
        cur.onset = mono_now();
        frame = 0;
        sd_bus_emit_signal(bus, SNI_PATH, SNI_IFACE, "NewIcon", "");
        if ((old_level >= 3) != (level >= 3)) {
            sd_bus_emit_signal(bus, SNI_PATH, SNI_IFACE, "NewStatus", "s", level >= 3 ? "NeedsAttention" : "Active");
            sd_bus_emit_signal(bus, SNI_PATH, SNI_IFACE, "NewAttentionIcon", "");
        }
    }
    snprintf(cur.status, sizeof cur.status, "%s", status);
    if (strcmp(tip, cur.tip)) {
        memcpy(cur.tip, tip, sizeof tip);
        emit_tip();
    }
    if (changed) {
        snprintf(menu_status_sent, sizeof menu_status_sent, "%s", cur.status);
        emit_menu();
    }
    anim_update();
}

static void apply_telemetry(void)
{
    static int kinds[MAX_ALERTS], levels[MAX_ALERTS];
    static char texts[MAX_ALERTS][96];
    int n = tm.nalerts < MAX_ALERTS ? tm.nalerts : MAX_ALERTS;
    for (int i = 0; i < n; i++) {
        kinds[i] = tm.alerts[i].kind;
        levels[i] = tm.alerts[i].nv;
        memcpy(texts[i], tm.alerts[i].text, 96);
    }
    apply_alerts(n, kinds, levels, texts);
}

/* The open window rewrites its alert file every 3 s or on a change. A file younger than
   7 s means the window reads for us; older (window closed or crashed) means read ourselves. */
static int read_window_alerts(void)
{
    static struct timespec seen;
    static ino_t seen_ino;
    struct stat st;
    if (stat(alerts_file, &st) != 0) { seen = (struct timespec){0}; seen_ino = 0; return 0; }
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    if (now.tv_sec - st.st_mtim.tv_sec > 7 || monitor_running_pid() <= 0) {
        seen = (struct timespec){0}; seen_ino = 0;
        return 0;
    }
    if (st.st_ino == seen_ino && st.st_mtim.tv_sec == seen.tv_sec && st.st_mtim.tv_nsec == seen.tv_nsec) return 1;
    seen = st.st_mtim;
    seen_ino = st.st_ino;
    FILE *f = fopen(alerts_file, "re");
    if (!f) return 0;
    static int kinds[MAX_ALERTS], levels[MAX_ALERTS];
    static char texts[MAX_ALERTS][96];
    char line[160];
    int n = 0;
    if (fgets(line, sizeof line, f))
        while (n < MAX_ALERTS && fgets(line, sizeof line, f)) {
            int k, l, off = 0;
            if (sscanf(line, "%d %d %n", &k, &l, &off) < 2 || off <= 0) continue;
            line[strcspn(line, "\n")] = 0;
            kinds[n] = k;
            levels[n] = l;
            snprintf(texts[n], 96, "%.95s", line + off);
            n++;
        }
    fclose(f);
    apply_alerts(n, kinds, levels, texts);
    return 1;
}

static int probe_ready(sd_event_source *s, int fd, uint32_t revents, void *u)
{
    (void)s; (void)revents; (void)u;
    sd_event_source_disable_unref(probe_src);
    probe_src = NULL;
    probe_fd = -1;
    next_probe = mono_now() + watch_nvml_probe_finish(fd);
    return 0;
}

static int tick(sd_event_source *s, uint64_t usec, void *u)
{
    (void)usec; (void)u;
    sd_event_source_set_time_relative(s, WATCH_PERIOD_S * 1000000ULL);
    sd_event_source_set_enabled(s, SD_EVENT_ONESHOT);
    double now = mono_now();
    if (read_window_alerts()) {
        cur.from_window = used_window = 1;
        return 0;
    }
    if (used_window) { watch_reset(); used_window = 0; }   /* our deltas are stale */
    cur.from_window = 0;
    watch_sample(&tm, now);
    apply_telemetry();
    if (watch_has_nvidia() && !eco_mode_on()) {
        if (probe_fd >= 0 && now - probe_started > 10) {
            sd_event_source_disable_unref(probe_src);   /* driver call hung: kill, try later */
            probe_src = NULL;
            watch_nvml_probe_finish(probe_fd);
            probe_fd = -1;
            next_probe = now + NVML_SLOW_S;
        } else if (probe_fd < 0 && now >= next_probe) {
            probe_fd = watch_nvml_probe_start();
            probe_started = now;
            if (probe_fd >= 0 && sd_event_add_io(ev, &probe_src, probe_fd, EPOLLIN, probe_ready, NULL) < 0) {
                watch_nvml_probe_finish(probe_fd);
                probe_fd = -1;
            }
            if (probe_fd < 0) next_probe = now + NVML_SLOW_S;
        }
    }
    return 0;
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

/* ------------------------------------------------------------------ updates */

/* pc-panel-update (a shell script next to this program) asks, downloads, checks the SHA256 and
   installs. An installed binary that changes is noticed by watch_self(); an AppImage is not on the
   watched path, so that one starts again here. Nothing of this runs or stays in memory otherwise. */
static pid_t update_pid;

static int update_ended(sd_event_source *s, int fd, uint32_t revents, void *u)
{
    (void)revents; (void)u;
    siginfo_t si;
    memset(&si, 0, sizeof si);
    if (waitid((idtype_t)P_PIDFD, (id_t)fd, &si, WEXITED | WNOHANG) == 0 && si.si_pid == 0) return 0;
    sd_event_source_disable_unref(s);
    close(fd);
    update_pid = 0;
    const char *image = getenv("APPIMAGE"), *mount = getenv("APPDIR");
    if (si.si_code != CLD_EXITED || si.si_status != 10 || !image || !mount ||
        strncmp(self_path, mount, strlen(mount)) != 0)
        return 0;
    int open_again = monitor_running_pid() > 0;
    close_monitor();
    sd_bus_release_name(bus, APP_ID);
    sd_bus_flush(bus);
    setenv("PC_PANEL_TRAY_REEXEC", "1", 1);
    reset_child();
    execl(image, image, open_again ? NULL : "--tray", (char *)NULL);
    sd_event_exit(ev, 1);
    return 0;
}

static void run_update(int quiet)
{
    char script[PATH_MAX + 32];
    snprintf(script, sizeof script, "%s/pc-panel-update", self_dir);
    if (update_pid > 0 || access(script, X_OK) != 0) return;
    pid_t p = fork();
    if (p == 0) {
        reset_child();
        signal(SIGPIPE, SIG_DFL);
        if (quiet) execl(script, script, "--auto", VERSION, self_path, (char *)NULL);
        else execl(script, script, VERSION, self_path, (char *)NULL);
        _exit(127);
    }
    if (p <= 0) return;
    int fd = (int)syscall(SYS_pidfd_open, p, 0);
    sd_event_source *src;
    if (fd >= 0 && sd_event_add_io(ev, &src, fd, EPOLLIN, update_ended, NULL) >= 0) update_pid = p;
    else if (fd >= 0) close(fd);
}

static int daily_check(sd_event_source *s, uint64_t usec, void *u)
{
    (void)usec; (void)u;
    if (update_daily) run_update(1);
    sd_event_source_set_time_relative(s, 6ull * 3600 * 1000000);   /* the script does it once a day */
    sd_event_source_set_enabled(s, SD_EVENT_ONESHOT);
    return 0;
}

/* ------------------------------------------------------------------ notifications */

static void notify(const char *summary, const char *body, int critical)
{
    sd_bus_message *m = NULL;
    if (sd_bus_message_new_method_call(bus, &m, "org.freedesktop.Notifications", "/org/freedesktop/Notifications",
                                       "org.freedesktop.Notifications", "Notify") < 0)
        return;
    int r = sd_bus_message_append(m, "susss", "PC Panel", (uint32_t)0, critical ? "dialog-error" : "pc-panel",
                                  summary, body);
    if (r >= 0) r = sd_bus_message_append(m, "as", 0);
    if (r >= 0) r = sd_bus_message_open_container(m, 'a', "{sv}");
    if (r >= 0) r = sd_bus_message_append(m, "{sv}", "desktop-entry", "s", "pc-panel");
    if (r >= 0) r = sd_bus_message_append(m, "{sv}", "urgency", "y", (uint8_t)(critical ? 2 : 1));
    if (r >= 0) r = sd_bus_message_close_container(m);
    if (r >= 0) r = sd_bus_message_append(m, "i", (int32_t)(critical ? 0 : 8000));
    if (r >= 0) sd_bus_call_async(bus, NULL, m, NULL, NULL, 0);
    sd_bus_message_unref(m);
    fprintf(stderr, "pc-panel-tray: %s: %s\n", summary, body);
}

/* ------------------------------------------------------------------ fan control as root */

/* pkexec asks for the password in its own window; the event loop keeps running meanwhile */
static char admin_what[64];
static char admin_log[PATH_MAX];

static int admin_ended(sd_event_source *s, int fd, uint32_t revents, void *u)
{
    (void)revents; (void)u;
    siginfo_t si;
    memset(&si, 0, sizeof si);
    if (waitid((idtype_t)P_PIDFD, (id_t)fd, &si, WEXITED | WNOHANG) == 0 && si.si_pid == 0) return 0;
    sd_event_source_disable_unref(s);
    close(fd);
    int ok = si.si_code == CLD_EXITED && si.si_status == 0;
    char msg[300] = "", line[300];
    FILE *f = fopen(admin_log, "r");
    while (f && fgets(line, sizeof line, f))
        if (line[0] != '\n') snprintf(msg, sizeof msg, "%s", line);
    if (f) fclose(f);
    unlink(admin_log);
    msg[strcspn(msg, "\n")] = 0;
    fans_admin_done(ok);
    /* 126 = the password dialog was closed, 127 = not authorised */
    if (si.si_code == CLD_EXITED && (si.si_status == 126 || si.si_status == 127))
        notify(admin_what, "Cancelled, nothing changed.", 0);
    else
        notify(admin_what, *msg ? msg : ok ? "Done." : "It did not work.", !ok);
    emit_menu();
    return 0;
}

static void run_admin(const char *const *argv, const char *what)
{
    snprintf(admin_what, sizeof admin_what, "%s", what);
    if (access("/usr/bin/pkexec", X_OK) != 0 && access("/bin/pkexec", X_OK) != 0) {
        notify(what, "pkexec (polkit) is not installed, so the admin password cannot be asked.", 1);
        fans_admin_done(0);
        emit_menu();
        return;
    }
    char copy[PATH_MAX];
    const char *mount = getenv("APPDIR");
    const char *args[8];
    int n = 0;
    for (; argv[n] && n < 7; n++) args[n] = argv[n];
    args[n] = NULL;
    /* root cannot read inside an AppImage (a FUSE mount of the user): copy the helper out */
    if (mount && n > 1 && !strncmp(args[1], mount, strlen(mount))) {
        snprintf(copy, sizeof copy, "%s.fand", monitor_log);
        int in = open(args[1], O_RDONLY | O_CLOEXEC), out = open(copy, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0700);
        char b[65536];
        ssize_t r;
        while (in >= 0 && out >= 0 && (r = read(in, b, sizeof b)) > 0)
            if (write(out, b, (size_t)r) != r) break;
        if (in >= 0) close(in);
        if (out >= 0) close(out);
        args[1] = copy;
    }
    snprintf(admin_log, sizeof admin_log, "%s.admin", monitor_log);
    pid_t p = fork();
    if (p == 0) {
        reset_child();
        int n2 = open("/dev/null", O_RDONLY);
        if (n2 >= 0) { dup2(n2, 0); if (n2 > 2) close(n2); }
        int lg = open(admin_log, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        if (lg >= 0) { dup2(lg, 1); dup2(lg, 2); close(lg); }
        execvp(args[0], (char *const *)args);
        _exit(127);
    }
    int fd = p > 0 ? (int)syscall(SYS_pidfd_open, p, 0) : -1;
    if (fd < 0 || sd_event_add_io(ev, NULL, fd, EPOLLIN, admin_ended, NULL) < 0) {
        if (fd >= 0) close(fd);
        if (p > 0) waitpid(p, NULL, 0);
        fans_admin_done(0);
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
    if (id >= FAN_ID_BASE) {
        if (fans_clicked(id)) emit_fans_changed();
        return 0;
    }
    if (id == M_MONITOR || id == M_STATUS)
        open_or_toggle_monitor(id == M_MONITOR);
    else if (id == M_SWITCH_OUT)
        switch_monitor_output();
    else if (id == M_ECO)
        set_eco_mode(!eco_mode_on());
    else if (id == M_KEEP || id == M_ANIM) {
        if (id == M_KEEP) keep_in_tray = !keep_in_tray;
        else animate = !animate;
        save_tray_conf();
        if (id == M_ANIM) {
            cur.onset = mono_now();   /* turning it on shows the pulse again */
            anim_update();
            sd_bus_emit_signal(bus, SNI_PATH, SNI_IFACE, "NewIcon", "");
        }
        emit_menu();
    } else if (id == M_AUTOSTART)
        set_autostart(!autostart_on());
    else if (id == M_DAILY) {
        update_daily = !update_daily;
        save_tray_conf();
        emit_menu();
    } else if (id == M_UPDATE)
        run_update(0);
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

static int append_icon(sd_bus_message *reply)
{
    double pulse = pulse_now();
    int r = sd_bus_message_open_container(reply, 'a', "(iiay)");
    for (int i = 0; r >= 0 && i < icon_count(); i++) {
        int n = icon_size(i);
        const unsigned char *px = icon_frame(i, cur.level, cur.badge, pulse);
        if ((r = sd_bus_message_open_container(reply, 'r', "iiay")) < 0 ||
            (r = sd_bus_message_append(reply, "ii", n, n)) < 0 ||
            (r = sd_bus_message_append_array(reply, 'y', px, (size_t)n * n * 4)) < 0)
            break;
        r = sd_bus_message_close_container(reply);
    }
    return r < 0 ? r : sd_bus_message_close_container(reply);
}

static int sni_prop(sd_bus *b, const char *path, const char *iface, const char *prop, sd_bus_message *reply,
                    void *u, sd_bus_error *err)
{
    (void)b; (void)path; (void)iface; (void)u; (void)err;
    if (!strcmp(prop, "Category")) return sd_bus_message_append(reply, "s", "SystemServices");
    if (!strcmp(prop, "Id")) return sd_bus_message_append(reply, "s", "pc-panel");
    if (!strcmp(prop, "Title")) return sd_bus_message_append(reply, "s", "PC Panel");
    /* NeedsAttention also brings the icon out of the hidden part of the tray */
    if (!strcmp(prop, "Status")) return sd_bus_message_append(reply, "s", cur.level >= 3 ? "NeedsAttention" : "Active");
    if (!strcmp(prop, "IconName") || !strcmp(prop, "AttentionIconName") || !strcmp(prop, "OverlayIconName"))
        return sd_bus_message_append(reply, "s", "");
    if (!strcmp(prop, "IconThemePath")) return sd_bus_message_append(reply, "s", icons_dir);
    if (!strcmp(prop, "IconPixmap") || !strcmp(prop, "AttentionIconPixmap")) return append_icon(reply);
    if (!strcmp(prop, "OverlayIconPixmap"))
        return sd_bus_message_append(reply, "a(iiay)", 0);
    if (!strcmp(prop, "ItemIsMenu")) return sd_bus_message_append(reply, "b", 0);
    if (!strcmp(prop, "Menu")) return sd_bus_message_append(reply, "o", MENU_PATH);
    if (!strcmp(prop, "WindowId")) return sd_bus_message_append(reply, "i", 0);
    if (!strcmp(prop, "ToolTip")) {
        char body[sizeof cur.tip + 160];
        const char *state = monitor_open ? (eco_mode_on() ? "Monitor open (Eco, no NVIDIA library)" : "Monitor open")
                                         : "Watching CPU, RAM, disks and GPU · click to open";
        if (cur.level > 0) snprintf(body, sizeof body, "%s\n%s", cur.tip, state);
        else snprintf(body, sizeof body, "No freeze risk\n%s", state);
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

/* "pc-panel-tray --open" while the tray runs: open the window (never close it) */
static int app_open(sd_bus_message *m, void *u, sd_bus_error *err)
{
    (void)u; (void)err;
    open_or_toggle_monitor(0);
    return sd_bus_reply_method_return(m, "");
}

static const sd_bus_vtable app_vtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("Open", "", "", app_open, 0),
    SD_BUS_VTABLE_END
};

/* ------------------------------------------------------------------ dbusmenu */

typedef struct {
    const char *label, *icon;
    int toggle;     /* -1 = not a checkbox */
    int enabled;
    int separator;
    int radio;
    int submenu;
} Item;

/* Fan items live in tray/fans.c, ids from FAN_ID_BASE */
static int valid_id(int id)
{
    FanItem2 f;
    return (id >= M_ROOT && id < M_COUNT) || (id >= FAN_ID_BASE && fans_item(id, &f));
}

static int children_of(int id, int *out, int max)
{
    if (id >= FAN_ID_BASE) return fans_children(id, out, max);
    if (id != M_ROOT) return 0;
    int n = 0;
    for (int c = M_ROOT + 1; c < M_COUNT && n < max; c++) {
        out[n++] = c;
        if (c == M_ECO && n < max) out[n++] = FAN_ID_BASE;
    }
    return n;
}

static Item item(int id)
{
    Item it = {NULL, NULL, -1, 1, 0, 0, 0};
    if (id >= FAN_ID_BASE) {
        FanItem2 f;
        if (fans_item(id, &f)) {
            it.label = f.label; it.icon = f.icon; it.toggle = f.toggle; it.enabled = f.enabled;
            it.separator = f.separator; it.radio = f.radio; it.submenu = f.submenu;
        }
        return it;
    }
    switch (id) {
    case M_STATUS:
        it.label = cur.status[0] ? cur.status : "No freeze risk";
        it.icon = cur.level >= 3 ? "dialog-error" : cur.level > 0 ? "dialog-warning" : "emblem-ok-symbolic";
        break;
    case M_MONITOR:
        it.label = monitor_open ? "Close monitor" : "Open monitor";
        it.icon = monitor_open ? "window-close" : "video-display";
        break;
    case M_SWITCH_OUT:
        it.label = "Switch display (next screen)";
        it.icon = "preferences-desktop-display";
        break;
    case M_ECO:
        it.label = "Eco mode (no NVIDIA library)";
        it.toggle = eco_mode_on();
        break;
    case M_KEEP:
        it.label = "Keep in tray when the window closes";
        it.toggle = keep_in_tray;
        break;
    case M_ANIM:
        it.label = "Animate alerts";
        it.toggle = animate;
        break;
    case M_AUTOSTART:
        it.label = "Start with system";
        it.toggle = autostart_on();
        break;
    case M_DAILY:
        it.label = "Check for updates every day";
        it.toggle = update_daily;
        break;
    case M_UPDATE:
        it.label = "Check for updates";
        it.icon = "system-software-update";
        break;
    case M_QUIT:
        it.label = "Quit";
        it.icon = "application-exit";
        break;
    case M_SEP0: case M_SEP1: case M_SEP2:
        it.separator = 1;
        break;
    }
    return it;
}

static int put_s(sd_bus_message *m, const char *k, const char *v)
{
    return sd_bus_message_append(m, "{sv}", k, "s", v);
}

static int append_props(sd_bus_message *m, int id)
{
    int r = sd_bus_message_open_container(m, 'a', "{sv}");
    if (r < 0) return r;
    if (id == M_ROOT) {
        put_s(m, "children-display", "submenu");
        return sd_bus_message_close_container(m);
    }
    Item it = item(id);
    if (it.separator) put_s(m, "type", "separator");
    if (it.label) put_s(m, "label", it.label);
    if (it.icon) put_s(m, "icon-name", it.icon);
    if (it.submenu) put_s(m, "children-display", "submenu");
    if (!it.enabled) sd_bus_message_append(m, "{sv}", "enabled", "b", 0);
    if (it.toggle >= 0) {
        put_s(m, "toggle-type", it.radio ? "radio" : "checkmark");
        sd_bus_message_append(m, "{sv}", "toggle-state", "i", (int32_t)it.toggle);
    }
    return sd_bus_message_close_container(m);
}

/* depth < 0 = the whole tree under id */
static int append_node(sd_bus_message *m, int id, int depth)
{
    sd_bus_message_open_container(m, 'r', "ia{sv}av");
    sd_bus_message_append(m, "i", (int32_t)id);
    append_props(m, id);
    sd_bus_message_open_container(m, 'a', "v");
    if (depth != 0) {
        int kids[64];
        int n = children_of(id, kids, 64);
        for (int i = 0; i < n; i++) {
            sd_bus_message_open_container(m, 'v', "(ia{sv}av)");
            append_node(m, kids[i], depth < 0 ? -1 : depth - 1);
            sd_bus_message_close_container(m);
        }
    }
    sd_bus_message_close_container(m);
    return sd_bus_message_close_container(m);
}

/* every id in the menu now, for GetGroupProperties with an empty list */
static int all_ids(int id, int *out, int n, int max)
{
    if (n < max) out[n++] = id;
    int kids[64];
    int k = children_of(id, kids, 64);
    for (int i = 0; i < k; i++) n = all_ids(kids[i], out, n, max);
    return n;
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
    if (!valid_id(parent))
        return sd_bus_reply_method_errorf(m, "com.canonical.dbusmenu.Error", "no item %d", parent);
    refresh_state();
    fans_refresh();
    snprintf(menu_status_sent, sizeof menu_status_sent, "%s", cur.status);
    r = sd_bus_message_new_method_return(m, &reply);
    if (r < 0) return r;
    r = sd_bus_message_append(reply, "u", revision);
    if (r >= 0) r = append_node(reply, parent, depth);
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
    int every[512];
    int nall = all_ids(M_ROOT, every, 0, 512);
    for (int j = 0; j < nall && r >= 0; j++) {
        int id = every[j];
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
    if (id != M_ROOT && valid_id(id)) {
        Item it = item(id);
        if (!strcmp(name, "label") && it.label) return sd_bus_reply_method_return(m, "v", "s", it.label);
        if (!strcmp(name, "icon-name") && it.icon) return sd_bus_reply_method_return(m, "v", "s", it.icon);
        if (!strcmp(name, "toggle-state") && it.toggle >= 0)
            return sd_bus_reply_method_return(m, "v", "i", (int32_t)it.toggle);
        if (!strcmp(name, "type") && it.separator) return sd_bus_reply_method_return(m, "v", "s", "separator");
    }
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

/* The status line carries live numbers; it is sent again only when the menu opens */
static int menu_stale(void)
{
    int r = refresh_state();
    if (fans_refresh()) {
        emit_menu();
        r = 1;
    }
    if (strcmp(menu_status_sent, cur.status)) {
        snprintf(menu_status_sent, sizeof menu_status_sent, "%s", cur.status);
        emit_menu();
        r = 1;
    }
    return r;
}

/* A fan submenu is always sent again when it opens: it is small, and the host may still
   show a radio item it checked by itself on the last click. */
static int menu_about_to_show(sd_bus_message *m, void *u, sd_bus_error *err)
{
    (void)u; (void)err;
    int32_t id = 0;
    int r = sd_bus_message_read(m, "i", &id);
    if (r < 0) return r;
    int stale = menu_stale();
    return sd_bus_reply_method_return(m, "b", stale || id >= FAN_ID_BASE);
}

static int menu_about_to_show_group(sd_bus_message *m, void *u, sd_bus_error *err)
{
    (void)u; (void)err;
    const int32_t *ids = NULL;
    size_t size = 0;
    int r = sd_bus_message_read_array(m, 'i', (const void **)&ids, &size);
    if (r < 0) return r;
    size /= sizeof(int32_t);
    int stale = menu_stale();
    sd_bus_message *reply = NULL;
    r = sd_bus_message_new_method_return(m, &reply);
    if (r < 0) return r;
    r = sd_bus_message_open_container(reply, 'a', "i");
    if (r >= 0 && stale) r = sd_bus_message_append(reply, "i", (int32_t)0);
    for (size_t i = 0; i < size && r >= 0; i++)
        if (ids[i] >= FAN_ID_BASE && valid_id(ids[i])) r = sd_bus_message_append(reply, "i", ids[i]);
    if (r >= 0) r = sd_bus_message_close_container(reply);
    if (r >= 0) r = sd_bus_message_append(reply, "ai", 0);
    return send_reply(reply, r);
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
        /* the open window is the old version too */
        if (monitor_running_pid() > 0) { close_monitor(); spawn_monitor(); }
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
    snprintf(tray_conf, sizeof tray_conf, "%s/tray.conf", cfg_dir);
    snprintf(autostart_file, sizeof autostart_file, "%s/autostart/pc-panel.desktop", base);
    const char *run = getenv("XDG_RUNTIME_DIR");
    snprintf(monitor_pid_file, sizeof monitor_pid_file, "%s/pc-panel/monitor.pid",
             (run && *run == '/') ? run : "/tmp");
    snprintf(alerts_file, sizeof alerts_file, "%s/pc-panel/alerts", (run && *run == '/') ? run : "/tmp");
    snprintf(monitor_log, sizeof monitor_log, "%s/pc-panel/monitor.log", (run && *run == '/') ? run : "/tmp");
    char rd[PATH_MAX];
    snprintf(rd, sizeof rd, "%s/pc-panel", (run && *run == '/') ? run : "/tmp");
    mkdir(rd, 0700);
}

int main(int argc, char **argv)
{
    int want_open = 0;
    if (argc > 1 && !strcmp(argv[1], "--version")) {
        puts("pc-panel-tray " VERSION);
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1], "--open")) want_open = 1;
    else if (argc > 1) {
        fprintf(stderr, "usage: pc-panel-tray [--open | --version]\n");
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
    int reexec = getenv("PC_PANEL_TRAY_REEXEC") != NULL;
    int r = sd_bus_request_name(bus, APP_ID, 0);
    for (int i = 0; r == -EEXIST && reexec && i < 20; i++) {
        nanosleep(&(struct timespec){0, 200000000}, NULL);
        r = sd_bus_request_name(bus, APP_ID, 0);
    }
    unsetenv("PC_PANEL_TRAY_REEXEC");
    if (r == -EEXIST) {
        /* already running: --open (app menu) opens the window, a bare second start toggles it */
        if (want_open)
            sd_bus_call_method(bus, APP_ID, APP_PATH, APP_ID, "Open", NULL, NULL, "");
        else
            sd_bus_call_method(bus, APP_ID, SNI_PATH, SNI_IFACE, "Activate", NULL, NULL, "ii", (int32_t)0, (int32_t)0);
        sd_bus_flush_close_unref(bus);
        sd_event_unref(ev);
        return 0;
    }

    load_tray_conf();
    fans_run_admin = run_admin;
    fans_init(self_dir, VERSION);
    watch_init();
    snprintf(cur.status, sizeof cur.status, "No freeze risk");
    tm.cpu_temp = tm.gpu_temp = NAN;
    pid_t running = monitor_running_pid();
    monitor_open = running > 0;
    sd_bus_add_object_vtable(bus, NULL, SNI_PATH, SNI_IFACE, sni_vtable, NULL);
    sd_bus_add_object_vtable(bus, NULL, MENU_PATH, MENU_IFACE, menu_vtable, NULL);
    sd_bus_add_object_vtable(bus, NULL, APP_PATH, APP_ID, app_vtable, NULL);
    sd_bus_add_match(bus, NULL, "type='signal',sender='org.freedesktop.DBus',interface='org.freedesktop.DBus',"
                     "member='NameOwnerChanged',arg0='org.kde.StatusNotifierWatcher'", watcher_changed, NULL);
    sd_bus_attach_event(bus, ev, SD_EVENT_PRIORITY_NORMAL);
    sd_event_add_signal(ev, NULL, SIGTERM, on_signal, NULL);
    sd_event_add_signal(ev, NULL, SIGINT, on_signal, NULL);
    sd_event_add_signal(ev, NULL, SIGHUP, on_signal, NULL);
    register_item();
    watch_self();
    if (running > 0) watch_monitor(running);
    /* Started from the app menu, or at login with "Keep in tray" off: show the window */
    else if (want_open || (!keep_in_tray && !reexec)) spawn_monitor();

    sd_event_add_time_relative(ev, NULL, CLOCK_MONOTONIC, 60 * 1000000, 60 * 1000000, daily_check, NULL);

    /* One reading every 2 s; 200 ms slack lets the kernel batch the wakeup with others */
    sd_event_add_time_relative(ev, &tick_src, CLOCK_MONOTONIC, 300000, 200000, tick, NULL);

    sd_event_loop(ev);

    if (probe_fd >= 0) watch_nvml_probe_finish(probe_fd);
    sd_bus_flush_close_unref(bus);
    sd_event_unref(ev);
    return 0;
}

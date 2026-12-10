/* pc-panel-fand: the fan control service of PC Panel. Runs as root (systemd system unit).
 *
 * Desktop and notebook fans alike: every hwmon PWM channel the kernel lets root change
 * (Super I/O chips like nct67xx and it87, dell-smm, thinkpad_acpi, asus and hp WMI, amdgpu
 * cards) and NVIDIA cards through NVML. Each one gets its own choice:
 *
 *   auto            what the BIOS, the EC or the driver did before PC Panel touched it
 *   max             full speed
 *   fixed:NN        NN % (20 to 100; NVIDIA keeps its own minimum)
 *   curve:NAME      quiet, balanced or cool
 *   curve:T-P,...   2 to 6 points, degrees C and %, both rising
 *
 * Curves follow the processor temperature (a card follows its own). On nct67xx chips the curve
 * is written into the chip, which then runs it alone; anything else is driven from here every
 * 2 s, with 3 degrees of hysteresis on the way down. Above 90 C (cards: 85 C) a curve gives
 * 100 %, and a temperature that cannot be read gives 100 % too.
 *
 * The choices live in /var/lib/pc-panel/fans.conf, one "id=mode" per line, a file owned by the
 * user who enabled fan control (the folder belongs to root, so the file cannot be swapped for a
 * link). Everything read from it is checked; an unknown or broken line means "auto".
 * The state goes to /run/pc-panel-fans/status for the tray menu. Before a channel is changed
 * its settings are saved in /run/pc-panel-fans/orig, and "auto", stopping the service and a
 * crash (ExecStopPost) put them back.
 *
 *   pc-panel-fand                 the service
 *   pc-panel-fand --install [USER] (root, from pkexec) installs and starts the service
 *   pc-panel-fand --uninstall     (root) stops it, gives the fans back and removes it
 *   pc-panel-fand --restore       (root) gives every changed fan back to its own control
 *   pc-panel-fand --list          prints the channels found (no root needed, changes nothing)
 *
 * MIT license.
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/signalfd.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef VERSION
#define VERSION "dev"
#endif

#define CONF_DIR "/var/lib/pc-panel"
#define CONF_FILE CONF_DIR "/fans.conf"
#define OLD_JSON CONF_DIR "/fans.json"
#define RUN_DIR "/run/pc-panel-fans"
#define STATUS_FILE RUN_DIR "/status"
#define ORIG_FILE RUN_DIR "/orig"
#define UNIT_FILE "/etc/systemd/system/pc-panel-fand.service"
#define LOCAL_BIN "/usr/local/sbin/pc-panel-fand"

#define MAX_CH 24
#define MAX_PTS 6
#define TICK_S 2
#define CPU_CRIT 90.0
#define GPU_CRIT 85.0
#define HYST 3.0

/* Sysfs root; tests run the service in a bwrap sandbox with fake /sys folders instead */
static const char *const sysroot = "";

typedef enum { MODE_AUTO, MODE_MAX, MODE_FIXED, MODE_CURVE } ModeKind;

typedef struct {
    ModeKind kind;
    int pct;
    int npts;
    double t[MAX_PTS];
    int p[MAX_PTS];
    char text[96];   /* as written in the file, normalised */
} Mode;

typedef struct {
    char id[48];
    char label[64];
    bool nvidia;
    int gpu_index;
    char dir[PATH_MAX];      /* hwmon dir */
    int n;                   /* pwm number */
    char chip[32];
    bool can_pwm, can_enable, hw_curve;
    int cpu_sel;             /* nct temp_sel value of the processor sensor, 0 = none */
    char temp_path[PATH_MAX];/* own temperature (cards), "" = processor */
    char rpm_path[PATH_MAX];
    Mode want, applied;
    bool have_applied;
    int cur_pct;             /* last value written by a software curve or fixed, -1 = none */
    char note[96];
    bool touched;
} Chan;

static Chan ch[MAX_CH];
static int nch;
static char cpu_temp_path[PATH_MAX];

/* ------------------------------------------------------------------ small file helpers */

static void sp(char *out, size_t n, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
static void sp(char *out, size_t n, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(out, n, fmt, ap);
    va_end(ap);
}

static bool read_str(const char *path, char *out, size_t n)
{
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    ssize_t r = read(fd, out, n - 1);
    close(fd);
    if (r <= 0) return false;
    out[r] = 0;
    while (r > 0 && (out[r - 1] == '\n' || out[r - 1] == ' ')) out[--r] = 0;
    return true;
}

static bool read_ll(const char *path, long long *v)
{
    char b[32];
    if (!read_str(path, b, sizeof b)) return false;
    char *e;
    errno = 0;
    *v = strtoll(b, &e, 10);
    return errno == 0 && e != b;
}

static int write_str(const char *path, const char *v)
{
    int fd = open(path, O_WRONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return -errno;
    ssize_t r = write(fd, v, strlen(v));
    int e = r < 0 ? -errno : 0;
    close(fd);
    return e;
}

static int write_ll(const char *path, long long v)
{
    char b[24];
    sp(b, sizeof b, "%lld", v);
    return write_str(path, b);
}

static bool writable(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && (st.st_mode & S_IWUSR);
}

static double now_mono(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

static double now_boot(void)
{
    struct timespec t;
    clock_gettime(CLOCK_BOOTTIME, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

/* ------------------------------------------------------------------ modes */

static const struct { const char *name; int n; double t[4]; int p[4]; } PRESETS[] = {
    {"quiet",    4, {45, 60, 75, 85}, {20, 35, 60, 100}},
    {"balanced", 4, {40, 55, 70, 82}, {30, 45, 70, 100}},
    {"cool",     4, {35, 50, 65, 75}, {40, 60, 85, 100}},
};

static bool parse_mode(const char *s, Mode *m)
{
    memset(m, 0, sizeof *m);
    if (!strcmp(s, "auto")) { m->kind = MODE_AUTO; sp(m->text, sizeof m->text, "auto"); return true; }
    if (!strcmp(s, "max")) { m->kind = MODE_MAX; m->pct = 100; sp(m->text, sizeof m->text, "max"); return true; }
    if (!strncmp(s, "fixed:", 6)) {
        char *e;
        long v = strtol(s + 6, &e, 10);
        if (e == s + 6 || *e) return false;
        if (v < 20) v = 20;
        if (v > 100) v = 100;
        m->kind = MODE_FIXED;
        m->pct = (int)v;
        sp(m->text, sizeof m->text, "fixed:%d", m->pct);
        return true;
    }
    if (strncmp(s, "curve:", 6)) return false;
    const char *c = s + 6;
    for (size_t i = 0; i < sizeof PRESETS / sizeof PRESETS[0]; i++)
        if (!strcmp(c, PRESETS[i].name)) {
            m->kind = MODE_CURVE;
            m->npts = PRESETS[i].n;
            for (int k = 0; k < m->npts; k++) { m->t[k] = PRESETS[i].t[k]; m->p[k] = PRESETS[i].p[k]; }
            sp(m->text, sizeof m->text, "curve:%s", c);
            return true;
        }
    /* T-P,T-P,... */
    int n = 0;
    while (*c && n < MAX_PTS) {
        char *e;
        long t = strtol(c, &e, 10);
        if (e == c || *e != '-') return false;
        c = e + 1;
        long p = strtol(c, &e, 10);
        if (e == c || (*e && *e != ',')) return false;
        c = *e ? e + 1 : e;
        if (t < 20 || t > 95 || p < 20 || p > 100) return false;
        if (n && (t <= m->t[n - 1] || p < m->p[n - 1])) return false;
        m->t[n] = (double)t;
        m->p[n] = (int)p;
        n++;
    }
    if (*c || n < 2) return false;
    m->kind = MODE_CURVE;
    m->npts = n;
    char *o = m->text;
    size_t left = sizeof m->text;
    int w = snprintf(o, left, "curve:");
    for (int k = 0; k < n && w > 0 && (size_t)w < left; k++) {
        o += w; left -= (size_t)w;
        w = snprintf(o, left, "%s%d-%d", k ? "," : "", (int)m->t[k], m->p[k]);
    }
    return true;
}

static int curve_pct(const Mode *m, double t, double crit)
{
    if (t != t || t >= crit) return 100;   /* unreadable or critical */
    if (t <= m->t[0]) return m->p[0];
    for (int k = 1; k < m->npts; k++)
        if (t <= m->t[k]) {
            double f = (t - m->t[k - 1]) / (m->t[k] - m->t[k - 1]);
            return (int)(m->p[k - 1] + f * (m->p[k] - m->p[k - 1]) + 0.5);
        }
    return m->p[m->npts - 1];
}

/* ------------------------------------------------------------------ discovery */

static void find_cpu_temp(void)
{
    char base[PATH_MAX];
    sp(base, sizeof base, "%s/sys/class/hwmon", sysroot);
    DIR *d = opendir(base);
    int best = 99;
    if (d) {
        struct dirent *de;
        while ((de = readdir(d))) {
            if (strncmp(de->d_name, "hwmon", 5)) continue;
            char p[PATH_MAX], name[32];
            sp(p, sizeof p, "%s/%s/name", base, de->d_name);
            if (!read_str(p, name, sizeof name)) continue;
            int rank = !strcmp(name, "k10temp") ? 0 : !strcmp(name, "zenpower") ? 1 : !strcmp(name, "coretemp") ? 2 : 99;
            if (rank >= best) continue;
            /* coretemp: the package sensor; k10temp/zenpower: Tctl or Tdie */
            for (int i = 1; i < 16; i++) {
                char lp[PATH_MAX], lab[32];
                sp(lp, sizeof lp, "%s/%s/temp%d_label", base, de->d_name, i);
                bool has = read_str(lp, lab, sizeof lab);
                if (rank == 2 ? (has && !strncmp(lab, "Package", 7)) : (!has || !strcmp(lab, "Tctl") || !strcmp(lab, "Tdie"))) {
                    sp(cpu_temp_path, sizeof cpu_temp_path, "%s/%s/temp%d_input", base, de->d_name, i);
                    if (access(cpu_temp_path, R_OK) == 0) { best = rank; break; }
                    cpu_temp_path[0] = 0;
                }
            }
        }
        closedir(d);
    }
    if (cpu_temp_path[0]) return;
    /* notebooks without those drivers: the package thermal zone, else the ACPI one */
    for (int pass = 0; pass < 2 && !cpu_temp_path[0]; pass++)
        for (int z = 0; z < 32; z++) {
            char p[PATH_MAX], type[32];
            sp(p, sizeof p, "%s/sys/class/thermal/thermal_zone%d/type", sysroot, z);
            if (!read_str(p, type, sizeof type)) continue;
            if (pass == 0 ? !strcmp(type, "x86_pkg_temp") : (!strcmp(type, "acpitz") || !strcmp(type, "cpu-thermal"))) {
                sp(cpu_temp_path, sizeof cpu_temp_path, "%s/sys/class/thermal/thermal_zone%d/temp", sysroot, z);
                break;
            }
        }
}

static const char *chip_kind(const char *name)
{
    if (!strncmp(name, "nct6", 4) || !strncmp(name, "it87", 4) || !strncmp(name, "it86", 4) ||
        !strncmp(name, "f718", 4) || !strncmp(name, "w83", 3) || !strncmp(name, "asus_ec", 7) ||
        !strncmp(name, "nzxt", 4) || !strncmp(name, "corsair", 7) || !strncmp(name, "aquacomputer", 12))
        return "Board fan";
    if (!strcmp(name, "amdgpu") || !strcmp(name, "radeon") || !strcmp(name, "nouveau"))
        return "Graphics card fan";
    if (!strcmp(name, "dell_smm") || !strcmp(name, "thinkpad") || !strncmp(name, "asus", 4) ||
        !strcmp(name, "hp") || !strncmp(name, "acer", 4) || !strcmp(name, "msi_ec") || !strcmp(name, "ideapad") ||
        !strncmp(name, "legion", 6) || !strcmp(name, "applesmc") || !strcmp(name, "gpd_fan") ||
        !strcmp(name, "steamdeck_hwmon") || !strncmp(name, "system76", 8) || !strcmp(name, "tuxedo"))
        return "Notebook fan";
    return "Fan";
}

static void add_hwmon(const char *hdir, const char *name, int dup)
{
    const char *kind = chip_kind(name);
    for (int n = 1; n <= 9 && nch < MAX_CH; n++) {
        char pwm[PATH_MAX], en[PATH_MAX], fan[PATH_MAX];
        sp(pwm, sizeof pwm, "%s/pwm%d", hdir, n);
        sp(en, sizeof en, "%s/pwm%d_enable", hdir, n);
        sp(fan, sizeof fan, "%s/fan%d_input", hdir, n);
        bool has_pwm = access(pwm, F_OK) == 0, has_en = access(en, F_OK) == 0;
        if (!has_pwm && !has_en) continue;
        bool can_pwm = has_pwm && writable(pwm), can_en = has_en && writable(en);
        if (!can_pwm && !can_en) continue;
        /* Super I/O chips list headers nothing is plugged in: skip channels with no fan input */
        if (!strcmp(kind, "Board fan") && access(fan, F_OK) != 0) continue;
        Chan *c = &ch[nch++];
        memset(c, 0, sizeof *c);
        sp(c->chip, sizeof c->chip, "%s", name);
        if (dup) sp(c->id, sizeof c->id, "%s#%d/pwm%d", name, dup + 1, n);
        else sp(c->id, sizeof c->id, "%s/pwm%d", name, n);
        sp(c->label, sizeof c->label, "%s %d", kind, n);
        sp(c->dir, sizeof c->dir, "%s", hdir);
        c->n = n;
        c->can_pwm = can_pwm;
        c->can_enable = can_en;
        c->cur_pct = -1;
        if (access(fan, R_OK) == 0) sp(c->rpm_path, sizeof c->rpm_path, "%s", fan);
        if (!strcmp(kind, "Graphics card fan")) {
            char t[PATH_MAX];
            sp(t, sizeof t, "%s/temp1_input", hdir);
            if (access(t, R_OK) == 0) sp(c->temp_path, sizeof c->temp_path, "%s", t);
        }
        /* nct67xx: Smart Fan IV runs a 5 point curve inside the chip; it needs the
           processor sensor (AMD: SMBUSMASTER 0, Intel: PECI Agent 0) as its source */
        char ap[PATH_MAX];
        sp(ap, sizeof ap, "%s/pwm%d_auto_point5_temp", hdir, n);
        if (!strncmp(name, "nct6", 4) && can_en && writable(ap)) {
            for (int i = 1; i < 32; i++) {
                char lp[PATH_MAX], lab[32];
                sp(lp, sizeof lp, "%s/temp%d_label", hdir, i);
                if (read_str(lp, lab, sizeof lab) && (!strcmp(lab, "SMBUSMASTER 0") || !strcmp(lab, "PECI Agent 0"))) {
                    c->cpu_sel = i;
                    break;
                }
            }
            c->hw_curve = c->cpu_sel > 0;
        }
    }
}

static void add_nvidia(void)
{
    char base[PATH_MAX];
    sp(base, sizeof base, "%s/sys/bus/pci/devices", sysroot);
    DIR *d = opendir(base);
    if (!d) return;
    char found[8][32];
    int nf = 0;
    struct dirent *de;
    while ((de = readdir(d)) && nf < 8) {
        if (de->d_name[0] == '.') continue;
        char p[PATH_MAX], v[16], cls[16];
        sp(p, sizeof p, "%s/%s/vendor", base, de->d_name);
        if (!read_str(p, v, sizeof v) || strcmp(v, "0x10de")) continue;
        sp(p, sizeof p, "%s/%s/class", base, de->d_name);
        if (!read_str(p, cls, sizeof cls) || strncmp(cls, "0x03", 4)) continue;
        sp(found[nf++], sizeof found[0], "%s", de->d_name);
    }
    closedir(d);
    /* NVML numbers the cards in PCI bus order */
    for (int i = 0; i < nf; i++)
        for (int j = i + 1; j < nf; j++)
            if (strcmp(found[j], found[i]) < 0) {
                char t[32];
                memcpy(t, found[i], 32); memcpy(found[i], found[j], 32); memcpy(found[j], t, 32);
            }
    for (int i = 0; i < nf && nch < MAX_CH; i++) {
        Chan *c = &ch[nch++];
        memset(c, 0, sizeof *c);
        c->nvidia = true;
        c->gpu_index = i;
        c->cur_pct = -1;
        sp(c->id, sizeof c->id, "nvidia/gpu%d", i);
        sp(c->label, sizeof c->label, nf > 1 ? "NVIDIA card %d fans" : "NVIDIA card fans", i + 1);
        sp(c->chip, sizeof c->chip, "nvidia");
    }
}

static void discover(void)
{
    nch = 0;
    char base[PATH_MAX];
    sp(base, sizeof base, "%s/sys/class/hwmon", sysroot);
    struct dirent **list = NULL;
    int n = scandir(base, &list, NULL, versionsort);
    char seen[MAX_CH][32];
    int nseen = 0;
    for (int i = 0; i < n; i++) {
        if (!strncmp(list[i]->d_name, "hwmon", 5)) {
            char hdir[PATH_MAX], p[PATH_MAX], name[32];
            sp(hdir, sizeof hdir, "%s/%s", base, list[i]->d_name);
            sp(p, sizeof p, "%s/name", hdir);
            if (read_str(p, name, sizeof name)) {
                int dup = 0;
                for (int k = 0; k < nseen; k++) dup += !strcmp(seen[k], name);
                if (nseen < MAX_CH) sp(seen[nseen++], sizeof seen[0], "%s", name);
                add_hwmon(hdir, name, dup);
            }
        }
        free(list[i]);
    }
    free(list);
    add_nvidia();
    find_cpu_temp();
}

/* ------------------------------------------------------------------ saving and restoring */

/* One "path=value" per line, first value seen in this boot wins */
static bool orig_has(const char *path)
{
    FILE *f = fopen(ORIG_FILE, "r");
    if (!f) return false;
    char line[PATH_MAX + 64];
    size_t n = strlen(path);
    bool hit = false;
    while (!hit && fgets(line, sizeof line, f)) hit = !strncmp(line, path, n) && line[n] == '=';
    fclose(f);
    return hit;
}

static void orig_save(const char *path)
{
    char v[32];
    if (access(path, F_OK) != 0 || orig_has(path) || !read_str(path, v, sizeof v)) return;
    int fd = open(ORIG_FILE, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0) return;
    dprintf(fd, "%s=%s\n", path, v);
    close(fd);
}

static void save_channel(Chan *c)
{
    if (c->touched || c->nvidia) { c->touched = true; return; }
    char p[PATH_MAX];
    /* curve points first so they come back before the mode that uses them */
    if (c->hw_curve) {
        for (int i = 1; i <= 5; i++) {
            sp(p, sizeof p, "%s/pwm%d_auto_point%d_temp", c->dir, c->n, i); orig_save(p);
            sp(p, sizeof p, "%s/pwm%d_auto_point%d_pwm", c->dir, c->n, i); orig_save(p);
        }
        sp(p, sizeof p, "%s/pwm%d_temp_sel", c->dir, c->n); orig_save(p);
    }
    sp(p, sizeof p, "%s/pwm%d", c->dir, c->n); orig_save(p);
    sp(p, sizeof p, "%s/pwm%d_enable", c->dir, c->n); orig_save(p);
    c->touched = true;
}

/* Writes back every saved value of one channel (prefix = its pwm path), or all of them */
static int restore_prefix(const char *prefix)
{
    FILE *f = fopen(ORIG_FILE, "r");
    if (!f) return 0;
    char line[PATH_MAX + 64];
    int errs = 0;
    size_t pn = prefix ? strlen(prefix) : 0;
    while (fgets(line, sizeof line, f)) {
        char *eq = strrchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        char *v = eq + 1;
        v[strcspn(v, "\n")] = 0;
        if (prefix && (strncmp(line, prefix, pn) || (line[pn] && line[pn] != '_'))) continue;
        /* only hwmon attributes, never anything else even if the file was edited */
        if (!strstr(line, "/hwmon") || strstr(line, "..") || !strstr(line, "/pwm")) continue;
        /* the manual value cannot be written while the chip runs its own mode: enable last */
        if (strstr(line, "_enable")) continue;
        (void)write_str(line, v);   /* pwmN may refuse while the chip runs its own mode: harmless */
    }
    rewind(f);
    while (fgets(line, sizeof line, f)) {
        char *eq = strrchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        char *v = eq + 1;
        v[strcspn(v, "\n")] = 0;
        if (prefix && (strncmp(line, prefix, pn) || strcmp(line + pn, "_enable"))) continue;
        if (!strstr(line, "/hwmon") || strstr(line, "..") || !strstr(line, "_enable")) continue;
        if (write_str(line, v) < 0) errs++;
    }
    fclose(f);
    return errs;
}

/* ------------------------------------------------------------------ NVIDIA through NVML */

static struct {
    void *dl;
    bool up;
    int (*init)(void);
    int (*shutdown)(void);
    int (*handle)(unsigned, void **);
    int (*nfans)(void *, unsigned *);
    int (*set)(void *, unsigned, unsigned);
    int (*deflt)(void *, unsigned);
    int (*temp)(void *, int, unsigned *);
    int (*minmax)(void *, unsigned *, unsigned *);
} nv;
static bool nv_touched[8];

static bool nv_up(void)
{
    if (nv.up) return true;
    if (!nv.dl) {
        nv.dl = dlopen("libnvidia-ml.so.1", RTLD_NOW);
        if (!nv.dl) return false;
        nv.init = (int (*)(void))dlsym(nv.dl, "nvmlInit_v2");
        nv.shutdown = (int (*)(void))dlsym(nv.dl, "nvmlShutdown");
        nv.handle = (int (*)(unsigned, void **))dlsym(nv.dl, "nvmlDeviceGetHandleByIndex_v2");
        nv.nfans = (int (*)(void *, unsigned *))dlsym(nv.dl, "nvmlDeviceGetNumFans");
        nv.set = (int (*)(void *, unsigned, unsigned))dlsym(nv.dl, "nvmlDeviceSetFanSpeed_v2");
        nv.deflt = (int (*)(void *, unsigned))dlsym(nv.dl, "nvmlDeviceSetDefaultFanSpeed_v2");
        nv.temp = (int (*)(void *, int, unsigned *))dlsym(nv.dl, "nvmlDeviceGetTemperature");
        nv.minmax = (int (*)(void *, unsigned *, unsigned *))dlsym(nv.dl, "nvmlDeviceGetMinMaxFanSpeed");
    }
    if (!nv.init || !nv.shutdown || !nv.handle || !nv.nfans || !nv.set || !nv.deflt) return false;
    nv.up = nv.init() == 0;
    return nv.up;
}

/* NVML stays loaded (about 25 MiB) only while a card follows a curve */
static void nv_down(void)
{
    if (nv.up) nv.shutdown();
    nv.up = false;
    if (nv.dl) dlclose(nv.dl);
    memset(&nv, 0, sizeof nv);
}

static int nv_apply(Chan *c, int pct)   /* pct < 0 = driver's own curve */
{
    if (!nv_up()) { sp(c->note, sizeof c->note, "NVIDIA driver not answering"); return -1; }
    void *h = NULL;
    if (nv.handle((unsigned)c->gpu_index, &h)) { sp(c->note, sizeof c->note, "NVIDIA card %d not found", c->gpu_index); return -1; }
    unsigned nf = 0;
    nv.nfans(h, &nf);
    if (pct >= 0 && nv.minmax) {
        unsigned lo = 0, hi = 100;
        if (nv.minmax(h, &lo, &hi) == 0 && (unsigned)pct < lo) pct = (int)lo;
    }
    int err = 0;
    for (unsigned i = 0; i < nf; i++) {
        int r = pct < 0 ? nv.deflt(h, i) : nv.set(h, i, (unsigned)pct);
        if (r) err = r;
    }
    if (err) { sp(c->note, sizeof c->note, "NVIDIA refused the fan speed (error %d)", err); return -1; }
    if (c->gpu_index < 8) nv_touched[c->gpu_index] = pct >= 0;
    c->cur_pct = pct;
    return 0;
}

static double nv_temp(Chan *c)
{
    void *h = NULL;
    unsigned t = 0;
    if (!nv_up() || !nv.temp || nv.handle((unsigned)c->gpu_index, &h) || nv.temp(h, 0, &t)) return 0.0 / 0.0;
    return (double)t;
}

/* ------------------------------------------------------------------ applying */

static int set_pwm_pct(Chan *c, int pct)
{
    char p[PATH_MAX];
    int r = 0;
    if (c->can_enable) {
        sp(p, sizeof p, "%s/pwm%d_enable", c->dir, c->n);
        if (c->can_pwm) r = write_ll(p, 1);              /* manual */
        else if (pct >= 100) r = write_ll(p, 0);         /* asus/hp WMI: 0 = full speed */
        else r = -EINVAL;
    }
    if (r == 0 && c->can_pwm) {
        sp(p, sizeof p, "%s/pwm%d", c->dir, c->n);
        r = write_ll(p, (pct * 255 + 50) / 100);
    }
    if (r < 0) {
        if (r == -EPERM || r == -EACCES)
            sp(c->note, sizeof c->note, !strcmp(c->chip, "thinkpad")
                   ? "locked: needs thinkpad_acpi fan_control=1" : "the driver does not allow changing it");
        else
            sp(c->note, sizeof c->note, "write failed (%s)", strerror(-r));
        return r;
    }
    c->cur_pct = pct;
    return 0;
}

static int hw_curve(Chan *c, const Mode *m)
{
    /* 4 points spread over the chip's 5, the fifth is the critical one: 100 % from 90 C */
    char p[PATH_MAX];
    int pts = m->npts > 4 ? 4 : m->npts;
    double t[5];
    int v[5];
    for (int i = 0; i < 4; i++) {
        int k = i < pts ? i : pts - 1;
        t[i] = m->t[k] + (i >= pts ? (i - pts + 1) : 0);
        v[i] = m->p[k];
    }
    t[4] = CPU_CRIT; v[4] = 100;
    for (int i = 1; i < 5; i++) if (t[i] <= t[i - 1]) t[i] = t[i - 1] + 1;
    int r = 0;
    sp(p, sizeof p, "%s/pwm%d_enable", c->dir, c->n);
    if ((r = write_ll(p, 1)) < 0) return r;           /* manual while the points change */
    sp(p, sizeof p, "%s/pwm%d", c->dir, c->n);
    write_ll(p, 255);
    sp(p, sizeof p, "%s/pwm%d_temp_sel", c->dir, c->n);
    if ((r = write_ll(p, c->cpu_sel)) < 0) return r;
    for (int i = 0; i < 5; i++) {
        sp(p, sizeof p, "%s/pwm%d_auto_point%d_temp", c->dir, c->n, i + 1);
        if ((r = write_ll(p, (long long)(t[i] * 1000))) < 0) return r;
        sp(p, sizeof p, "%s/pwm%d_auto_point%d_pwm", c->dir, c->n, i + 1);
        if ((r = write_ll(p, (v[i] * 255 + 50) / 100)) < 0) return r;
    }
    sp(p, sizeof p, "%s/pwm%d_enable", c->dir, c->n);
    if ((r = write_ll(p, 5)) < 0) return r;
    long long back = 0;
    if (!read_ll(p, &back) || back != 5) return -EIO;
    return 0;
}

static double chan_temp(Chan *c)
{
    if (c->nvidia) return nv_temp(c);
    long long v;
    const char *p = c->temp_path[0] ? c->temp_path : cpu_temp_path;
    if (!p[0] || !read_ll(p, &v)) return 0.0 / 0.0;
    return v / 1000.0;
}

static double crit_of(const Chan *c)
{
    return (c->nvidia || c->temp_path[0]) ? GPU_CRIT : CPU_CRIT;
}

/* One step of a curve run from here: up at once, down only 3 degrees later, 5 % at a time */
static void soft_step(Chan *c)
{
    double t = chan_temp(c);
    int up = curve_pct(&c->applied, t, crit_of(c));
    int down = curve_pct(&c->applied, t + HYST, crit_of(c));
    int target = c->cur_pct;
    if (c->cur_pct < 0 || up > c->cur_pct) target = up;
    else if (down < c->cur_pct) target = c->cur_pct - 5 < down ? down : c->cur_pct - 5;
    if (target == c->cur_pct) return;
    /* a failed write leaves cur_pct as it was, so the next step tries again */
    int r = c->nvidia ? nv_apply(c, target) : set_pwm_pct(c, target);
    if (r == 0) c->note[0] = 0;
}

static void apply(Chan *c)
{
    const Mode *m = &c->want;
    c->note[0] = 0;
    int r = 0;
    if (c->nvidia) {
        if (m->kind == MODE_AUTO) {
            if (c->gpu_index < 8 && nv_touched[c->gpu_index]) r = nv_apply(c, -1);
            c->cur_pct = -1;
        } else if (m->kind == MODE_CURVE) {
            c->cur_pct = -1;
            c->applied = *m;
            soft_step(c);
        } else {
            r = nv_apply(c, m->pct);
        }
    } else if (m->kind == MODE_AUTO) {
        if (c->touched) {
            char p[PATH_MAX];
            sp(p, sizeof p, "%s/pwm%d", c->dir, c->n);
            r = restore_prefix(p) ? -EIO : 0;
            if (r) sp(c->note, sizeof c->note, "could not give it back to the board");
        }
        c->cur_pct = -1;
    } else {
        save_channel(c);
        if (m->kind == MODE_CURVE && !c->can_pwm) {
            sp(c->note, sizeof c->note, "this fan has only automatic and full speed");
            r = -EINVAL;
        } else if (m->kind == MODE_CURVE && c->hw_curve) {
            r = hw_curve(c, m);
            c->cur_pct = -1;
            if (r < 0) {
                /* the chip refused: run the curve from here instead */
                c->hw_curve = false;
                c->applied = *m;
                soft_step(c);
                r = 0;
            }
        } else if (m->kind == MODE_CURVE) {
            c->cur_pct = -1;
            c->applied = *m;
            soft_step(c);
        } else {
            if (!c->can_pwm && m->pct < 100) {
                sp(c->note, sizeof c->note, "this fan has only automatic and full speed");
                r = -EINVAL;
            } else {
                r = set_pwm_pct(c, m->pct);
            }
        }
    }
    c->applied = *m;
    c->have_applied = true;
    if (r < 0 && !c->note[0]) sp(c->note, sizeof c->note, "not applied (%s)", strerror(-r));
    if (r < 0) fprintf(stderr, "%s: %s\n", c->id, c->note);
}

static bool soft_running(const Chan *c)
{
    return c->have_applied && c->applied.kind == MODE_CURVE && !c->hw_curve && (c->nvidia || c->can_pwm);
}

/* ------------------------------------------------------------------ choice file and status */

static void read_conf(void)
{
    for (int i = 0; i < nch; i++) parse_mode("auto", &ch[i].want);
    int fd = open(CONF_FILE, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return;
    char buf[8192];
    ssize_t n = read(fd, buf, sizeof buf - 1);
    close(fd);
    if (n <= 0) return;
    buf[n] = 0;
    char *save = NULL;
    for (char *line = strtok_r(buf, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        while (isspace((unsigned char)*line)) line++;
        if (*line == '#' || !*line) continue;
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        char *v = eq + 1;
        size_t l = strlen(v);
        while (l && isspace((unsigned char)v[l - 1])) v[--l] = 0;
        for (int i = 0; i < nch; i++)
            if (!strcmp(ch[i].id, line) || !strcmp(line, "all")) {
                Mode m;
                if (parse_mode(v, &m)) ch[i].want = m;
            }
    }
}

static void write_status(void)
{
    char tmp[] = STATUS_FILE ".new";
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    fprintf(f, "version=%s\npid=%d\ncpu_temp=%s\n", VERSION, (int)getpid(), cpu_temp_path[0] ? cpu_temp_path : "-");
    for (int i = 0; i < nch; i++) {
        Chan *c = &ch[i];
        /* caps: a auto, m max, f fixed, c curve (h = inside the chip) */
        char caps[8] = "am";
        if (c->nvidia || c->can_pwm) strcat(caps, "fc");
        if (c->hw_curve) strcat(caps, "h");
        fprintf(f, "ch\t%s\t%s\t%s\t%s\t%d\t%s\t%s\n", c->id, caps, c->label, c->have_applied ? c->applied.text : "auto",
                c->cur_pct, c->rpm_path[0] ? c->rpm_path : "-", c->note[0] ? c->note : "-");
    }
    fchmod(fileno(f), 0644);
    if (fclose(f) == 0) rename(tmp, STATUS_FILE);
    else unlink(tmp);
}

/* ------------------------------------------------------------------ the service */

static void apply_all(bool force)
{
    read_conf();
    for (int i = 0; i < nch; i++) {
        Chan *c = &ch[i];
        if (!force && c->have_applied && !strcmp(c->want.text, c->applied.text) && !c->note[0]) continue;
        apply(c);
    }
    bool need_nv = false;
    for (int i = 0; i < nch; i++) need_nv |= ch[i].nvidia && soft_running(&ch[i]);
    if (!need_nv) nv_down();
    write_status();
}

static int run_service(void)
{
    mkdir(RUN_DIR, 0755);
    chmod(RUN_DIR, 0755);
    discover();
    fprintf(stderr, "pc-panel-fand %s: %d fan channel(s), processor sensor %s\n", VERSION, nch,
            cpu_temp_path[0] ? cpu_temp_path : "not found");
    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGTERM); sigaddset(&mask, SIGINT); sigaddset(&mask, SIGHUP);
    sigprocmask(SIG_BLOCK, &mask, NULL);
    int sfd = signalfd(-1, &mask, SFD_CLOEXEC);
    int ifd = inotify_init1(IN_CLOEXEC | IN_NONBLOCK);
    if (ifd >= 0) inotify_add_watch(ifd, CONF_DIR, IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE);
    apply_all(true);
    double last_mono = now_mono(), last_boot = now_boot();
    for (;;) {
        bool soft = false;
        for (int i = 0; i < nch; i++) soft |= soft_running(&ch[i]);
        /* nothing to drive: sleep until the file changes, waking once a minute to notice a resume */
        struct pollfd pf[2] = {{sfd, POLLIN, 0}, {ifd, POLLIN, 0}};
        int r = poll(pf, 2, soft ? TICK_S * 1000 : 60000);
        if (r < 0 && errno != EINTR) break;
        if (pf[0].revents & POLLIN) {
            struct signalfd_siginfo si;
            if (read(sfd, &si, sizeof si) == (ssize_t)sizeof si && si.ssi_signo == SIGHUP) {
                apply_all(true);
                continue;
            }
            break;
        }
        bool changed = false;
        if (pf[1].revents & POLLIN) {
            char b[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
            ssize_t n;
            while ((n = read(ifd, b, sizeof b)) > 0)
                for (char *p = b; p < b + n; p += sizeof(struct inotify_event) + ((struct inotify_event *)p)->len) {
                    struct inotify_event *e = (struct inotify_event *)p;
                    if (e->len && !strcmp(e->name, "fans.conf")) changed = true;
                }
        }
        /* time asleep counts in BOOTTIME only: a gap means the PC was suspended, and the
           board or the card may have forgotten what they were told */
        double m = now_mono(), b = now_boot();
        bool resumed = (b - last_boot) - (m - last_mono) > 5.0;
        last_mono = m; last_boot = b;
        if (resumed) {
            fprintf(stderr, "resumed from sleep, applying again\n");
            for (int i = 0; i < nch; i++) ch[i].cur_pct = -1;
            apply_all(true);
        } else if (changed) {
            apply_all(false);
        }
        bool st = false;
        /* at boot the NVIDIA driver may come up after this service: try again */
        for (int i = 0; i < nch; i++)
            if (r == 0 && ch[i].nvidia && ch[i].note[0] && !soft_running(&ch[i])) {
                apply(&ch[i]);
                nv_down();
                st = true;
            }
        for (int i = 0; i < nch; i++)
            if (soft_running(&ch[i])) {
                int before = ch[i].cur_pct;
                soft_step(&ch[i]);
                st |= before != ch[i].cur_pct;
            }
        if (st) write_status();
    }
    /* stopping: every fan back to its own control */
    for (int i = 0; i < nch; i++)
        if (ch[i].nvidia && ch[i].gpu_index < 8 && nv_touched[ch[i].gpu_index]) nv_apply(&ch[i], -1);
    nv_down();
    restore_prefix(NULL);
    unlink(ORIG_FILE);
    unlink(STATUS_FILE);
    return 0;
}

/* ------------------------------------------------------------------ install */

static int run(const char *const argv[])
{
    pid_t p = fork();
    if (p == 0) {
        int n = open("/dev/null", O_RDWR);
        if (n >= 0) { dup2(n, 1); if (n > 2) close(n); }
        execv(argv[0], (char *const *)argv);
        _exit(127);
    }
    int st = 0;
    if (p < 0 || waitpid(p, &st, 0) < 0) return -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static const char *systemctl(void)
{
    return access("/usr/bin/systemctl", X_OK) == 0 ? "/usr/bin/systemctl" : "/bin/systemctl";
}

static bool copy_file(const char *from, const char *to, mode_t mode)
{
    int in = open(from, O_RDONLY | O_CLOEXEC);
    if (in < 0) return false;
    char tmp[PATH_MAX];
    sp(tmp, sizeof tmp, "%s.new", to);
    unlink(tmp);
    int out = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, mode);
    bool ok = out >= 0;
    char b[65536];
    ssize_t n;
    while (ok && (n = read(in, b, sizeof b)) > 0) ok = write(out, b, (size_t)n) == n;
    close(in);
    if (out >= 0) { ok = fchmod(out, mode) == 0 && ok; ok = close(out) == 0 && ok; }
    if (ok) ok = rename(tmp, to) == 0;
    if (!ok) unlink(tmp);
    return ok;
}

/* the value after "key": in a small trusted JSON, "" if missing */
static const char *json_after(const char *from, const char *key)
{
    const char *k = strstr(from, key);
    if (!k) return "";
    k += strlen(key);
    return k + strspn(k, ": ");
}

/* The Python helper of PC Panel 0.1 to 0.8 kept its choice in fans.json; its absent channels
   meant 100 %. Turned into the new file so nothing changes on the first start. */
static void migrate_old(FILE *out)
{
    int fd = open(OLD_JSON, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return;
    char b[8192];
    ssize_t n = read(fd, b, sizeof b - 1);
    close(fd);
    if (n <= 0) return;
    b[n] = 0;
    fprintf(out, "# carried over from the old fans.json\n");
    char *g = strstr(b, "\"gpu\"");
    if (g) {
        const char *v = json_after(g, "\"modo\"");
        const char *pc = strstr(g, "\"pct\"");
        int pct = pc ? atoi(json_after(pc, "\"pct\"")) : 100;
        if (!strncmp(v, "\"auto\"", 6)) fprintf(out, "nvidia/gpu0=auto\n");
        else if (!strncmp(v, "\"fixo\"", 6)) fprintf(out, "nvidia/gpu0=fixed:%d\n", pct);
        else if (!strncmp(v, "\"curva\"", 7)) fprintf(out, "nvidia/gpu0=curve:balanced\n");
        else fprintf(out, "nvidia/gpu0=max\n");
    }
    /* board: every nct channel was 100 % unless it had its own choice */
    discover();
    char *p = strstr(b, "\"placa\"");
    for (int i = 0; i < nch; i++) {
        if (ch[i].nvidia || strncmp(ch[i].chip, "nct6", 4)) continue;
        const char *mode = "max";
        char key[8], fixed[24];
        sp(key, sizeof key, "\"%d\"", ch[i].n);
        char *k = p ? strstr(p, key) : NULL;
        if (k) {
            const char *v = json_after(k, "\"modo\"");
            if (!strncmp(v, "\"fixo\"", 6)) {
                char *pc = strstr(k, "\"pct\"");
                sp(fixed, sizeof fixed, "fixed:%d", pc ? atoi(json_after(pc, "\"pct\"")) : 100);
                mode = fixed;
            } else if (!strncmp(v, "\"curva\"", 7)) mode = "curve:balanced";
        }
        fprintf(out, "%s=%s\n", ch[i].id, mode);
    }
}

static int install(const char *user)
{
    if (geteuid() != 0) { fprintf(stderr, "pc-panel-fand --install must run as root (pkexec)\n"); return 1; }
    struct passwd *pw = NULL;
    const char *pk = getenv("PKEXEC_UID");
    if (user && *user) pw = getpwnam(user);
    else if (pk) pw = getpwuid((uid_t)atoi(pk));
    if (!pw || pw->pw_uid == 0) { fprintf(stderr, "which user? pc-panel-fand --install USER\n"); return 1; }

    /* the service never runs a program the user can change: a root copy in /usr/local/sbin,
       the same path for every kind of install, in a folder SELinux labels as programs */
    char self[PATH_MAX];
    if (!realpath("/proc/self/exe", self)) return 1;
    const char *exe;
    struct stat st;
    mkdir("/usr/local/sbin", 0755);
    if (strcmp(self, LOCAL_BIN) && !copy_file(self, LOCAL_BIN, 0755)) { perror("copy " LOCAL_BIN); return 1; }
    exe = LOCAL_BIN;
    if (access("/usr/sbin/restorecon", X_OK) == 0)
        run((const char *const[]){"/usr/sbin/restorecon", LOCAL_BIN, NULL});

    FILE *u = fopen(UNIT_FILE ".new", "w");
    if (!u) { perror(UNIT_FILE); return 1; }
    fprintf(u,
            "[Unit]\n"
            "Description=PC Panel fan control\n"
            "Documentation=https://github.com/Kxinha/ServerStats\n"
            "After=systemd-modules-load.service nvidia-persistenced.service\n"
            "\n"
            "[Service]\n"
            "Type=simple\n"
            "ExecStart=%s\n"
            "ExecStopPost=%s --restore\n"
            "Restart=on-failure\n"
            "RestartSec=3\n"
            "NoNewPrivileges=yes\n"
            "ProtectHome=yes\n"
            "ProtectSystem=full\n"
            "PrivateNetwork=yes\n"
            "PrivateTmp=yes\n"
            "MemoryMax=96M\n"
            "\n"
            "[Install]\n"
            "WantedBy=multi-user.target\n",
            exe, exe);
    if (fclose(u) != 0 || rename(UNIT_FILE ".new", UNIT_FILE) != 0) { perror(UNIT_FILE); return 1; }

    /* choice file: root folder, file owned by the user */
    mkdir(CONF_DIR, 0755);
    if (chown(CONF_DIR, 0, 0) != 0 || chmod(CONF_DIR, 0755) != 0) { perror(CONF_DIR); return 1; }
    if (lstat(CONF_FILE, &st) != 0) {
        FILE *f = fopen(CONF_FILE, "wx");
        if (!f) { perror(CONF_FILE); return 1; }
        fprintf(f, "# PC Panel fans: id=auto | max | fixed:NN | curve:quiet|balanced|cool | curve:T-P,T-P,...\n");
        migrate_old(f);
        fclose(f);
    } else if (!S_ISREG(st.st_mode)) {
        unlink(CONF_FILE);
        int fd = open(CONF_FILE, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0644);
        if (fd >= 0) close(fd);
    }
    if (chown(CONF_FILE, pw->pw_uid, pw->pw_gid) != 0 || chmod(CONF_FILE, 0644) != 0) { perror(CONF_FILE); return 1; }

    /* the old Python helper and its path unit go away */
    const char *sc = systemctl();
    run((const char *const[]){sc, "disable", "--now", "--quiet", "pc-panel-fans.path", "pc-panel-fans.service", NULL});
    unlink("/etc/systemd/system/pc-panel-fans.path");
    unlink("/etc/systemd/system/pc-panel-fans.service");
    unlink("/usr/local/lib/pc-panel/pc-panel-fans");
    unlink(OLD_JSON);
    unlink("/run/pc-panel-fans.json");

    run((const char *const[]){sc, "daemon-reload", NULL});
    run((const char *const[]){sc, "enable", "--quiet", "pc-panel-fand.service", NULL});
    int r = run((const char *const[]){sc, "restart", "pc-panel-fand.service", NULL});
    if (r != 0) { fprintf(stderr, "the service did not start, see: journalctl -u pc-panel-fand\n"); return 1; }
    printf("fan control enabled for %s (service pc-panel-fand, choices in %s)\n", pw->pw_name, CONF_FILE);
    return 0;
}

static int uninstall(void)
{
    if (geteuid() != 0) { fprintf(stderr, "pc-panel-fand --uninstall must run as root (pkexec)\n"); return 1; }
    const char *sc = systemctl();
    run((const char *const[]){sc, "disable", "--now", "--quiet", "pc-panel-fand.service", NULL});
    unlink(UNIT_FILE);
    unlink(LOCAL_BIN);
    unlink(CONF_FILE);
    rmdir(CONF_DIR);
    run((const char *const[]){sc, "daemon-reload", NULL});
    printf("fan control removed, every fan is back to the board and the drivers\n");
    return 0;
}

static int list(void)
{
    discover();
    printf("processor sensor: %s\n", cpu_temp_path[0] ? cpu_temp_path : "not found");
    for (int i = 0; i < nch; i++) {
        Chan *c = &ch[i];
        printf("%-22s %-24s %s%s\n", c->id, c->label,
               (c->nvidia || c->can_pwm) ? "auto max fixed curve" : "auto max",
               c->hw_curve ? " (curve inside the chip)" : "");
    }
    if (!nch) printf("no fan this program can change (as root) was found\n");
    return 0;
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "--version")) { puts("pc-panel-fand " VERSION); return 0; }
    if (argc > 1 && !strcmp(argv[1], "--install")) return install(argc > 2 ? argv[2] : NULL);
    if (argc > 1 && !strcmp(argv[1], "--uninstall")) return uninstall();
    if (argc > 1 && !strcmp(argv[1], "--list")) return list();
    if (argc > 1 && !strcmp(argv[1], "--restore")) {
        if (geteuid() != 0) return 1;
        int e = restore_prefix(NULL);
        /* the card back to its own curve, only if this service had changed it */
        FILE *f = fopen(STATUS_FILE, "r");
        if (f) {
            char line[512];
            while (fgets(line, sizeof line, f)) {
                int idx;
                char mode[96];
                if (sscanf(line, "ch\tnvidia/gpu%d\t%*s\t%*[^\t]\t%95s", &idx, mode) == 2 && strcmp(mode, "auto")) {
                    Chan c;
                    memset(&c, 0, sizeof c);
                    c.nvidia = true;
                    c.gpu_index = idx;
                    nv_apply(&c, -1);
                }
            }
            fclose(f);
            nv_down();
        }
        unlink(ORIG_FILE);
        unlink(STATUS_FILE);
        return e ? 1 : 0;
    }
    if (argc > 1) {
        fprintf(stderr, "usage: pc-panel-fand [--install [USER] | --uninstall | --restore | --list | --version]\n");
        return 2;
    }
    if (geteuid() != 0) { fprintf(stderr, "pc-panel-fand: the service runs as root\n"); return 1; }
    return run_service();
}

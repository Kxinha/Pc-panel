#define _GNU_SOURCE
#include "data.h"
#include "power.h"
#include <stdatomic.h>

#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <limits.h>
#include <math.h>
#include <netinet/in.h>
#include <netinet/ip_icmp.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/eventfd.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <sys/utsname.h>
#include <time.h>
#include <unistd.h>

/* ---------------- Small Utilities ---------------- */

static double mono_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

static bool read_file_str(const char *path, char *buf, size_t sz) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    ssize_t n = read(fd, buf, sz - 1);
    close(fd);
    if (n <= 0) return false;
    buf[n] = '\0';
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' || buf[n - 1] == ' '))
        buf[--n] = '\0';
    return true;
}

static bool read_file_ll(const char *path, long long *out) {
    char buf[64];
    if (!read_file_str(path, buf, sizeof(buf))) return false;
    char *end = NULL;
    long long v = strtoll(buf, &end, 10);
    if (end == buf) return false;
    *out = v;
    return true;
}

/* Hot files stay open: a re-read is one pread() instead of open+read+close.
   sysfs and /proc regenerate the text on every read from offset 0.
   Each reader thread keeps its own table, so no lock is needed. */
typedef struct { uint64_t key; int fd; } HotFd;
static __thread HotFd g_hot[96];
static __thread int g_nhot;

static uint64_t path_key(const char *p) {
    uint64_t h = 1469598103934665603ULL;
    for (; *p; p++) h = (h ^ (unsigned char)*p) * 1099511628211ULL;
    return h ? h : 1;
}

static int hot_fd(const char *path) {
    uint64_t k = path_key(path);
    for (int i = 0; i < g_nhot; i++) if (g_hot[i].key == k) return g_hot[i].fd;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    if (g_nhot < (int)(sizeof(g_hot) / sizeof(g_hot[0]))) {
        g_hot[g_nhot].key = k;
        g_hot[g_nhot].fd = fd;
        g_nhot++;
    }
    return fd;
}

static void hot_close_all(void) {
    for (int i = 0; i < g_nhot; i++) close(g_hot[i].fd);
    g_nhot = 0;
}

/* Raw read of a hot file into buf (NUL terminated), returns length or -1 */
static ssize_t read_hot(const char *path, char *buf, size_t sz) {
    int fd = hot_fd(path);
    if (fd < 0) return -1;
    ssize_t n = pread(fd, buf, sz - 1, 0);
    if (n < 0) {
        /* stale handle (device gone): drop it and try once with a fresh one */
        uint64_t k = path_key(path);
        for (int i = 0; i < g_nhot; i++) if (g_hot[i].key == k) { close(g_hot[i].fd); g_hot[i] = g_hot[--g_nhot]; break; }
        return -1;
    }
    buf[n] = 0;
    return n;
}

static bool read_hot_str(const char *path, char *buf, size_t sz) {
    ssize_t n = read_hot(path, buf, sz);
    if (n <= 0) return false;
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' || buf[n - 1] == ' ')) buf[--n] = 0;
    return true;
}

static bool read_hot_ll(const char *path, long long *out) {
    char buf[64];
    if (!read_hot_str(path, buf, sizeof(buf))) return false;
    char *end = NULL;
    long long v = strtoll(buf, &end, 10);
    if (end == buf) return false;
    *out = v;
    return true;
}

static bool due(double *last, double now, double period) {
    if (*last > 0 && now - *last < period) return false;
    *last = now;
    return true;
}

void data_update_self_rss(Telemetry *tm) {
    FILE *f = fopen("/proc/self/smaps_rollup", "r");
    if (!f) return;
    char line[128];
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, "Pss:", 4) == 0) {
            double kb = 0;
            if (sscanf(line + 4, "%lf", &kb) == 1) tm->self_mib = kb / 1024.0;
            break;
        }
    }
    fclose(f);
}

/* Friendly display names for common desktop processes */
static const char *friendly_proc_name(const char *comm) {
    static const struct { const char *raw; const char *nice; } map[] = {
        {"chrome", "Chrome"}, {"chromium", "Chromium"}, {"firefox", "Firefox"},
        {"vesktop", "Vesktop"}, {"discord", "Discord"}, {"Telegram", "Telegram"},
        {"kwin_wayland", "KWin"}, {"plasmashell", "Plasma"}, {"Xwayland", "Xwayland"},
        {"steam", "Steam"}, {"steamwebhelper", "Steam"}, {"obs", "OBS"},
        {"cs2", "CS2"}, {"pc-panel-monito", "PC Panel"}, {"pc-panel-tray", "PC Panel Tray"},
        {"claude", "Claude Code"}, {"Code", "VS Code"}, {"code", "VS Code"}
    };
    for (size_t i = 0; i < sizeof(map)/sizeof(map[0]); i++) {
        if (strcmp(comm, map[i].raw) == 0) return map[i].nice;
    }
    return comm;
}

/* ---------------- Dynamic NVML ABI (dlopen, zero build-time CUDA dep) ---------------- */

typedef void *nvmlDevice_t;
typedef struct { unsigned int gpu; unsigned int memory; } nvmlUtilization_t;
typedef struct { unsigned long long total; unsigned long long free; unsigned long long used; } nvmlMemory_t;
typedef struct { unsigned int version; unsigned int fan; unsigned int speed; } nvmlFanSpeedInfo_t;
typedef struct { unsigned int pid; unsigned long long usedGpuMemory; unsigned int gpuInstanceId; unsigned int computeInstanceId; } nvmlProcV3_t;
typedef struct { unsigned int pid; unsigned long long usedGpuMemory; } nvmlProcV1_t;

typedef struct {
    void *dl;
    nvmlDevice_t dev;
    bool ok;
    int (*shutdown)(void);
    int (*driver_ver)(char *, unsigned int);
    int (*name)(nvmlDevice_t, char *, unsigned int);
    int (*util)(nvmlDevice_t, nvmlUtilization_t *);
    int (*temp)(nvmlDevice_t, unsigned int, unsigned int *);
    int (*mem)(nvmlDevice_t, nvmlMemory_t *);
    int (*pwr)(nvmlDevice_t, unsigned int *);
    int (*pwr_lim)(nvmlDevice_t, unsigned int *);
    int (*fan_pct)(nvmlDevice_t, unsigned int *);
    int (*fan_rpm)(nvmlDevice_t, nvmlFanSpeedInfo_t *);
    int (*clock)(nvmlDevice_t, unsigned int, unsigned int *);
    int (*enc)(nvmlDevice_t, unsigned int *, unsigned int *);
    int (*pcie_gen)(nvmlDevice_t, unsigned int *);
    int (*pcie_w)(nvmlDevice_t, unsigned int *);
    int (*throttle)(nvmlDevice_t, unsigned long long *);
    int (*procs_v3)(nvmlDevice_t, unsigned int *, nvmlProcV3_t *);
    int (*procs_v1)(nvmlDevice_t, unsigned int *, nvmlProcV1_t *);
} NvmlCtx;

static NvmlCtx g_nv;

static void nvml_open(Telemetry *tm) {
    memset(&g_nv, 0, sizeof(g_nv));
    g_nv.dl = dlopen("libnvidia-ml.so.1", RTLD_LAZY);
    if (!g_nv.dl) return;
    int (*init)(void) = dlsym(g_nv.dl, "nvmlInit_v2");
    int (*geth)(unsigned int, nvmlDevice_t *) = dlsym(g_nv.dl, "nvmlDeviceGetHandleByIndex_v2");
    if (!init || !geth || init() != 0 || geth(0, &g_nv.dev) != 0) {
        dlclose(g_nv.dl);
        g_nv.dl = NULL;
        return;
    }
    g_nv.shutdown   = dlsym(g_nv.dl, "nvmlShutdown");
    g_nv.driver_ver = dlsym(g_nv.dl, "nvmlSystemGetDriverVersion");
    g_nv.name       = dlsym(g_nv.dl, "nvmlDeviceGetName");
    g_nv.util       = dlsym(g_nv.dl, "nvmlDeviceGetUtilizationRates");
    g_nv.temp       = dlsym(g_nv.dl, "nvmlDeviceGetTemperature");
    g_nv.mem        = dlsym(g_nv.dl, "nvmlDeviceGetMemoryInfo");
    g_nv.pwr        = dlsym(g_nv.dl, "nvmlDeviceGetPowerUsage");
    g_nv.pwr_lim    = dlsym(g_nv.dl, "nvmlDeviceGetPowerManagementLimit");
    g_nv.fan_pct    = dlsym(g_nv.dl, "nvmlDeviceGetFanSpeed");
    g_nv.fan_rpm    = dlsym(g_nv.dl, "nvmlDeviceGetFanSpeedRPM");
    g_nv.clock      = dlsym(g_nv.dl, "nvmlDeviceGetClockInfo");
    g_nv.enc        = dlsym(g_nv.dl, "nvmlDeviceGetEncoderUtilization");
    g_nv.pcie_gen   = dlsym(g_nv.dl, "nvmlDeviceGetCurrPcieLinkGeneration");
    g_nv.pcie_w     = dlsym(g_nv.dl, "nvmlDeviceGetCurrPcieLinkWidth");
    g_nv.throttle   = dlsym(g_nv.dl, "nvmlDeviceGetCurrentClocksThrottleReasons");
    g_nv.procs_v3   = dlsym(g_nv.dl, "nvmlDeviceGetGraphicsRunningProcesses_v3");
    g_nv.procs_v1   = dlsym(g_nv.dl, "nvmlDeviceGetGraphicsRunningProcesses");
    g_nv.ok = true;

    if (g_nv.driver_ver) g_nv.driver_ver(tm->driver, sizeof(tm->driver));
    if (g_nv.name) {
        char raw[96] = "";
        if (g_nv.name(g_nv.dev, raw, sizeof(raw)) == 0) {
            const char *s = raw;
            if (strncmp(s, "NVIDIA GeForce ", 15) == 0) s += 15;
            else if (strncmp(s, "NVIDIA ", 7) == 0) s += 7;
            snprintf(tm->gpu_name, sizeof(tm->gpu_name), "%.63s", s);
        }
    }
}

/* ---------------- Persistent Collector State (0 heap churn per sample!) ---------------- */

typedef struct {
    char label[48];
    char path[256];
    double lim;
    double max_seen;
    bool is_cpu;
    bool is_nvme;
    int slow;           /* 1 = DDR5 SPD over I2C (once a minute), 2 = Super I/O chip, read with the fans */
    bool bg;            /* read by the background thread: the read can sleep (NVMe admin command, I2C, EC) */
    double t_read;      /* background thread: last read */
    bool has_last;
    double last_c;
    char dev_hint[32];
} TempSrc;

typedef struct {
    char label[48];
    char rpm_path[256];
    char pwm_path[256];
    int rpm, pct;
} FanSrc;

typedef struct {
    char name[48];
    char mount[128];
    char bdev[32];      /* e.g., nvme0n1, sda */
    int temp_idx;       /* index in g_st.temps, -1 if none */
    unsigned long long prev_rsec, prev_wsec, prev_ioticks, prev_ops, prev_opms;
    bool has_prev;
    /* Last 5 readings: busy share and request time, for a steady saturation figure */
    double ring_busy[5], ring_ms[5], ring_ops[5], ring_dt[5];
    int ring_i, ring_n;
    double total_b, free_b;
    bool has_space;
} DiskSrc;

typedef struct {
    pid_t pid;
    unsigned long long ticks;
    unsigned long long io;   /* read_bytes + write_bytes, valid when io_gen == gen */
    uint32_t gen;
    uint32_t io_gen;
} PidCpu;

static struct {
    bool inited;
    int ncpus;
    long clk_tck;
    long page_kb;
    double last_mono;

    /* CPU stat deltas */
    unsigned long long prev_tot[MAX_CORES + 1];
    unsigned long long prev_idle[MAX_CORES + 1];
    bool has_cpu_prev;

    /* CPU power */
    char cpu_pwr_path[256];
    bool cpu_pwr_is_rapl;
    unsigned long long prev_rapl_uj;
    bool has_rapl_prev;

    /* AMD fallback GPU */
    char amd_busy_path[256];
    char amd_temp_path[256];
    char amd_pwr_path[256];
    char amd_vram_used[256];
    char amd_vram_tot[256];

    /* Intel integrated graphics (i915 or xe): busy share from the idle (RC6) time */
    char intel_idle_path[256];
    char intel_freq_path[256];
    long long intel_prev_idle_ms;
    double intel_prev_t;

    /* Discovered sensors & disks */
    TempSrc temps[MAX_TEMPS];
    int ntemps;
    FanSrc fans[MAX_FANS];
    int nfans;
    DiskSrc disks[MAX_DISKS];
    int ndisks;

    FILE *swaps;

    /* Network */
    char net_iface[32];
    uint32_t gw_ip;
    int icmp_fd;
    uint16_t ping_seq;
    unsigned long long prev_rx, prev_tx;
    bool has_net_prev;
    double ping_hist[60];             /* last 60 s of internet pings: loss and jitter */
    int ping_n, ping_idx;
    /* Pings are sent at one tick and their replies collected until the next one, so a
       slow reply never holds anything up and the kernel receive time gives the real RTT */
    struct { uint32_t ip; uint16_t seq; bool sent, got; struct timespec ts; double rtt; } ping[2];

    /* Power session stats */
    PowerReader reader;
    double pot_ema;
    double pot_peak;
    double pot_wh;
    double gpu_max_c;

    /* Process CPU delta table */
    PidCpu pid_tbl[1024];
    uint32_t proc_gen;

    /* Active game tracking */
    char game_name[64];
    double game_start_mono;

    /* Slow readings and when they last ran */
    bool fast;                    /* a game runs (background thread) */
    double t_gpu_slow, t_gpu_fan, t_gpu_procs, t_fans, t_procs, t_space, t_headset;
    char net_rx_path[96], net_tx_path[96];
} g_st;

/* What the background thread hands to the 1 s reader. Guarded by g_mx, as are the
   cached values in TempSrc (bg ones), FanSrc and DiskSrc space. */
typedef struct {
    PowerReadings power;
    bool valid;
    double t_mono;              /* when the background thread last finished a pass */
    double t_procs;             /* when the process list was last walked */
    bool gpu_ok;
    double gpu_uso, gpu_temp, gpu_w, gpu_w_max, vram_mib, vram_tot_mib, gpu_max_c;
    int gpu_fan_pct, gpu_rpm, gpu_mhz, gpu_enc, pcie_gen, pcie_w, fr_temp, fr_hw, fr_pwr;
    int nprog_ram, nprog_cpu, nprog_vram;
    ProgItem prog_ram[MAX_PROGS], prog_cpu[MAX_PROGS], prog_vram[MAX_PROGS];
    bool game_active;
    char game_name[64];
    double game_start_mono;
    bool hs_ok, hs_charging;
    int hs_pct;
    char hs_name[32];
    char io_top_name[40];
    double io_top_mbs;
} SlowPart;

static pthread_mutex_t g_mx = PTHREAD_MUTEX_INITIALIZER;
static SlowPart g_slow;
static double g_cpu_uso_shared;             /* for the game bottleneck, under g_mx */
static bool g_io_watch;                     /* a disk is saturated: the process walk also reads
                                               /proc/<pid>/io to name the culprit; under g_mx */

static struct {
    bool running;
    int stop_fd, notify_fd;
    pthread_t fast_th, slow_th;
    Telemetry *pub;                          /* last published sample, under g_mx */
    Telemetry *work;                         /* 1 s reader's own sample */
    Telemetry *bgt;                          /* background thread scratch */
} g_th = { .stop_fd = -1, .notify_fd = -1 };

/* ---------------- Hardware Discovery (Runs Once at Startup) ---------------- */

static void discover_cpu_info(Telemetry *tm) {
    g_st.ncpus = (int)sysconf(_SC_NPROCESSORS_ONLN);
    if (g_st.ncpus < 1) g_st.ncpus = 1;
    if (g_st.ncpus > MAX_CORES) g_st.ncpus = MAX_CORES;
    g_st.clk_tck = sysconf(_SC_CLK_TCK);
    if (g_st.clk_tck <= 0) g_st.clk_tck = 100;
    g_st.page_kb = sysconf(_SC_PAGESIZE) / 1024;
    if (g_st.page_kb <= 0) g_st.page_kb = 4;

    FILE *f = fopen("/proc/cpuinfo", "r");
    if (f) {
        char line[256];
        while (fgets(line, sizeof(line), f)) {
            if (strncmp(line, "model name", 10) == 0) {
                char *c = strchr(line, ':');
                if (c) {
                    c++;
                    while (*c == ' ' || *c == '\t') c++;
                    char *nl = strchr(c, '\n'); if (nl) *nl = 0;
                    if (strncmp(c, "AMD ", 4) == 0) c += 4;
                    else if (strncmp(c, "Intel(R) Core(TM) ", 18) == 0) c += 18;
                    char *cut = strstr(c, " 8-Core"); if (cut) *cut = 0;
                    cut = strstr(c, " 6-Core"); if (cut) *cut = 0;
                    cut = strstr(c, " 12-Core"); if (cut) *cut = 0;
                    cut = strstr(c, " 16-Core"); if (cut) *cut = 0;
                    cut = strstr(c, " Processor"); if (cut) *cut = 0;
                    snprintf(tm->cpu_name, sizeof(tm->cpu_name), "%.63s", c);
                }
                break;
            }
        }
        fclose(f);
    }
    if (!tm->cpu_name[0]) snprintf(tm->cpu_name, sizeof(tm->cpu_name), "CPU (%dT)", g_st.ncpus);

    /* 1. AMD Ryzen 7000/9000 APU/iGPU socket PPT power (readable without root!) */
    for (int card = 0; card < 8 && !g_st.cpu_pwr_path[0]; card++) {
        char p[256], v[32];
        snprintf(p, sizeof(p), "/sys/class/drm/card%d/device/vendor", card);
        if (!read_file_str(p, v, sizeof(v)) || strcmp(v, "0x1002") != 0) continue;
        snprintf(p, sizeof(p), "/sys/class/drm/card%d/device/gpu_metrics", card);
        int fd = open(p, O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        unsigned char hdr[4] = {0};
        ssize_t n = read(fd, hdr, 4);
        close(fd);
        if (n < 4 || hdr[2] < 2) continue; /* rev >= 2 = Ryzen APU/iGPU whole-socket PPT */
        snprintf(p, sizeof(p), "/sys/class/drm/card%d/device/hwmon", card);
        DIR *d = opendir(p);
        if (!d) continue;
        struct dirent *de;
        while ((de = readdir(d))) {
            if (strncmp(de->d_name, "hwmon", 5) != 0) continue;
            char cand[320];
            snprintf(cand, sizeof(cand), "%.200s/%.60s/power1_average", p, de->d_name);
            if (access(cand, R_OK) == 0) { snprintf(g_st.cpu_pwr_path, sizeof(g_st.cpu_pwr_path), "%.255s", cand); break; }
            snprintf(cand, sizeof(cand), "%.200s/%.60s/power1_input", p, de->d_name);
            if (access(cand, R_OK) == 0) { snprintf(g_st.cpu_pwr_path, sizeof(g_st.cpu_pwr_path), "%.255s", cand); break; }
        }
        closedir(d);
    }
    /* 2. Fallback: Intel/AMD RAPL energy_uj if readable */
    if (!g_st.cpu_pwr_path[0] && access("/sys/class/powercap/intel-rapl:0/energy_uj", R_OK) == 0) {
        snprintf(g_st.cpu_pwr_path, sizeof(g_st.cpu_pwr_path), "/sys/class/powercap/intel-rapl:0/energy_uj");
        g_st.cpu_pwr_is_rapl = true;
    }
}

static void add_temp_src(const char *label, const char *path, double lim, bool is_cpu, bool is_nvme, const char *hint) {
    if (g_st.ntemps >= MAX_TEMPS - 1) return; /* leave 1 slot for GPU */
    long long v = 0;
    if (!read_file_ll(path, &v) || v < 5000 || v > 150000) return;
    double t0 = mono_sec();           /* time a second read: the first one may be cold */
    read_file_ll(path, &v);
    double took = mono_sec() - t0;
    TempSrc *t = &g_st.temps[g_st.ntemps++];
    memset(t, 0, sizeof(*t));
    /* A sensor that answers in more than 0.3 ms is waiting on hardware (an NVMe admin
       command takes ~2.3 ms, an I2C or embedded controller read more, and much more under
       heavy disk or bus load). Those are read by the background thread so they can never
       hold up the 1 s readings or the window. */
    t->bg = is_nvme || took > 0.0003;
    snprintf(t->label, sizeof(t->label), "%.47s", label);
    snprintf(t->path, sizeof(t->path), "%.255s", path);
    t->lim = lim;
    t->is_cpu = is_cpu;
    t->is_nvme = is_nvme;
    if (hint) snprintf(t->dev_hint, sizeof(t->dev_hint), "%.31s", hint);
}

static void discover_hwmon(void) {
    DIR *d = opendir("/sys/class/hwmon");
    if (!d) return;
    char cpu_path[256] = "", board_path[256] = "", ddr_path[256] = "";
    struct { char path[256]; char label[48]; char bdev[32]; } nvmes[6];
    int nnvme = 0;

    struct dirent *de;
    while ((de = readdir(d))) {
        if (strncmp(de->d_name, "hwmon", 5) != 0) continue;
        char dir[192], name[64] = "";
        snprintf(dir, sizeof(dir), "/sys/class/hwmon/%.32s", de->d_name);
        char np[256];
        snprintf(np, sizeof(np), "%s/name", dir);
        if (!read_file_str(np, name, sizeof(name))) continue;

        /* CPU temp */
        if (!cpu_path[0] && (strcmp(name, "k10temp") == 0 || strcmp(name, "coretemp") == 0 ||
                             strcmp(name, "zenpower") == 0 || strcmp(name, "cpu_thermal") == 0)) {
            char tp[256];
            snprintf(tp, sizeof(tp), "%s/temp1_input", dir);
            if (access(tp, R_OK) == 0) snprintf(cpu_path, sizeof(cpu_path), "%s", tp);
        }
        /* NVMe SSD temps */
        else if (strcmp(name, "nvme") == 0 && nnvme < 6) {
            char tp[256];
            snprintf(tp, sizeof(tp), "%s/temp1_input", dir);
            if (access(tp, R_OK) == 0) {
                char devlink[256], model[64] = "", bdev[32] = "";
                snprintf(devlink, sizeof(devlink), "%s/device/model", dir);
                read_file_str(devlink, model, sizeof(model));
                char dl2[256], realp[PATH_MAX];
                snprintf(dl2, sizeof(dl2), "%s/device", dir);
                if (realpath(dl2, realp)) {
                    const char *base = strrchr(realp, '/');
                    if (base && strncmp(base + 1, "nvme", 4) == 0)
                        snprintf(bdev, sizeof(bdev), "%.15sn1", base + 1);
                }
                snprintf(nvmes[nnvme].path, sizeof(nvmes[nnvme].path), "%s", tp);
                snprintf(nvmes[nnvme].bdev, sizeof(nvmes[nnvme].bdev), "%s", bdev);
                if (model[0]) {
                    char *sp = strstr(model, " SSD"); if (sp) *sp = 0;
                    snprintf(nvmes[nnvme].label, sizeof(nvmes[nnvme].label), "SSD %.20s", model);
                } else {
                    snprintf(nvmes[nnvme].label, sizeof(nvmes[nnvme].label), "NVMe %d", nnvme + 1);
                }
                nnvme++;
            }
        }
        /* DDR5 RAM temp */
        else if (!ddr_path[0] && (strcmp(name, "spd5118") == 0 || strcmp(name, "jc42") == 0)) {
            char tp[256];
            snprintf(tp, sizeof(tp), "%s/temp1_input", dir);
            if (access(tp, R_OK) == 0) snprintf(ddr_path, sizeof(ddr_path), "%s", tp);
        }
        /* Motherboard Super-I/O temps + fans */
        else if (strncmp(name, "nct", 3) == 0 || strncmp(name, "it87", 4) == 0 ||
                 strncmp(name, "asus", 4) == 0 || strncmp(name, "gigabyte", 8) == 0 ||
                 strncmp(name, "msi", 3) == 0 || strcmp(name, "acpitz") == 0) {
            if (!board_path[0]) {
                for (int i = 1; i <= 4; i++) {
                    char tp[256]; long long v = 0;
                    snprintf(tp, sizeof(tp), "%s/temp%d_input", dir, i);
                    if (read_file_ll(tp, &v) && v >= 15000 && v <= 90000) {
                        snprintf(board_path, sizeof(board_path), "%s", tp);
                        break;
                    }
                }
            }
            for (int i = 1; i <= 10 && g_st.nfans < MAX_FANS - 1; i++) {
                char fp[256]; long long rpm = 0;
                snprintf(fp, sizeof(fp), "%s/fan%d_input", dir, i);
                if (!read_file_ll(fp, &rpm) || rpm < 100 || rpm > 12000) continue;
                FanSrc *fs = &g_st.fans[g_st.nfans++];
                memset(fs, 0, sizeof(*fs));
                snprintf(fs->rpm_path, sizeof(fs->rpm_path), "%s", fp);
                char lp[256], lbl[48] = "";
                snprintf(lp, sizeof(lp), "%s/fan%d_label", dir, i);
                if (read_file_str(lp, lbl, sizeof(lbl)) && lbl[0])
                    snprintf(fs->label, sizeof(fs->label), "%.47s", lbl);
                else
                    snprintf(fs->label, sizeof(fs->label), "Fan %d", g_st.nfans);
                char pw[256];
                snprintf(pw, sizeof(pw), "%s/pwm%d", dir, i);
                if (access(pw, R_OK) == 0) snprintf(fs->pwm_path, sizeof(fs->pwm_path), "%s", pw);
            }
        }
    }
    closedir(d);

    /* Add in clean visual order: CPU, NVMe(s), Board, DDR5 (GPU inserted right after CPU at render/sample) */
    if (cpu_path[0]) add_temp_src("CPU", cpu_path, 90.0, true, false, NULL);
    for (int i = 0; i < nnvme; i++) add_temp_src(nvmes[i].label, nvmes[i].path, 75.0, false, true, nvmes[i].bdev);
    if (board_path[0]) {
        add_temp_src("Board", board_path, 75.0, false, false, NULL);
        if (g_st.ntemps > 0 && strcmp(g_st.temps[g_st.ntemps - 1].label, "Board") == 0) {
            g_st.temps[g_st.ntemps - 1].slow = 2;
            g_st.temps[g_st.ntemps - 1].bg = true;
        }
    }
    if (ddr_path[0]) {
        add_temp_src("DDR5", ddr_path, 65.0, false, false, NULL);
        if (g_st.ntemps > 0 && strcmp(g_st.temps[g_st.ntemps - 1].label, "DDR5") == 0) {
            g_st.temps[g_st.ntemps - 1].slow = 1;
            g_st.temps[g_st.ntemps - 1].bg = true;
        }
    }
}

static void strip_part_suffix(const char *dev, char *out, size_t sz) {
    const char *b = strrchr(dev, '/');
    b = b ? b + 1 : dev;
    size_t n = strlen(b);
    if (n >= sz) n = sz - 1;
    memcpy(out, b, n);
    out[n] = 0;
    size_t len = strlen(out);
    if (strncmp(out, "nvme", 4) == 0 || strncmp(out, "mmcblk", 6) == 0) {
        char *p = strrchr(out, 'p');
        if (p && p > out + 4 && isdigit((unsigned char)p[1])) *p = 0;
    } else {
        while (len > 1 && isdigit((unsigned char)out[len - 1])) out[--len] = 0;
    }
}

static void discover_disks(void) {
    FILE *f = fopen("/proc/mounts", "r");
    if (!f) return;
    char line[512];
    while (fgets(line, sizeof(line), f) && g_st.ndisks < MAX_DISKS) {
        char dev[128], mnt[256], fstype[64];
        if (sscanf(line, "%127s %255s %63s", dev, mnt, fstype) != 3) continue;
        if (strncmp(dev, "/dev/", 5) != 0) continue;
        if (strncmp(dev, "/dev/loop", 9) == 0 || strncmp(dev, "/dev/zram", 9) == 0) continue;
        if (strcmp(mnt, "/boot") == 0 || strncmp(mnt, "/boot/", 6) == 0 || strcmp(mnt, "/efi") == 0) continue;
        if (strcmp(fstype, "vfat") == 0 || strcmp(fstype, "squashfs") == 0 || strcmp(fstype, "iso9660") == 0) continue;

        /* Unescape \040 spaces in /proc/mounts */
        char umnt[256];
        size_t o = 0;
        for (size_t i = 0; mnt[i] && o + 1 < sizeof(umnt); ) {
            if (mnt[i] == '\\' && mnt[i+1] == '0' && mnt[i+2] == '4' && mnt[i+3] == '0') {
                umnt[o++] = ' '; i += 4;
            } else umnt[o++] = mnt[i++];
        }
        umnt[o] = 0;

        char bdev[32];
        strip_part_suffix(dev, bdev, sizeof(bdev));
        bool dup = false;
        for (int i = 0; i < g_st.ndisks; i++) {
            if (strcmp(g_st.disks[i].mount, umnt) == 0 ||
                (strcmp(g_st.disks[i].bdev, bdev) == 0 && strcmp(umnt, "/") != 0)) {
                dup = true; break;
            }
        }
        if (dup) continue;
        struct statvfs sv;
        if (statvfs(umnt, &sv) != 0) continue;
        double tot = (double)sv.f_blocks * (double)sv.f_frsize;
        if (tot < 2e9) continue; /* skip tiny < 2GB partitions */

        DiskSrc *ds = &g_st.disks[g_st.ndisks++];
        memset(ds, 0, sizeof(*ds));
        snprintf(ds->mount, sizeof(ds->mount), "%.127s", umnt);
        snprintf(ds->bdev, sizeof(ds->bdev), "%.31s", bdev);
        ds->temp_idx = -1;
        if (strcmp(umnt, "/") == 0) {
            snprintf(ds->name, sizeof(ds->name), "System /");
        } else {
            const char *last = strrchr(umnt, '/');
            snprintf(ds->name, sizeof(ds->name), "%.47s", (last && last[1]) ? last + 1 : umnt);
        }
        /* Match NVMe temp sensor if available */
        for (int t = 0; t < g_st.ntemps; t++) {
            if (g_st.temps[t].is_nvme && g_st.temps[t].dev_hint[0] &&
                strcmp(g_st.temps[t].dev_hint, bdev) == 0) {
                ds->temp_idx = t;
                if (strcmp(umnt, "/") == 0) snprintf(g_st.temps[t].label, sizeof(g_st.temps[t].label), "NVMe /");
                break;
            }
        }
    }
    fclose(f);
}

static void discover_network(Telemetry *tm) {
    FILE *f = fopen("/proc/net/route", "r");
    if (f) {
        char line[256];
        if (fgets(line, sizeof(line), f)) {
            while (fgets(line, sizeof(line), f)) {
                char iface[32];
                unsigned long dest = 1, gw = 0;
                if (sscanf(line, "%31s %lx %lx", iface, &dest, &gw) == 3 && dest == 0 && gw != 0) {
                    snprintf(g_st.net_iface, sizeof(g_st.net_iface), "%s", iface);
                    g_st.gw_ip = (uint32_t)gw;
                    break;
                }
            }
        }
        fclose(f);
    }
    snprintf(tm->net_iface, sizeof(tm->net_iface), "%s", g_st.net_iface);
    if (g_st.net_iface[0]) {
        snprintf(g_st.net_rx_path, sizeof(g_st.net_rx_path), "/sys/class/net/%.31s/statistics/rx_bytes", g_st.net_iface);
        snprintf(g_st.net_tx_path, sizeof(g_st.net_tx_path), "/sys/class/net/%.31s/statistics/tx_bytes", g_st.net_iface);
    }

    if (g_st.net_iface[0]) {
        struct ifaddrs *ifa = NULL;
        if (getifaddrs(&ifa) == 0) {
            for (struct ifaddrs *p = ifa; p; p = p->ifa_next) {
                if (!p->ifa_addr || p->ifa_addr->sa_family != AF_INET) continue;
                if (strcmp(p->ifa_name, g_st.net_iface) == 0) {
                    struct sockaddr_in *sin = (struct sockaddr_in *)p->ifa_addr;
                    inet_ntop(AF_INET, &sin->sin_addr, tm->net_ip, sizeof(tm->net_ip));
                    break;
                }
            }
            freeifaddrs(ifa);
        }
    }

    g_st.icmp_fd = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, IPPROTO_ICMP);
    if (g_st.icmp_fd >= 0) {
        int on = 1;
        (void)setsockopt(g_st.icmp_fd, SOL_SOCKET, SO_TIMESTAMPNS, &on, sizeof(on));
    }
}

/* "Kaby Lake-R GT2 [UHD Graphics 620]" in pci.ids becomes "Intel UHD Graphics 620" */
static void intel_gpu_name(int card, char *out, size_t n) {
    char p[96], dev[16];
    snprintf(out, n, "Intel Graphics");
    snprintf(p, sizeof(p), "/sys/class/drm/card%d/device/device", card);
    if (!read_file_str(p, dev, sizeof(dev)) || strncmp(dev, "0x", 2)) return;
    const char *ids[] = {"/usr/share/hwdata/pci.ids", "/usr/share/misc/pci.ids", "/usr/share/pci.ids", NULL};
    FILE *f = NULL;
    for (int i = 0; ids[i] && !f; i++) f = fopen(ids[i], "r");
    if (!f) return;
    char line[256];
    bool in_intel = false;
    while (fgets(line, sizeof(line), f)) {
        if (line[0] != '\t' && line[0] != '#') {
            if (in_intel) break;
            in_intel = !strncmp(line, "8086  ", 6);
            continue;
        }
        if (!in_intel || line[0] != '\t' || line[1] == '\t' || strncasecmp(line + 1, dev + 2, 4) || line[5] != ' ') continue;
        char *name = line + 7;
        name[strcspn(name, "\n")] = 0;
        char *lb = strchr(name, '['), *rb = lb ? strchr(lb, ']') : NULL;
        if (lb && rb) { *rb = 0; name = lb + 1; }
        snprintf(out, n, "Intel %.50s", name);
        break;
    }
    fclose(f);
}

static void discover_intel_gpu(Telemetry *tm, int card) {
    char p[256];
    static const char *const IDLE[] = {"gt/gt0/rc6_residency_ms", "power/rc6_residency_ms",
                                       "device/tile0/gt0/gtidle/idle_residency_ms", NULL};
    static const char *const FREQ[] = {"gt_act_freq_mhz", "gt/gt0/rps_act_freq_mhz",
                                       "device/tile0/gt0/freq0/act_freq", NULL};
    for (int i = 0; IDLE[i]; i++) {
        snprintf(p, sizeof(p), "/sys/class/drm/card%d/%s", card, IDLE[i]);
        if (access(p, R_OK) == 0) { snprintf(g_st.intel_idle_path, sizeof(g_st.intel_idle_path), "%s", p); break; }
    }
    for (int i = 0; FREQ[i]; i++) {
        snprintf(p, sizeof(p), "/sys/class/drm/card%d/%s", card, FREQ[i]);
        if (access(p, R_OK) == 0) { snprintf(g_st.intel_freq_path, sizeof(g_st.intel_freq_path), "%s", p); break; }
    }
    if (!g_st.intel_idle_path[0] && !g_st.intel_freq_path[0]) return;
    intel_gpu_name(card, tm->gpu_name, sizeof(tm->gpu_name));
    tm->gpu_shared = true;
    g_st.intel_prev_idle_ms = -1;
}

static void discover_amd_gpu_fallback(Telemetry *tm) {
    if (g_nv.ok) return;
    for (int card = 0; card < 8; card++) {
        char p[256], v[32];
        snprintf(p, sizeof(p), "/sys/class/drm/card%d/device/vendor", card);
        if (!read_file_str(p, v, sizeof(v))) continue;
        if (strcmp(v, "0x1002") != 0 && strcmp(v, "0x8086") != 0) continue;
        char busy[256];
        snprintf(busy, sizeof(busy), "/sys/class/drm/card%d/device/gpu_busy_percent", card);
        if (access(busy, R_OK) == 0) {
            snprintf(g_st.amd_busy_path, sizeof(g_st.amd_busy_path), "%s", busy);
            snprintf(g_st.amd_vram_used, sizeof(g_st.amd_vram_used), "/sys/class/drm/card%d/device/mem_info_vram_used", card);
            snprintf(g_st.amd_vram_tot, sizeof(g_st.amd_vram_tot), "/sys/class/drm/card%d/device/mem_info_vram_total", card);
            snprintf(tm->gpu_name, sizeof(tm->gpu_name), "%s GPU", strcmp(v, "0x1002") == 0 ? "AMD" : "Intel");
            char hdir[256];
            snprintf(hdir, sizeof(hdir), "/sys/class/drm/card%d/device/hwmon", card);
            DIR *d = opendir(hdir);
            if (d) {
                struct dirent *de;
                while ((de = readdir(d))) {
                    if (strncmp(de->d_name, "hwmon", 5) != 0) continue;
                    snprintf(g_st.amd_temp_path, sizeof(g_st.amd_temp_path), "%.180s/%.50s/temp1_input", hdir, de->d_name);
                    snprintf(g_st.amd_pwr_path, sizeof(g_st.amd_pwr_path), "%.180s/%.50s/power1_input", hdir, de->d_name);
                    break;
                }
                closedir(d);
            }
            break;
        }
        /* i915 and xe have no gpu_busy_percent */
        if (!strcmp(v, "0x8086") && !g_st.intel_idle_path[0] && !g_st.intel_freq_path[0]) {
            discover_intel_gpu(tm, card);
            if (g_st.intel_idle_path[0] || g_st.intel_freq_path[0]) break;
        }
    }
}

void data_init(Telemetry *tm, bool enable_nvml) {
    memset(tm, 0, sizeof(*tm));
    memset(&g_st, 0, sizeof(g_st));
    g_st.icmp_fd = -1;
    tm->connected = true;
    tm->passo = 2.0;
    tm->cpu_temp = tm->cpu_ghz = tm->cpu_w = NAN;
    tm->gpu_temp = tm->gpu_w = tm->gpu_w_max = NAN;
    tm->gpu_fan_pct = -1;
    tm->gpu_enc = -1;
    tm->net_ping = tm->net_gw = tm->net_jit = NAN;
    tm->pot_cpu = tm->pot_gpu = tm->pot_tot = tm->pot_normal = tm->pot_idle = tm->pot_game = tm->pot_peak24 = NAN;
    tm->fps = tm->fps_avg = tm->fps_low = NAN;

    struct utsname u;
    if (uname(&u) == 0) snprintf(tm->kernel, sizeof(tm->kernel), "%.47s", u.release);

    discover_cpu_info(tm);
    discover_hwmon();
    discover_disks();
    discover_network(tm);
    if (enable_nvml) nvml_open(tm);
    discover_amd_gpu_fallback(tm);
    g_st.inited = true;
}

void data_shutdown(void) {
    hot_close_all();
    if (g_st.swaps) { fclose(g_st.swaps); g_st.swaps = NULL; }
    if (g_st.icmp_fd >= 0) { close(g_st.icmp_fd); g_st.icmp_fd = -1; }
    if (g_nv.ok && g_nv.shutdown) g_nv.shutdown();
    if (g_nv.dl) { dlclose(g_nv.dl); g_nv.dl = NULL; g_nv.ok = false; }
}

/* ---------------- Unprivileged Pure-C ICMP Ping (0 subprocesses!) ---------------- */

static uint16_t icmp_cksum(const void *data, size_t len) {
    const uint16_t *w = data;
    uint32_t sum = 0;
    while (len > 1) { sum += *w++; len -= 2; }
    if (len) sum += *(const uint8_t *)w;
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    return (uint16_t)~sum;
}

/* Pings never wait: one round goes out at each tick and is read at the next one. The
   socket stamps each reply with the kernel receive time (SO_TIMESTAMPNS), so the RTT stays
   right even when this process runs late under heavy load. No reply within the tick
   (1 s) counts as lost. */
static void ping_collect(void) {
    if (g_st.icmp_fd < 0) return;
    for (;;) {
        unsigned char rbuf[128];
        union { char buf[CMSG_SPACE(sizeof(struct timespec)) + 64]; struct cmsghdr align; } cb;
        struct sockaddr_in src;
        struct iovec iov = { rbuf, sizeof(rbuf) };
        struct msghdr mh = { .msg_name = &src, .msg_namelen = sizeof(src), .msg_iov = &iov, .msg_iovlen = 1,
                             .msg_control = cb.buf, .msg_controllen = sizeof(cb.buf) };
        ssize_t n = recvmsg(g_st.icmp_fd, &mh, MSG_DONTWAIT);
        if (n < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (n < (ssize_t)sizeof(struct icmphdr)) continue;
        const struct icmphdr *rh = (const struct icmphdr *)rbuf;
        if (rh->type != ICMP_ECHOREPLY) continue;
        struct timespec rx;
        bool stamped = false;
        for (struct cmsghdr *c = CMSG_FIRSTHDR(&mh); c; c = CMSG_NXTHDR(&mh, c)) {
            if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_TIMESTAMPNS) {
                memcpy(&rx, CMSG_DATA(c), sizeof(rx));
                stamped = true;
            }
        }
        if (!stamped) clock_gettime(CLOCK_REALTIME, &rx);
        uint16_t seq = ntohs(rh->un.echo.sequence);
        for (int k = 0; k < 2; k++) {
            if (!g_st.ping[k].sent || g_st.ping[k].got || g_st.ping[k].seq != seq ||
                g_st.ping[k].ip != src.sin_addr.s_addr) continue;
            double ms = (double)(rx.tv_sec - g_st.ping[k].ts.tv_sec) * 1000.0 +
                        (double)(rx.tv_nsec - g_st.ping[k].ts.tv_nsec) / 1e6;
            g_st.ping[k].rtt = ms < 0 ? 0 : ms;
            g_st.ping[k].got = true;
        }
    }
}

/* Result of the round sent at the previous tick: ms, -1 when lost, NaN when none was sent,
   -2 when it is too early to tell */
static double ping_result(int k) {
    if (!g_st.ping[k].sent) return NAN;
    if (g_st.ping[k].got) return g_st.ping[k].rtt;
    /* Asked again too soon (first tick, a late tick catching up): unknown, not lost */
    struct timespec now;
    clock_gettime(CLOCK_REALTIME, &now);
    double since = (double)(now.tv_sec - g_st.ping[k].ts.tv_sec) + (double)(now.tv_nsec - g_st.ping[k].ts.tv_nsec) / 1e9;
    return since < 0.8 ? -2.0 : -1.0;
}

static void ping_send(int k, uint32_t ip) {
    g_st.ping[k].sent = false;
    g_st.ping[k].got = false;
    if (g_st.icmp_fd < 0 || ip == 0) return;
    struct { struct icmphdr hdr; uint32_t magic; } pkt;
    memset(&pkt, 0, sizeof(pkt));
    uint16_t seq = ++g_st.ping_seq;
    pkt.hdr.type = ICMP_ECHO;
    pkt.hdr.un.echo.sequence = htons(seq);
    pkt.magic = htonl(0x5043504Eu);
    pkt.hdr.checksum = icmp_cksum(&pkt, sizeof(pkt));
    struct sockaddr_in dst;
    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_addr.s_addr = ip;
    clock_gettime(CLOCK_REALTIME, &g_st.ping[k].ts);
    if (sendto(g_st.icmp_fd, &pkt, sizeof(pkt), MSG_DONTWAIT, (struct sockaddr *)&dst, sizeof(dst)) < 0) return;
    g_st.ping[k].ip = ip;
    g_st.ping[k].seq = seq;
    g_st.ping[k].sent = true;
}

static void ping_round(void) {
    struct in_addr cf;
    inet_pton(AF_INET, "1.1.1.1", &cf);
    ping_send(0, g_st.gw_ip);
    ping_send(1, cf.s_addr);
}

/* ---------------- Per-Sample Pure-C Collection (< 1 ms!) ---------------- */

static void sample_cpu(Telemetry *tm, double dt) {
    static char sbuf[16384];
    if (read_hot("/proc/stat", sbuf, sizeof(sbuf)) > 0) {
        int core_cnt = 0;
        char *line = sbuf;
        while (line && strncmp(line, "cpu", 3) == 0) {
            char *next = strchr(line, '\n');
            if (next) *next++ = 0;
            int idx = -1;
            char *q = line + 3;
            if (*q == ' ') idx = 0;
            else if (isdigit((unsigned char)*q)) {
                idx = (int)strtol(q, &q, 10) + 1;
                if (idx > MAX_CORES) { line = next; continue; }
                if (idx > core_cnt) core_cnt = idx;
            }
            if (idx >= 0) {
                unsigned long long f[8] = {0};
                int nf = 0;
                for (; nf < 8; nf++) {
                    char *e;
                    f[nf] = strtoull(q, &e, 10);
                    if (e == q) break;
                    q = e;
                }
                if (nf >= 4) {
                    unsigned long long idle = f[3] + f[4];
                    unsigned long long tot = f[0] + f[1] + f[2] + f[3] + f[4] + f[5] + f[6] + f[7];
                    if (g_st.has_cpu_prev) {
                        unsigned long long dtot = tot - g_st.prev_tot[idx];
                        unsigned long long didle = idle - g_st.prev_idle[idx];
                        double pct = dtot > 0 ? 100.0 * (double)(dtot - didle) / (double)dtot : 0.0;
                        if (pct < 0) pct = 0;
                        if (pct > 100) pct = 100;
                        if (idx == 0) tm->cpu_uso = pct;
                        else tm->cores[idx - 1] = pct;
                    }
                    g_st.prev_tot[idx] = tot;
                    g_st.prev_idle[idx] = idle;
                }
            }
            line = next;
        }
        g_st.has_cpu_prev = true;
        tm->ncores = core_cnt > 0 ? core_cnt : g_st.ncpus;
    }

    /* Peak clock GHz across online cores */
    long long max_khz = 0;
    for (int i = 0; i < g_st.ncpus; i++) {
        char p[128]; long long khz = 0;
        snprintf(p, sizeof(p), "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_cur_freq", i);
        if (read_hot_ll(p, &khz) && khz > max_khz) max_khz = khz;
    }
    if (max_khz > 0) tm->cpu_ghz = max_khz / 1e6;

    /* Load 1m */
    char buf[128];
    if (read_hot_str("/proc/loadavg", buf, sizeof(buf))) tm->cpu_load = strtod(buf, NULL);

    /* PSI CPU */
    if (read_hot_str("/proc/pressure/cpu", buf, sizeof(buf))) {
        char *p = strstr(buf, "avg10=");
        if (p) tm->cpu_psi = strtod(p + 6, NULL);
    }

    tm->cpu_w = NAN;
    /* CPU Package Watts */
    if (g_st.cpu_pwr_path[0]) {
        long long v = 0;
        if (read_hot_ll(g_st.cpu_pwr_path, &v)) {
            if (g_st.cpu_pwr_is_rapl) {
                if (g_st.has_rapl_prev && dt > 0.1 && (unsigned long long)v >= g_st.prev_rapl_uj) {
                    tm->cpu_w = ((double)((unsigned long long)v - g_st.prev_rapl_uj) / 1e6) / dt;
                }
                g_st.prev_rapl_uj = (unsigned long long)v;
                g_st.has_rapl_prev = true;
            } else {
                tm->cpu_w = v / 1e6;
            }
        }
    }
}

/* /proc/swaps escapes whitespace in names. Read the kernel's type column so
   zram, disk partitions and multiple swap files are handled independently. */
static double swap_file_used_kb(FILE *swaps) {
    char header[128], type[16];
    if (!fgets(header, sizeof(header), swaps)) return NAN;
    double total = 0;
    unsigned long long used;
    int fields;
    while ((fields = fscanf(swaps, "%*s %15s %*s %llu %*s", type, &used)) == 2)
        if (strcmp(type, "file") == 0) total += (double)used;
    return fields == EOF && !ferror(swaps) ? total : NAN;
}

static void sample_mem(Telemetry *tm) {
    static char mbuf[8192];
    if (read_hot("/proc/meminfo", mbuf, sizeof(mbuf)) <= 0) return;
    double tot=0, avail=0, buf=0, cach=0, srecl=0, stot=0, sfree=0;
    static const struct { const char *k; size_t n; int slot; } keys[] = {
        {"MemTotal:", 9, 0}, {"MemAvailable:", 13, 1}, {"Buffers:", 8, 2}, {"Cached:", 7, 3},
        {"SReclaimable:", 13, 4}, {"SwapTotal:", 10, 5}, {"SwapFree:", 9, 6}
    };
    double *dst[7] = {&tot, &avail, &buf, &cach, &srecl, &stot, &sfree};
    int found = 0;
    for (char *line = mbuf; line && *line && found < 7; ) {
        char *next = strchr(line, '\n');
        for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
            if (strncmp(line, keys[i].k, keys[i].n) == 0) {
                *dst[keys[i].slot] = strtod(line + keys[i].n, NULL);
                found++;
                break;
            }
        }
        line = next ? next + 1 : NULL;
    }
    tm->ram_tot_kb = tot;
    tm->ram_disp_kb = avail;
    tm->ram_used_kb = fmax(0, tot - avail);
    tm->ram_cache_kb = buf + cach + srecl;
    tm->ram_swap_kb = fmax(0, stot - sfree);
    tm->swap_file_kb = 0;
    if (tm->ram_swap_kb > 0) {
        if (!g_st.swaps) g_st.swaps = fopen("/proc/swaps", "re");
        if (g_st.swaps) {
            rewind(g_st.swaps);
            tm->swap_file_kb = swap_file_used_kb(g_st.swaps);
        } else tm->swap_file_kb = NAN;
    }

    char pbuf[192];
    if (read_hot_str("/proc/pressure/memory", pbuf, sizeof(pbuf))) {
        char *p = strstr(pbuf, "avg10=");
        if (p) tm->ram_psi = strtod(p + 6, NULL);
        /* "full" = every runnable task waited on memory (reclaim, swap in): the desktop froze */
        char *f = strstr(pbuf, "full ");
        p = f ? strstr(f, "avg10=") : NULL;
        if (p) tm->ram_psi_full = strtod(p + 6, NULL);
    }
    /* "full" = every task that wanted to run was waiting on storage: the machine froze */
    if (read_hot_str("/proc/pressure/io", pbuf, sizeof(pbuf))) {
        char *f = strstr(pbuf, "full ");
        char *p = f ? strstr(f, "avg10=") : NULL;
        if (p) tm->io_psi = strtod(p + 6, NULL);
    }
}

static int cmp_prog_desc(const void *a, const void *b) {
    double va = ((const ProgItem *)a)->val;
    double vb = ((const ProgItem *)b)->val;
    return (vb > va) - (vb < va);
}

static void sample_gpu(Telemetry *tm, double now) {
    if (g_nv.ok) {
        /* NVML fan and power limit calls cost ~0.3 ms each on this driver: the fan every
           5 s, power limit and PCIe link once a minute (10 s while gaming), VRAM per
           program with the process list */
        bool slow = due(&g_st.t_gpu_slow, now, g_st.fast ? 10.0 : 60.0);
        bool fan = due(&g_st.t_gpu_fan, now, 5.0);
        bool vprocs = due(&g_st.t_gpu_procs, now, PROCS_PERIOD_S);
        tm->gpu_ok = true;
        nvmlUtilization_t u = {0, 0};
        if (g_nv.util && g_nv.util(g_nv.dev, &u) == 0) tm->gpu_uso = u.gpu;
        unsigned int t = 0;
        if (g_nv.temp && g_nv.temp(g_nv.dev, 0, &t) == 0) {
            tm->gpu_temp = (double)t;
        }
        nvmlMemory_t m = {0, 0, 0};
        if (g_nv.mem && g_nv.mem(g_nv.dev, &m) == 0) {
            tm->vram_mib = (double)m.used / (1024.0 * 1024.0);
            tm->vram_tot_mib = (double)m.total / (1024.0 * 1024.0);
        }
        unsigned int mw = 0;
        if (g_nv.pwr && g_nv.pwr(g_nv.dev, &mw) == 0) tm->gpu_w = mw / 1000.0;
        if (slow && g_nv.pwr_lim && g_nv.pwr_lim(g_nv.dev, &mw) == 0) tm->gpu_w_max = mw / 1000.0;
        unsigned int fp = 0;
        if (fan && g_nv.fan_pct && g_nv.fan_pct(g_nv.dev, &fp) == 0) tm->gpu_fan_pct = (int)fp;
        if (fan && g_nv.fan_rpm) {
            nvmlFanSpeedInfo_t fi = { (unsigned int)sizeof(fi) | (1u << 24), 0, 0 };
            if (g_nv.fan_rpm(g_nv.dev, &fi) == 0) tm->gpu_rpm = (int)fi.speed;
        }
        unsigned int clk = 0;
        if (g_nv.clock && g_nv.clock(g_nv.dev, 0, &clk) == 0) tm->gpu_mhz = (int)clk;
        unsigned int enc = 0, sp = 0;
        if (g_nv.enc && g_nv.enc(g_nv.dev, &enc, &sp) == 0) tm->gpu_enc = (int)enc;
        unsigned int pg = 0, pw = 0;
        if (slow && g_nv.pcie_gen && g_nv.pcie_gen(g_nv.dev, &pg) == 0) tm->pcie_gen = (int)pg;
        if (slow && g_nv.pcie_w && g_nv.pcie_w(g_nv.dev, &pw) == 0) tm->pcie_w = (int)pw;
        unsigned long long thr = 0;
        tm->fr_pwr = tm->fr_temp = tm->fr_hw = 0;
        if (g_nv.throttle && g_nv.throttle(g_nv.dev, &thr) == 0) {
            if (thr & 0x04ULL) tm->fr_pwr = 100;
            if (thr & 0x60ULL) tm->fr_temp = 100;
            if (thr & 0x08ULL) tm->fr_hw = 100;
        }

        /* Top VRAM processes: refreshed with the process list */
        if (!vprocs) return;
        tm->nprog_vram = 0;
        ProgItem agg[32];
        int nagg = 0;
        unsigned int cnt = 32;
        nvmlProcV3_t p3[32];
        nvmlProcV1_t p1[32];
        int got = 0;
        bool use_v3 = false;
        if (g_nv.procs_v3 && g_nv.procs_v3(g_nv.dev, &cnt, p3) == 0) { got = (int)cnt; use_v3 = true; }
        else if (g_nv.procs_v1) {
            cnt = 32;
            if (g_nv.procs_v1(g_nv.dev, &cnt, p1) == 0) got = (int)cnt;
        }
        for (int i = 0; i < got; i++) {
            unsigned int pid = use_v3 ? p3[i].pid : p1[i].pid;
            unsigned long long bytes = use_v3 ? p3[i].usedGpuMemory : p1[i].usedGpuMemory;
            if (bytes == 0 || bytes == ~0ULL) continue;
            double mib = (double)bytes / (1024.0 * 1024.0);
            char cpath[64], comm[64] = "";
            snprintf(cpath, sizeof(cpath), "/proc/%u/comm", pid);
            if (!read_file_str(cpath, comm, sizeof(comm))) snprintf(comm, sizeof(comm), "pid %u", pid);
            const char *nm = friendly_proc_name(comm);
            int idx = -1;
            for (int j = 0; j < nagg; j++) if (strcmp(agg[j].name, nm) == 0) { idx = j; break; }
            if (idx >= 0) { agg[idx].val += mib; agg[idx].count++; }
            else if (nagg < 32) {
                snprintf(agg[nagg].name, sizeof(agg[nagg].name), "%.39s", nm);
                agg[nagg].val = mib;
                agg[nagg].count = 1;
                nagg++;
            }
        }
        if (nagg > 1) qsort(agg, (size_t)nagg, sizeof(ProgItem), cmp_prog_desc);
        tm->nprog_vram = nagg > MAX_PROGS ? MAX_PROGS : nagg;
        for (int i = 0; i < tm->nprog_vram; i++) tm->prog_vram[i] = agg[i];
        return;
    }

    /* AMD / Intel DRM fallback */
    tm->nprog_vram = 0;
    if (g_st.amd_busy_path[0]) {
        long long v = 0;
        tm->gpu_ok = true;
        if (read_hot_ll(g_st.amd_busy_path, &v)) tm->gpu_uso = (double)v;
        if (g_st.amd_temp_path[0] && read_hot_ll(g_st.amd_temp_path, &v)) {
            tm->gpu_temp = v / 1000.0;
        }
        if (g_st.amd_pwr_path[0] && read_hot_ll(g_st.amd_pwr_path, &v)) tm->gpu_w = v / 1e6;
        if (read_hot_ll(g_st.amd_vram_used, &v)) tm->vram_mib = v / (1024.0 * 1024.0);
        if (read_hot_ll(g_st.amd_vram_tot, &v)) tm->vram_tot_mib = v / (1024.0 * 1024.0);
    } else if (g_st.intel_idle_path[0] || g_st.intel_freq_path[0]) {
        long long v = 0;
        tm->gpu_ok = true;
        if (g_st.intel_freq_path[0] && read_hot_ll(g_st.intel_freq_path, &v)) tm->gpu_mhz = (int)v;
        if (g_st.intel_idle_path[0] && read_hot_ll(g_st.intel_idle_path, &v)) {
            double dt = (now - g_st.intel_prev_t) * 1000.0;
            if (g_st.intel_prev_idle_ms >= 0 && dt > 200.0) {
                double busy = 100.0 - (double)(v - g_st.intel_prev_idle_ms) * 100.0 / dt;
                tm->gpu_uso = busy < 0 ? 0 : busy > 100 ? 100 : busy;
            }
            g_st.intel_prev_idle_ms = v;
            g_st.intel_prev_t = now;
        }
    }
}

/* Background thread: sensors that wait on hardware, and the board fans. A Super I/O read
   (nct6799 and friends) makes the driver refresh the whole chip over the LPC bus, about
   5 ms of CPU: board temp and board fans share one refresh, every 5 minutes when idle and
   every minute while a game runs. NVMe drives every 5 s (each read wakes the drive with an
   admin command), the DDR5 SPD sensor once a minute. */
static void bg_read_sensors(double now) {
    bool fans_now = due(&g_st.t_fans, now, g_st.fast ? 60.0 : 300.0);
    for (int i = 0; i < g_st.ntemps; i++) {
        TempSrc *s = &g_st.temps[i];
        if (!s->bg) continue;
        bool go = s->slow == 2 ? fans_now : due(&s->t_read, now, s->slow == 1 ? 60.0 : 5.0);
        if (!go) continue;
        long long mc = 0;
        bool ok = read_hot_ll(s->path, &mc);
        pthread_mutex_lock(&g_mx);
        if (ok) { s->last_c = mc / 1000.0; s->has_last = true; }
        pthread_mutex_unlock(&g_mx);
    }
    if (!fans_now) return;
    for (int i = 0; i < g_st.nfans; i++) {
        FanSrc *fs = &g_st.fans[i];
        long long rpm = 0, pwm = 0;
        int r = read_hot_ll(fs->rpm_path, &rpm) ? (int)rpm : -1;
        int pct = (r >= 0 && fs->pwm_path[0] && read_hot_ll(fs->pwm_path, &pwm)) ? (int)lround(pwm * 100.0 / 255.0) : -1;
        pthread_mutex_lock(&g_mx);
        fs->rpm = r;
        fs->pct = pct;
        pthread_mutex_unlock(&g_mx);
    }
}

static void temp_item(Telemetry *tm, const char *label, double c, double lim, double max24, int nv) {
    TempItem *it = &tm->temps[tm->ntemps++];
    snprintf(it->label, sizeof(it->label), "%.47s", label);
    it->c = c;
    it->lim = lim;
    it->max24 = max24;
    it->has_max24 = true;
    it->nv = nv;
}

/* 1 s reader: fast sensors are read here, the others come from the background cache */
static void sample_thermals_fans(Telemetry *tm) {
    double val[MAX_TEMPS];
    bool have[MAX_TEMPS];
    for (int i = 0; i < g_st.ntemps; i++) {
        long long mc = 0;
        have[i] = !g_st.temps[i].bg && read_hot_ll(g_st.temps[i].path, &mc);
        val[i] = mc / 1000.0;
    }
    pthread_mutex_lock(&g_mx);
    for (int i = 0; i < g_st.ntemps; i++) {
        if (g_st.temps[i].bg && g_st.temps[i].has_last) { have[i] = true; val[i] = g_st.temps[i].last_c; }
    }
    tm->nfans = 0;
    if (tm->gpu_ok && (tm->gpu_rpm > 0 || tm->gpu_fan_pct >= 0)) {
        FanItem *fi = &tm->fans[tm->nfans++];
        snprintf(fi->label, sizeof(fi->label), "GPU Fan");
        fi->rpm = tm->gpu_rpm;
        fi->pct = tm->gpu_fan_pct;
        fi->nv = 0;
    }
    for (int i = 0; i < g_st.nfans && tm->nfans < MAX_FANS; i++) {
        FanSrc *fs = &g_st.fans[i];
        if (fs->rpm < 0) continue;
        FanItem *fi = &tm->fans[tm->nfans++];
        snprintf(fi->label, sizeof(fi->label), "%.47s", fs->label);
        fi->rpm = fs->rpm;
        fi->pct = fs->pct;
        fi->nv = 0;
    }
    pthread_mutex_unlock(&g_mx);

    tm->ntemps = 0;
    bool inserted_gpu = false;
    bool gpu = tm->gpu_ok && !isnan(tm->gpu_temp);
    if (gpu && tm->gpu_temp > g_st.gpu_max_c) g_st.gpu_max_c = tm->gpu_temp;
    int gnv = tm->gpu_temp >= 86 ? 3 : tm->gpu_temp >= 80 ? 2 : tm->gpu_temp >= 74 ? 1 : 0;
    for (int i = 0; i < g_st.ntemps && tm->ntemps < MAX_TEMPS; i++) {
        if (!have[i]) continue;
        TempSrc *s = &g_st.temps[i];
        double c = val[i];
        if (c > s->max_seen) s->max_seen = c;
        if (s->is_cpu) tm->cpu_temp = c;
        temp_item(tm, s->label, c, s->lim, s->max_seen,
                  c >= s->lim ? 3 : c >= s->lim - 7 ? 2 : c >= s->lim - 14 ? 1 : 0);
        /* GPU right after the CPU */
        if (s->is_cpu && gpu && tm->ntemps < MAX_TEMPS) {
            temp_item(tm, "GPU", tm->gpu_temp, 85.0, g_st.gpu_max_c, gnv);
            inserted_gpu = true;
        }
    }
    if (!inserted_gpu && gpu && tm->ntemps < MAX_TEMPS)
        temp_item(tm, "GPU", tm->gpu_temp, 85.0, g_st.gpu_max_c, gnv);
}

/* Background thread: free space once a minute (statvfs can wait on a busy or sleeping disk) */
static void bg_read_space(double now) {
    if (!due(&g_st.t_space, now, 60.0)) return;
    for (int i = 0; i < g_st.ndisks; i++) {
        struct statvfs sv;
        bool ok = statvfs(g_st.disks[i].mount, &sv) == 0;
        pthread_mutex_lock(&g_mx);
        g_st.disks[i].has_space = ok;
        if (ok) {
            g_st.disks[i].total_b = (double)sv.f_blocks * (double)sv.f_frsize;
            g_st.disks[i].free_b  = (double)sv.f_bavail * (double)sv.f_frsize;
        }
        pthread_mutex_unlock(&g_mx);
    }
}

static void sample_disks(Telemetry *tm, double dt) {
    /* Read /proc/diskstats once for all disks */
    typedef struct { char name[32]; unsigned long long rsec, wsec, iot, ops, opms; } DStat;
    DStat ds_arr[32];
    int nds = 0;
    static char dbuf[16384];
    if (read_hot("/proc/diskstats", dbuf, sizeof(dbuf)) > 0) {
        char *line = dbuf;
        while (line && *line && nds < 32) {
            char *nextl = strchr(line, '\n');
            if (nextl) *nextl++ = 0;
            unsigned int maj, min;
            char name[32];
            unsigned long long rd, rmg, rsec, rt, wr, wmg, wsec, wt, cur, iot;
            /* Cheap name check first: only our disks get the full parse */
            const char *q = line;
            for (int fld = 0; fld < 2; fld++) {
                while (*q == ' ') q++;
                while (*q && *q != ' ') q++;
            }
            while (*q == ' ') q++;
            bool ours = false;
            for (int i = 0; i < g_st.ndisks && !ours; i++) {
                size_t bl = strlen(g_st.disks[i].bdev);
                if (bl && strncmp(q, g_st.disks[i].bdev, bl) == 0 && q[bl] == ' ') ours = true;
            }
            if (!ours) { line = nextl; continue; }
            if (sscanf(line, "%u %u %31s %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu",
                       &maj, &min, name, &rd, &rmg, &rsec, &rt, &wr, &wmg, &wsec, &wt, &cur, &iot) == 13) {
                for (int i = 0; i < g_st.ndisks; i++) {
                    if (strcmp(g_st.disks[i].bdev, name) == 0) {
                        snprintf(ds_arr[nds].name, sizeof(ds_arr[nds].name), "%s", name);
                        ds_arr[nds].rsec = rsec;
                        ds_arr[nds].wsec = wsec;
                        ds_arr[nds].iot = iot;
                        ds_arr[nds].ops = rd + wr;
                        ds_arr[nds].opms = rt + wt;
                        nds++;
                        break;
                    }
                }
            }
            line = nextl;
        }
    }

    tm->ndisks = 0;
    for (int i = 0; i < g_st.ndisks && tm->ndisks < MAX_DISKS; i++) {
        DiskSrc *src = &g_st.disks[i];
        pthread_mutex_lock(&g_mx);
        bool has = src->has_space;
        double total_b = src->total_b, free_b = src->free_b;
        double temp_c = (src->temp_idx >= 0 && g_st.temps[src->temp_idx].has_last) ? g_st.temps[src->temp_idx].last_c : 0;
        pthread_mutex_unlock(&g_mx);
        if (!has) continue;
        DiskItem *d = &tm->disks[tm->ndisks++];
        memset(d, 0, sizeof(*d));
        snprintf(d->name, sizeof(d->name), "%.47s", src->name);
        d->total_b = total_b;
        d->free_b  = free_b;
        d->used_pct = d->total_b > 0 ? 100.0 * (d->total_b - d->free_b) / d->total_b : 0;
        d->smart_pct = -1;
        d->nv = d->used_pct >= 95 ? 3 : d->used_pct >= 90 ? 2 : d->used_pct >= 84 ? 1 : 0;

        d->temp_c = temp_c;
        for (int j = 0; j < nds; j++) {
            if (strcmp(ds_arr[j].name, src->bdev) == 0) {
                if (src->has_prev && dt > 0.1) {
                    d->read_mbs  = (double)(ds_arr[j].rsec - src->prev_rsec) * 512.0 / (1048576.0 * dt);
                    d->write_mbs = (double)(ds_arr[j].wsec - src->prev_wsec) * 512.0 / (1048576.0 * dt);
                    d->busy_pct  = fmin(100.0, (double)(ds_arr[j].iot - src->prev_ioticks) / (dt * 10.0));
                    /* Requests finished in this second and the time they took. A request that
                       never finishes adds nothing, so a disk stuck at 100 % with nothing
                       completing counts the whole second as waiting. */
                    double ops = ds_arr[j].ops >= src->prev_ops ? (double)(ds_arr[j].ops - src->prev_ops) : 0;
                    double ms = ds_arr[j].opms >= src->prev_opms ? (double)(ds_arr[j].opms - src->prev_opms) : 0;
                    if (ops < 1 && d->busy_pct >= 98) { ops = 1; ms = dt * 1000.0; }
                    int k = src->ring_i;
                    src->ring_busy[k] = d->busy_pct * dt; src->ring_ms[k] = ms;
                    src->ring_ops[k] = ops; src->ring_dt[k] = dt;
                    src->ring_i = (k + 1) % 5;
                    if (src->ring_n < 5) src->ring_n++;
                }
                if (src->ring_n > 0) {
                    double sb = 0, sm = 0, so = 0, sd = 0;
                    for (int k = 0; k < src->ring_n; k++) {
                        sb += src->ring_busy[k]; sm += src->ring_ms[k]; so += src->ring_ops[k]; sd += src->ring_dt[k];
                    }
                    d->busy_avg = sd > 0 ? sb / sd : 0;
                    d->wait_ms = so > 0 ? sm / so : 0;
                }
                src->prev_rsec = ds_arr[j].rsec;
                src->prev_wsec = ds_arr[j].wsec;
                src->prev_ioticks = ds_arr[j].iot;
                src->prev_ops = ds_arr[j].ops;
                src->prev_opms = ds_arr[j].opms;
                src->has_prev = true;
                break;
            }
        }
    }
}

static void sample_net(Telemetry *tm, double dt) {
    long long rxl = 0, txl = 0;
    if (g_st.net_rx_path[0] && read_hot_ll(g_st.net_rx_path, &rxl) && read_hot_ll(g_st.net_tx_path, &txl)) {
        unsigned long long rx = (unsigned long long)rxl, tx = (unsigned long long)txl;
        if (g_st.has_net_prev && dt > 0.1 && rx >= g_st.prev_rx && tx >= g_st.prev_tx) {
            double drx = (double)(rx - g_st.prev_rx);
            double dtx = (double)(tx - g_st.prev_tx);
            tm->net_rx_mbit = (drx * 8.0) / (1e6 * dt);
            tm->net_tx_mbit = (dtx * 8.0) / (1e6 * dt);
            tm->net_today_rx += drx;
            tm->net_today_tx += dtx;
        }
        g_st.prev_rx = rx;
        g_st.prev_tx = tx;
        g_st.has_net_prev = true;
    }

    /* Replies to the round sent at the previous tick, then the next round */
    ping_collect();
    double gw = ping_result(0);
    double p = ping_result(1);
    ping_round();
    if (gw != -2.0) tm->net_gw = gw;
    if (p == -2.0) return;            /* keep the last reading, add nothing to the stats */
    tm->net_ping = p;

    if (!isnan(p)) {
        g_st.ping_hist[g_st.ping_idx] = p;
        g_st.ping_idx = (g_st.ping_idx + 1) % 60;
        if (g_st.ping_n < 60) g_st.ping_n++;

        int lost = 0;
        double prev_g = -1, jit_sum = 0;
        int jit_n = 0;
        for (int i = 0; i < g_st.ping_n; i++) {
            double v = g_st.ping_hist[i];
            if (v < 0) lost++;
            else {
                if (prev_g >= 0) { jit_sum += fabs(v - prev_g); jit_n++; }
                prev_g = v;
            }
        }
        tm->net_loss = g_st.ping_n > 0 ? 100.0 * lost / g_st.ping_n : 0.0;
        tm->net_jit = jit_n > 0 ? jit_sum / jit_n : (double)NAN;
    }
}

static void sample_procs_and_game(Telemetry *tm, double dt, double now_mono) {
    DIR *d = opendir("/proc");
    if (!d) return;

    g_st.proc_gen++;
    ProgItem ram_agg[64], cpu_agg[64], io_agg[64];
    int nram = 0, ncpu = 0, nio = 0;
    /* Per program disk traffic only while a disk is saturated: one more read per process */
    pthread_mutex_lock(&g_mx);
    bool want_io = g_io_watch;
    pthread_mutex_unlock(&g_mx);
    char found_game[64] = "";

    struct dirent *de;
    while ((de = readdir(d))) {
        if (!isdigit((unsigned char)de->d_name[0])) continue;
        pid_t pid = (pid_t)atoi(de->d_name);
        if (pid <= 2) continue;

        /* Relative to the open /proc: no lookup of "/proc" for each of the ~400 files */
        char sp[64], buf[512];
        snprintf(sp, sizeof(sp), "%d/stat", pid);
        int fd = openat(dirfd(d), sp, O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        ssize_t n = read(fd, buf, sizeof(buf) - 1);
        close(fd);
        if (n <= 0) continue;
        buf[n] = 0;

        char *lp = strchr(buf, '(');
        char *rp = strrchr(buf, ')');
        if (!lp || !rp || rp <= lp + 1) continue;
        char comm[40];
        size_t clen = (size_t)(rp - lp - 1);
        if (clen >= sizeof(comm)) clen = sizeof(comm) - 1;
        memcpy(comm, lp + 1, clen);
        comm[clen] = 0;

        /* Skip kernel threads / ourselves */
        unsigned long long ut=0, st=0;
        long rss_pages = 0;
        /* Fields after ") ": state(1) ppid(2) pgrp(3) sess(4) tty(5) tpgid(6) flags(7)
           minflt(8) cminflt(9) majflt(10) cmajflt(11) utime(12) stime(13) cutime(14) cstime(15)
           prio(16) nice(17) nthr(18) itreal(19) start(20) vsize(21) rss(22) */
        const char *p = rp + 2;
        int fld = 1;
        while (*p && fld <= 22) {
            if (fld == 12) ut = strtoull(p, NULL, 10);
            else if (fld == 13) st = strtoull(p, NULL, 10);
            else if (fld == 22) { rss_pages = strtol(p, NULL, 10); break; }
            while (*p && *p != ' ') p++;
            while (*p == ' ') p++;
            fld++;
        }
        if (rss_pages <= 0) continue;

        /* Private RSS via /proc/<pid>/statm (rss - shared, avoids double-counting Chrome!).
           Private is never above RSS, so small processes skip this second read. */
        long priv_pages = rss_pages;
        char mp[64], mbuf[96];
        snprintf(mp, sizeof(mp), "%d/statm", pid);
        int mfd = (double)rss_pages * (double)g_st.page_kb >= 24576.0 ? openat(dirfd(d), mp, O_RDONLY | O_CLOEXEC) : -1;
        ssize_t mn = mfd >= 0 ? read(mfd, mbuf, sizeof(mbuf) - 1) : -1;
        if (mfd >= 0) close(mfd);
        if (mn > 0) {
            mbuf[mn] = 0;
            long sz_p = 0, rs_p = 0, sh_p = 0;
            if (sscanf(mbuf, "%ld %ld %ld", &sz_p, &rs_p, &sh_p) == 3 && rs_p >= sh_p) {
                priv_pages = rs_p - sh_p;
            }
        }
        double ram_kb = (double)priv_pages * (double)g_st.page_kb;
        unsigned long long ticks = ut + st;
        double cpu_pct = 0.0;

        /* Bytes this process made the disks read or write (page cache hits excluded).
           Readable for our own processes; others fail with EACCES and are skipped. */
        unsigned long long iob = 0;
        bool has_io = false;
        if (want_io) {
            char ip[64], ibuf[256];
            snprintf(ip, sizeof(ip), "%d/io", pid);
            int ifd = openat(dirfd(d), ip, O_RDONLY | O_CLOEXEC);
            ssize_t in = ifd >= 0 ? read(ifd, ibuf, sizeof(ibuf) - 1) : -1;
            if (ifd >= 0) close(ifd);
            if (in > 0) {
                ibuf[in] = 0;
                char *rb = strstr(ibuf, "\nread_bytes: ");
                char *wb = strstr(ibuf, "\nwrite_bytes: ");
                if (rb && wb) {
                    iob = strtoull(rb + 13, NULL, 10) + strtoull(wb + 14, NULL, 10);
                    has_io = true;
                }
            }
        }
        double io_mbs = 0.0;

        /* Hash slot lookup for previous CPU ticks */
        unsigned h = ((unsigned)pid * 2654435761u) & 1023u;
        for (int probe = 0; probe < 16; probe++) {
            unsigned idx = (h + (unsigned)probe) & 1023u;
            if (g_st.pid_tbl[idx].pid == pid) {
                if (g_st.pid_tbl[idx].gen == g_st.proc_gen - 1 && dt > 0.1 && ticks >= g_st.pid_tbl[idx].ticks) {
                    cpu_pct = 100.0 * (double)(ticks - g_st.pid_tbl[idx].ticks) / ((double)g_st.clk_tck * dt * g_st.ncpus);
                }
                if (has_io && g_st.pid_tbl[idx].io_gen != 0 && g_st.pid_tbl[idx].io_gen == g_st.proc_gen - 1 && dt > 0.1 && iob >= g_st.pid_tbl[idx].io)
                    io_mbs = (double)(iob - g_st.pid_tbl[idx].io) / (1048576.0 * dt);
                g_st.pid_tbl[idx].ticks = ticks;
                g_st.pid_tbl[idx].gen = g_st.proc_gen;
                g_st.pid_tbl[idx].io = iob;
                g_st.pid_tbl[idx].io_gen = has_io ? g_st.proc_gen : 0;
                break;
            }
            if (g_st.pid_tbl[idx].gen < g_st.proc_gen - 1 || g_st.pid_tbl[idx].pid == 0) {
                g_st.pid_tbl[idx].pid = pid;
                g_st.pid_tbl[idx].ticks = ticks;
                g_st.pid_tbl[idx].gen = g_st.proc_gen;
                g_st.pid_tbl[idx].io = iob;
                g_st.pid_tbl[idx].io_gen = has_io ? g_st.proc_gen : 0;
                break;
            }
        }

        const char *nm = friendly_proc_name(comm);
        if (ram_kb >= 24576.0) { /* >= 24 MiB */
            int idx = -1;
            for (int j = 0; j < nram; j++) if (strcmp(ram_agg[j].name, nm) == 0) { idx = j; break; }
            if (idx >= 0) { ram_agg[idx].val += ram_kb; ram_agg[idx].count++; }
            else if (nram < 64) {
                snprintf(ram_agg[nram].name, sizeof(ram_agg[nram].name), "%.39s", nm);
                ram_agg[nram].val = ram_kb; ram_agg[nram].count = 1; nram++;
            }
        }
        if (cpu_pct >= 0.15) {
            int idx = -1;
            for (int j = 0; j < ncpu; j++) if (strcmp(cpu_agg[j].name, nm) == 0) { idx = j; break; }
            if (idx >= 0) { cpu_agg[idx].val += cpu_pct; cpu_agg[idx].count++; }
            else if (ncpu < 64) {
                snprintf(cpu_agg[ncpu].name, sizeof(cpu_agg[ncpu].name), "%.39s", nm);
                cpu_agg[ncpu].val = cpu_pct; cpu_agg[ncpu].count = 1; ncpu++;
            }
        }

        if (io_mbs >= 0.05) {
            int idx = -1;
            for (int j = 0; j < nio; j++) if (strcmp(io_agg[j].name, nm) == 0) { idx = j; break; }
            if (idx >= 0) { io_agg[idx].val += io_mbs; io_agg[idx].count++; }
            else if (nio < 64) {
                snprintf(io_agg[nio].name, sizeof(io_agg[nio].name), "%.39s", nm);
                io_agg[nio].val = io_mbs; io_agg[nio].count = 1; nio++;
            }
        }

        /* Lightweight Steam game detector (only inspects heavy procs > 250 MiB) */
        if (!found_game[0] && ram_kb > 262144.0) {
            char cp[64], cmd[512];
            snprintf(cp, sizeof(cp), "/proc/%d/cmdline", pid);
            int cfd = open(cp, O_RDONLY | O_CLOEXEC);
            if (cfd >= 0) {
                ssize_t cn = read(cfd, cmd, sizeof(cmd) - 1);
                close(cfd);
                if (cn > 0) {
                    for (ssize_t k = 0; k < cn; k++) if (cmd[k] == 0) cmd[k] = ' ';
                    cmd[cn] = 0;
                    char *sc = strstr(cmd, "steamapps/common/");
                    if (sc) {
                        sc += 17;
                        char *sl = strchr(sc, '/');
                        size_t gl = sl ? (size_t)(sl - sc) : strlen(sc);
                        if (gl > 0 && gl < sizeof(found_game)) {
                            memcpy(found_game, sc, gl);
                            found_game[gl] = 0;
                        }
                    }
                }
            }
        }
    }
    closedir(d);

    if (nram > 1) qsort(ram_agg, (size_t)nram, sizeof(ProgItem), cmp_prog_desc);
    if (ncpu > 1) qsort(cpu_agg, (size_t)ncpu, sizeof(ProgItem), cmp_prog_desc);
    tm->nprog_ram = nram > MAX_PROGS ? MAX_PROGS : nram;
    tm->nprog_cpu = ncpu > MAX_PROGS ? MAX_PROGS : ncpu;
    for (int i = 0; i < tm->nprog_ram; i++) tm->prog_ram[i] = ram_agg[i];
    for (int i = 0; i < tm->nprog_cpu; i++) tm->prog_cpu[i] = cpu_agg[i];
    tm->io_top_name[0] = 0;
    tm->io_top_mbs = 0;
    for (int i = 0; i < nio; i++) {
        if (io_agg[i].val > tm->io_top_mbs) {
            tm->io_top_mbs = io_agg[i].val;
            snprintf(tm->io_top_name, sizeof(tm->io_top_name), "%.39s", io_agg[i].name);
        }
    }

    if (found_game[0]) {
        if (!tm->game_active || strcmp(g_st.game_name, found_game) != 0) {
            snprintf(g_st.game_name, sizeof(g_st.game_name), "%.63s", found_game);
            g_st.game_start_mono = now_mono;
        }
        tm->game_active = true;
        snprintf(tm->game_name, sizeof(tm->game_name), "%.63s", g_st.game_name);
        tm->game_dur = now_mono - g_st.game_start_mono;
    } else {
        tm->game_active = false;
        tm->has_fps = false;
    }
}

/* Wireless headset, mouse or controller battery: power_supply entries with scope
   Device (a notebook battery has scope System or none). The folder disappears when the
   device is switched off, so it is looked up again every 30 s instead of kept open. */
static void sample_headset(Telemetry *tm, double now) {
    if (!due(&g_st.t_headset, now, 30.0)) return;
    tm->hs_ok = false;
    DIR *d = opendir("/sys/class/power_supply");
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char base[300], path[340], v[96];
        snprintf(base, sizeof(base), "/sys/class/power_supply/%.250s", e->d_name);
        snprintf(path, sizeof(path), "%s/scope", base);
        if (!read_file_str(path, v, sizeof(v)) || strncmp(v, "Device", 6) != 0) continue;
        long long pct = -1;
        snprintf(path, sizeof(path), "%s/capacity", base);
        if (!read_file_ll(path, &pct) || pct < 0 || pct > 100) continue;
        snprintf(path, sizeof(path), "%s/status", base);
        if (!read_file_str(path, v, sizeof(v))) continue;
        bool chg = strncmp(v, "Charging", 8) == 0;
        if (!chg && strncmp(v, "Discharging", 11) != 0 && strncmp(v, "Full", 4) != 0 &&
            strncmp(v, "Not charging", 12) != 0) continue;
        char model[96] = "";
        snprintf(path, sizeof(path), "%s/model_name", base);
        read_file_str(path, model, sizeof(model));
        char up[96];
        size_t i = 0;
        for (; model[i] && i < sizeof(up) - 1; i++) up[i] = (char)toupper((unsigned char)model[i]);
        up[i] = 0;
        const char *name = (strstr(up, "VOID") || strstr(up, "HEADSET") || strstr(up, "HEADPHONE") ||
                            strstr(up, "ARCTIS") || strstr(up, "CLOUD") || strstr(up, "BARRACUDA"))
                           ? "HEADSET" : (strstr(up, "MOUSE") ? "MOUSE" :
                             (strstr(up, "CONTROLLER") || strstr(up, "GAMEPAD") || strstr(up, "DUALSENSE") ? "PAD" : "DEVICE"));
        tm->hs_ok = true;
        tm->hs_pct = (int)pct;
        tm->hs_charging = chg;
        snprintf(tm->hs_name, sizeof(tm->hs_name), "%s", name);
        if (strcmp(name, "HEADSET") == 0) break;   /* a headset wins over other devices */
    }
    closedir(d);
}

/* ---------------- Background thread pass ---------------- */

/* Everything that can wait on hardware or on other processes: NVIDIA (NVML), the process
   walk (reading another process can wait on its memory lock when RAM is short), sensors
   that sleep, free space and the headset. Results go to g_slow under g_mx. */
static void bg_pass(Telemetry *bt, double now, bool force_procs) {
    pthread_mutex_lock(&g_mx);
    bt->cpu_uso = g_cpu_uso_shared;
    pthread_mutex_unlock(&g_mx);
    g_st.fast = bt->game_active;

    bt->gpu_w = NAN;
    sample_gpu(bt, now);
    power_read(&g_st.reader, "/sys/class", now, &bt->power);
    bg_read_sensors(now);
    bg_read_space(now);
    sample_headset(bt, now);
    /* Walking every process is the most expensive reading (~2 ms of CPU for 400
       processes): every PROCS_PERIOD_S. CPU % per program is the average over that window. */
    static double last_scan;
    bool walked = false;
    bool go = due(&g_st.t_procs, now, PROCS_PERIOD_S);
    if (force_procs) { go = true; g_st.t_procs = now; }
    if (go) {
        double sdt = last_scan > 0 ? now - last_scan : 0.0;
        last_scan = now;
        sample_procs_and_game(bt, sdt, now);
        walked = true;
    }

    pthread_mutex_lock(&g_mx);
    SlowPart *o = &g_slow;
    o->power = bt->power;
    o->valid = true;
    o->t_mono = mono_sec();
    if (walked) o->t_procs = now;
    o->gpu_ok = bt->gpu_ok;
    o->gpu_uso = bt->gpu_uso; o->gpu_temp = bt->gpu_temp; o->gpu_w = bt->gpu_w; o->gpu_w_max = bt->gpu_w_max;
    o->vram_mib = bt->vram_mib; o->vram_tot_mib = bt->vram_tot_mib;
    o->gpu_fan_pct = bt->gpu_fan_pct; o->gpu_rpm = bt->gpu_rpm; o->gpu_mhz = bt->gpu_mhz; o->gpu_enc = bt->gpu_enc;
    o->pcie_gen = bt->pcie_gen; o->pcie_w = bt->pcie_w;
    o->fr_temp = bt->fr_temp; o->fr_hw = bt->fr_hw; o->fr_pwr = bt->fr_pwr;
    o->nprog_vram = bt->nprog_vram; memcpy(o->prog_vram, bt->prog_vram, sizeof(o->prog_vram));
    o->nprog_ram = bt->nprog_ram; memcpy(o->prog_ram, bt->prog_ram, sizeof(o->prog_ram));
    o->nprog_cpu = bt->nprog_cpu; memcpy(o->prog_cpu, bt->prog_cpu, sizeof(o->prog_cpu));
    o->game_active = bt->game_active;
    snprintf(o->game_name, sizeof(o->game_name), "%.63s", bt->game_name);
    o->game_start_mono = g_st.game_start_mono;
    o->hs_ok = bt->hs_ok; o->hs_pct = bt->hs_pct; o->hs_charging = bt->hs_charging;
    snprintf(o->hs_name, sizeof(o->hs_name), "%.31s", bt->hs_name);
    if (walked) {
        snprintf(o->io_top_name, sizeof(o->io_top_name), "%.39s", bt->io_top_name);
        o->io_top_mbs = bt->io_top_mbs;
    }
    pthread_mutex_unlock(&g_mx);
}

static void apply_slow(Telemetry *tm, double now) {
    pthread_mutex_lock(&g_mx);
    g_cpu_uso_shared = tm->cpu_uso;
    const SlowPart *o = &g_slow;
    if (o->valid) {
        tm->power = o->power;
        tm->gpu_ok = o->gpu_ok;
        tm->gpu_uso = o->gpu_uso; tm->gpu_temp = o->gpu_temp; tm->gpu_w = o->gpu_w; tm->gpu_w_max = o->gpu_w_max;
        tm->vram_mib = o->vram_mib; tm->vram_tot_mib = o->vram_tot_mib;
        tm->gpu_fan_pct = o->gpu_fan_pct; tm->gpu_rpm = o->gpu_rpm; tm->gpu_mhz = o->gpu_mhz; tm->gpu_enc = o->gpu_enc;
        tm->pcie_gen = o->pcie_gen; tm->pcie_w = o->pcie_w;
        tm->fr_temp = o->fr_temp; tm->fr_hw = o->fr_hw; tm->fr_pwr = o->fr_pwr;
        tm->nprog_vram = o->nprog_vram; memcpy(tm->prog_vram, o->prog_vram, sizeof(tm->prog_vram));
        tm->nprog_ram = o->nprog_ram; memcpy(tm->prog_ram, o->prog_ram, sizeof(tm->prog_ram));
        tm->nprog_cpu = o->nprog_cpu; memcpy(tm->prog_cpu, o->prog_cpu, sizeof(tm->prog_cpu));
        tm->game_active = o->game_active;
        snprintf(tm->game_name, sizeof(tm->game_name), "%.63s", o->game_name);
        tm->game_dur = o->game_active ? now - o->game_start_mono : 0;
        if (!o->game_active) tm->has_fps = false;
        tm->hs_ok = o->hs_ok; tm->hs_pct = o->hs_pct; tm->hs_charging = o->hs_charging;
        snprintf(tm->hs_name, sizeof(tm->hs_name), "%.31s", o->hs_name);
        snprintf(tm->io_top_name, sizeof(tm->io_top_name), "%.39s", o->io_top_name);
        tm->io_top_mbs = o->io_top_mbs;
        tm->bg_age = now - o->t_mono;
        tm->procs_age = now - o->t_procs;
    }
    pthread_mutex_unlock(&g_mx);
    if (tm->game_active) {
        if (tm->gpu_uso >= 92) snprintf(tm->garg_type, sizeof(tm->garg_type), "gpu");
        else if (tm->cpu_uso >= 80) {
            snprintf(tm->garg_type, sizeof(tm->garg_type), "cpu");
            snprintf(tm->garg_thread, sizeof(tm->garg_thread), "CPU");
            tm->garg_pct = (int)tm->cpu_uso;
        } else snprintf(tm->garg_type, sizeof(tm->garg_type), "equilibrado");
    }
}

/* ---------------- 1 s reader pass ---------------- */

/* Only reads that the kernel answers from memory (/proc counters, fast sensors): this
   never sleeps on hardware, so it keeps its 1 s pace whatever the machine is doing. */
static atomic_bool clean_requested;
static atomic_int power_limit;
void data_set_power_limit(int watts) { atomic_store(&power_limit, watts); }
void data_request_clean(void) { atomic_store(&clean_requested, true); }

static void fast_pass(Telemetry *tm) {
    bool reset = atomic_exchange(&clean_requested, false);
    tm->power_limit = atomic_load(&power_limit);
    char previous_source[64];
    strcpy(previous_source, tm->power.source);
    if (reset) {
        tm->nhist = tm->nevents = 0;
        tm->net_today_rx = tm->net_today_tx = tm->net_loss = 0;
        tm->net_jit = NAN;
        g_st.has_net_prev = false;
        g_st.ping_n = g_st.ping_idx = 0;
        g_st.gpu_max_c = g_st.pot_peak = g_st.pot_wh = g_st.pot_ema = 0;
        for (int i = 0; i < g_st.ntemps; ++i) g_st.temps[i].max_seen = 0;
    }
    double now_mono = mono_sec();
    double dt = g_st.last_mono > 0 ? (now_mono - g_st.last_mono) : 0.0;
    g_st.last_mono = now_mono;
    tm->sample_mono = now_mono;
    tm->t = (double)time(NULL);
    tm->seq++;
    tm->connected = true;
    tm->has_data = true;

    sample_cpu(tm, dt);
    sample_mem(tm);
    apply_slow(tm, now_mono);
    sample_thermals_fans(tm);
    sample_disks(tm, dt);
    sample_net(tm, dt);

    bool shared = tm->gpu_shared || (g_st.amd_pwr_path[0] &&
        !strncmp(g_st.cpu_pwr_path, g_st.amd_pwr_path, strlen(g_st.amd_pwr_path) - strlen("input")));
    if (tm->bg_age > 4) {
        tm->power = (PowerReadings){.watts = NAN};
        tm->gpu_w = NAN;
    }
    power_select(&tm->power, tm->cpu_w, tm->gpu_w, shared);
    tm->pot_cpu = tm->cpu_w;
    tm->pot_gpu = tm->gpu_w;
    tm->pot_tot = tm->power.watts;
    tm->has_power = isfinite(tm->pot_tot);
    if (strcmp(previous_source, tm->power.source)) {
        g_st.pot_peak = g_st.pot_ema = g_st.pot_wh = 0;
        tm->pot_normal = tm->pot_peak24 = NAN;
        tm->pot_today_wh = 0;
        for (int i = 0; i < tm->nhist; ++i) tm->hist[i].tot_w = NAN;
    }
    if (tm->has_power) {
        /* time constant ~2 minutes whatever the sampling period */
        double a = dt > 0 && dt < 30.0 ? fmin(1.0, dt / 125.0) : 0.04;
        if (g_st.pot_ema <= 0) g_st.pot_ema = tm->pot_tot;
        else g_st.pot_ema = g_st.pot_ema * (1.0 - a) + tm->pot_tot * a;
        if (tm->pot_tot > g_st.pot_peak) g_st.pot_peak = tm->pot_tot;
        if (!reset && !strcmp(previous_source, tm->power.source) && dt > 0.1 && dt < 30.0) g_st.pot_wh += tm->pot_tot * dt / 3600.0;
        tm->pot_normal = g_st.pot_ema;
        tm->pot_peak24 = g_st.pot_peak;
        tm->pot_today_wh = g_st.pot_wh;
    }

    /* Uptime */
    char ubuf[64];
    if (read_hot_str("/proc/uptime", ubuf, sizeof(ubuf))) tm->uptime = strtod(ubuf, NULL);

    data_evaluate_alerts(tm);
    pthread_mutex_lock(&g_mx);
    g_io_watch = tm->nv_io >= 1;
    pthread_mutex_unlock(&g_mx);

    /* Append to chronological history ring (skip first sample before CPU deltas settle) */
    if (tm->seq >= 2) {
        HistRow hr;
        hr.t        = tm->t;
        hr.ram_gib  = tm->ram_used_kb / 1048576.0;
        hr.vram_gib = tm->vram_mib / 1024.0;
        hr.gpu_pct  = tm->gpu_uso;
        hr.cpu_pct  = tm->cpu_uso;
        hr.ping_ms  = tm->net_ping;
        hr.rx_mbit  = tm->net_rx_mbit;
        hr.tx_mbit  = tm->net_tx_mbit;
        hr.cpu_temp = tm->cpu_temp;
        hr.gpu_temp = tm->gpu_temp;
        hr.gw_ms    = tm->net_gw;
        hr.fps      = tm->has_fps ? tm->fps : (double)NAN;
        hr.ft_max   = tm->has_fps ? tm->ft_max_ms : (double)NAN;
        hr.ft_avg   = tm->has_fps ? tm->ft_ms : (double)NAN;
        hr.cpu_w    = tm->pot_cpu;
        hr.gpu_w    = tm->pot_gpu;
        hr.tot_w    = tm->pot_tot;
        if (tm->nhist >= MAX_HIST) {
            memmove(tm->hist, tm->hist + 1, (MAX_HIST - 1) * sizeof(HistRow));
            tm->hist[MAX_HIST - 1] = hr;
        } else {
            tm->hist[tm->nhist++] = hr;
        }
    }
}

/* One synchronous reading, for --screenshot and tests: the background pass runs inline
   and the ping round sent here is read at the next call. */
void data_sample(Telemetry *tm) {
    if (!g_st.inited) data_init(tm, true);
    if (!g_th.bgt && (g_th.bgt = malloc(sizeof(Telemetry)))) memcpy(g_th.bgt, tm, sizeof(Telemetry));
    if (g_th.bgt) bg_pass(g_th.bgt, mono_sec(), g_st.proc_gen < 2);
    fast_pass(tm);
}

/* ---------------- Threads ---------------- */

static void set_thread_nice(int nice) {
    (void)setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), nice);
}

/* Sleep until `deadline` (monotonic seconds) or until data_stop(); false when stopping */
static bool wait_until(double deadline) {
    for (;;) {
        double rem = deadline - mono_sec();
        if (rem <= 0) return true;
        struct pollfd pfd = { .fd = g_th.stop_fd, .events = POLLIN };
        int r = poll(&pfd, 1, (int)ceil(rem * 1000.0));
        if (r > 0) return false;
        if (r < 0 && errno != EINTR) return false;
    }
}

static void *fast_thread(void *arg) {
    (void)arg;
    double next = mono_sec() + DATA_PERIOD_S;
    while (wait_until(next)) {
        fast_pass(g_th.work);
        pthread_mutex_lock(&g_mx);
        memcpy(g_th.pub, g_th.work, sizeof(Telemetry));
        pthread_mutex_unlock(&g_mx);
        uint64_t one = 1;
        if (g_th.notify_fd >= 0) (void)!write(g_th.notify_fd, &one, sizeof(one));
        next += DATA_PERIOD_S;
        double now = mono_sec();
        if (next < now) next = now + DATA_PERIOD_S;   /* fell behind (suspend, starved): no burst */
    }
    hot_close_all();
    return NULL;
}

static void *slow_thread(void *arg) {
    (void)arg;
    /* Lowest weight but still the normal scheduler: SCHED_IDLE would get no time at all
       while every core is busy, which is exactly when the process list matters */
    set_thread_nice(19);
    /* 0.1 s ahead of each 1 s reading, so it picks up fresh graphics card values */
    double next = mono_sec() + DATA_PERIOD_S - 0.1;
    while (wait_until(next)) {
        bg_pass(g_th.bgt, mono_sec(), false);
        next += DATA_PERIOD_S;
        double now = mono_sec();
        if (next < now) next = now + DATA_PERIOD_S - 0.1;
    }
    hot_close_all();
    return NULL;
}

bool data_start(Telemetry *tm, bool enable_nvml, int notify_fd) {
    data_init(tm, enable_nvml);
    g_th.pub = calloc(1, sizeof(Telemetry));
    g_th.work = calloc(1, sizeof(Telemetry));
    g_th.bgt = calloc(1, sizeof(Telemetry));
    if (!g_th.pub || !g_th.work || !g_th.bgt) return false;
    /* First reading in place, two process walks back to back so CPU % shows at once */
    memcpy(g_th.work, tm, sizeof(Telemetry));
    memcpy(g_th.bgt, tm, sizeof(Telemetry));
    bg_pass(g_th.bgt, mono_sec(), true);
    fast_pass(g_th.work);
    usleep(120000);
    bg_pass(g_th.bgt, mono_sec(), true);
    fast_pass(g_th.work);
    memcpy(tm, g_th.work, sizeof(Telemetry));
    memcpy(g_th.pub, g_th.work, sizeof(Telemetry));

    g_th.notify_fd = notify_fd;
    g_th.stop_fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (g_th.stop_fd < 0) return false;
    pthread_attr_t at;
    pthread_attr_init(&at);
    pthread_attr_setstacksize(&at, 256 * 1024);
    bool ok = pthread_create(&g_th.fast_th, &at, fast_thread, NULL) == 0;
    if (ok && pthread_create(&g_th.slow_th, &at, slow_thread, NULL) != 0) {
        uint64_t one = 1;
        (void)!write(g_th.stop_fd, &one, sizeof(one));
        pthread_join(g_th.fast_th, NULL);
        ok = false;
    }
    pthread_attr_destroy(&at);
    g_th.running = ok;
    return ok;
}

/* Copy the newest reading into dst; false when nothing new since the last call */
bool data_snapshot(Telemetry *dst) {
    bool fresh = false;
    pthread_mutex_lock(&g_mx);
    if (g_th.pub && g_th.pub->seq != dst->seq) {
        memcpy(dst, g_th.pub, sizeof(Telemetry));
        fresh = true;
    }
    pthread_mutex_unlock(&g_mx);
    return fresh;
}

void data_stop(void) {
    if (g_th.running) {
        uint64_t one = 1;
        (void)!write(g_th.stop_fd, &one, sizeof(one));
        pthread_join(g_th.fast_th, NULL);
        pthread_join(g_th.slow_th, NULL);
        g_th.running = false;
    }
    if (g_th.stop_fd >= 0) { close(g_th.stop_fd); g_th.stop_fd = -1; }
    data_shutdown();
    free(g_th.pub); free(g_th.work); free(g_th.bgt);
    g_th.pub = g_th.work = g_th.bgt = NULL;
}

/* ---------------- Synthetic Demo Telemetry (for --demo / --gaming previews) ---------------- */

void data_fill_demo(Telemetry *tm, bool gaming) {
    memset(tm, 0, sizeof(*tm));
    tm->hs_ok = true; tm->hs_pct = 64; tm->hs_charging = false; snprintf(tm->hs_name, sizeof(tm->hs_name), "HEADSET");
    tm->connected = true;
    tm->has_data = true;
    tm->passo = 2.0;
    tm->t = (double)time(NULL);
    tm->self_mib = 7.4;
    tm->draw_ms = 0.6;

    snprintf(tm->cpu_name, sizeof(tm->cpu_name), "Ryzen 7 9800X3D");
    tm->cpu_uso = gaming ? 54.0 : 34.0;
    tm->cpu_temp = gaming ? 68.0 : 53.0;
    tm->cpu_ghz = 5.22;
    tm->cpu_load = gaming ? 4.2 : 1.3;
    tm->cpu_psi = 0.2;
    tm->cpu_w = gaming ? 94.0 : 48.0;
    tm->ncores = 16;
    const double c_idle[16] = {42,28,36,24,52,31,60,26,38,22,44,30,18,25,19,14};
    const double c_game[16] = {78,64,86,52,72,60,92,58,66,48,54,44,36,38,28,22};
    for (int i = 0; i < 16; i++) tm->cores[i] = gaming ? c_game[i] : c_idle[i];

    tm->gpu_ok = true;
    snprintf(tm->gpu_name, sizeof(tm->gpu_name), "RTX 3060 Ti");
    tm->gpu_uso = gaming ? 97.0 : 42.0;
    tm->gpu_temp = gaming ? 71.0 : 52.0;
    tm->gpu_w = gaming ? 196.0 : 92.0;
    tm->gpu_w_max = 200.0;
    tm->vram_mib = gaming ? 6480.0 : 2460.0;
    tm->vram_tot_mib = 8192.0;
    tm->gpu_fan_pct = gaming ? 68 : 42;
    tm->gpu_rpm = gaming ? 2140 : 1380;
    tm->gpu_mhz = gaming ? 1965 : 1680;
    tm->gpu_enc = gaming ? 18 : 4;
    tm->pcie_gen = 4; tm->pcie_w = 16;
    tm->fr_pwr = gaming ? 84 : 0;

    tm->ram_tot_kb = 31900000.0;
    tm->ram_used_kb = gaming ? 19500000.0 : 11900000.0;
    tm->ram_disp_kb = tm->ram_tot_kb - tm->ram_used_kb;
    tm->ram_cache_kb = 9650000.0;
    tm->ram_swap_kb = 0.0;
    tm->ram_psi = 0.0;

    snprintf(tm->net_iface, sizeof(tm->net_iface), "enp7s0");
    snprintf(tm->net_ip, sizeof(tm->net_ip), "192.168.1.20");
    tm->net_ping = 12.0; tm->net_gw = 0.4; tm->net_loss = 0.0; tm->net_jit = 0.8;
    tm->net_rx_mbit = 18.4; tm->net_tx_mbit = 2.6;
    tm->net_today_rx = 14.2e9; tm->net_today_tx = 2.0e9;

    tm->has_power = true;
    tm->pot_cpu = tm->cpu_w; tm->pot_gpu = tm->gpu_w; tm->pot_tot = tm->cpu_w + tm->gpu_w;
    strcpy(tm->power.source, "System power");
    tm->pot_tot += 28;
    tm->power.watts = tm->pot_tot;
    tm->power.meters[0] = (Meter){"Board +12V", 12.08, 'V'};
    tm->power.meters[1] = (Meter){"Board +5V", 5.01, 'V'};
    tm->power.meters[2] = (Meter){"CPU Vcore", 1.14, 'V'};
    tm->power.meters[3] = (Meter){"DRAM", 6.4, 'W'};
    tm->power.count = 4;
    tm->pot_normal = gaming ? 308.0 : 175.0; tm->pot_idle = 68.0; tm->pot_game = 285.0;
    tm->pot_peak24 = gaming ? 360.0 : 220.0; tm->pot_today_wh = 1640.0;

    if (gaming) {
        tm->game_active = true;
        snprintf(tm->game_name, sizeof(tm->game_name), "Counter-Strike 2");
        tm->game_dur = 3420; tm->has_fps = true;
        tm->fps = 218; tm->ft_ms = 4.6; tm->ft_max_ms = 8.4; tm->fps_avg = 211; tm->fps_low = 148;
        snprintf(tm->garg_type, sizeof(tm->garg_type), "gpu");
    }

    const struct { const char *l; double c, lim, m; } tlist[] = {
        {"CPU", tm->cpu_temp, 90, 76}, {"GPU", tm->gpu_temp, 85, 73},
        {"NVMe /", 41, 75, 46}, {"Board", 37, 75, 41}, {"DDR5", 39, 65, 43}
    };
    tm->ntemps = 5;
    for (int i = 0; i < 5; i++) {
        snprintf(tm->temps[i].label, 48, "%s", tlist[i].l);
        tm->temps[i].c = tlist[i].c; tm->temps[i].lim = tlist[i].lim;
        tm->temps[i].max24 = tlist[i].m; tm->temps[i].has_max24 = true;
    }

    tm->nfans = 3;
    snprintf(tm->fans[0].label, 48, "GPU Fan"); tm->fans[0].rpm = tm->gpu_rpm; tm->fans[0].pct = tm->gpu_fan_pct;
    snprintf(tm->fans[1].label, 48, "Fan 1");   tm->fans[1].rpm = 1525; tm->fans[1].pct = 62;
    snprintf(tm->fans[2].label, 48, "Fan 2");   tm->fans[2].rpm = 1490; tm->fans[2].pct = 60;

    tm->ndisks = 3;
    snprintf(tm->disks[0].name, 48, "System /");      tm->disks[0].total_b = 233e9; tm->disks[0].free_b = 55.3e9; tm->disks[0].used_pct = 76; tm->disks[0].smart_pct = 99; tm->disks[0].temp_c = 41; tm->disks[0].read_mbs = 12.4; tm->disks[0].write_mbs = 4.2; tm->disks[0].busy_pct = 6;
    snprintf(tm->disks[1].name, 48, "Samsung980Pro"); tm->disks[1].total_b = 916e9; tm->disks[1].free_b = 220e9;  tm->disks[1].used_pct = 76; tm->disks[1].smart_pct = 76; tm->disks[1].temp_c = 38; tm->disks[1].read_mbs = 1.2;  tm->disks[1].write_mbs = 0.4; tm->disks[1].busy_pct = 1;
    snprintf(tm->disks[2].name, 48, "SSDKingston");   tm->disks[2].total_b = 879e9; tm->disks[2].free_b = 167e9;  tm->disks[2].used_pct = 81; tm->disks[2].smart_pct = 94; tm->disks[2].temp_c = 36; tm->disks[2].read_mbs = 0.0;  tm->disks[2].write_mbs = 0.0; tm->disks[2].busy_pct = 0;

    tm->nprog_ram = 5;
    const char *rn[5] = {"Counter-Strike 2","Steam","Vesktop","OBS","Plasma"};
    const double rv[5] = {6500000,1450000,700000,550000,300000};
    for (int i = 0; i < 5; i++) { snprintf(tm->prog_ram[i].name, 40, "%s", rn[i]); tm->prog_ram[i].val = rv[i]; }
    tm->nprog_cpu = 5;
    const char *cn[5] = {"Counter-Strike 2","OBS","Vesktop","KWin","PC Panel"};
    const double cv[5] = {31.4,7.8,2.1,1.4,0.08};
    for (int i = 0; i < 5; i++) { snprintf(tm->prog_cpu[i].name, 40, "%s", cn[i]); tm->prog_cpu[i].val = cv[i]; }
    tm->nprog_vram = 4;
    const char *vn[4] = {"Counter-Strike 2","OBS","KWin","Steam"};
    const double vv[4] = {4720,840,320,210};
    for (int i = 0; i < 4; i++) { snprintf(tm->prog_vram[i].name, 40, "%s", vn[i]); tm->prog_vram[i].val = vv[i]; }

    tm->uptime = 22400;
    snprintf(tm->kernel, sizeof(tm->kernel), "7.3.6-arch1-2");
    snprintf(tm->driver, sizeof(tm->driver), "620.73.04");

    data_evaluate_alerts(tm);

    tm->nhist = 180;
    for (int i = 0; i < tm->nhist; i++) {
        double p = i / (double)(tm->nhist - 1);
        HistRow *r = &tm->hist[i];
        r->t = tm->t - (1.0 - p) * 600.0;
        double w1 = sin(p * 14.0), w2 = cos(p * 23.0);
        r->cpu_pct  = fmax(6, fmin(98, (gaming ? 58 : 34) + w1 * 18 + w2 * 10));
        r->cpu_temp = (gaming ? 67 : 51) + w1 * 6 + w2 * 3;
        r->gpu_pct  = fmax(12, fmin(99, (gaming ? 90 : 46) + cos(p * 11.0) * 14 + sin(p * 19.0) * 8));
        r->gpu_temp = (gaming ? 70 : 52) + cos(p * 11.0) * 5;
        r->cpu_w    = (gaming ? 95 : 50) + w1 * 18;
        r->gpu_w    = (gaming ? 185 : 108) + cos(p * 11.0) * 32;
        r->tot_w    = r->cpu_w + r->gpu_w + 28;
        r->ping_ms  = 11.5 + fabs(w2) * 3.5 + (i % 37 == 0 ? 14.0 : 0.0);
        r->gw_ms    = 0.4 + fabs(w1) * 0.25;
        r->rx_mbit  = fmax(0.4, 8.0 + sin(p * 17.0) * 7.5 + cos(p * 7.0) * 3.0);
        r->tx_mbit  = fmax(0.2, 2.2 + cos(p * 13.0) * 1.4);
        r->fps      = gaming ? (212 + w1 * 24 - (i % 29 == 0 ? 48 : 0)) : (double)NAN;
        r->ft_max   = gaming ? (8.2 + fabs(w2) * 2.1 + (i % 29 == 0 ? 8.5 : 0)) : (double)NAN;
        r->ft_avg   = gaming ? (1000.0 / fmax(60.0, r->fps)) : (double)NAN;
    }
}

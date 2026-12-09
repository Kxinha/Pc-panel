/* Lean readings for the tray icon. See watch.h. Every file stays open and is re-read with one
   pread(); the kernel regenerates /proc and sysfs text on each read from offset 0. */
#define _GNU_SOURCE
#include "watch.h"

#include <dirent.h>
#include <errno.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define RING 3   /* disk busy window: 3 readings x 2 s, close to the window's 5 x 1 s */

typedef struct {
    char bdev[32];
    char name[48];
    bool has_prev;
    unsigned long long iot, ops, opms;
    double busy[RING], ms[RING], nops[RING], dt[RING];
    int ri, rn;
} Disk;

static struct {
    int fd_stat, fd_mem, fd_psi_cpu, fd_psi_mem, fd_psi_io, fd_disk, fd_cpu_temp;
    int fd_gpu_temp, fd_vram_used, fd_vram_tot;
    bool has_cpu_prev;
    unsigned long long cpu_tot, cpu_idle;
    double t_prev, t_disks;
    int ndisks;
    Disk disks[MAX_DISKS];
    FILE *swaps;
    bool nvidia;
    pid_t probe_pid;
    double nv_used_mib, nv_tot_mib, nv_temp, nv_t;
} W = {
    .fd_stat = -1, .fd_mem = -1, .fd_psi_cpu = -1, .fd_psi_mem = -1, .fd_psi_io = -1,
    .fd_disk = -1, .fd_cpu_temp = -1, .fd_gpu_temp = -1, .fd_vram_used = -1, .fd_vram_tot = -1
};

static double mono(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + t.tv_nsec / 1e9;
}

static int ro(const char *path)
{
    return open(path, O_RDONLY | O_CLOEXEC);
}

static ssize_t rd(int fd, char *buf, size_t sz)
{
    if (fd < 0) return -1;
    ssize_t n = pread(fd, buf, sz - 1, 0);
    buf[n > 0 ? n : 0] = 0;
    return n;
}

static bool rd_ll(int fd, long long *v)
{
    char b[32];
    if (rd(fd, b, sizeof b) <= 0) return false;
    char *e;
    *v = strtoll(b, &e, 10);
    return e != b;
}

static void trim_copy(char *dst, size_t sz, const char *src)
{
    while (*src == ' ') src++;
    snprintf(dst, sz, "%s", src);
    size_t n = strlen(dst);
    while (n && (dst[n - 1] == ' ' || dst[n - 1] == '\n')) dst[--n] = 0;
}

/* Physical whole disks only: partitions, loop, zram, device mapper and optical drives are
   either counted in their disk already or cannot stall the desktop by themselves */
static void scan_disks(void)
{
    Disk old[MAX_DISKS];
    int nold = W.ndisks;
    memcpy(old, W.disks, sizeof old);
    W.ndisks = 0;
    DIR *d = opendir("/sys/block");
    if (!d) return;
    struct dirent *de;
    static const char *skip[] = {"loop", "ram", "zram", "dm-", "md", "sr", "nbd", "fd", "mtd"};
    while ((de = readdir(d)) && W.ndisks < MAX_DISKS) {
        if (de->d_name[0] == '.') continue;
        bool bad = false;
        for (size_t i = 0; i < sizeof skip / sizeof *skip && !bad; i++)
            bad = !strncmp(de->d_name, skip[i], strlen(skip[i]));
        char p[300];
        snprintf(p, sizeof p, "/sys/block/%.60s/device", de->d_name);
        if (bad || access(p, F_OK) != 0) continue;
        Disk *k = &W.disks[W.ndisks];
        int prev = -1;
        for (int i = 0; i < nold; i++) if (!strcmp(old[i].bdev, de->d_name)) prev = i;
        if (prev >= 0) { *k = old[prev]; W.ndisks++; continue; }
        memset(k, 0, sizeof *k);
        snprintf(k->bdev, sizeof k->bdev, "%.31s", de->d_name);
        char model[64] = "";
        snprintf(p, sizeof p, "/sys/block/%.60s/device/model", de->d_name);
        int fd = ro(p);
        if (fd >= 0) { rd(fd, model, sizeof model); close(fd); }
        trim_copy(k->name, sizeof k->name, model);
        if (!k->name[0]) memcpy(k->name, k->bdev, sizeof k->bdev);
        W.ndisks++;
    }
    closedir(d);
}

static int find_cpu_temp(void)
{
    DIR *d = opendir("/sys/class/hwmon");
    if (!d) return -1;
    int fd = -1;
    struct dirent *de;
    while (fd < 0 && (de = readdir(d))) {
        if (strncmp(de->d_name, "hwmon", 5)) continue;
        char p[300], name[32] = "";
        snprintf(p, sizeof p, "/sys/class/hwmon/%.32s/name", de->d_name);
        int n = ro(p);
        if (n < 0) continue;
        rd(n, name, sizeof name);
        close(n);
        name[strcspn(name, "\n")] = 0;
        /* Same sensor the window shows: Tctl on AMD, package on Intel */
        if (!strcmp(name, "k10temp") || !strcmp(name, "coretemp") || !strcmp(name, "zenpower") ||
            !strcmp(name, "cpu_thermal")) {
            snprintf(p, sizeof p, "/sys/class/hwmon/%.32s/temp1_input", de->d_name);
            fd = ro(p);
        }
    }
    closedir(d);
    return fd;
}

/* AMD (and Intel) report heat and VRAM in sysfs: free to read, nothing to load */
static void find_drm_gpu(void)
{
    for (int card = 0; card < 8; card++) {
        char p[256], v[16] = "";
        snprintf(p, sizeof p, "/sys/class/drm/card%d/device/vendor", card);
        int fd = ro(p);
        if (fd < 0) continue;
        rd(fd, v, sizeof v);
        close(fd);
        if (strncmp(v, "0x1002", 6) && strncmp(v, "0x8086", 6)) continue;
        snprintf(p, sizeof p, "/sys/class/drm/card%d/device/mem_info_vram_used", card);
        int vu = ro(p);
        snprintf(p, sizeof p, "/sys/class/drm/card%d/device/mem_info_vram_total", card);
        int vt = ro(p);
        /* Skip tiny reserved VRAM apertures on integrated AMD APUs (<= 512 MiB with larger GTT):
           they spill into shared system RAM, which the RAM alerts already cover. */
        if (vu >= 0 && vt >= 0) {
            long long tot = 0, gtt = 0;
            snprintf(p, sizeof p, "/sys/class/drm/card%d/device/mem_info_gtt_total", card);
            int gt = ro(p);
            bool has_gtt = gt >= 0 && rd_ll(gt, &gtt);
            if (gt >= 0) close(gt);
            if (rd_ll(vt, &tot) && tot <= 512LL * 1048576 && has_gtt && gtt >= 4 * tot) {
                close(vu); close(vt);
                vu = vt = -1;
            }
        } else {
            if (vu >= 0) { close(vu); vu = -1; }
            if (vt >= 0) { close(vt); vt = -1; }
        }
        int gt_fd = -1;
        char hd[64];
        snprintf(hd, sizeof hd, "/sys/class/drm/card%d/device/hwmon", card);
        DIR *d = opendir(hd);
        struct dirent *de;
        while (d && (de = readdir(d)))
            if (!strncmp(de->d_name, "hwmon", 5)) {
                snprintf(p, sizeof p, "%s/%.32s/temp1_input", hd, de->d_name);
                gt_fd = ro(p);
                if (gt_fd >= 0) break;
            }
        if (d) closedir(d);
        if (gt_fd < 0 && vu < 0) continue;
        W.fd_vram_used = vu;
        W.fd_vram_tot = vt;
        W.fd_gpu_temp = gt_fd;
        return;
    }
}

void watch_init(void)
{
    W.fd_stat = ro("/proc/stat");
    W.fd_mem = ro("/proc/meminfo");
    W.fd_psi_cpu = ro("/proc/pressure/cpu");
    W.fd_psi_mem = ro("/proc/pressure/memory");
    W.fd_psi_io = ro("/proc/pressure/io");
    W.fd_disk = ro("/proc/diskstats");
    W.fd_cpu_temp = find_cpu_temp();
    W.fd_gpu_temp = W.fd_vram_used = W.fd_vram_tot = -1;
    W.nvidia = access("/proc/driver/nvidia/version", F_OK) == 0;
    if (!W.nvidia) find_drm_gpu();
    W.nv_temp = NAN;
    scan_disks();
    W.t_disks = mono();
}

void watch_reset(void)
{
    W.has_cpu_prev = false;
    W.t_prev = 0;
    for (int i = 0; i < W.ndisks; i++) { W.disks[i].has_prev = false; W.disks[i].rn = W.disks[i].ri = 0; }
}

static double psi_some(int fd)
{
    char b[192];
    if (rd(fd, b, sizeof b) <= 0) return NAN;
    char *p = strstr(b, "avg10=");
    return p ? strtod(p + 6, NULL) : NAN;
}

static double psi_full(int fd)
{
    char b[192];
    if (rd(fd, b, sizeof b) <= 0) return NAN;
    char *f = strstr(b, "full ");
    char *p = f ? strstr(f, "avg10=") : NULL;
    return p ? strtod(p + 6, NULL) : NAN;
}

static void sample_cpu(Telemetry *tm)
{
    char b[512];
    if (rd(W.fd_stat, b, sizeof b) <= 0 || strncmp(b, "cpu ", 4)) return;
    unsigned long long f[8] = {0};
    char *q = b + 4;
    for (int i = 0; i < 8; i++) f[i] = strtoull(q, &q, 10);
    unsigned long long idle = f[3] + f[4], tot = 0;
    for (int i = 0; i < 8; i++) tot += f[i];
    if (W.has_cpu_prev && tot > W.cpu_tot) {
        double dt = (double)(tot - W.cpu_tot), di = (double)(idle - W.cpu_idle);
        tm->cpu_uso = fmax(0, fmin(100, 100.0 * (dt - di) / dt));
    } else if (!W.has_cpu_prev) {
        tm->cpu_uso = 0;
    }
    W.cpu_tot = tot;
    W.cpu_idle = idle;
    W.has_cpu_prev = true;
    long long v;
    tm->cpu_temp = rd_ll(W.fd_cpu_temp, &v) ? v / 1000.0 : NAN;
    tm->cpu_psi = psi_some(W.fd_psi_cpu);
}

static void sample_mem(Telemetry *tm)
{
    char b[2048];
    if (rd(W.fd_mem, b, sizeof b) <= 0) return;
    double tot = 0, avail = 0, stot = 0, sfree = 0;
    char *p;
    if ((p = strstr(b, "MemTotal:"))) tot = strtod(p + 9, NULL);
    if ((p = strstr(b, "MemAvailable:"))) avail = strtod(p + 13, NULL);
    if ((p = strstr(b, "SwapTotal:"))) stot = strtod(p + 10, NULL);
    if ((p = strstr(b, "SwapFree:"))) sfree = strtod(p + 9, NULL);
    tm->ram_tot_kb = tot;
    tm->ram_disp_kb = avail;
    tm->ram_used_kb = fmax(0, tot - avail);
    tm->ram_swap_kb = fmax(0, stot - sfree);
    tm->swap_file_kb = 0;
    if (tm->ram_swap_kb > 0) {
        /* Same rule as the window: only regular swap files (zram and partitions are fine) */
        if (!W.swaps) W.swaps = fopen("/proc/swaps", "re");
        if (W.swaps) {
            rewind(W.swaps);
            char line[256], type[16];
            unsigned long long used;
            double sum = 0;
            if (fgets(line, sizeof line, W.swaps))
                while (fgets(line, sizeof line, W.swaps))
                    if (sscanf(line, "%*s %15s %*s %llu", type, &used) == 2 && !strcmp(type, "file")) sum += (double)used;
            tm->swap_file_kb = sum;
        }
    }
    tm->ram_psi_full = psi_full(W.fd_psi_mem);
    tm->io_psi = psi_full(W.fd_psi_io);
}

static void sample_disks(Telemetry *tm, double dt)
{
    static char b[16384];
    tm->ndisks = 0;
    if (rd(W.fd_disk, b, sizeof b) <= 0) return;
    for (char *line = b; line && *line; ) {
        char *next = strchr(line, '\n');
        if (next) *next++ = 0;
        unsigned maj, min;
        char name[32];
        unsigned long long rdn, rmg, rsec, rt, wr, wmg, wsec, wt, cur, iot;
        /* name is the third field: skip lines that are not one of our disks before parsing */
        const char *q = line;
        for (int f = 0; f < 2; f++) { while (*q == ' ') q++; while (*q && *q != ' ') q++; }
        while (*q == ' ') q++;
        Disk *k = NULL;
        for (int i = 0; i < W.ndisks && !k; i++) {
            size_t n = strlen(W.disks[i].bdev);
            if (!strncmp(q, W.disks[i].bdev, n) && q[n] == ' ') k = &W.disks[i];
        }
        if (k && sscanf(line, "%u %u %31s %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu", &maj, &min, name,
                        &rdn, &rmg, &rsec, &rt, &wr, &wmg, &wsec, &wt, &cur, &iot) == 13) {
            unsigned long long ops = rdn + wr, opms = rt + wt;
            if (k->has_prev && dt > 0.1) {
                double busy = fmin(100.0, (double)(iot - k->iot) / (dt * 10.0));
                double o = ops >= k->ops ? (double)(ops - k->ops) : 0;
                double ms = opms >= k->opms ? (double)(opms - k->opms) : 0;
                if (o < 1 && busy >= 98) { o = 1; ms = dt * 1000.0; }
                k->busy[k->ri] = busy * dt; k->ms[k->ri] = ms; k->nops[k->ri] = o; k->dt[k->ri] = dt;
                k->ri = (k->ri + 1) % RING;
                if (k->rn < RING) k->rn++;
            }
            k->iot = iot; k->ops = ops; k->opms = opms; k->has_prev = true;
            if (tm->ndisks < MAX_DISKS) {
                DiskItem *d = &tm->disks[tm->ndisks++];
                memset(d, 0, sizeof *d);
                snprintf(d->name, sizeof d->name, "%s", k->name);
                double sb = 0, sm = 0, so = 0, sd = 0;
                for (int i = 0; i < k->rn; i++) { sb += k->busy[i]; sm += k->ms[i]; so += k->nops[i]; sd += k->dt[i]; }
                d->busy_avg = sd > 0 ? sb / sd : 0;
                d->wait_ms = so > 0 ? sm / so : 0;
            }
        }
        line = next;
    }
}

static void sample_gpu(Telemetry *tm, double now)
{
    long long v;
    tm->gpu_temp = NAN;
    tm->vram_mib = tm->vram_tot_mib = 0;
    if (W.nvidia) {
        /* An answer older than three slow periods is not shown as current */
        if (W.nv_t > 0 && now - W.nv_t < 3 * NVML_SLOW_S) {
            tm->gpu_temp = W.nv_temp;
            tm->vram_mib = W.nv_used_mib;
            tm->vram_tot_mib = W.nv_tot_mib;
        }
        return;
    }
    if (rd_ll(W.fd_gpu_temp, &v)) tm->gpu_temp = v / 1000.0;
    if (rd_ll(W.fd_vram_used, &v)) tm->vram_mib = v / 1048576.0;
    if (rd_ll(W.fd_vram_tot, &v)) tm->vram_tot_mib = v / 1048576.0;
}

void watch_sample(Telemetry *tm, double now)
{
    double dt = W.t_prev > 0 ? now - W.t_prev : 0;
    W.t_prev = now;
    if (now - W.t_disks >= 60) { scan_disks(); W.t_disks = now; }   /* USB disks come and go */
    tm->t = (double)time(NULL);
    tm->sample_mono = now;
    tm->net_ping = NAN;   /* network and headset are the window's business, not freezes */
    tm->hs_ok = false;
    sample_cpu(tm);
    sample_mem(tm);
    sample_disks(tm, dt);
    sample_gpu(tm, now);
    data_evaluate_alerts(tm);
}

/* ------------------------------------------------------------------ NVIDIA probe */

bool watch_has_nvidia(void)
{
    return W.nvidia;
}

void watch_clear_nvidia(void)
{
    W.nv_used_mib = W.nv_tot_mib = W.nv_t = 0;
    W.nv_temp = NAN;
}

typedef struct { unsigned long long total, free, used; } NvMem;

int watch_nvml_probe_start(void)
{
    if (!W.nvidia || W.probe_pid > 0) return -1;
    int p[2];
    if (pipe2(p, O_CLOEXEC) < 0) return -1;
    pid_t pid = fork();
    if (pid < 0) { close(p[0]); close(p[1]); return -1; }
    if (pid == 0) {
        close(p[0]);
        setpriority(PRIO_PROCESS, 0, 19);
        void *dl = dlopen("libnvidia-ml.so.1", RTLD_LAZY);
        if (!dl) _exit(2);
        int (*init)(void) = (int (*)(void))dlsym(dl, "nvmlInit_v2");
        int (*geth)(unsigned, void **) = (int (*)(unsigned, void **))dlsym(dl, "nvmlDeviceGetHandleByIndex_v2");
        int (*mem)(void *, NvMem *) = (int (*)(void *, NvMem *))dlsym(dl, "nvmlDeviceGetMemoryInfo");
        int (*temp)(void *, int, unsigned *) = (int (*)(void *, int, unsigned *))dlsym(dl, "nvmlDeviceGetTemperature");
        void *dev;
        NvMem m = {0, 0, 0};
        unsigned t = 0;
        if (!init || !geth || !mem || init() != 0 || geth(0, &dev) != 0 || mem(dev, &m) != 0) _exit(1);
        if (!temp || temp(dev, 0, &t) != 0) t = 0;
        char out[96];
        int n = snprintf(out, sizeof out, "%llu %llu %u\n", m.used, m.total, t);
        (void)!write(p[1], out, (size_t)n);
        _exit(0);   /* no nvmlShutdown: exiting frees everything at once */
    }
    close(p[1]);
    fcntl(p[0], F_SETFL, O_NONBLOCK);   /* a timed out probe is read without waiting */
    W.probe_pid = pid;
    return p[0];
}

int watch_nvml_probe_finish(int fd)
{
    char b[96] = "";
    ssize_t n = fd >= 0 ? read(fd, b, sizeof b - 1) : -1;
    if (fd >= 0) close(fd);
    int st = 0;
    if (W.probe_pid > 0) {
        if (n <= 0 && waitpid(W.probe_pid, &st, WNOHANG) == 0) {
            kill(W.probe_pid, SIGKILL);   /* a hung driver call: give up on this one */
            while (waitpid(W.probe_pid, &st, 0) < 0 && errno == EINTR)
                ;
        } else if (n > 0) {
            while (waitpid(W.probe_pid, &st, 0) < 0 && errno == EINTR)
                ;
        }
        W.probe_pid = 0;
    }
    if (n <= 0 && WIFEXITED(st) && WEXITSTATUS(st) == 2) {
        W.nvidia = false;   /* libnvidia-ml.so.1 absent: stop forking every 20 s */
        return NVML_SLOW_S;
    }
    unsigned long long used, total;
    unsigned t;
    if (n > 0 && sscanf(b, "%llu %llu %u", &used, &total, &t) == 3 && total > 0) {
        W.nv_used_mib = used / 1048576.0;
        W.nv_tot_mib = total / 1048576.0;
        W.nv_temp = t ? (double)t : NAN;
        W.nv_t = mono();
        if (100.0 * used / total >= 75 || (t && t >= 75)) return NVML_FAST_S;
    }
    return NVML_SLOW_S;
}

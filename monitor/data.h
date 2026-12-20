#ifndef PC_PANEL_DATA_H
#define PC_PANEL_DATA_H

#include <stdbool.h>
#include <stdint.h>

/* One reading a second; charts span 10 minutes */
#define DATA_PERIOD_S 1.0
#define PROCS_PERIOD_S 3.0
#define MAX_HIST 660
#define MAX_CORES 64
#define MAX_TEMPS 16
#define MAX_FANS 12
#define MAX_DISKS 10
#define MAX_PROGS 8
#define CPU_CRIT_C 92
#define GPU_CRIT_C 86

typedef enum {
    ALERT_CPU_TEMP, ALERT_CPU_LOAD, ALERT_CPU_STALL, ALERT_GPU_TEMP, ALERT_VRAM, ALERT_RAM,
    ALERT_SWAP_FILE, ALERT_NETWORK, ALERT_BATTERY, ALERT_DISK_BUSY, ALERT_IO_STALL, ALERT_RAM_STALL, ALERT_POWER, MAX_ALERTS
} AlertKind;

typedef struct {
    double t;
    double ram_gib;
    double vram_gib;
    double gpu_pct;
    double cpu_pct;
    double ping_ms;   /* <0 means lost, NaN means missing */
    double rx_mbit;
    double tx_mbit;
    double cpu_temp;
    double gpu_temp;
    double gw_ms;
    double fps;
    double ft_max;
    double ft_avg;
    double cpu_w;
    double gpu_w;
    double tot_w;
} HistRow;

typedef struct {
    char label[48];
    double c;
    double lim;
    double max24;
    bool has_max24;
    int nv; /* 0=ok, 1=warn, 2=high, 3=crit */
} TempItem;

typedef struct {
    char label[48];
    int rpm;
    int pct; /* -1 if unknown */
    int nv;
} FanItem;

typedef struct {
    char name[48];
    double free_b;
    double total_b;
    double used_pct;
    int smart_pct; /* -1 if none */
    bool smart_prob;
    double temp_c; /* <=0 if none */
    double read_mbs;
    double write_mbs;
    double busy_pct;   /* last second */
    double busy_avg;   /* last 5 seconds, what the alert uses */
    double wait_ms;    /* average time a request took over the last 5 seconds */
    double years; /* <=0 if none */
    int nv;            /* free space level */
    int io_nv;         /* saturation level, set by data_evaluate_alerts */
} DiskItem;

typedef struct {
    char name[40];
    int count;
    double val; /* KiB for RAM, MiB for VRAM, % total CPU for CPU */
} ProgItem;

typedef struct {
    char text[96];
    char limit[64];
    double since;
    int nv;
    int kind;   /* AlertKind */
} AlertItem;

#define MAX_METERS 96
#define MAX_EVENTS 24
typedef struct {
    char name[64];
    double value;
    char unit;
} Meter;

/* Higher priority sources replace narrower readings, never add to them. */
typedef enum {
    POWER_MISSING, POWER_COMPONENTS, POWER_BATTERY, POWER_PLATFORM, POWER_PSU
} PowerScope;

typedef struct {
    int count;
    Meter meters[MAX_METERS];
    double watts;
    PowerScope scope;
    char source[64];
    double cpu_w, drm_w;
    char cpu_source[48];
    bool shared_package;
} PowerReadings;

typedef struct {
    bool connected;
    bool has_data;
    char inst[32];
    int seq;
    double passo;
    double t;
    double sample_mono; /* monotonic seconds at the last live sample */
    double bg_age;      /* seconds since the background reader (GPU, sensors) last finished */
    double procs_age;   /* seconds since the process list was read */

    /* Self footprint */
    double self_mib;
    double draw_ms;

    /* CPU */
    char cpu_name[64];
    double cpu_uso;
    double cpu_temp;
    double cpu_ghz;
    double cpu_load;
    double cpu_psi;
    double cpu_w;
    int ncores;
    double cores[MAX_CORES];
    int nv_cpu;

    /* GPU */
    bool gpu_ok;
    bool gpu_absent;
    bool gpu_shared;
    char gpu_name[64];
    double gpu_uso;
    double gpu_temp;
    double gpu_w;
    double gpu_w_max;
    double vram_mib;
    double vram_tot_mib;
    int gpu_fan_pct;
    int gpu_rpm;
    int gpu_mhz;
    int gpu_mhz_mem;
    int gpu_enc;
    int pcie_gen;
    int pcie_w;
    int pcie_max_gen;
    int pcie_max_w;
    int fr_temp;
    int fr_hw;
    int fr_pwr;
    int nv_gpu;
    int nv_vram;

    /* RAM */
    double ram_tot_kb;
    double ram_used_kb;
    double ram_disp_kb;
    double ram_cache_kb;
    double ram_swap_kb;
    double swap_file_kb; /* used in regular swap files only; NaN if unavailable */
    double ram_swap_mibs;
    double ram_psi;
    double ram_psi_full;  /* % of time every task waited on memory (PSI memory full avg10) */
    int nv_ram;

    /* Network */
    char net_iface[32];
    char net_ip[48];
    char net_target[48];
    char net_diag[24];
    double net_ping;
    double net_gw;
    double net_loss;
    double net_jit;
    double net_rx_mbit;
    double net_tx_mbit;
    int net_link;
    double net_today_rx;
    double net_today_tx;
    int nv_net;

    /* Power */
    PowerReadings power;
    int power_limit;
    bool has_power;
    double pot_cpu;
    double pot_gpu;
    double pot_tot;
    double pot_normal;
    double pot_idle;
    double pot_game;
    double pot_peak24;
    double pot_today_peak;
    double pot_today_wh;
    int nv_pot;

    /* Game */
    bool game_active;
    char game_name[64];
    double game_dur;
    double game_ram_kb;
    double game_vram_mib;
    bool has_fps;
    double fps;
    double ft_ms;
    double ft_max_ms;
    double fps_avg;
    double fps_low;
    char garg_type[24];
    char garg_thread[32];
    int garg_pct;

    /* Lists */
    int ntemps;
    TempItem temps[MAX_TEMPS];
    int nfans;
    FanItem fans[MAX_FANS];
    int ndisks;
    DiskItem disks[MAX_DISKS];
    double io_psi;          /* % of time every task waited on storage (PSI io full avg10) */
    int nv_io;              /* worst of the disk and storage wait alerts */
    int io_disk;            /* index of the busiest disk, -1 if none */
    char io_top_name[40];   /* program reading or writing the most while a disk is saturated */
    double io_top_mbs;
    int nprog_ram, nprog_cpu, nprog_vram;
    ProgItem prog_ram[MAX_PROGS];
    ProgItem prog_cpu[MAX_PROGS];
    ProgItem prog_vram[MAX_PROGS];

    /* Wireless headset or other device battery (power_supply scope Device) */
    bool hs_ok;
    int hs_pct;
    bool hs_charging;
    char hs_name[32];
    int nv_hs;

    /* System Health */
    double uptime;
    char kernel[48];
    char driver[32];
    int kerr;
    int crashes;
    bool reboot;
    int npac;
    int flatpak;
    int failed_svc;
    bool upd_checked;
    double daemon_cpu;
    int daemon_mib;

    /* Alerts */
    int nevents;
    AlertItem events[MAX_EVENTS]; /* newest transitions first, since = event time */
    int nalerts;
    int worst_nv;
    AlertItem alerts[MAX_ALERTS];
    struct {
        int level;
        double since[4]; /* start of each continuously exceeded level */
    } alert_clock[MAX_ALERTS];

    /* History ring (chronological) */
    int nhist;
    HistRow hist[MAX_HIST];
} Telemetry;

void data_init(Telemetry *tm, bool enable_nvml);
/* Readers in their own threads: a 1 s one that never waits on hardware and a background
   one (nice 19) for everything that can. notify_fd (an eventfd) gets a write per reading. */
bool data_start(Telemetry *tm, bool enable_nvml, int notify_fd);
bool data_snapshot(Telemetry *dst);
void data_stop(void);
void data_set_power_limit(int watts);
void data_request_clean(void);
bool clean_panel_files(void);
void data_shutdown(void);
void data_sample(Telemetry *tm);
void data_evaluate_alerts(Telemetry *tm);
void data_fill_demo(Telemetry *tm, bool gaming);
void data_update_self_rss(Telemetry *tm);

#endif

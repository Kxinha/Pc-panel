/* Alert rules shared by the monitor window and the tray icon. Pure functions on
   Telemetry, no I/O: the tray links this file alone, without the reader threads. */
#include "data.h"

#include <stdio.h>
#include <string.h>

/* Each kind contributes at most one row. Insert on severity, preserving a
   predictable order among equal levels. Only active alerts format strings. */
static AlertItem *active_alert(Telemetry *tm, AlertKind kind, int level, int visible_from) {
    double now = tm->sample_mono > 0 ? tm->sample_mono : tm->t;
    for (int i = 1; i <= level; i++) {
        if (i > tm->alert_clock[kind].level || now < tm->alert_clock[kind].since[i])
            tm->alert_clock[kind].since[i] = now;
    }
    tm->alert_clock[kind].level = level;
    if (level < visible_from) return NULL;

    int i = tm->nalerts++;
    while (i > 0 && tm->alerts[i - 1].nv < level) {
        tm->alerts[i] = tm->alerts[i - 1];
        i--;
    }
    AlertItem *item = &tm->alerts[i];
    item->nv = level;
    item->kind = (int)kind;
    item->since = tm->t - (now - tm->alert_clock[kind].since[level]);
    return item;
}

/* Zero in a limit table disables that tier, as for temperature warnings. */
static int upper_alert(Telemetry *tm, AlertKind kind, const char *name, double reading,
                       const char *unit, const int limits[4], int visible_from) {
    int level = 0;
    for (int i = 1; i <= 3; i++)
        if (limits[i] && reading >= limits[i]) level = i;
    AlertItem *item = active_alert(tm, kind, level, visible_from);
    if (item) {
        snprintf(item->text, sizeof(item->text), "%s %.0f%s", name, reading, unit);
        snprintf(item->limit, sizeof(item->limit), ">= %d%s", limits[level], unit);
    }
    return level;
}

void data_evaluate_alerts(Telemetry *tm) {
    AlertItem previous[MAX_ALERTS] = {0};
    for (int i = 0; i < tm->nalerts; ++i) previous[tm->alerts[i].kind] = tm->alerts[i];
    tm->nalerts = 0;
    double ram_pct = tm->ram_tot_kb > 0 ? 100 * tm->ram_used_kb / tm->ram_tot_kb : 0;
    double vram_pct = tm->vram_tot_mib > 0 ? 100 * tm->vram_mib / tm->vram_tot_mib : 0;
    int temp = upper_alert(tm, ALERT_CPU_TEMP, "CPU", tm->cpu_temp, "°C", (int[]){0, 0, 85, CPU_CRIT_C}, 2);
    int load = upper_alert(tm, ALERT_CPU_LOAD, "CPU load", tm->cpu_uso, "%", (int[]){0, 95, 0, 0}, 1);
    int cpu_stall = upper_alert(tm, ALERT_CPU_STALL, "PC waiting on CPU", tm->cpu_psi, "%", (int[]){0, 50, 75, 90}, 1);
    tm->nv_cpu = temp > load ? temp : load;
    if (cpu_stall > tm->nv_cpu) tm->nv_cpu = cpu_stall;
    tm->nv_gpu = upper_alert(tm, ALERT_GPU_TEMP, "GPU", tm->gpu_temp, "°C", (int[]){0, 0, 80, GPU_CRIT_C}, 2);
    tm->nv_vram = upper_alert(tm, ALERT_VRAM, "VRAM", vram_pct, "%", (int[]){0, 85, 88, 94}, 2);
    tm->nv_ram = upper_alert(tm, ALERT_RAM, "RAM", ram_pct, "%", (int[]){0, 82, 88, 94}, 1);

    AlertItem *item = active_alert(tm, ALERT_SWAP_FILE, tm->swap_file_kb > 0, 1);
    if (item) {
        if (tm->swap_file_kb < 1024)
            snprintf(item->text, sizeof(item->text), "Swap file %.0f KiB", tm->swap_file_kb);
        else
            snprintf(item->text, sizeof(item->text), "Swap file %.1f MiB", tm->swap_file_kb / 1024);
        snprintf(item->limit, sizeof(item->limit), "> 0 KiB");
    }

    tm->nv_net = (tm->net_ping < 0) ? 3 : (tm->net_loss >= 5 || tm->net_ping >= 150) ? 2 :
                 (tm->net_loss >= 1 || tm->net_ping >= 90) ? 1 : 0;
    item = active_alert(tm, ALERT_NETWORK, tm->nv_net, 2);
    if (item) {
        if (tm->net_ping < 0) {
            snprintf(item->text, sizeof(item->text), "Internet offline");
            snprintf(item->limit, sizeof(item->limit), "No ping reply");
        } else {
            if (tm->net_loss >= 5)
                snprintf(item->text, sizeof(item->text), "Packet loss %.1f%%", tm->net_loss);
            else
                snprintf(item->text, sizeof(item->text), "High ping %.0f ms", tm->net_ping);
            snprintf(item->limit, sizeof(item->limit), "150 ms or 5%% loss");
        }
    }

    tm->nv_hs = (!tm->hs_ok || tm->hs_charging) ? 0 : tm->hs_pct <= 5 ? 3 : tm->hs_pct <= 10 ? 2 : tm->hs_pct <= 20 ? 1 : 0;
    item = active_alert(tm, ALERT_BATTERY, tm->nv_hs, 2);
    if (item) {
        snprintf(item->text, sizeof(item->text), "%s battery %d%%", tm->hs_name[0] == 'H' ? "Headset" : "Device", tm->hs_pct);
        snprintf(item->limit, sizeof(item->limit), "<= %d%%", tm->nv_hs == 3 ? 5 : 10);
    }

    /* Storage. A disk whose queue is never empty for 5 s is saturated (the "100 %" of a disk:
       busy share, not speed; a cheap SSD can sit there at 20 MB/s). Saturated with requests
       taking 100 ms or more means every program that touches that disk stalls. */
    int disk_nv = 0, busiest = -1;
    for (int i = 0; i < tm->ndisks; i++) {
        DiskItem *d = &tm->disks[i];
        d->io_nv = d->busy_avg >= 98 ? (d->wait_ms >= 100 ? 3 : 2) : d->busy_avg >= 90 ? 1 : 0;
        if (busiest < 0 || d->io_nv > tm->disks[busiest].io_nv ||
            (d->io_nv == tm->disks[busiest].io_nv && d->busy_avg > tm->disks[busiest].busy_avg)) busiest = i;
        if (d->io_nv > disk_nv) disk_nv = d->io_nv;
    }
    tm->io_disk = busiest;
    item = active_alert(tm, ALERT_DISK_BUSY, disk_nv, 1);
    if (item) {
        const DiskItem *d = &tm->disks[busiest];
        /* Reading first: the rail badge cuts long lines from the right */
        if (d->wait_ms >= 10)
            snprintf(item->text, sizeof(item->text), "Disk %.0f%% busy · %.0f ms · %.40s", d->busy_avg, d->wait_ms, d->name);
        else
            snprintf(item->text, sizeof(item->text), "Disk %.0f%% busy · %.40s", d->busy_avg, d->name);
        snprintf(item->limit, sizeof(item->limit), disk_nv == 3 ? ">= 98%% busy + 100 ms wait" : disk_nv == 2 ? ">= 98%% busy" : ">= 90%% busy");
    }
    int mem_stall = upper_alert(tm, ALERT_RAM_STALL, "PC waiting on memory", tm->ram_psi_full, "%", (int[]){0, 5, 15, 30}, 1);
    if (mem_stall > tm->nv_ram) tm->nv_ram = mem_stall;
    int stall = upper_alert(tm, ALERT_IO_STALL, "PC waiting on disk", tm->io_psi, "%", (int[]){0, 10, 25, 50}, 1);
    tm->nv_io = disk_nv > stall ? disk_nv : stall;

    tm->nv_pot = upper_alert(tm, ALERT_POWER, "Power", tm->pot_tot, " W",
                             (int[]){0, 0, tm->power_limit, 0}, 2);
    for (int kind = 0; kind < MAX_ALERTS; ++kind) {
        const AlertItem *current = NULL;
        for (int i = 0; i < tm->nalerts; ++i)
            if (tm->alerts[i].kind == kind) current = &tm->alerts[i];
        int level = current ? current->nv : 0;
        if (level == previous[kind].nv) continue;
        if (tm->nevents < MAX_EVENTS) tm->nevents++;
        memmove(tm->events + 1, tm->events, (tm->nevents - 1) * sizeof(AlertItem));
        tm->events[0] = current ? *current : previous[kind];
        tm->events[0].nv = level;
        tm->events[0].since = tm->t;
    }
    tm->worst_nv = tm->nalerts ? tm->alerts[0].nv : 0;
}

/* Synthetic samples exercise the same alert evaluation as the live monitor. */
#include "../monitor/data.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static void sample(Telemetry *tm, double t) {
    tm->t = t;
    data_evaluate_alerts(tm);
    for (int i = 1; i < tm->nalerts; i++)
        assert(tm->alerts[i - 1].nv >= tm->alerts[i].nv);
    assert(tm->worst_nv == (tm->nalerts ? tm->alerts[0].nv : 0));
}

static const AlertItem *find(const Telemetry *tm, const char *prefix) {
    for (int i = 0; i < tm->nalerts; i++)
        if (strncmp(tm->alerts[i].text, prefix, strlen(prefix)) == 0)
            return &tm->alerts[i];
    return NULL;
}

int main(void) {
    Telemetry tm = {0};
    tm.ram_tot_kb = 100;
    tm.cpu_temp = tm.gpu_temp = NAN;
    tm.ram_used_kb = 81.9;
    tm.ram_swap_kb = 4096; /* aggregate swap alone must not raise a file alert */
    sample(&tm, 100);
    assert(tm.nalerts == 0);

    tm.ram_used_kb = 82;
    sample(&tm, 105);
    assert(tm.nalerts == 1 && tm.alerts[0].nv == 1);
    assert(strcmp(tm.alerts[0].limit, ">= 82%") == 0);
    tm.ram_used_kb = 88;
    sample(&tm, 110);
    assert(tm.alerts[0].since == 110 && tm.alerts[0].nv == 2);
    tm.ram_used_kb = 94;
    tm.swap_file_kb = 4;
    tm.cpu_temp = 85;
    tm.cpu_uso = 95;
    tm.gpu_temp = 86;
    tm.vram_mib = 94;
    tm.vram_tot_mib = 100;
    tm.hs_ok = true;
    tm.hs_pct = 5;
    tm.net_ping = -1;
    sample(&tm, 120);
    assert(tm.nalerts == 8);
    assert(strcmp(tm.alerts[0].text, "GPU 86°C") == 0);
    const AlertItem *ram = find(&tm, "RAM");
    assert(ram && ram->nv == 3 && ram->since == 120);
    assert(find(&tm, "Swap file 4 KiB") && find(&tm, "Internet offline"));

    tm.cpu_temp = 84;
    tm.cpu_uso = 94.9;
    tm.gpu_temp = 79;
    tm.vram_mib = 84;
    tm.hs_charging = true;
    tm.net_ping = 12;
    tm.net_loss = 7;
    tm.ram_used_kb = 90;
    sample(&tm, 130);
    assert(tm.nalerts == 3);
    assert(find(&tm, "Packet loss"));
    ram = find(&tm, "RAM");
    assert(ram && ram->nv == 2 && ram->since == 110);
    assert(find(&tm, "Swap file")->since == 120);

    tm.net_loss = 0;
    tm.swap_file_kb = 0;
    tm.ram_used_kb = 81;
    sample(&tm, 140);
    assert(tm.nalerts == 0);
    tm.swap_file_kb = 1024;
    tm.sample_mono = 15;
    sample(&tm, 150);
    assert(tm.nalerts == 1 && find(&tm, "Swap file 1.0 MiB")->since == 150);
    tm.sample_mono = 20;
    sample(&tm, 130); /* a wall-clock step cannot change elapsed duration */
    assert(tm.t - tm.alerts[0].since == 5);
    tm.swap_file_kb = NAN;
    sample(&tm, 135);
    assert(tm.nalerts == 0);

    /* Storage: busy share over 5 s, request time, and the whole PC waiting on disk */
    tm.ndisks = 2;
    snprintf(tm.disks[0].name, sizeof(tm.disks[0].name), "System /");
    snprintf(tm.disks[1].name, sizeof(tm.disks[1].name), "Data");
    tm.disks[0].busy_avg = 89.9;
    sample(&tm, 140);
    assert(tm.nalerts == 0 && tm.nv_io == 0 && tm.disks[0].io_nv == 0);
    tm.disks[0].busy_avg = 90;
    sample(&tm, 141);
    assert(tm.nalerts == 1 && tm.nv_io == 1 && tm.disks[0].io_nv == 1 && tm.io_disk == 0);
    assert(strcmp(tm.alerts[0].text, "Disk 90% busy · System /") == 0);
    tm.disks[1].busy_avg = 100;
    tm.disks[1].wait_ms = 99;
    sample(&tm, 142);
    assert(tm.nalerts == 1 && tm.alerts[0].nv == 2 && tm.io_disk == 1 && tm.disks[0].io_nv == 1);
    assert(strcmp(tm.alerts[0].text, "Disk 100% busy · 99 ms · Data") == 0);
    tm.disks[1].wait_ms = 633;
    tm.io_psi = 41;
    sample(&tm, 143);
    assert(tm.nalerts == 2 && tm.alerts[0].nv == 3 && tm.nv_io == 3);
    assert(strcmp(tm.alerts[0].limit, ">= 98% busy + 100 ms wait") == 0);
    assert(find(&tm, "PC waiting on disk 41%")->nv == 2);
    tm.disks[0].busy_avg = tm.disks[1].busy_avg = 3;
    tm.io_psi = 9.9;
    sample(&tm, 150);
    assert(tm.nalerts == 0 && tm.nv_io == 0);
    tm.io_psi = 50;
    sample(&tm, 151);
    assert(tm.nalerts == 1 && tm.alerts[0].nv == 3 && tm.nv_io == 3);
    tm.io_psi = 0;
    tm.ndisks = 0;
    sample(&tm, 152);
    assert(tm.nalerts == 0 && tm.io_disk == -1);

    /* Memory and CPU starvation (PSI) */
    tm.ram_psi_full = 4.9;
    tm.cpu_psi = 49.9;
    sample(&tm, 160);
    assert(tm.nalerts == 0 && tm.nv_ram == 0 && tm.nv_cpu == 0);
    tm.ram_psi_full = 5;
    tm.cpu_psi = 50;
    sample(&tm, 161);
    assert(tm.nalerts == 2 && tm.nv_ram == 1 && tm.nv_cpu == 1);
    assert(find(&tm, "PC waiting on memory 5%")->kind == ALERT_RAM_STALL);
    assert(find(&tm, "PC waiting on CPU 50%")->kind == ALERT_CPU_STALL);
    tm.ram_psi_full = 30;
    tm.cpu_psi = 90;
    sample(&tm, 162);
    assert(tm.nalerts == 2 && tm.nv_ram == 3 && tm.nv_cpu == 3 && tm.worst_nv == 3);
    tm.ram_psi_full = 0;
    tm.cpu_psi = 0;
    sample(&tm, 163);
    assert(tm.nalerts == 0 && tm.nv_ram == 0 && tm.nv_cpu == 0);
    tm.power_limit = 100;
    tm.pot_tot = 101;
    sample(&tm, 164);
    assert(tm.nv_pot == 2 && tm.events[0].kind == ALERT_POWER);
    sample(&tm, 165);
    assert(tm.events[0].since == 164);
    tm.pot_tot = 95;
    sample(&tm, 166);
    assert(!tm.nalerts && tm.events[0].nv == 0 && tm.events[0].since == 166);
    puts("Alert ordering, limits, elapsed times and recovery passed");
}

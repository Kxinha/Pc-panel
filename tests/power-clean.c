#define _GNU_SOURCE
#include "../monitor/power.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void put(const char *path, const char *s) {
    FILE *f = fopen(path, "w");
    assert(f);
    assert(fputs(s, f) >= 0);
    assert(!fclose(f));
}

static off_t size(const char *path) {
    struct stat st;
    assert(!stat(path, &st));
    return st.st_size;
}

int main(void) {
    char tmp[] = "/tmp/pc-panel-test-XXXXXX";
    assert(mkdtemp(tmp) && !chdir(tmp));
    assert(!system("mkdir -p power_supply/BAT0 hwmon/hwmon0 powercap/intel-rapl:1 pc-panel"));
    PowerReader reader = {0};
    PowerReadings p;
    power_read(&reader, ".", 1, &p);
    assert(!p.count && isnan(p.watts));
    power_select(&p, 33, 33, true);
    assert(p.watts == 33 && p.scope == POWER_COMPONENTS);
    power_read(&reader, ".", 1, &p);
    power_select(&p, NAN, 102, false);
    assert(p.scope == POWER_MISSING && isnan(p.watts));
    power_select(&p, 51, NAN, false);
    assert(p.scope == POWER_MISSING && isnan(p.watts));
    put("power_supply/BAT0/type", "Battery");
    put("power_supply/BAT0/status", "Discharging");
    put("power_supply/BAT0/current_now", "-2000000");
    put("power_supply/BAT0/voltage_now", "12000000");
    put("hwmon/hwmon0/name", "board");
    put("hwmon/hwmon0/in0_input", "1234");
    put("hwmon/hwmon0/in0_label", "Vcore");
    put("hwmon/hwmon0/in1_input", "12x");
    put("hwmon/hwmon0/power1_average", "2500000");
    put("hwmon/hwmon0/power1_input", "3500000");
    put("powercap/intel-rapl:1/name", "psys");
    put("powercap/intel-rapl:1/energy_uj", "50000");
    power_read(&reader, ".", 2, &p);
    power_select(&p, 20, 10, false);
    assert(p.watts == 24 && p.count == 5);
    assert(p.meters[3].value == 1.234 && p.meters[4].value == 3.5);
    put("powercap/intel-rapl:1/energy_uj", "70050000");
    power_read(&reader, ".", 4, &p);
    assert(p.watts == 35 && p.count == 6);
    put("power_supply/BAT0/status", "Charging");
    put("powercap/intel-rapl:1/energy_uj", "0");
    power_read(&reader, ".", 5, &p);
    assert(isnan(p.watts));
    power_select(&p, 20, 10, false);
    assert(p.watts == 30 && p.scope == POWER_COMPONENTS);
    put("hwmon/hwmon0/power1_label", "System Power");
    power_read(&reader, ".", 6, &p);
    assert(p.watts == 3.5);
    assert(p.scope == POWER_PLATFORM);
    power_select(&p, 30, 40, false);
    assert(p.watts == 3.5); /* never add components to a platform meter */
    put("hwmon/hwmon0/name", "corsairpsu");
    put("hwmon/hwmon0/power1_label", "power total");
    put("hwmon/hwmon0/power1_input", "180000000");
    power_read(&reader, ".", 7, &p);
    assert(p.scope == POWER_PSU && p.watts == 180);

    /* Ryzen 9800X3D + NVML. hwmon input in mW on this desktop iGPU. */
    assert(!system("mkdir -p hwmon/hwmon0/device"));
    put("hwmon/hwmon0/name", "amdgpu");
    put("hwmon/hwmon0/device/device", "0x13c0");
    put("hwmon/hwmon0/power1_label", "PPT");
    put("hwmon/hwmon0/power1_input", "51000");
    power_read(&reader, ".", 8, &p);
    assert(p.cpu_w == 51 && !p.shared_package && isnan(p.drm_w));
    assert(p.meters[3].value == 51 && p.meters[3].unit == 'W');
    power_select(&p, p.cpu_w, 82, false);
    assert(p.watts == 133 && p.scope == POWER_COMPONENTS);

    /* The integrated GPU is part of package power. */
    strcpy(reader.drm_hwmon, "hwmon0");
    put("hwmon/hwmon0/power1_input", "51000000");
    power_read(&reader, ".", 9, &p);
    assert(p.cpu_w == 51 && p.shared_package && isnan(p.drm_w));
    power_select(&p, p.cpu_w, p.drm_w, p.shared_package);
    assert(p.watts == 51);

    /* A discrete AMD card must keep standard microwatt units. */
    put("hwmon/hwmon0/device/device", "0x744c");
    put("hwmon/hwmon0/power1_input", "51000");
    power_read(&reader, ".", 10, &p);
    assert(isnan(p.cpu_w) && !p.shared_package && fabs(p.drm_w - .051) < .00001);

    /* Package zone numbers need not start at zero. */
    assert(!system("mkdir -p powercap/intel-rapl:3 powercap/intel-rapl:3:0 powercap/other:0"));
    put("powercap/intel-rapl:3/name", "package-0");
    put("powercap/intel-rapl:3:0/name", "core");
    put("powercap/intel-rapl:3/energy_uj", "1000000");
    put("powercap/intel-rapl:3:0/energy_uj", "500000");
    put("powercap/other:0/name", "package-0");
    put("powercap/other:0/energy_uj", "1000000");
    power_read(&reader, ".", 11, &p);
    assert(isnan(p.cpu_w));
    put("powercap/intel-rapl:3/energy_uj", "81000000");
    put("powercap/intel-rapl:3:0/energy_uj", "30500000");
    put("powercap/other:0/energy_uj", "81000000");
    power_read(&reader, ".", 13, &p);
    assert(p.cpu_w == 40);
    power_select(&p, p.cpu_w, 42, false);
    assert(p.watts == 82);
    assert(!setenv("XDG_RUNTIME_DIR",tmp,1) && !setenv("XDG_CACHE_HOME",tmp,1));
    put("pc-panel/monitor.log", "message");
    put("pc-panel/monitor.log.admin", "old");
    put("pc-panel/update-check", "");
    put("pc-panel/monitor.conf", "keep");
    put("pc-panel/alerts", "keep");
    assert(clean_panel_files());
    assert(!size("pc-panel/monitor.log") && !size("pc-panel/monitor.log.admin"));
    assert(access("pc-panel/update-check",F_OK) && size("pc-panel/alerts")==4);
    assert(!unlink("pc-panel/monitor.log"));
    assert(!symlink("monitor.conf","pc-panel/monitor.log"));
    assert(!clean_panel_files() && size("pc-panel/monitor.conf")==4);
    assert(!unlink("pc-panel/monitor.log"));
    assert(!link("pc-panel/monitor.conf","pc-panel/monitor.log"));
    assert(!clean_panel_files() && size("pc-panel/monitor.conf")==4);
    assert(!system("rm -rf pc-panel hwmon powercap power_supply"));
    assert(!chdir("/") && !rmdir(tmp));
    puts("Sensor units, totals, missing readings and private cleanup passed");
}

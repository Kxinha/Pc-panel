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
    assert(p.watts == 33 && strstr(p.source, "Partial"));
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
    assert(p.watts == 30 && strstr(p.source,"Partial"));
    put("hwmon/hwmon0/power1_label", "System Power");
    power_read(&reader, ".", 6, &p);
    assert(p.watts == 3.5);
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

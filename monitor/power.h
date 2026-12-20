#ifndef PC_PANEL_POWER_H
#define PC_PANEL_POWER_H
#include "data.h"

typedef struct {
    double last_t, energy;
    char zone[64];
} EnergyCounter;

typedef struct {
    char drm_hwmon[32];  /* selected DRM device, empty for NVML */
    EnergyCounter zones[32];
    int count;
} PowerReader;

void power_read(PowerReader *reader, const char *sys_class, double now, PowerReadings *out);
void power_select(PowerReadings *out, double cpu, double gpu, bool shared);
#endif

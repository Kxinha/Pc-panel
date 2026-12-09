/* Lean readings for the tray icon while the monitor window is closed: only what can freeze
   the desktop (CPU, RAM and memory stalls, disks and storage stalls, GPU heat, VRAM). */
#ifndef PC_PANEL_WATCH_H
#define PC_PANEL_WATCH_H

#include <stdbool.h>
#include "../monitor/data.h"

/* Seconds between readings. Each reading costs about 40 microseconds of CPU. */
#define WATCH_PERIOD_S 2

void watch_init(void);
/* Fills tm with fresh readings and evaluates the alerts (the same rules as the window) */
void watch_sample(Telemetry *tm, double now);
/* Forget deltas and windows, after the monitor window ran in our place */
void watch_reset(void);

/* NVIDIA has no cheap kernel counters. NVML costs ~22 MiB for as long as it is loaded, so the
   tray loads it in a short lived child instead: ~8 ms every NVML_SLOW_S (NVML_FAST_S while VRAM
   or the GPU is near a limit). Returns the read end of a pipe, -1 if there is nothing to ask. */
#define NVML_SLOW_S 20
#define NVML_FAST_S 5
bool watch_has_nvidia(void);
void watch_clear_nvidia(void);
int watch_nvml_probe_start(void);
/* Reads the child's answer and reaps it; returns the seconds until the next probe. Called
   with no answer yet (a hung driver call), it kills the child instead. */
int watch_nvml_probe_finish(int fd);

#endif

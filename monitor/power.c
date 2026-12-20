#define _GNU_SOURCE
#include "power.h"
#include <dirent.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Called only from the slow reader. A failed or removed channel disappears
   from the next snapshot. Values from different rails are never added. */
static bool attr(const char *base, const char *key, char *buf, size_t len) {
    char path[512];
    if (snprintf(path, sizeof path, "%s/%s", base, key) >= (int)sizeof path) return false;
    FILE *f = fopen(path, "re");
    if (!f) return false;
    bool ok = fgets(buf, len, f) != NULL;
    fclose(f);
    if (ok) buf[strcspn(buf, "\r\n")] = 0;
    return ok && *buf;
}

static double number(const char *base, const char *key) {
    char buf[64], *end;
    if (!attr(base, key, buf, sizeof buf)) return NAN;
    errno = 0;
    long long n = strtoll(buf, &end, 10);
    return errno || end == buf || *end ? NAN : (double)n;
}

static void add(PowerReadings *out, const char *dev, const char *label, double v, char unit) {
    if (!isfinite(v) || out->count >= MAX_METERS) return;
    Meter *m = &out->meters[out->count++];
    snprintf(m->name, sizeof m->name, "%.28s %.32s", dev, label);
    m->value = v;
    m->unit = unit;
}

static void select_meter(PowerReadings *out, double w, const char *name) {
    if (!isfinite(w) || w < 0) return;
    out->watts = w;
    snprintf(out->source, sizeof out->source, "%.63s", name);
}

static void supply(const char *base, const char *dev, PowerReadings *out) {
    char type[32], status[32] = "", scope[32];
    if (!attr(base, "type", type, sizeof type)) return;
    bool device = attr(base, "scope", scope, sizeof scope) && !strcmp(scope, "Device");
    attr(base, "status", status, sizeof status);
    double v = number(base, "voltage_now") / 1e6, a = number(base, "current_now") / 1e6;
    double w = fabs(number(base, "power_now")) / 1e6;
    if (!isfinite(w)) w = fabs(a * v);
    add(out, dev, type, v, 'V');
    add(out, dev, type, a, 'A');
    add(out, dev, *status ? status : type, w, 'W');
    if (!device && !strcmp(type, "Battery") && !strcmp(status, "Discharging") && !isfinite(out->watts)) {
        char name[64];
        snprintf(name, sizeof name, "%.30s discharge", dev);
        select_meter(out, w, name);
    }
}

static void hwmon(const char *base, const char *dev, PowerReadings *out) {
    char name[40], chip[32];
    if (!attr(base, "name", chip, sizeof chip)) return;
    snprintf(name, sizeof name, "%.18s %.8s", chip, dev);
    DIR *d = opendir(base);
    if (!d) return;
    struct dirent *e;
    while ((e = readdir(d))) {
        char key[32], label[48], channel[24], suffix[32];
        unsigned n;
        bool volts = sscanf(e->d_name, "in%u_%31s", &n, suffix) == 2;
        if (!volts && sscanf(e->d_name, "power%u_%31s", &n, suffix) != 2) continue;
        snprintf(channel, sizeof channel, "%s%u", volts ? "in" : "power", n);
        double v;
        if (!strcmp(suffix, "input")) v = number(base, e->d_name);
        else if (!volts && !strcmp(suffix, "average")) {
            snprintf(key, sizeof key, "%s_input", channel);
            if (isfinite(number(base, key))) continue;
            v = number(base, e->d_name);
        } else continue;
        if (!isfinite(v)) continue;
        snprintf(key, sizeof key, "%s_label", channel);
        if (!attr(base, key, label, sizeof label)) strcpy(label, channel);
        v /= volts ? 1000.0 : 1e6;
        add(out, name, label, v, volts ? 'V' : 'W');
        if (!volts && (!strcasecmp(label, "system power") || !strcasecmp(label, "psys") ||
                       !strcasecmp(label, "total system power"))) {
            char src[64];
            snprintf(src, sizeof src, "%.18s %.30s", chip, label);
            select_meter(out, v, src);
        }
    }
    closedir(d);
}

static void rapl(PowerReader *r, const char *base, const char *dev, double now, PowerReadings *out) {
    char label[48];
    double energy = number(base, "energy_uj");
    if (!isfinite(energy) || energy < 0 || !attr(base, "name", label, sizeof label)) return;
    int i = 0;
    while (i < r->count && strcmp(dev, r->zones[i].zone)) i++;
    if (i == 32 || strlen(dev) >= sizeof r->zones[i].zone) return;
    EnergyCounter *c = &r->zones[i];
    if (i == r->count) {
        r->count++;
        strcpy(c->zone, dev);
    } else if (now > c->last_t && now - c->last_t < 10 && energy > c->energy) {
        double w = (energy - c->energy) / 1e6 / (now - c->last_t);
        add(out, dev, label, w, 'W');
        if (!strcasecmp(label, "psys")) select_meter(out, w, "RAPL platform");
    }
    c->energy = energy;
    c->last_t = now;
}

static int by_name(const void *a, const void *b) {
    const Meter *x = a, *y = b;
    int d = strcmp(x->name, y->name);
    return d ? d : x->unit - y->unit;
}

void power_read(PowerReader *r, const char *root, double now, PowerReadings *out) {
    *out = (PowerReadings){.watts = NAN};
    const char *classes[] = {"power_supply", "hwmon", "powercap"};
    for (int i = 0; i < 3; i++) {
        char path[256], base[512];
        snprintf(path, sizeof path, "%s/%s", root, classes[i]);
        DIR *d = opendir(path);
        if (!d) continue;
        struct dirent *e;
        while ((e = readdir(d))) {
            if (*e->d_name == '.') continue;
            snprintf(base, sizeof base, "%s/%s", path, e->d_name);
            if (i == 0) supply(base, e->d_name, out);
            if (i == 1) hwmon(base, e->d_name, out);
            if (i == 2) rapl(r, base, e->d_name, now, out);
        }
        closedir(d);
    }
    qsort(out->meters, out->count, sizeof(Meter), by_name);
}

void power_select(PowerReadings *out, double cpu, double gpu, bool shared) {
    if (isfinite(out->watts)) return;
    if (isfinite(cpu) && isfinite(gpu) && !shared)
        select_meter(out, cpu + gpu, "Partial CPU + GPU");
    else if (isfinite(cpu)) select_meter(out, cpu, "Partial package");
    else if (isfinite(gpu)) select_meter(out, gpu, "Partial GPU");
    else strcpy(out->source, "No system meter");
}

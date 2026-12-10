/* The Fans submenu of the PC Panel tray icon.
 *
 *   Fans
 *     Board fan 2 · 1518 rpm · Balanced curve   ▸ Automatic / Quiet / Balanced / Cool curve,
 *     NVIDIA card fans · Maximum                ▸   Fixed 30 / 50 / 70 %, Maximum
 *     All fans                                  ▸ the same choices for every fan at once
 *     Turn fan control off (admin password)
 *
 * Before fan control is enabled there is a single "Enable fan control" item: pkexec runs
 * pc-panel-fand --install, which installs the root service. After that a choice is one line in
 * /var/lib/pc-panel/fans.conf (a file the user owns) and needs no password. What the service
 * found and did is read from /run/pc-panel-fans/status when the menu opens.
 *
 * MIT license.
 */
#define _GNU_SOURCE
#include "fans.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define CONF "/var/lib/pc-panel/fans.conf"
#define STATUS "/run/pc-panel-fans/status"
#define UNIT "/etc/systemd/system/pc-panel-fand.service"
#define ROOT_COPY "/usr/local/sbin/pc-panel-fand"
#define MAX_FC 24

enum {
    F_ROOT = FAN_ID_BASE, F_ENABLE, F_INFO, F_INFO2, F_UPDATE, F_OFF, F_SEP1, F_SEP2, F_NONE,
    F_ALL = FAN_ID_BASE + 20,   /* + 1..8 choices */
    F_CH = FAN_ID_BASE + 100    /* + i*20, + 1..8 choices, + 9 note, + 10 custom */
};

static const struct { const char *label, *mode; char cap; } CHOICES[9] = {
    {NULL, NULL, 0},
    {"Automatic (board, notebook or driver)", "auto", 'a'},
    {"Quiet curve", "curve:quiet", 'c'},
    {"Balanced curve", "curve:balanced", 'c'},
    {"Cool curve", "curve:cool", 'c'},
    {"Fixed 30 %", "fixed:30", 'f'},
    {"Fixed 50 %", "fixed:50", 'f'},
    {"Fixed 70 %", "fixed:70", 'f'},
    {"Maximum", "max", 'm'},
};

typedef struct {
    char id[48], caps[8], label[64], mode[96], rpm_path[256], note[96];
    int pct;
    char menu[200], custom[128], notel[128];
} FChan;

static FChan fc[MAX_FC];
static int nfc;
static int have_status, have_unit;
static char svc_version[32], my_version[32];
static char fand_path[PATH_MAX];
static int admin_busy;
static char root_label[48], update_label[96];
static char last_sig[4096];

void (*fans_run_admin)(const char *const *argv, const char *what);

void fans_init(const char *self_dir, const char *version)
{
    snprintf(my_version, sizeof my_version, "%s", version);
    char p[PATH_MAX + 32];
    snprintf(p, sizeof p, "%s/../lib/pc-panel/pc-panel-fand", self_dir);
    if (!realpath(p, fand_path)) fand_path[0] = 0;
    fans_refresh();
}

static const char *mode_name(const char *m)
{
    for (int k = 1; k <= 8; k++)
        if (!strcmp(m, CHOICES[k].mode)) return k == 1 ? "Automatic" : CHOICES[k].label;
    return m;
}

int fans_refresh(void)
{
    have_unit = access(UNIT, F_OK) == 0;
    FILE *f = fopen(STATUS, "r");
    have_status = f != NULL;
    nfc = 0;
    svc_version[0] = 0;
    char line[1024];
    while (f && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\n")] = 0;
        if (!strncmp(line, "version=", 8)) snprintf(svc_version, sizeof svc_version, "%s", line + 8);
        if (strncmp(line, "ch\t", 3) || nfc >= MAX_FC) continue;
        char *fld[8] = {0};
        int n = 0;
        for (char *s = line + 3, *t; n < 7 && s; s = t) {
            t = strchr(s, '\t');
            if (t) *t++ = 0;
            fld[n++] = s;
        }
        if (n < 7) continue;
        FChan *c = &fc[nfc++];
        snprintf(c->id, sizeof c->id, "%s", fld[0]);
        snprintf(c->caps, sizeof c->caps, "%s", fld[1]);
        snprintf(c->label, sizeof c->label, "%s", fld[2]);
        snprintf(c->mode, sizeof c->mode, "%s", fld[3]);
        c->pct = atoi(fld[4]);
        snprintf(c->rpm_path, sizeof c->rpm_path, "%s", strcmp(fld[5], "-") ? fld[5] : "");
        snprintf(c->note, sizeof c->note, "%s", strcmp(fld[6], "-") ? fld[6] : "");
    }
    if (f) fclose(f);
    /* labels with live numbers: read only now, when the menu opens */
    int problems = 0;
    for (int i = 0; i < nfc; i++) {
        FChan *c = &fc[i];
        char rpm[32] = "", pct[24] = "";
        if (c->rpm_path[0]) {
            FILE *r = fopen(c->rpm_path, "r");
            int v = -1;
            if (r) { if (fscanf(r, "%d", &v) != 1) v = -1; fclose(r); }
            if (v == 0) snprintf(rpm, sizeof rpm, " · stopped");
            else if (v > 0) snprintf(rpm, sizeof rpm, " · %d rpm", v);
        }
        if (!strncmp(c->mode, "curve:", 6) && c->pct >= 0) snprintf(pct, sizeof pct, " (%d %%)", c->pct);
        snprintf(c->menu, sizeof c->menu, "%s%s · %s%s%s", c->label, rpm, mode_name(c->mode), pct, c->note[0] ? " ⚠" : "");
        snprintf(c->custom, sizeof c->custom, "Now: %s (set by hand in fans.conf)", c->mode);
        snprintf(c->notel, sizeof c->notel, "⚠ %s", c->note);
        problems += c->note[0] != 0;
    }
    if (problems) snprintf(root_label, sizeof root_label, "Fans (%d problem%s)", problems, problems > 1 ? "s" : "");
    else snprintf(root_label, sizeof root_label, "Fans");
    snprintf(update_label, sizeof update_label, "Update fan control %s → %s (admin password)", svc_version, my_version);

    /* tells the caller whether the menu would look different */
    char sig[4096];
    int o = snprintf(sig, sizeof sig, "%d%d%d%s%s|", have_unit, have_status, admin_busy, svc_version, root_label);
    for (int i = 0; i < nfc && o > 0 && (size_t)o < sizeof sig; i++)
        o += snprintf(sig + o, sizeof sig - (size_t)o, "%s|", fc[i].menu);
    int changed = strcmp(sig, last_sig) != 0;
    if (changed) snprintf(last_sig, sizeof last_sig, "%s", sig);
    return changed;
}

static int has_cap(const FChan *c, char cap)
{
    return strchr(c->caps, cap) != NULL;
}

int fans_children(int id, int *out, int max)
{
    int n = 0;
#define ADD(x) do { if (n < max) out[n++] = (x); } while (0)
    if (id == F_ROOT) {
        if (admin_busy) { ADD(F_INFO); return n; }
        if (!have_status) {
            if (have_unit) { ADD(F_INFO); ADD(F_UPDATE); ADD(F_SEP1); ADD(F_OFF); }
            else { ADD(F_ENABLE); ADD(F_INFO2); }
            return n;
        }
        for (int i = 0; i < nfc; i++) ADD(F_CH + i * 20);
        if (!nfc) ADD(F_NONE);
        if (nfc > 1) { ADD(F_SEP1); ADD(F_ALL); }
        ADD(F_SEP2);
        if (strcmp(svc_version, my_version)) ADD(F_UPDATE);
        ADD(F_OFF);
    } else if (id == F_ALL) {
        for (int k = 1; k <= 8; k++) ADD(F_ALL + k);
    } else if (id >= F_CH && id < F_CH + MAX_FC * 20 && (id - F_CH) % 20 == 0) {
        FChan *c = &fc[(id - F_CH) / 20];
        if ((id - F_CH) / 20 >= nfc) return 0;
        if (c->note[0]) ADD(id + 9);
        int known = 0;
        for (int k = 1; k <= 8; k++) {
            if (has_cap(c, CHOICES[k].cap)) ADD(id + k);
            known |= !strcmp(c->mode, CHOICES[k].mode);
        }
        if (!known) ADD(id + 10);
    }
#undef ADD
    return n;
}

static int all_same(int k)
{
    int any = 0;
    for (int i = 0; i < nfc; i++) {
        if (!has_cap(&fc[i], CHOICES[k].cap)) continue;
        if (strcmp(fc[i].mode, CHOICES[k].mode)) return 0;
        any = 1;
    }
    return any;
}

int fans_item(int id, FanItem2 *it)
{
    memset(it, 0, sizeof *it);
    it->toggle = -1;
    it->enabled = 1;
    switch (id) {
    case F_ROOT: it->label = root_label; it->icon = "fan"; it->submenu = 1; return 1;
    case F_ENABLE:
        it->label = fand_path[0] ? "Enable fan control (admin password)" : "Fan control is missing from this install";
        it->enabled = fand_path[0] != 0;
        it->icon = "security-high";
        return 1;
    case F_INFO2:
        it->label = "Board, notebook and NVIDIA fans; the password is asked once";
        it->enabled = 0;
        return 1;
    case F_INFO:
        it->label = admin_busy ? "Waiting for the admin password…" : "The fan service is not running";
        it->enabled = 0;
        return 1;
    case F_UPDATE:
        it->label = have_status ? update_label : "Start the fan service again (admin password)";
        it->icon = "system-software-update";
        it->enabled = fand_path[0] != 0;
        return 1;
    case F_OFF: it->label = "Turn fan control off (admin password)"; it->icon = "process-stop"; return 1;
    case F_NONE:
        it->label = "No fan here can be changed by software";
        it->enabled = 0;
        return 1;
    case F_SEP1: case F_SEP2: it->separator = 1; return 1;
    case F_ALL: it->label = "All fans"; it->submenu = 1; return 1;
    }
    if (id > F_ALL && id <= F_ALL + 8) {
        int k = id - F_ALL;
        it->label = CHOICES[k].label;
        it->toggle = all_same(k);
        it->radio = 1;
        return 1;
    }
    if (id >= F_CH && id < F_CH + MAX_FC * 20) {
        int i = (id - F_CH) / 20, k = (id - F_CH) % 20;
        if (i >= nfc) return 0;
        FChan *c = &fc[i];
        if (k == 0) { it->label = c->menu; it->submenu = 1; return 1; }
        if (k == 9) { it->label = c->notel; it->enabled = 0; return 1; }
        if (k == 10) { it->label = c->custom; it->enabled = 0; return 1; }
        if (k >= 1 && k <= 8) {
            it->label = CHOICES[k].label;
            it->radio = 1;
            it->toggle = !strcmp(c->mode, CHOICES[k].mode);
            return 1;
        }
    }
    return 0;
}

/* The choice file is rewritten in place: the folder belongs to root, the file to the user */
static int write_choice(const char *const *ids, int nids, const char *mode)
{
    char old[8192] = "";
    int fd = open(CONF, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd >= 0) {
        ssize_t r = read(fd, old, sizeof old - 1);
        old[r > 0 ? r : 0] = 0;
        close(fd);
    }
    char out[12288];
    size_t o = 0;
    char *save = NULL;
    for (char *l = strtok_r(old, "\n", &save); l; l = strtok_r(NULL, "\n", &save)) {
        char *eq = strchr(l, '=');
        int drop = eq && !strncmp(l, "all=", 4);
        for (int i = 0; eq && i < nids && !drop; i++)
            drop = (size_t)(eq - l) == strlen(ids[i]) && !strncmp(l, ids[i], (size_t)(eq - l));
        if (!drop && o + strlen(l) + 2 < sizeof out) o += (size_t)snprintf(out + o, sizeof out - o, "%s\n", l);
    }
    for (int i = 0; i < nids; i++)
        if (o + 200 < sizeof out) o += (size_t)snprintf(out + o, sizeof out - o, "%s=%s\n", ids[i], mode);
    fd = open(CONF, O_WRONLY | O_TRUNC | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return -errno;
    ssize_t w = write(fd, out, o);
    int e = w == (ssize_t)o ? 0 : -EIO;
    close(fd);
    return e;
}

static void admin(const char *what, const char *arg)
{
    if (!fans_run_admin || admin_busy) return;
    const char *argv[] = {"pkexec", strcmp(arg, "--uninstall") || access(ROOT_COPY, X_OK) ? fand_path : ROOT_COPY,
                          arg, NULL};
    if (!argv[1][0]) return;
    admin_busy = 1;
    fans_run_admin(argv, what);
}

void fans_admin_done(int ok)
{
    (void)ok;
    admin_busy = 0;
    /* the service writes its status a moment after systemctl returns */
    for (int i = 0; i < 20 && access(STATUS, F_OK) != 0 && access(UNIT, F_OK) == 0; i++)
        usleep(50000);
    fans_refresh();
}

int fans_clicked(int id)
{
    if (id == F_ENABLE || id == F_UPDATE) { admin("Enabling fan control", "--install"); return 1; }
    if (id == F_OFF) { admin("Turning fan control off", "--uninstall"); return 1; }
    const char *ids[MAX_FC];
    int n = 0, k = 0;
    if (id > F_ALL && id <= F_ALL + 8) {
        k = id - F_ALL;
        for (int i = 0; i < nfc; i++)
            if (has_cap(&fc[i], CHOICES[k].cap)) ids[n++] = fc[i].id;
    } else if (id >= F_CH && id < F_CH + MAX_FC * 20) {
        int i = (id - F_CH) / 20;
        k = (id - F_CH) % 20;
        if (i >= nfc || k < 1 || k > 8) return 0;
        ids[n++] = fc[i].id;
    }
    if (!n || k < 1 || k > 8) return 0;
    struct stat before;
    if (stat(STATUS, &before) != 0) memset(&before, 0, sizeof before);
    if (write_choice(ids, n, CHOICES[k].mode) < 0) return 0;
    /* the service answers within milliseconds (inotify); wait a little for its new status */
    for (int t = 0; t < 15; t++) {
        struct stat now;
        usleep(20000);
        if (stat(STATUS, &now) == 0 && (now.st_ino != before.st_ino || now.st_mtim.tv_nsec != before.st_mtim.tv_nsec ||
                                        now.st_mtim.tv_sec != before.st_mtim.tv_sec))
            break;
    }
    fans_refresh();
    return 1;
}

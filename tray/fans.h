#ifndef PC_PANEL_TRAY_FANS_H
#define PC_PANEL_TRAY_FANS_H

/* The Fans submenu of the tray. Fan items use menu ids from FAN_ID_BASE up; the service
   (pc-panel-fand, root) is talked to through two files only: the user's choice file and the
   service's status file. Anything that needs root runs pkexec. */
#define FAN_ID_BASE 1000

typedef struct {
    const char *label, *icon;
    int toggle;        /* -1 = none */
    int radio;         /* toggle is a radio button */
    int enabled;
    int separator;
    int submenu;
} FanItem2;

void fans_init(const char *self_dir, const char *version);
/* Reads the status again; returns 1 when the menu changed */
int fans_refresh(void);
/* Children of a menu id (FAN_ID_BASE = the Fans submenu itself), 0 if none */
int fans_children(int id, int *out, int max);
int fans_item(int id, FanItem2 *it);
/* A click on a fan item. Returns 1 if the menu should be sent again. */
int fans_clicked(int id);
/* pkexec ended (status of the child); returns 1 if the menu should be sent again */
void fans_admin_done(int ok);
/* Set by fans.c: run this argument list as root through pkexec */
extern void (*fans_run_admin)(const char *const *argv, const char *what);

#endif

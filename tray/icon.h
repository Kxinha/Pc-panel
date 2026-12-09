/* Tray icon frames: the four static icons (tray/icons.h) plus, while an alert is on, a pulse
   around the edge and a badge that names the part (C, R, V, G, D). Drawn on request into one
   buffer per size, about 20 microseconds for all four sizes; nothing is cached. */
#ifndef PC_PANEL_ICON_H
#define PC_PANEL_ICON_H

int icon_count(void);
int icon_size(int i);
/* ARGB32, network byte order, as the StatusNotifierItem spec asks. level 0..3; badge is
   one of "CRVGD!" or 0 for none; pulse 0..1 is the animation phase brightness. */
const unsigned char *icon_frame(int i, int level, char badge, double pulse);

#endif

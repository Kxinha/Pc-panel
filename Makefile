PREFIX ?= /usr
DESTDIR ?=
CC ?= cc
PKG_CONFIG ?= pkg-config
CFLAGS ?= -O3 -pipe
VERSION := 0.15.0
ARCH := $(shell uname -m)

MONITOR_SRCS := monitor/main.c monitor/data.c monitor/alerts.c monitor/gfx.c monitor/render.c \
                monitor/proto/xdg-shell-protocol.c monitor/proto/xdg-decoration-protocol.c \
                monitor/proto/xdg-toplevel-icon-protocol.c
MONITOR_CFLAGS := $(shell $(PKG_CONFIG) --cflags freetype2 2>/dev/null)
MONITOR_LIBS := -lwayland-client -lxkbcommon -lm -ldl -pthread

.PHONY: all install dist bundle check clean
all: bin/pc-panel-tray bin/pc-panel-monitor bin/pc-panel-fand

# Tray icon: pure C on sd-bus (~0.5 MiB PSS, 0% CPU idle)
TRAY_SRCS := tray/pc-panel-tray.c tray/watch.c tray/icon.c tray/fans.c monitor/alerts.c
bin/pc-panel-tray: $(TRAY_SRCS) tray/watch.h tray/icon.h tray/icons.h tray/fans.h monitor/data.h
	@mkdir -p bin
	$(CC) $(CPPFLAGS) $(CFLAGS) -Wall -Wextra -Wno-format-truncation -DVERSION='"$(VERSION)"' -o $@ $(TRAY_SRCS) $(LDFLAGS) -lsystemd -lm -ldl

# Fan control service (root, systemd system unit, installed through the tray with pkexec)
bin/pc-panel-fand: fand/pc-panel-fand.c
	@mkdir -p bin
	$(CC) $(CPPFLAGS) $(CFLAGS) -Wall -Wextra -DVERSION='"$(VERSION)"' -o $@ fand/pc-panel-fand.c $(LDFLAGS) -ldl

# Native 2D CPU monitor: pure C Wayland wl_shm + direct pixel engine (0 GPU, 0 Python, 0 Cairo/Pango)
bin/pc-panel-monitor: $(MONITOR_SRCS) monitor/data.h monitor/gfx.h monitor/render.h
	@mkdir -p bin
	$(CC) $(CPPFLAGS) $(CFLAGS) -Wall -Wextra -DVERSION='"$(VERSION)"' $(MONITOR_CFLAGS) -o $@ $(MONITOR_SRCS) $(LDFLAGS) $(MONITOR_LIBS)

install: bin/pc-panel-tray bin/pc-panel-monitor bin/pc-panel-fand
	install -Dm755 bin/pc-panel-tray $(DESTDIR)$(PREFIX)/bin/pc-panel-tray
	install -Dm755 tray/pc-panel-update $(DESTDIR)$(PREFIX)/bin/pc-panel-update
	install -Dm755 bin/pc-panel-monitor $(DESTDIR)$(PREFIX)/bin/pc-panel-monitor
	install -Dm755 bin/pc-panel-fand $(DESTDIR)$(PREFIX)/lib/pc-panel/pc-panel-fand
	install -d $(DESTDIR)$(PREFIX)/share/icons/hicolor/scalable/apps
	install -m644 share/icons/hicolor/scalable/apps/pc-panel*.svg $(DESTDIR)$(PREFIX)/share/icons/hicolor/scalable/apps/
	sed 's|@TRAY@|$(PREFIX)/bin/pc-panel-tray|' share/applications/pc-panel.desktop > pc-panel.desktop.tmp
	install -Dm644 pc-panel.desktop.tmp $(DESTDIR)$(PREFIX)/share/applications/pc-panel.desktop
	rm -f pc-panel.desktop.tmp
	install -Dm644 LICENSE $(DESTDIR)$(PREFIX)/share/licenses/pc-panel/LICENSE

dist:
	git archive --prefix=pc-panel-$(VERSION)/ -o pc-panel-$(VERSION).tar.gz HEAD

bundle: bin/pc-panel-tray bin/pc-panel-monitor bin/pc-panel-fand
	rm -rf bundle-tmp && mkdir -p bundle-tmp
	git archive --prefix=pc-panel-$(VERSION)/ HEAD | tar -x -C bundle-tmp
	mkdir -p bundle-tmp/pc-panel-$(VERSION)/bin
	cp bin/pc-panel-tray bin/pc-panel-monitor bin/pc-panel-fand bundle-tmp/pc-panel-$(VERSION)/bin/
	tar -C bundle-tmp -czf pc-panel-$(VERSION)-$(ARCH).tar.gz pc-panel-$(VERSION)
	rm -rf bundle-tmp

# Syntax of the installer, partial redraw against full redraw pixel for pixel, and an offscreen
# render of the wide and narrow layouts (no compositor needed)
check: bin/pc-panel-monitor bin/pc-panel-tray bin/pc-panel-fand
	sh -n install.sh
	sh -n tray/pc-panel-update
	sh -n packaging/appimage/build.sh
	sh -n tests/fand.sh
	# fan service against fake fans in a bwrap sandbox (skipped without bwrap)
	sh tests/fand.sh bin/pc-panel-fand
	$(CC) $(CPPFLAGS) -O2 -Wall -Wextra -o bin/alerts tests/alerts.c monitor/data.c monitor/alerts.c $(LDFLAGS) -lm -ldl -pthread
	bin/alerts
	$(CC) $(CPPFLAGS) -O2 -Wall -Wextra -o bin/tray-icon tests/tray-icon.c tray/icon.c $(LDFLAGS) -lm
	bin/tray-icon
	$(CC) $(CPPFLAGS) -O2 -Wall -Wextra -Imonitor $(MONITOR_CFLAGS) -o bin/partial-redraw tests/partial-redraw.c \
		monitor/data.c monitor/alerts.c monitor/gfx.c monitor/render.c $(LDFLAGS) -lm -ldl -pthread
	bin/partial-redraw
	env -u WAYLAND_DISPLAY bin/pc-panel-monitor --demo --width 1920 --height 1080 --screenshot bin/check-wide.ppm
	env -u WAYLAND_DISPLAY bin/pc-panel-monitor --gaming --width 960 --height 1044 --screenshot bin/check-narrow.ppm
	# Live readings through the reader threads for 3 s, as the window gets them
	env -u WAYLAND_DISPLAY timeout 60 bin/pc-panel-monitor --no-gpu --wait 3 --screenshot bin/check-live.ppm
	rm -f bin/alerts bin/tray-icon bin/partial-redraw bin/check-wide.ppm bin/check-narrow.ppm bin/check-live.ppm

clean:
	rm -f bin/pc-panel-tray bin/pc-panel-monitor bin/pc-panel-fand bin/alerts bin/tray-icon bin/partial-redraw bin/check-*.ppm pc-panel-*.tar.gz

#!/bin/sh
# PC Panel installer (100% Pure C, ZERO Python, ZERO browser, ZERO GPU context).
#   curl -fsSL https://raw.githubusercontent.com/Kxinha/Pc-panel/main/install.sh | sh
# Options:  --uninstall  remove everything this script installed
set -eu
REPO="Kxinha/Pc-panel"
PREFIX="$HOME/.local"
CONF="${XDG_CONFIG_HOME:-$HOME/.config}"
OLD_UNIT="$CONF/systemd/user/pc-panel.service"
AUTOSTART="$CONF/autostart/pc-panel.desktop"
ACTION=install
for a in "$@"; do
    case "$a" in
        --uninstall) ACTION=uninstall ;;
        --update) ACTION=update ;;
        *) echo "unknown option: $a" >&2; exit 2 ;;
    esac
done
tray_running() { pgrep -x -u "$(id -u)" pc-panel-tray >/dev/null 2>&1; }

if [ "$ACTION" = uninstall ]; then
    pkill -x -u "$(id -u)" pc-panel-tray 2>/dev/null || true
    pkill -x -u "$(id -u)" pc-panel-monito 2>/dev/null || true
    systemctl --user disable --now pc-panel.service 2>/dev/null || true
    if [ -x /usr/local/sbin/pc-panel-fand ] && [ ! -e /usr/bin/pc-panel-tray ]; then
        echo "Fan control is on; turning it off asks for the admin password."
        pkexec /usr/local/sbin/pc-panel-fand --uninstall || echo "Fan control stays: run pkexec /usr/local/sbin/pc-panel-fand --uninstall" >&2
    fi
    rm -f "$PREFIX/bin/pc-panel" "$PREFIX/bin/pc-panel-tray" "$PREFIX/bin/pc-panel-monitor" \
          "$PREFIX/lib/pc-panel/pc-panel-fand" "$PREFIX/lib/pc-panel/update-dialog" "$PREFIX/bin/pc-panel-update" "$OLD_UNIT" "$AUTOSTART" "$PREFIX/share/applications/pc-panel.desktop" \
          "$PREFIX"/share/icons/hicolor/scalable/apps/pc-panel*.svg \
          "$PREFIX/share/pc-panel/page.html"
    systemctl --user daemon-reload 2>/dev/null || true
    echo "PC Panel removed. Settings were kept in $CONF/pc-panel"
    exit 0
fi

SRC="$(cd "$(dirname "$0")" 2>/dev/null && pwd || true)"
TMP=""
if [ ! -f "$SRC/Makefile" ] || [ ! -f "$SRC/monitor/data.c" ]; then
    TMP="$(mktemp -d)"
    trap 'rm -rf "$TMP"' EXIT
    TAG="$(curl -fsSL "https://api.github.com/repos/$REPO/releases/latest" 2>/dev/null | sed -n 's/.*"tag_name": *"\([^"]*\)".*/\1/p' | head -n 1)"
    CHANNEL="https://raw.githubusercontent.com/$REPO/updates"
    FEED=$(curl -fsSL "$CHANNEL/VERSION" 2>/dev/null | grep -Ex '[0-9]+[.][0-9]+[.][0-9]+' | head -1)
    V=$(printf '%s\n' "${TAG#v}" "$FEED" | sort -V | tail -1)
    if [ -n "$V" ]; then
        BASE="https://github.com/$REPO/releases/download/$TAG"
        if [ "$V" = "$FEED" ]; then BASE="$CHANNEL"; fi
        NAME="pc-panel-$V-$(uname -m).tar.gz"
        curl -fsSL -o "$TMP/$NAME" "$BASE/$NAME" 2>/dev/null || { NAME="pc-panel-$V.tar.gz"; curl -fsSL -o "$TMP/$NAME" "$BASE/$NAME"; }
        curl -fsSL -o "$TMP/SHA256SUMS" "$BASE/SHA256SUMS"
        (cd "$TMP" && grep " \*\{0,1\}$NAME\$" SHA256SUMS | sha256sum -c - >/dev/null) || { echo "Checksum mismatch for $NAME" >&2; exit 1; }
    else
        NAME=main.tar.gz
        curl -fsSL -o "$TMP/$NAME" "https://github.com/$REPO/archive/refs/heads/main.tar.gz"
    fi
    mkdir "$TMP/src"
    tar -xzf "$TMP/$NAME" -C "$TMP/src" --strip-components=1
    SRC="$TMP/src"
fi

V="$(sed -n 's/^VERSION *:= *\(.*\)/\1/p' "$SRC/Makefile")"

TRAY=""
OUT_TRAY=""
if [ -x "$SRC/bin/pc-panel-tray" ] && [ "$("$SRC/bin/pc-panel-tray" --version 2>/dev/null)" = "pc-panel-tray $V" ]; then
    TRAY="$SRC/bin/pc-panel-tray"
elif command -v cc >/dev/null && [ -f /usr/include/systemd/sd-bus.h ]; then
    OUT_TRAY="$(mktemp)"
    if cc -O3 -DVERSION="\"$V\"" -o "$OUT_TRAY" "$SRC/tray/pc-panel-tray.c" "$SRC/tray/watch.c" "$SRC/tray/icon.c" "$SRC/tray/fans.c" \
          "$SRC/monitor/alerts.c" -lsystemd -lm -ldl 2>/dev/null; then
        TRAY="$OUT_TRAY"
    fi
fi

MONITOR=""
OUT_MON=""
if [ -x "$SRC/bin/pc-panel-monitor" ] && [ "$("$SRC/bin/pc-panel-monitor" --version 2>/dev/null)" = "pc-panel-monitor $V" ]; then
    MONITOR="$SRC/bin/pc-panel-monitor"
elif command -v cc >/dev/null && command -v pkg-config >/dev/null; then
    OUT_MON="$(mktemp)"
    if cc -O3 -DVERSION="\"$V\"" $(pkg-config --cflags freetype2 2>/dev/null || true) \
          -o "$OUT_MON" \
          "$SRC/monitor/main.c" "$SRC/monitor/data.c" "$SRC/monitor/power.c" "$SRC/monitor/clean.c" "$SRC/monitor/alerts.c" "$SRC/monitor/gfx.c" "$SRC/monitor/render.c" \
          "$SRC/monitor/proto/xdg-shell-protocol.c" "$SRC/monitor/proto/xdg-decoration-protocol.c" \
          "$SRC/monitor/proto/xdg-toplevel-icon-protocol.c" \
          -lwayland-client -lxkbcommon -lm -ldl 2>/dev/null; then
        MONITOR="$OUT_MON"
    fi
fi
FAND=""
OUT_FAND=""
if [ -x "$SRC/bin/pc-panel-fand" ] && [ "$("$SRC/bin/pc-panel-fand" --version 2>/dev/null)" = "pc-panel-fand $V" ]; then
    FAND="$SRC/bin/pc-panel-fand"
elif command -v cc >/dev/null; then
    OUT_FAND="$(mktemp)"
    if cc -O2 -DVERSION="\"$V\"" -o "$OUT_FAND" "$SRC/fand/pc-panel-fand.c" -ldl 2>/dev/null; then
        FAND="$OUT_FAND"
    fi
fi
[ -n "$MONITOR" ] || { echo "Error: pc-panel-monitor requires wayland-client, libxkbcommon and freetype2 headers." >&2; rm -f "$OUT_TRAY" "$OUT_MON"; exit 1; }

# The update window (Qt 6): the one in the release bundle when it runs here, else built when Qt 6
# Widgets and a C++ compiler are there. Without it the updater uses notifications.
DIALOG=""
OUT_DIALOG=""
if [ -x "$SRC/bin/pc-panel-update-dialog" ] && { "$SRC/bin/pc-panel-update-dialog" >/dev/null 2>&1; [ $? = 2 ]; }; then
    DIALOG="$SRC/bin/pc-panel-update-dialog"
elif command -v c++ >/dev/null && command -v pkg-config >/dev/null && pkg-config --exists Qt6Widgets 2>/dev/null; then
    OUT_DIALOG="$(mktemp)"
    if c++ -std=c++17 -O2 -fPIC $(pkg-config --cflags Qt6Widgets) -o "$OUT_DIALOG" "$SRC/tray/update-dialog.cpp" \
          $(pkg-config --libs Qt6Widgets) 2>/dev/null; then
        DIALOG="$OUT_DIALOG"
    fi
fi

FRESH=no
[ -e "$PREFIX/bin/pc-panel-monitor" ] || [ -e "$PREFIX/bin/pc-panel-tray" ] || FRESH=yes

# Stop and remove the legacy pre-0.9 Python daemon + HTML page (ZERO Python left running!)
systemctl --user disable --now pc-panel.service 2>/dev/null || true
rm -f "$OLD_UNIT" "$PREFIX/bin/pc-panel" "$PREFIX/share/pc-panel/page.html"
systemctl --user daemon-reload 2>/dev/null || true

put() { mkdir -p "$(dirname "$3")"; install -m "$1" "$2" "$3.new"; mv -f "$3.new" "$3"; }
for i in "$SRC"/share/icons/hicolor/scalable/apps/pc-panel*.svg; do
    put 644 "$i" "$PREFIX/share/icons/hicolor/scalable/apps/${i##*/}"
done
put 755 "$MONITOR" "$PREFIX/bin/pc-panel-monitor"
put 755 "$SRC/tray/pc-panel-update" "$PREFIX/bin/pc-panel-update"
[ -n "$FAND" ] && put 755 "$FAND" "$PREFIX/lib/pc-panel/pc-panel-fand"
[ -n "$DIALOG" ] && put 755 "$DIALOG" "$PREFIX/lib/pc-panel/update-dialog"
if [ -n "$TRAY" ]; then
    put 755 "$TRAY" "$PREFIX/bin/pc-panel-tray"
    mkdir -p "$PREFIX/share/applications"
    sed "s|@TRAY@|$PREFIX/bin/pc-panel-tray|" "$SRC/share/applications/pc-panel.desktop" > "$PREFIX/share/applications/pc-panel.desktop"
    gtk-update-icon-cache -f -t "$PREFIX/share/icons/hicolor" 2>/dev/null || true
    update-desktop-database "$PREFIX/share/applications" 2>/dev/null || true
    kbuildsycoca6 2>/dev/null || true
fi
[ -n "$OUT_TRAY" ] && rm -f "$OUT_TRAY"
[ -n "$OUT_MON" ] && rm -f "$OUT_MON"
[ -n "$OUT_FAND" ] && rm -f "$OUT_FAND"
[ -n "$OUT_DIALOG" ] && rm -f "$OUT_DIALOG"

if [ "$FRESH" = yes ] && [ "$ACTION" = install ] && [ -n "$TRAY" ]; then
    mkdir -p "$(dirname "$AUTOSTART")"
    printf '[Desktop Entry]\nType=Application\nName=PC Panel\nComment=Pure C 2D hardware monitor tray icon\nExec="%s"\nIcon=pc-panel\nTerminal=false\nNoDisplay=true\nX-GNOME-Autostart-enabled=true\n' \
        "$PREFIX/bin/pc-panel-tray" > "$AUTOSTART"
fi

if ! tray_running && [ "$ACTION" != update ] && [ -n "$TRAY" ] && { [ -n "${WAYLAND_DISPLAY:-}" ] || [ -n "${DISPLAY:-}" ]; }; then
    setsid -f "$PREFIX/bin/pc-panel-tray" >/dev/null 2>&1 < /dev/null || true
fi

[ "$ACTION" = update ] && exit 0
echo
echo "PC Panel $V (100% Pure C, ZERO Python, ZERO browser, ZERO GPU context) is installed."
echo "Click the tray icon to open/close the 1080p monitor. When closed, total usage is ~0.5 MiB / 0.00% CPU."

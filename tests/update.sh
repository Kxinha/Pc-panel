#!/bin/sh
# The updater end to end, away from the desktop: a fake curl serves a fake release, the Qt
# window runs offscreen and answers by itself, notifications go to a fake notify-send, and
# HOME, the cache and D-Bus are throwaway ones, so nothing reaches the session it runs in.
#   sh tests/update.sh            (PC_PANEL_TEST_SHOTS=DIR keeps the window pictures)
set -u
cd "$(dirname "$0")/.."
DIALOG=$PWD/bin/pc-panel-update-dialog
SCRIPT=$PWD/tray/pc-panel-update
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
fails=0
ok() { if [ "$1" = 0 ]; then echo "ok   $2"; else echo "FAIL $2"; fails=$((fails + 1)); fi; }

# only the tools the updater uses, so a kdialog or zenity on this machine is never picked
mkdir -p "$T/bin" "$T/fix" "$T/run" "$T/shots"
chmod 700 "$T/run"
for t in sh sed awk grep sort tail head find mktemp sha256sum tar gzip readlink dirname cut tr mkfifo \
         kill chmod mkdir rm uname cat cp mv sleep printf echo env install; do
    p=$(command -v "$t") && [ -x "$p" ] && ln -sf "$p" "$T/bin/$t"
done
cat >"$T/bin/curl" <<'EOF'
#!/bin/sh
out= w= url=
while [ $# -gt 0 ]; do
    case $1 in -o) out=$2; shift ;; -w) w=$2; shift ;; --max-time) shift ;; http*) url=$1 ;; esac
    shift
done
echo "$url" >>"$FAKE_LOG"
case $url in
    https://raw.githubusercontent.com/*/updates/VERSION) printf '%s' "$FAKE_FEED" ;;
    https://raw.githubusercontent.com/*/updates/*) cp "$FAKE_FIX/${url##*/}" "$out" ;;
    https://github.com/*/releases/latest) [ -z "$w" ] || printf 'https://github.com/x/y/releases/tag/v%s' "$FAKE_NEW" ;;
    https://github.com/*/releases/download/*) [ -f "$FAKE_FIX/${url##*/}" ] && cp "$FAKE_FIX/${url##*/}" "$out" || exit 22 ;;
    *) exit 22 ;;
esac
EOF
cat >"$T/bin/notify-send" <<'EOF'
#!/bin/sh
for a; do last=$a; done
echo "$last" >>"$FAKE_NOTES"
case " $* " in *" -A "*) echo go ;; esac
EOF
chmod 755 "$T/bin/curl" "$T/bin/notify-send"

# the release: a home install bundle whose installer only leaves a mark
A=$(uname -m)
mkdir -p "$T/pkg/pc-panel-9.9.9"
printf '#!/bin/sh\n[ "$1" = --update ] && echo installed >"$FAKE_MARK"\n' >"$T/pkg/pc-panel-9.9.9/install.sh"
tar -czf "$T/fix/pc-panel-9.9.9-$A.tar.gz" -C "$T/pkg" pc-panel-9.9.9
(cd "$T/fix" && sha256sum "pc-panel-9.9.9-$A.tar.gz" >SHA256SUMS)

# run NAME NEWEST ANSWER [DIALOG]: one updater run as the tray menu starts it
run() {
    rm -f "$T/mark" "$T/curl.log" "$T/notes"
    : >"$T/curl.log"; : >"$T/notes"
    env -i PATH="$T/bin" HOME="$T/home" XDG_CACHE_HOME="$T/cache" XDG_RUNTIME_DIR="$T/run" LANG=C.UTF-8 \
        DBUS_SESSION_BUS_ADDRESS="unix:path=$T/no-bus" QT_QPA_PLATFORM=offscreen \
        UPDATE_DIALOG_ANSWER="$3" UPDATE_DIALOG_SHOT="$T/shots/$1" PC_PANEL_DIALOG="${4:-$DIALOG}" \
        FAKE_LOG="$T/curl.log" FAKE_NOTES="$T/notes" FAKE_FIX="$T/fix" FAKE_FEED="${FEED:-}" FAKE_NEW="$2" FAKE_MARK="$T/mark" \
        sh "$SCRIPT" 0.15.0 "$T/home/.local/bin/pc-panel-tray" >/dev/null 2>&1
    rc=$?
    # the progress window lives on for a moment after the script ends
    i=0
    while [ $i -lt 50 ] && [ -n "${5:-}" ] && [ ! -f "$T/shots/$1-$5.png" ]; do sleep 0.2; i=$((i + 1)); done
    sleep 0.6
}

if [ -x "$DIALOG" ] && "$DIALOG" >/dev/null 2>&1; [ $? = 2 ]; then
    run new 9.9.9 yes "" done
    ok "$([ $rc = 10 ] && echo 0)" "new version: installed, ends with 10 (got $rc)"
    ok "$([ -f "$T/mark" ] && echo 0)" "new version: the bundle installer ran with --update"
    for s in ask busy done; do ok "$([ -s "$T/shots/new-$s.png" ] && echo 0)" "new version: $s window shown"; done
    ok "$([ -s "$T/notes" ] && echo 1 || echo 0)" "new version: no notification while the window shows it"

    run later 9.9.9 no
    ok "$([ $rc = 0 ] && [ ! -f "$T/mark" ] && echo 0)" "Later: nothing installed (got $rc)"
    ok "$(grep -q SHA256SUMS "$T/curl.log" && echo 1 || echo 0)" "Later: nothing downloaded"

    run same 0.15.0 yes
    ok "$([ $rc = 0 ] && [ -s "$T/shots/same-info.png" ] && echo 0)" "up to date: info window (got $rc)"

    printf '%064d  pc-panel-9.9.9-%s.tar.gz\n' 0 "$A" >"$T/fix/SHA256SUMS"
    run bad 9.9.9 yes "" fail
    ok "$([ $rc = 1 ] && [ ! -f "$T/mark" ] && echo 0)" "wrong SHA256: nothing installed, ends with 1 (got $rc)"
    ok "$([ -s "$T/shots/bad-fail.png" ] && echo 0)" "wrong SHA256: the progress window turns into the error"
    (cd "$T/fix" && sha256sum "pc-panel-9.9.9-$A.tar.gz" >SHA256SUMS)
else
    echo "Qt window tests skipped: bin/pc-panel-update-dialog not built (no Qt 6 Widgets)"
fi

# without the Qt window (and no kdialog or zenity): notifications only, still installs
run plain 9.9.9 yes /nonexistent
ok "$([ $rc = 10 ] && [ -f "$T/mark" ] && echo 0)" "no Qt window: installed through the notification (got $rc)"
ok "$(grep -q 'Downloading 9.9.9' "$T/notes" && grep -q 'Version 9.9.9 is installed' "$T/notes" && echo 0)" \
    "no Qt window: download and installed notifications"

mkdir -p "$T/home/.local/bin"
printf '#!/bin/sh\necho pc-panel-tray 0.16.0\n' > "$T/home/.local/bin/pc-panel-tray"
chmod +x "$T/home/.local/bin/pc-panel-tray"
rm -f "$T/mark"
env -i PATH="$T/bin" HOME="$T/home" XDG_CACHE_HOME="$T/cache" PC_PANEL_DIALOG=/nonexistent \
    FAKE_LOG="$T/curl.log" FAKE_NOTES="$T/notes" FAKE_FIX="$T/fix" FAKE_NEW=0.16.0 FAKE_FEED=9.9.9 FAKE_MARK="$T/mark" \
    sh "$SCRIPT" --migrate
ok "$([ $? = 0 ] && [ -f "$T/mark" ] && echo 0)" "one-time migration from a release-only tray"

FEED=9.9.9 run channel 0.16.0 yes /nonexistent
ok "$([ $rc = 10 ] && [ -f "$T/mark" ] && grep -q '/updates/SHA256SUMS' "$T/curl.log" && echo 0)" "channel newer than release"
FEED=10.0.0 run stale 0.16.0 yes /nonexistent
ok "$([ $rc = 1 ] && [ ! -f "$T/mark" ] && echo 0)" "ignore a stale manifest for another version"

[ -z "${PC_PANEL_TEST_SHOTS:-}" ] || { mkdir -p "$PC_PANEL_TEST_SHOTS" && cp "$T"/shots/*.png "$PC_PANEL_TEST_SHOTS"/ 2>/dev/null; }
if [ $fails = 0 ]; then echo "updater: all passed"; else echo "updater: $fails failed"; exit 1; fi

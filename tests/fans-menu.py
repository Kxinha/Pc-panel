#!/usr/bin/env python3
"""The tray's Fans submenu as Plasma's tray shows it: one radio checked per fan, always.

Plasma builds the tray menu with its DBusMenuImporter, which keeps the QActions of a
submenu between openings. A click checks the clicked radio item on the spot (Qt does
that by itself) and the old one stays checked until the tray icon says so: by
ItemsPropertiesUpdated, by LayoutUpdated for that submenu, or by answering true to
AboutToShow. This test plays that importer against the real pc-panel-tray and a fake
fan service, all in a private D-Bus session and a bwrap sandbox, so the user's session,
/run and /var/lib stay untouched.

    python3 tests/fans-menu.py [bin/pc-panel-tray]
"""
import os
import shutil
import subprocess
import sys
import tempfile
import threading
import time

APP_ID = "io.github.gabrielmf1998.PcPanel"
MENU_PATH = "/MenuBar"
MENU_IFACE = "com.canonical.dbusmenu"
F_ROOT = 1000                       # FAN_ID_BASE
F_ALL = F_ROOT + 20
F_CH = F_ROOT + 100                 # + i*20, choices + 1..8
CHOICE_MODES = [None, "auto", "curve:quiet", "curve:balanced", "curve:cool",
                "fixed:30", "fixed:50", "fixed:70", "max"]
CHANNELS = [("hwmon/nct6799/pwm2", "acfm", "Board fan 2"),
            ("hwmon/nct6799/pwm4", "acfm", "Board fan 4"),
            ("nvidia/gpu0", "afm", "NVIDIA card fans")]


def main():
    if os.environ.get("PC_PANEL_FANS_TEST") != "1":
        for tool in ("bwrap", "dbus-run-session"):
            if not shutil.which(tool):
                print(f"fans menu test skipped: {tool} not installed")
                return 0
        if subprocess.run(["bwrap", "--dev-bind", "/", "/", "true"], stderr=subprocess.DEVNULL).returncode:
            print("fans menu test skipped: bwrap cannot make a sandbox here")
            return 0
        env = dict(os.environ, PC_PANEL_FANS_TEST="1")
        os.execvpe("dbus-run-session", ["dbus-run-session", "--", sys.executable, *sys.argv], env)

    try:
        from gi.repository import Gio, GLib  # python-gobject, only needed here
    except ImportError:
        print("fans menu test skipped: python3-gi not installed")
        return 0

    repo = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
    tray = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else os.path.join(repo, "bin", "pc-panel-tray"))
    tmp = tempfile.mkdtemp(prefix="pc-panel-fans-menu-")
    fails = 0

    def ok(cond, what):
        nonlocal fails
        print(("ok   " if cond else "FAIL ") + what)
        if not cond:
            fails += 1

    run_fans, var_lib = os.path.join(tmp, "run-fans"), os.path.join(tmp, "var-lib")
    for d in (run_fans, var_lib, os.path.join(tmp, "cfg"), os.path.join(tmp, "run"), os.path.join(tmp, "home")):
        os.makedirs(d)
    conf, status = os.path.join(var_lib, "fans.conf"), os.path.join(run_fans, "status")
    open(conf, "w").write("hwmon/nct6799/pwm2=fixed:50\n")

    # the fake pc-panel-fand: follows fans.conf like the real one (inotify there, polling here)
    stop = threading.Event()

    def fand():
        last = None
        while not stop.is_set():
            text = open(conf).read()
            if text != last:
                last = text
                want = {}
                for line in text.splitlines():
                    k, _, v = line.partition("=")
                    if k == "all":
                        want = {c[0]: v for c in CHANNELS}
                    elif v:
                        want[k] = v
                with open(status + ".new", "w") as f:
                    f.write("version=test\n")
                    for cid, caps, label in CHANNELS:
                        f.write("ch\t%s\t%s\t%s\t%s\t-1\t-\t-\n" % (cid, caps, label, want.get(cid, "auto")))
                os.replace(status + ".new", status)
            time.sleep(0.01)
    threading.Thread(target=fand, daemon=True).start()
    time.sleep(0.1)

    env = dict(os.environ, HOME=os.path.join(tmp, "home"), XDG_CONFIG_HOME=os.path.join(tmp, "cfg"),
               XDG_RUNTIME_DIR=os.path.join(tmp, "run"))
    env.pop("WAYLAND_DISPLAY", None)
    env.pop("DISPLAY", None)
    bus_dir = os.path.dirname(os.environ["DBUS_SESSION_BUS_ADDRESS"].split("path=", 1)[1].split(",")[0]) \
        if "path=" in os.environ["DBUS_SESSION_BUS_ADDRESS"] else None
    cmd = ["bwrap", "--ro-bind", "/", "/", "--dev", "/dev", "--proc", "/proc", "--tmpfs", "/run",
           "--bind", run_fans, "/run/pc-panel-fans", "--bind", var_lib, "/var/lib/pc-panel",
           "--bind", tmp, tmp, "--die-with-parent"]
    if bus_dir and not bus_dir.startswith(tmp):
        cmd += ["--bind", bus_dir, bus_dir]
    proc = subprocess.Popen(cmd + [tray], env=env)

    bus = Gio.bus_get_sync(Gio.BusType.SESSION)

    def call(method, sig, args, rsig):
        return bus.call_sync(APP_ID, MENU_PATH, MENU_IFACE, method, GLib.Variant(sig, args) if sig else None,
                             GLib.VariantType(rsig), Gio.DBusCallFlags.NONE, 3000).unpack()

    for _ in range(100):
        try:
            call("GetLayout", "(iias)", (0, 0, []), "(u(ia{sv}av))")
            break
        except GLib.Error:
            time.sleep(0.05)

    # ---------------------------------------------------- Plasma's importer, in short
    menus, props, signals = {}, {}, []

    def refresh(parent):
        _, (pid, pprops, kids) = call("GetLayout", "(iias)", (parent, 1, []), "(u(ia{sv}av))")
        menus[parent] = []
        for kid in kids:
            cid, cprops, _ = kid
            menus[parent].append(cid)
            props.setdefault(cid, {}).update(cprops)   # an existing QAction is updated in place
            if cprops.get("children-display") == "submenu":
                menus.setdefault(cid, [])               # its QMenu exists, filled on first show

    def on_signal(_c, _s, _p, _i, name, params):
        signals.append((name, params.unpack()))
    bus.signal_subscribe(APP_ID, MENU_IFACE, None, MENU_PATH, None, Gio.DBusSignalFlags.NONE, on_signal)

    def pump(seconds=0.25):
        ctx = GLib.MainContext.default()
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            while ctx.pending():
                ctx.iteration(False)
            time.sleep(0.01)
        while signals:
            name, args = signals.pop(0)
            if name == "LayoutUpdated" and args[1] in menus:
                refresh(args[1])
            elif name == "ItemsPropertiesUpdated":
                for cid, cprops in args[0]:
                    if cid in props:
                        props[cid].update(cprops)

    def show(mid):
        (need,) = call("AboutToShow", "(i)", (mid,), "(b)")
        if need or not menus.get(mid):
            refresh(mid)
        pump(0.05)

    def click(mid):
        p = props[mid]
        if p.get("toggle-type") == "radio":    # Qt checks it before the app hears of it
            p["toggle-state"] = 1
        bus.call_sync(APP_ID, MENU_PATH, MENU_IFACE, "Event",
                      GLib.Variant("(isvu)", (mid, "clicked", GLib.Variant("s", ""), 0)),
                      None, Gio.DBusCallFlags.NONE, 3000)
        pump(0.4)

    def checked(menu):
        return [CHOICE_MODES[(c - menu) % 20] for c in menus[menu]
                if props[c].get("toggle-type") == "radio" and props[c].get("toggle-state") == 1]

    def open_fan(i):
        show(0)
        show(F_ROOT)
        show(F_CH + i * 20)
        return checked(F_CH + i * 20)

    try:
        ok(open_fan(0) == ["fixed:50"], "first look: Board fan 2 shows only Fixed 50 %% (%s)" % open_fan(0))
        for target in ("fixed:30", "fixed:50", "max", "fixed:30", "curve:quiet"):
            click(F_CH + CHOICE_MODES.index(target))
            got = checked(F_CH)
            ok(got == [target], "right after clicking %s: one radio checked (%s)" % (target, got))
            got = open_fan(0)
            ok(got == [target], "menu opened again after %s: one radio checked (%s)" % (target, got))
            ok("%s=%s" % (CHANNELS[0][0], target) in open(conf).read(), "fans.conf says %s" % target)
        # All fans: the per fan submenus must follow, the All fans radios too
        show(F_ALL)
        click(F_ALL + CHOICE_MODES.index("fixed:70"))
        for i in range(3):
            got = open_fan(i)
            ok(got == ["fixed:70"], "after All fans Fixed 70 %%, %s shows only it (%s)" % (CHANNELS[i][2], got))
        show(F_ALL)
        ok(checked(F_ALL) == ["fixed:70"], "All fans shows Fixed 70 %% (%s)" % checked(F_ALL))
        click(F_CH + 20 + CHOICE_MODES.index("max"))
        show(F_ALL)
        ok(checked(F_ALL) == [], "one fan changed alone: All fans shows no choice (%s)" % checked(F_ALL))
        ok(open_fan(1) == ["max"] and open_fan(0) == ["fixed:70"], "Board fan 4 max, Board fan 2 kept")
        ok(proc.poll() is None, "tray still running")
    finally:
        stop.set()
        proc.terminate()
        try:
            proc.wait(3)
        except subprocess.TimeoutExpired:
            proc.kill()
        shutil.rmtree(tmp, ignore_errors=True)
    print("fans menu: %s" % ("FAILED" if fails else "all passed"))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())

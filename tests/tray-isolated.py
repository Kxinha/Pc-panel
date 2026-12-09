#!/usr/bin/env python3
"""Isolated end-to-end test for pc-panel-tray in a private D-Bus session and temp dirs.

Never touches the user's session bus, ~/.config/pc-panel, or $XDG_RUNTIME_DIR/pc-panel.
Run directly or via: dbus-run-session -- python3 tests/tray-isolated.py
"""
import json
import os
import shutil
import signal
import stat
import subprocess
import sys
import tempfile
import time

APP_ID = "io.github.gabrielmf1998.PcPanel"
SNI_PATH = "/StatusNotifierItem"
SNI_IFACE = "org.kde.StatusNotifierItem"
MENU_PATH = "/MenuBar"
MENU_IFACE = "com.canonical.dbusmenu"

# Menu IDs from tray/pc-panel-tray.c
M_STATUS = 1
M_MONITOR = 3
M_ECO = 5
M_KEEP = 7
M_ANIM = 8
M_QUIT = 11

MOCK_MONITOR = """#!/usr/bin/env python3
import fcntl, os, signal, sys, time

run = os.environ["XDG_RUNTIME_DIR"]
d = os.path.join(run, "pc-panel")
os.makedirs(d, exist_ok=True)
pid_path = os.path.join(d, "monitor.pid")
ctrl_path = os.path.join(d, "mock.cmd")
fd = os.open(pid_path, os.O_RDWR | os.O_CREAT, 0o600)
fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
os.ftruncate(fd, 0)
os.write(fd, f"{os.getpid()}\\n".encode())

stop = False
def on_term(sig, frame):
    global stop
    stop = True
signal.signal(signal.SIGTERM, on_term)
signal.signal(signal.SIGINT, on_term)

while not stop:
    if os.path.exists(ctrl_path):
        try:
            cmd = open(ctrl_path).read().strip()
            os.unlink(ctrl_path)
        except OSError:
            cmd = ""
        if cmd == "user_close":
            break
    time.sleep(0.05)

try:
    os.unlink(pid_path)
except OSError:
    pass
os.close(fd)
sys.exit(0)
"""


def bus_json(args, env):
    out = subprocess.check_output(
        ["busctl", "--user", "--json=short", "--"] + args, env=env, text=True, timeout=5
    )
    return json.loads(out)


def get_prop(prop, env):
    return bus_json(["get-property", APP_ID, SNI_PATH, SNI_IFACE, prop], env)["data"]


def click_menu(item_id, env):
    subprocess.check_call(
        [
            "busctl", "--user", "call", APP_ID, MENU_PATH, MENU_IFACE, "Event",
            "isvu", str(item_id), "clicked", "s", "", "0",
        ],
        env=env,
        stdout=subprocess.DEVNULL,
        timeout=5,
    )


def get_menu_items(env):
    res = bus_json(["call", APP_ID, MENU_PATH, MENU_IFACE, "GetLayout", "iias", "0", "-1", "0"], env)
    root = res["data"][1]
    items = {}
    for child_v in root[2]:
        cid, props, _ = child_v["data"]
        items[cid] = {k: v["data"] for k, v in props.items()}
    return items


def wait_for(fn, timeout=5.0, step=0.05, msg="condition"):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        val = fn()
        if val:
            return val
        time.sleep(step)
    raise AssertionError(f"Timed out waiting for: {msg}")


def write_alerts(run_dir, text):
    p = os.path.join(run_dir, "pc-panel", "alerts")
    os.makedirs(os.path.dirname(p), exist_ok=True)
    tmp = p + ".new"
    with open(tmp, "w") as f:
        f.write(text)
    os.replace(tmp, p)


def count_signals(env, seconds):
    mon = subprocess.Popen(
        ["dbus-monitor", "--session", f"type='signal',interface='{SNI_IFACE}'"],
        env=env,
        stdout=subprocess.PIPE,
        stderr=subprocess.DEVNULL,
        text=True,
    )
    time.sleep(seconds)
    mon.terminate()
    try:
        out, _ = mon.communicate(timeout=2)
    except subprocess.TimeoutExpired:
        mon.kill()
        out, _ = mon.communicate()
    return {
        "NewIcon": out.count("member=NewIcon"),
        "NewAttentionIcon": out.count("member=NewAttentionIcon"),
        "NewStatus": out.count("member=NewStatus"),
        "NewToolTip": out.count("member=NewToolTip"),
    }


def main():
    if "DBUS_SESSION_BUS_ADDRESS" not in os.environ or os.environ.get("PC_PANEL_ISOLATED") != "1":
        env = os.environ.copy()
        env["PC_PANEL_ISOLATED"] = "1"
        os.execvpe("dbus-run-session", ["dbus-run-session", "--", sys.executable, __file__], env)

    repo = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))
    tray_src = os.path.join(repo, "bin", "pc-panel-tray")
    assert os.path.exists(tray_src), f"Build {tray_src} first"

    tmp = tempfile.mkdtemp(prefix="pc-panel-tray-test-")
    tray_proc = None
    try:
        bin_dir = os.path.join(tmp, "bin")
        cfg_dir = os.path.join(tmp, "cfg")
        run_dir = os.path.join(tmp, "run")
        home_dir = os.path.join(tmp, "home")
        for d in (bin_dir, cfg_dir, run_dir, home_dir):
            os.makedirs(d, exist_ok=True)

        tray_bin = os.path.join(bin_dir, "pc-panel-tray")
        mon_bin = os.path.join(bin_dir, "pc-panel-monitor")
        shutil.copy2(tray_src, tray_bin)
        with open(mon_bin, "w") as f:
            f.write(MOCK_MONITOR)
        os.chmod(mon_bin, 0o755)

        env = os.environ.copy()
        env["HOME"] = home_dir
        env["XDG_CONFIG_HOME"] = cfg_dir
        env["XDG_RUNTIME_DIR"] = run_dir
        env.pop("WAYLAND_DISPLAY", None)
        env.pop("DISPLAY", None)

        pid_file = os.path.join(run_dir, "pc-panel", "monitor.pid")
        cmd_file = os.path.join(run_dir, "pc-panel", "mock.cmd")
        tray_conf = os.path.join(cfg_dir, "pc-panel", "tray.conf")

        # 1. Start tray (default keep_in_tray=1 -> starts quietly in tray)
        tray_proc = subprocess.Popen([tray_bin], env=env)
        wait_for(lambda: subprocess.run(
            ["busctl", "--user", "get-property", APP_ID, SNI_PATH, SNI_IFACE, "Id"],
            env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL
        ).returncode == 0, msg="tray D-Bus registration")

        assert get_prop("Id", env) == "pc-panel"
        assert get_prop("Status", env) == "Active"
        base_px = get_prop("IconPixmap", env)
        assert [p[0] for p in base_px] == [16, 22, 32, 48]
        assert not os.path.exists(pid_file), "default start with keep_in_tray=1 should not open window"

        items = get_menu_items(env)
        assert items[M_KEEP]["toggle-state"] == 1
        assert items[M_ANIM]["toggle-state"] == 1
        assert "Open monitor" in items[M_MONITOR]["label"]

        # 2. --open launches monitor; user closing window with keep_in_tray=1 keeps tray alive
        subprocess.check_call([tray_bin, "--open"], env=env, timeout=5)
        wait_for(lambda: os.path.exists(pid_file), msg="monitor started via --open")
        with open(cmd_file, "w") as f:
            f.write("user_close\n")
        wait_for(lambda: not os.path.exists(pid_file), msg="monitor closed by user")
        time.sleep(0.3)
        assert tray_proc.poll() is None, "tray must stay alive when keep_in_tray=1"
        assert "Open monitor" in get_menu_items(env)[M_MONITOR]["label"]

        # 3. Disable keep_in_tray: closing via tray menu keeps tray alive, closing window exits tray
        click_menu(M_KEEP, env)
        wait_for(lambda: os.path.exists(tray_conf) and "keep_in_tray=0" in open(tray_conf).read(),
                 msg="tray.conf updated to keep_in_tray=0")
        assert get_menu_items(env)[M_KEEP]["toggle-state"] == 0

        subprocess.check_call([tray_bin, "--open"], env=env, timeout=5)
        wait_for(lambda: os.path.exists(pid_file), msg="monitor reopened")
        click_menu(M_MONITOR, env)  # tray itself closes monitor -> tray stays alive
        wait_for(lambda: not os.path.exists(pid_file), msg="monitor closed via tray menu")
        time.sleep(0.3)
        assert tray_proc.poll() is None, "tray must stay alive when closed from tray menu"

        subprocess.check_call([tray_bin, "--open"], env=env, timeout=5)
        wait_for(lambda: os.path.exists(pid_file), msg="monitor reopened before user close")
        with open(cmd_file, "w") as f:
            f.write("user_close\n")
        wait_for(lambda: tray_proc.poll() is not None, timeout=3.0, msg="tray exits when window closed and keep_in_tray=0")
        assert tray_proc.returncode == 0
        tray_proc = None

        # 4. Restart with keep_in_tray=0 -> opens monitor automatically, then re-enable keep_in_tray
        tray_proc = subprocess.Popen([tray_bin], env=env)
        wait_for(lambda: os.path.exists(pid_file), msg="monitor auto-opened when keep_in_tray=0")
        click_menu(M_KEEP, env)
        wait_for(lambda: "keep_in_tray=1" in open(tray_conf).read(), msg="keep_in_tray restored to 1")

        # 5. Test alert animations across freeze-risk categories (Disk, VRAM, RAM/CPU/GPU critical)
        # Level 1 Warning: Disk busy (AlertKind ALERT_DISK_BUSY = 9)
        write_alerts(run_dir, "1\n9 1 Disk 92% busy · NVMe\n")
        wait_for(lambda: "Disk 92% busy" in get_prop("ToolTip", env)[3], timeout=4.0, msg="Disk warning tooltip")
        assert get_prop("Status", env) == "Active"
        disk_px = get_prop("IconPixmap", env)
        assert disk_px != base_px
        sigs_w = count_signals(env, 1.3)
        assert sigs_w["NewIcon"] >= 2, f"expected warning pulse NewIcon >= 2, got {sigs_w}"

        # Level 2 High: VRAM (AlertKind ALERT_VRAM = 4)
        write_alerts(run_dir, "2\n4 2 VRAM 90%\n")
        wait_for(lambda: "VRAM 90%" in get_prop("ToolTip", env)[3], timeout=4.0, msg="VRAM high tooltip")
        assert get_prop("Status", env) == "Active"
        vram_px = get_prop("IconPixmap", env)
        assert vram_px != disk_px and vram_px != base_px

        # Level 3 Critical: RAM stall + CPU stall + GPU temp (kinds 11, 2, 3)
        write_alerts(run_dir, "3\n11 3 PC waiting on memory 45%\n2 3 PC waiting on CPU 92%\n3 3 GPU 88°C\n")
        wait_for(lambda: get_prop("Status", env) == "NeedsAttention", timeout=4.0, msg="Critical NeedsAttention status")
        tip = get_prop("ToolTip", env)[3]
        assert "PC waiting on memory 45%" in tip and "PC waiting on CPU 92%" in tip and "GPU 88°C" in tip
        assert get_menu_items(env)[M_STATUS]["label"].startswith("Critical: PC waiting on memory")
        sigs_c = count_signals(env, 1.3)
        assert sigs_c["NewIcon"] >= 4 and sigs_c["NewAttentionIcon"] >= 4, f"expected fast critical pulse, got {sigs_c}"

        # Disable Animate alerts -> signals stop immediately while critical status remains
        click_menu(M_ANIM, env)
        wait_for(lambda: "animate=0" in open(tray_conf).read(), msg="animate=0 persisted")
        time.sleep(0.25)
        sigs_off = count_signals(env, 1.0)
        assert sigs_off["NewIcon"] == 0 and sigs_off["NewAttentionIcon"] == 0, f"animation should stop: {sigs_off}"
        assert get_prop("Status", env) == "NeedsAttention"

        # Re-enable animation and clear alerts -> returns to idle blue icon with 0 signals
        click_menu(M_ANIM, env)
        wait_for(lambda: "animate=1" in open(tray_conf).read(), msg="animate=1 persisted")
        write_alerts(run_dir, "0\n")
        wait_for(lambda: get_prop("Status", env) == "Active" and "No freeze risk" in get_prop("ToolTip", env)[3],
                 timeout=4.0, msg="alerts cleared")
        assert get_prop("IconPixmap", env) == base_px
        time.sleep(0.25)
        sigs_idle = count_signals(env, 1.0)
        assert sigs_idle["NewIcon"] == 0, f"no pulses when idle: {sigs_idle}"

        # 6. Quit closes monitor and exits tray cleanly
        click_menu(M_QUIT, env)
        wait_for(lambda: tray_proc.poll() is not None, timeout=3.0, msg="tray exited on Quit")
        assert tray_proc.returncode == 0
        assert not os.path.exists(pid_file), "Quit must also close the monitor"
        tray_proc = None

        print("Isolated tray integration tests passed (keep-in-tray, alerts, animations, menu, quit)")
    finally:
        if tray_proc and tray_proc.poll() is None:
            tray_proc.terminate()
            try:
                tray_proc.wait(timeout=2)
            except subprocess.TimeoutExpired:
                tray_proc.kill()
        shutil.rmtree(tmp, ignore_errors=True)


if __name__ == "__main__":
    main()

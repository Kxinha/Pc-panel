# PC Panel

A hardware monitor for Linux made to live on a second screen. Since 0.9.0 it is a **native Wayland
window written in C**: its own 2D renderer drawing into shared memory, no browser, no Python, no
GPU context. A tiny tray icon opens and closes it. With the window closed only the tray icon is
left, at 0 % CPU.

## Install

| You want | Command |
|---|---|
| Install for your user, no root | `curl -fsSL https://raw.githubusercontent.com/Kxinha/Pc-panel/main/install.sh \| sh` |
| Update | **Check for updates** in the tray menu asks, downloads, checks and installs it in one window |
| Remove it | `curl -fsSL https://raw.githubusercontent.com/Kxinha/Pc-panel/main/install.sh \| sh -s -- --uninstall` |

### Updating an existing installation

From 0.17.0 the tray checks both the [update channel](https://github.com/Kxinha/Pc-panel/tree/updates)
and published releases. It offers the newer version and verifies the package against SHA256SUMS.
A version bump on main builds and tests the packages before publishing them together on the
updates branch. Only a separate version tag creates a GitHub Release.

The tray through 0.16.0 only checks releases. To switch an existing installation to the
update channel once, run the new updater directly and approve the update in its dialog.

```sh
curl -fsSL https://raw.githubusercontent.com/Kxinha/Pc-panel/main/tray/pc-panel-update | sh -s -- --migrate
```

It checks the per-user install first, then the system package. For an AppImage, add the
absolute path to your existing PC Panel AppImage after `--migrate`. Reopen PC Panel after
migration. Preferences stay in place. Prebuilt packages are for x86_64.

Other ways, from the [releases page](https://github.com/Kxinha/Pc-panel/releases)
(also on [GitLab](https://gitlab.com/kxinha/pc-panel/-/releases)):

| System | How |
|---|---|
| Arch Linux | `sudo pacman -U ./pc-panel-*-x86_64.pkg.tar.zst`, or build `packaging/arch/PKGBUILD` with `makepkg -si` |
| Fedora | `sudo dnf install ./pc-panel-*.x86_64.rpm` |
| Any distro | `chmod +x pc-panel-*-x86_64.AppImage` and run it |

After a package install, open **PC Panel** from the application menu once and tick
**Start with system** in the tray menu.

Coming from 0.8.0 or older: the quick installer stops and removes the old Python service and its
web page. Settings in `~/.config/pc-panel` are kept.

## What it shows

- **Processor**: load dial, temperature, peak clock, package power, load average, pressure stall,
  a bar for every core, and a 10 minute chart of load and temperature
- **Graphics card** (NVIDIA through NVML): load, temperature, clock, board power against its
  limit, fan, encoder, VRAM, PCIe link, and a 10 minute chart
- **Power** shows watts, a rolling average, energy and a chart. Click **Power** for individual meters.
- **Network**: internet and router ping, loss, jitter, download and upload, with charts
- **Memory and VRAM**: used, page cache, available, swap, and the program using the most VRAM
- **Thermals and cooling**: processor, graphics card, NVMe, SSD, motherboard and DDR5
  temperatures with the highest value seen, graphics card and motherboard fans
- **Storage**: free space, temperature, read and write speed and busy share per disk, with an
  alert when a disk is saturated and the name of the program moving the most data
- **Top processes** by RAM, CPU and VRAM
- **System**: uptime, kernel, NVIDIA driver, and what the panel itself costs
- **Headset battery** (or another wireless device the kernel reports, such as a mouse or a
  controller) in the top bar, with an alert at 10 % and 5 %

On short screens, scroll with the mouse wheel, arrows, Page Up/Down or Home/End.
Below 1280 px the dashboard uses two columns, below 800 px one column and below 400 px a
stacked numeric view. Power stays available while gaming. Hover over a chart for the time
and values of the nearest recorded sample. Blank intervals have no readings.

Click the interval in the top bar to cycle through 1, 2, 3 and 5 seconds between display
updates. Sensor sampling and alert evaluation continue every second. The process list
refreshes every 3 seconds. Alert changes can update the display sooner.

### Power sources

The monitor reads accessible [hwmon](https://docs.kernel.org/hwmon/sysfs-interface.html),
[power supply](https://docs.kernel.org/power/power_supply_class.html) and
[powercap](https://docs.kernel.org/power/powercap/powercap.html) channels. The main reading
prefers a [supported PSU total](https://docs.kernel.org/hwmon/corsair-psu.html), then a
platform meter (RAPL psys or a system channel), then a discharging system battery.

When there is no system meter, **Total · CPU + GPU** adds the CPU package and the
discrete GPU. This excludes other components such as drives and motherboard power.
Integrated graphics count once within the package. If only the discrete GPU is readable,
the total stays blank and the GPU reading remains visible.

Press **P** for the power chart, coverage, CPU sensor and individual readings. CPU watts
come from readable RAPL package counters, an AMD socket PPT sensor or a labeled CPU
package channel. On Ryzen desktops with PCI ID 13c0 or 164e, the monitor handles the
PPT scaling quirk that could turn 51 W into a displayed 0 W.

Separate voltage rails, subsystem meters and charging power are listed
individually. A wall reading requires a suitable meter. The average, peak, energy and main
trace restart when the source changes.

**Clean** asks before resetting chart history, recent alert events, session traffic, ping
statistics, temperature peaks and energy counters. It truncates only the panel's
`monitor.log` and `monitor.log.admin` in the runtime directory and removes its
`update-check` cache marker. Active conditions, preferences and fan settings stay in place.
Demo mode never clears files.

## Alerts in the monitor

Open Alerts even when all readings are normal to see the last 24 changes and recoveries
in this session. Use the + and − buttons in Alerts or Power to set a power alarm in 25 W
steps. Zero disables it. This alarm follows the main reading while the monitor is open.

The alert with the highest severity appears first. Click the alert to see all active readings,
the threshold each one reached and how long it has met that threshold. Focus shows how close
the CPU and GPU temperatures are to critical. In Zen, a compact alert stays visible while the
top bar is hidden. These details also work in the two-column layout.

RAM usage raises a warning at 82%, high at 88% and critical at 94%. A swap file raises a warning
as soon as it holds any pages and clears when its usage returns to zero. The reading counts
space occupied in regular swap files. Compressed zram and swap partitions are excluded from this
alert. Pages can remain in a swap file after disk activity has stopped.

A disk is saturated when its queue is never empty, whatever its speed: a cheap SSD can sit at
100 % busy while moving 20 MB/s, and every program that touches it freezes while the processor
and memory look idle. The busy share of the last 5 seconds raises a warning at 90 %, high at 98 %
and critical at 98 % with requests taking 100 ms or more. A second alert, PC waiting on disk, reads
the kernel pressure figure (`/proc/pressure/io`, full: the share of time every runnable task was
waiting on storage) and raises a warning at 10 %, high at 25 % and critical at 50 %. The disk row
is tinted in the alert color with a `BUSY` badge and the request time, and the Storage header names
the program reading or writing the most (only your own programs; that extra reading runs only
while a disk is saturated).

## Using the window

| Key | Does |
|---|---|
| `1` `2` `3` `4` | Monolith, Focus, Zen, Numbers |
| `P` | Open or close power readings |
| `R` | Cycle display refresh interval |
| `C` | Open Clean confirmation |
| `A` | Open or close alert details |
| `T` / `Shift+T` | Next / previous theme (10 themes) |
| `W` | Light or dark |
| `M` | Move the window to the next screen |
| `F` or `F11` | Full screen |
| `Esc` | Leave full screen, or close |
| `Q` | Close |

The tray menu has **Open/Close monitor**, **Switch display**, **Eco mode** (no NVIDIA library in
the window, no NVIDIA probe in the tray), **Keep in tray when the window closes** (on by default;
turn off to quit completely when closing the window), **Animate alerts** (pulses the icon with a
`C`/`R`/`V`/`G`/`D` part badge on CPU, RAM, VRAM, GPU or disk freeze risks), **Start with system**,
**Fans**, **Check for updates** (and the daily check) and **Quit**. Window choices are saved in `~/.config/pc-panel/monitor.conf` and tray choices in
`~/.config/pc-panel/tray.conf`.

With the window closed, the tray keeps watching CPU, RAM, memory/CPU/IO stalls (PSI), disks, GPU
temperature and VRAM every 2 s (~0.54 MiB PSS, 0.00 % CPU, 0.50 wakeups/s; NVIDIA is probed in a
short-lived child every 20 s so NVML stays out of the tray's RAM). While the window is open, the
tray pauses its own readings and animates from the window's alerts.

## Cost

Measured on the development machine (Ryzen 7 9800X3D, RTX 3060 Ti), 0.10.0 and 0.11.0 side by
side in a headless KWin over 5 minutes, window open at 960 x 1044:

| | 0.10.0 | 0.11.0 |
|---|---|---|
| Readings | every 5 s (2 s gaming) | **every 1 s** |
| Top processes | every 60 s (10 s gaming) | **every 3 s** |
| Processor | 0.04 % of one core | 0.26 % of one core |
| Wakeups per second | 3.2 | 5.6 |
| Memory (PSS) | 28.8 MiB | 29.2 MiB |
| Window on 2 cores filled by 32 busy programs | 2 frames in 40 s, 21.9 s frozen | **40 frames in 40 s, at most 1.0 s apart** |

Per second, 0.11.0 spends about 0.9 ms drawing, 0.4 ms on the 1 s readings and 1 ms in the
background thread (mostly the walk over every process, about 2 ms every 3 s).

How it stays light and keeps up:

- **Two reader threads.** The 1 s reader only reads what the kernel answers from memory
  (processor, memory, disk and network counters, fast sensors), so it never waits on hardware.
  The background reader (nice 19) takes what can wait: NVMe temperatures (an admin command to the
  drive each time), DDR5 and motherboard sensors, the NVIDIA library, free space and the process
  list. A sensor that takes more than 0.3 ms to answer is moved there on its own. When those
  values lag, the graphics card and process panels show their age.
- **Normal scheduler, low priority**: nice 5 for the window and the 1 s reader. The idle class
  used before 0.11.0 gets no time at all while every core is busy. The program image and the
  font atlas are locked in RAM (about 0.6 MiB) so the window still draws while the machine swaps.
- **Pings never wait**: sent at one tick, read at the next with the kernel receive time.
- Each reading builds a record of every drawing call, compares it with the frame on screen, and
  redraws and sends to the compositor only the boxes that changed. When nothing changed, nothing
  is sent. The partial frame is checked pixel for pixel against a full redraw by
  `tests/partial-redraw.c`.
- Charts keep the lowest and highest point of every 2 pixel column, so peaks stay and the line
  costs a third of drawing every reading.
- Slow sources keep their own pace: graphics card fan every 5 s; power limit and PCIe link once a
  minute (10 s while gaming); motherboard temperature and fans every 5 minutes (every minute while
  gaming), because each read of the Nuvoton fan chip costs about 5 ms of processor time; DDR5
  temperature once a minute; NVMe temperatures every 5 s.
- Sensor files are opened once and read again with `pread`.
- When the compositor reports the window as hidden (for example minimized on KDE Plasma), it draws nothing.
- About 27 MiB of the memory is the NVIDIA library; Eco mode leaves it out.

## Not in this version

The 0.8.0 web dashboard had features the native window does not have yet: custom thresholds for temperature and memory and desktop notifications, the 24 h history, black box, game sessions, MangoHud FPS,
SSD wear from SMART, and the energy cost per day. The FPS card and the SSD
health percentage show only in the demo mode (`pc-panel-monitor --demo` or `--gaming`).

## Fan control

Tray menu, **Fans**, **Enable fan control** (the admin password is asked once). Then each fan gets:

| You want | Choice |
|---|---|
| What the BIOS or the driver does | Automatic |
| A curve that follows the temperature | Quiet, Balanced or Cool curve |
| One speed | Fixed 30, 50 or 70 % |
| Full speed | Maximum |

It reaches motherboard fans (Nuvoton, ITE and others), NVIDIA and AMD cards, and the notebook fans
Linux drivers open up (Dell, ThinkPad, ASUS, HP and others). Many notebooks keep the fan locked in
firmware; the menu then says no fan can be changed. A ThinkPad needs `thinkpad_acpi fan_control=1`.

Your own curve goes in `/var/lib/pc-panel/fans.conf`, degrees and percent, for example
`nct6799/pwm2=curve:40-30,60-50,80-100`. Above 90 °C (85 °C on a card) a curve gives 100 %.
Fans go back to their own control when the service stops, and **Turn fan control off** removes it.

## Requirements

- Linux with a Wayland compositor (KDE Plasma, GNOME, Sway and others).
- `wayland`, `libxkbcommon` and `freetype2`; the tray icon needs `libsystemd` and a tray that speaks
  StatusNotifierItem (KDE Plasma, XFCE, LXQt, Cinnamon, GNOME with the AppIndicator extension).
- Graphics card readings: NVIDIA with the proprietary driver, AMD, and Intel integrated graphics
  (usage and clock; they share the system RAM).
- Any Liberation, DejaVu or Adwaita font, or whatever fontconfig calls sans-serif and monospace.
- The window needs Wayland. In an X11 session the tray icon works and says so when clicked.
- Fan control (optional): systemd, polkit, and a fan the kernel lets root change.
- The update window (optional) is a small Qt 6 program; without Qt 6 the updater shows
  notifications instead.
- Built for x86_64. Elsewhere the quick installer compiles it when a C compiler and the headers exist.
- Developed and tested on one Arch Linux machine with KDE Plasma 6. Reports are welcome.

## Layout of this repository

```
monitor/                     the monitor window (C: Wayland, data, alerts, 2D renderer, layout)
fand/                        the optional fan control service (C, runs as root)
tray/                        the tray icon (C, sd-bus, lightweight watchdog, animated icon), the
                             updater script and its Qt update window
tests/                       alert rules, tray icon frames, partial redraw, fan menu and updater
                             tests, all isolated from the desktop
install.sh                   quick installer
packaging/                   Arch, RPM and AppImage recipes
```

## License

MIT

# PC Panel

A hardware monitor for Linux made to live on a second screen. Since 0.9.0 it is a **native Wayland
window written in C**: its own 2D renderer drawing into shared memory, no browser, no Python, no
GPU context. A tiny tray icon opens and closes it. With the window closed only the tray icon is
left, at 0 % CPU.

## Install

| You want | Command |
|---|---|
| Install for your user, no root | `curl -fsSL https://raw.githubusercontent.com/Kxinha/Pc-panel/main/install.sh \| sh` |
| Update a quick install | run the same command again |
| Remove it | `curl -fsSL https://raw.githubusercontent.com/Kxinha/Pc-panel/main/install.sh \| sh -s -- --uninstall` |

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
- **Power**: processor plus graphics card watts now, average, session energy and a chart
- **Network**: internet and router ping, loss, jitter, download and upload, with charts
- **Memory and VRAM**: used, page cache, available, swap, and the program using the most VRAM
- **Thermals and cooling**: processor, graphics card, NVMe, SSD, motherboard and DDR5
  temperatures with the highest value seen, graphics card and motherboard fans
- **Storage**: free space, temperature, read and write speed and busy share per disk
- **Top processes** by RAM, CPU and VRAM
- **System**: uptime, kernel, NVIDIA driver, and what the panel itself costs
- **Headset battery** (or another wireless device the kernel reports, such as a mouse or a
  controller) in the top bar, with an alert at 10 % and 5 %

On a window narrower than 1280 px (half of a 1080p screen, for example) it shows only the main
panels in two columns: processor, graphics card, power or the running game, network, memory,
temperatures and the top programs.

A game is detected on its own; while it runs, readings come every 2 seconds instead of 5.

## Alerts in the monitor

The alert with the highest severity appears first. Click the alert to see all active readings,
the threshold each one reached and how long it has met that threshold. Focus shows how close
the CPU and GPU temperatures are to critical. In Zen, a compact alert stays visible while the
top bar is hidden. These details also work in the two-column layout.

RAM usage raises a warning at 82%, high at 88% and critical at 94%. A swap file raises a warning
as soon as it holds any pages and clears when its usage returns to zero. The reading counts
space occupied in regular swap files. Compressed zram and swap partitions are excluded from this
alert. Pages can remain in a swap file after disk activity has stopped.

## Using the window

| Key | Does |
|---|---|
| `1` `2` `3` | Layout: Monolith, Focus (bigger numbers), Zen |
| `A` | Open or close alert details |
| `T` / `Shift+T` | Next / previous theme (10 themes) |
| `W` | Light or dark |
| `M` | Move the window to the next screen |
| `F` or `F11` | Full screen |
| `Esc` | Leave full screen, or close |
| `Q` | Close |

The tray menu has **Open/Close monitor**, **Switch display**, **Eco mode** (no NVIDIA library,
about 7 MiB, graphics card readings off), **Start with system** and **Quit**. Choices are saved in
`~/.config/pc-panel/monitor.conf`.

## Cost

Measured on the development machine (Ryzen 7 9800X3D, RTX 3060 Ti), share of one processor core
over 9 minutes, window open:

| | 0.9.0 first build | 0.9.2 |
|---|---|---|
| Processor | 0.30 to 0.60 % | **0.04 %** |
| Wakeups per second | 6.4 | 1.8 to 2.9 |
| Memory | about 52 MiB | about 52 MiB |

How it gets there:

- Each reading builds a record of every drawing call, compares it with the frame on screen, and
  redraws and sends to the compositor only the boxes that changed. A new number repaints only that
  number. When nothing changed, nothing is sent. The partial frame is checked pixel for pixel
  against a full redraw by `tests/partial-redraw.c`.
- Slow sources have their own pace: the process list, VRAM per program and graphics card fan and
  power limit once a minute (every 10 s while gaming); motherboard temperature and fans every
  5 minutes (every minute while gaming), because each read of the Nuvoton fan chip costs about 5 ms
  of processor time; DDR5 temperature once a minute.
- Sensor files are opened once and read again with `pread`.
- When the compositor reports the window as hidden (for example minimized on KDE Plasma), it draws nothing.
- About 27 MiB of the memory is the NVIDIA library; Eco mode leaves it out.

## Not in this version

The 0.8.0 web dashboard had features the native window does not have yet: fan control, configurable alert
thresholds and desktop notifications, the 24 h history, black box, game sessions, MangoHud FPS,
SSD wear from SMART, the energy cost per day, and the self update button. The FPS card and the SSD
health percentage show only in the demo mode (`pc-panel-monitor --demo` or `--gaming`).

## Requirements

- Linux with a Wayland compositor (KDE Plasma, GNOME, Sway and others).
- `wayland`, `libxkbcommon` and `freetype2`; the tray icon needs `libsystemd` and a tray that speaks
  StatusNotifierItem (KDE Plasma, XFCE, LXQt, Cinnamon, GNOME with the AppIndicator extension).
- Graphics card readings: NVIDIA with the proprietary driver. Other cards show processor side
  readings only.
- Built for x86_64. Elsewhere the quick installer compiles it when a C compiler and the headers exist.
- Developed and tested on one Arch Linux machine with KDE Plasma 6. Reports are welcome.

## Layout of this repository

```
monitor/                     the monitor window (C: Wayland, data, 2D renderer, layout)
tray/pc-panel-tray.c         the tray icon (C, sd-bus)
tests/partial-redraw.c       partial redraw against full redraw, pixel for pixel
install.sh                   quick installer
packaging/                   Arch, RPM and AppImage recipes
```

## License

MIT

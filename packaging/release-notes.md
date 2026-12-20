## 0.16.0: full panel on a portrait screen

- **Portrait screens.** On a 1080p monitor turned on its side (1080x1920), in a window or full
  screen, the panel used to show the narrow layout: huge stretched charts, no storage, no system
  panel and empty space at the bottom. Now every panel is there: processor, graphics card, the
  running game, power, network, memory, temperatures and fans, storage, all 8 top programs and the
  system panel, with the charts at a normal shape and the lists sized to what they hold.
- **Top bar on narrower windows.** From 1000 px wide the light/dark button is back, and short
  layout buttons (1 MON, 2 FOC, 3 ZEN) show whenever they fit.
- **Memory line** shows swap and pressure whenever there is room for them.
- **Fans menu** keeps one choice per fan (30 % and 50 % could both look selected in Plasma).
- **Check for updates** opens one Qt window that asks, shows the download and install, and ends
  with done or the error.

## 0.15.0: fan control is back, and Fedora shows text again

- **Fan control, desktop and notebook.** The tray menu has **Fans**: automatic, three curves, fixed
  speeds or maximum for each motherboard, notebook, AMD or NVIDIA fan. **Enable fan control** asks
  for the admin password once. A small root service does the work and gives every fan back when it
  stops. Notebooks whose firmware locks the fan cannot be controlled, and the menu says so.
- **No text on Fedora fixed.** Fonts are now found through fontconfig. With no usable font the
  window says so instead of drawing empty panels.
- **A click that did nothing now explains itself.** When the window cannot open, for example in an
  X11 session, a notification tells why.
- **Intel integrated graphics** show name, usage and clock.

Notebook fans were tested against simulated drivers only. Reports are welcome.

## 0.14.0: the tray menu updates PC Panel

The tray menu has **Check for updates**. When a new version is out, **Update now** downloads it,
checks its SHA256, installs it the way this copy was installed (pacman or dnf package with one
password dialog, AppImage, or the copy in your home) and starts it again. It also looks once a day,
which **Check for updates every day** turns off. Nothing stays in memory for it: the tray only runs
a short shell script.

Coming from 0.13.0 or older, install this one by hand one last time.

## 0.13.0: tray icon watchdog and animated freeze-risk alerts

The tray icon now watches for everything that can freeze a Linux desktop even while the monitor
window is closed, with animated alerts and a choice of whether closing the window keeps the app in
the tray or quits it completely. Built to stay virtually invisible on low-end PCs.

- **Choose close behavior.** Tick or untick **Keep in tray when the window closes** in the tray
  menu (saved in `~/.config/pc-panel/tray.conf`). When on (default), closing the window leaves the
  lightweight tray icon watching in the background; when off, closing the window (`X`, `Q`, `Esc`)
  quits both the window and the tray icon cleanly.
- **Animated tray icon with part badges.** When an alert triggers, the tray icon shifts to amber
  (warning), orange (high) or red (critical), pulses around its rim, and displays a corner badge
  naming the component in trouble: `C` (CPU), `R` (RAM / memory stall / swap file), `V` (VRAM),
  `G` (GPU temperature), or `D` (disk saturation / I/O stall). Warnings pulse for 8 s and settle;
  high alerts pulse at 3 FPS; critical alerts pulse at 5 FPS and raise `NeedsAttention` so hidden
  tray drawers surface the icon. Toggleable via **Animate alerts** in the menu.
- **All desktop-freeze risks watched** (shared rules between the window and the tray):
  - **RAM & memory starvation**: usage at 82 / 88 / 94 %, regular swap file usage, and kernel PSI
    memory full stall (`/proc/pressure/memory` `full avg10` at 5 / 15 / 30 % — "PC waiting on memory").
  - **Disk saturation & I/O stalls**: disk busy share >= 90 / 98 % and >= 100 ms average wait, plus
    `/proc/pressure/io` `full avg10` at 10 / 25 / 50 % ("PC waiting on disk").
  - **CPU heat, load & starvation**: CPU temperature >= 85 / 92 °C, load >= 95 %, and kernel PSI
    CPU starvation (`/proc/pressure/cpu` `some avg10` at 50 / 75 / 90 % — "PC waiting on CPU").
  - **GPU heat & VRAM**: GPU temperature >= 80 / 86 °C and VRAM >= 88 / 94 % (sysfs for AMD/Intel
    GPUs without loading extra libraries; short-lived child probe for NVIDIA every 20 s — or 5 s
    when near limits — so the ~22 MiB NVML library is never kept resident in the tray; disabled in
    Eco mode).
- **Zero duplicate work while the window is open.** The monitor window writes its active alerts to
  `$XDG_RUNTIME_DIR/pc-panel/alerts` (tmpfs) on change and every 3 s; the tray pauses its own
  sampling and animates from that file until the window closes.
- **App menu launch (`--open`).** Opening PC Panel from the application menu or AppImage now always
  opens the monitor window instead of accidentally toggling it closed; autostart still starts
  quietly in the tray when "Keep in tray" is enabled.
- **Measured cost (isolated D-Bus session, `-O3`)**:
  - Idle watching (Eco / non-NVIDIA): **0.54 MiB PSS**, **0.000 % CPU**, **0.50 wakeups/s** (one
    reading every 2 s from persistent open `/proc` & `/sys` fds via `pread`).
  - Idle watching with NVIDIA probe every 20 s: **0.54 MiB PSS**, **0.000 % CPU**, **0.56 wakeups/s**.
  - Critical alert animating at 5 FPS (with tray host fetching `IconPixmap`): **0.60 MiB PSS**,
    **0.000 % CPU**, **9.31 wakeups/s** (~87 µs to render all 4 icon sizes, cached per frame).
- **Tested** in isolated environments: unit tests (`tests/alerts.c`, `tests/tray-icon.c`,
  `tests/partial-redraw.c`), isolated private `dbus-run-session` integration suite
  (`tests/tray-isolated.py`) covering keep-in-tray on/off, all alert levels/animations, menu toggles
  and clean quit, AddressSanitizer + UndefinedBehaviorSanitizer passes, and headless `kwin_wayland`
  real monitor + tray handoff.

## 0.12.0: a disk at 100 % can not hide anymore

A PC can freeze with every meter far from 100 %: the processor idle, RAM free, and the system disk
with a queue that never empties. A cheap SSD (no DRAM, nearly full) can sit at 100 % busy while
moving only 20 MB/s, each request waiting more than half a second, and everything that touches
that disk stalls. Before this version the panel only had a small grey "busy" figure for it, and a
half screen window did not show disks at all.

- **Disk saturation alert.** Busy share over the last 5 seconds: warning at 90 %, high at 98 %,
  critical at 98 % with requests taking 100 ms or more (the point where programs freeze). The alert
  reads first in the top bar, for example `Disk 100% busy · 633 ms · System /`.
- **PC waiting on disk alert**, from the kernel pressure figure (`/proc/pressure/io`, "full": the
  share of time every task that wanted to run was waiting on storage): warning at 10 %, high at
  25 %, critical at 50 %. This is the freeze itself, whichever disk causes it.
- **The disk row stands out**: tinted in the level color with a colored edge, the read and write
  speed in the same color and a filled `BUSY 100% · 633 ms` badge. The Storage header gets a
  `DISK 100%` (or `PC WAITS 41%`) badge and the name of the program moving the most data, such as
  `qemu-system-x86 29.3 MB/s`.
- **Half screen windows show the disks while one is saturated**: they take the place of the program
  list and give it back when the disk calms down.
- Same colors as every other alert in each of the 10 themes; nothing changes while no disk is
  saturated.
- **Cost**: one more small file read a second. Per program disk traffic is read only while a disk is
  saturated (one extra read per process every 3 s) and only for your own programs. Measured side by
  side over 60 s: 0.157 % of one core against 0.170 % for 0.11.0, the same within noise.
- Tested with alert unit tests, the pixel for pixel partial redraw test with saturation coming and
  going, every theme and layout at 1920 and 960 px, and live with a direct read saturating a SATA SSD.

## 0.11.0: every second, also under full load

- **Readings every second** instead of every 5 (2 while gaming). Charts still span 10 minutes,
  now with a point a second; peaks are kept when a chart has more points than pixels.
- **No more freezing when the machine is busy.** Until 0.10.0 the panel ran in the idle scheduler
  class, which gets no processor time while every core is busy, and it read sensors that wait on
  hardware in the same loop as the window. Measured with the window on two cores filled by
  spinning programs (32 of them): 0.10.0 drew 2 frames in 40 s and went 21.9 s without an update;
  0.11.0 drew 40 frames in 40 s, never more than 1.0 s apart.
  - Two reader threads. The 1 s one only reads what the kernel answers from memory (processor,
    memory, disk and network counters, fast sensors) and never waits on hardware. A background
    one (nice 19) reads what can wait: NVMe temperatures (each read is an admin command to the
    drive, about 2.3 ms here and much longer under heavy disk load), the DDR5 and motherboard
    sensors, the NVIDIA library, free space and the process list. Any sensor that takes more than
    0.3 ms to answer is moved there on its own, so slow embedded controllers on notebooks are
    handled too. If the background values lag, the graphics card and process panels say how old
    they are instead of showing them as live.
  - Normal scheduler at nice 5 for the window and the 1 s reader, nice 19 for the background
    reader. The program image and the font atlas are locked in RAM (about 0.6 MiB), so the window
    still draws when the machine is swapping.
- **Ping fixed.** A ping slower than 35 ms counted as lost, so the panel could report the internet
  as offline on a normal 40 ms connection. Pings are now sent at each tick and read at the next,
  with the kernel receive time, so the reading is right even when the panel runs late, and only no
  answer within a second counts as lost. Loss and jitter cover the last 60 s.
- **Top processes every 3 s** (was once a minute, 10 s while gaming), with VRAM per program at the
  same pace; a game is detected within 3 s. Graphics card fan every 5 s (was once a minute).
- Taking a frame no longer waits: one reading went from about 38 ms of waiting (two pings and the
  NVMe sensors) to 0.3 ms.
- **Cost**, measured side by side over 5 minutes with the window open: 0.26 % of one core
  (0.10.0: 0.04 %), 5.6 wakeups a second (3.2), memory unchanged at about 29 MiB PSS. Per second
  that is about 0.9 ms drawing, 0.4 ms of 1 s readings and 1 ms in the background thread, most of
  it the walk over every process every 3 s.
- `make check` and the Arch and Fedora package builds now also run the reader threads for 3 s.

## 0.10.0: RAM, swap file and alert details

- The monitor shows the highest-severity alert first. Click it to inspect every active
  reading, its threshold and how long it has met that threshold.
- RAM alerts start at 82%, rise to high at 88% and become critical at 94%. Any space used
  in a regular swap file raises a warning, including on machines that also use zram.
- Focus shows the thermal margin for the CPU and GPU. Zen keeps a compact active alert visible.
  The alert details also work in a half-screen window.
- Checks run at the existing sampling interval, with no additional service or timer.

## 0.9.2: cleaner text, checked code

- **Nothing cut off on a narrow window.** The graphics card fan shows its percentage when the
  revolutions do not fit (they stay in Thermals), chart headers switch to a short `12 / 14 / 29ms`
  form instead of ending in `...`, the processor and graphics card charts no longer write their
  numbers over the `LOAD % / TEMP °C` legend at 1280 px, and `BOARD PWR` becomes `POWER` when the
  column is tight.
- **Checked code.** Built and run under AddressSanitizer and UndefinedBehaviorSanitizer (the pixel
  test and a live window in a headless KWin), compiled with every extra warning on and with the
  GCC static analyzer. Fixed what they found: the tray could close its autostart file twice when a
  write failed, and the font atlas did not check a failed allocation.
- **Old files removed.** The 0.8.0 Python service, its fan helper and its systemd units were still
  in the repository though no package shipped them.
- Same cost as 0.9.1: 0.04 % of one core with the window open, about 52 MiB of memory.

## 0.9.1: half screen layout, headset battery

- **Half of a 1080p screen looks right now.** Below 1280 px of width the window switches to two
  columns with only the main panels: processor and graphics card, power (the game while one runs)
  and network, memory and VRAM, temperatures and fans, and the programs using the most. Storage
  and the system panel come back on a wider window. The top bar keeps the status, theme, full
  screen, battery and clock; the layout keys `1` `2` `3` and `W` still work.
- **Headset battery** in the top bar, read from the kernel (`/sys/class/power_supply`, any device
  whose driver reports its battery there; checked with a Corsair Void Elite): level, a `+` while
  charging, and an alert at 10 % and 5 %. Looked up every 30 s, so a headset switched on
  later shows up by itself.
- The top bar no longer draws the layout buttons over the alert line when the window is narrower
  than they need.

## 0.9.0: native window, 0.04 % of one core

PC Panel is now a **native Wayland window written in C** instead of a web page served by Python.
It draws with its own 2D renderer into shared memory: no browser, no Python, no GPU context.
The tray icon opens and closes it; with the window closed only the tray icon is left, at 0 % CPU.

- **One screen with everything**: processor (dial, clock, power, every core, chart), graphics card
  (NVIDIA: load, temperature, clock, power against the limit, fan, VRAM, PCIe, chart), power,
  network (internet and router ping, loss, jitter, traffic, charts), memory and VRAM, thermals and
  fans, storage, top processes by RAM, CPU and VRAM, and system.
- **3 layouts and 10 themes**: `1` `2` `3` switch Monolith, Focus and Zen, `T` changes the theme,
  `W` light or dark, `M` moves the window to the next screen, `F` full screen. Choices are saved.
- **Light**: measured over 9 minutes on the development machine with the window open, 0.04 % of
  one core (the first native build took 0.30 to 0.60 %), 1.8 wakeups a second, about 52 MiB of
  memory, 27 MiB of it the NVIDIA library (Eco mode in the tray menu leaves it out).
  - Readings every 5 s, every 2 s while a game runs.
  - Only the parts of the window that changed are redrawn and sent to the compositor. A new number
    repaints just that number; when nothing changed, nothing is sent. Checked pixel for pixel
    against a full redraw.
  - The process list, VRAM per program and graphics card fan and power limit are read once a minute
    (10 s while gaming). Motherboard temperature and fans are read every 5 minutes (every minute
    while gaming), because each read of the Nuvoton fan chip costs about 5 ms of processor time.
  - Sensor files are opened once. A window the compositor reports as hidden draws nothing.
- **Upgrade**: the quick installer stops and removes the 0.8.0 Python service and its page.

**Not in this version yet**: fan control, alert thresholds and desktop notifications, the 24 h
history, black box, game sessions, MangoHud FPS, SSD wear from SMART, energy cost per day and the
self update button. Stay on 0.8.0 if you need them. To update later, run the quick install command
again.

## Files

| File | For |
|---|---|
| `pc-panel-*-x86_64.pkg.tar.zst` | Arch Linux: `sudo pacman -U ./pc-panel-*.pkg.tar.zst` |
| `pc-panel-*.x86_64.rpm` | Fedora: `sudo dnf install ./pc-panel-*.rpm` |
| `pc-panel-*-x86_64.AppImage` | Any distribution with Wayland |
| `pc-panel-*-x86_64.tar.gz` | Used by the curl installer |
| `pc-panel-*.tar.gz` | Source |

Quick install or update for one user, no root:

```sh
curl -fsSL https://raw.githubusercontent.com/Kxinha/Pc-panel/main/install.sh | sh
```

## 0.8.0: Complete 1080p telemetry overhaul

- **Purpose-built 1080p Command Bar & Layouts.** Replaced the legacy layout with a single 46 px command bar (views `1`–`4`, instant layout format switch, live theme & accent picker, direct buttons for Network, Power, Fans, Sensors, History and Settings, plus Fullscreen toggle `F`).
- **Three distinct 1080p Monitor formats:** **Command Deck** (full-system telemetry on one 1920 × 1080 screen with zero scrolling, plus automatic top Game FPS/Frametime/Bottleneck ribbon), **Wide Focus** (oversized numbers and wide charts for gaming/distance reading), and **Instrument HUD** (240° radial arc gauges paired with live sparklines).
- **8 redesigned themes & 6 accents.** Upgraded Obsidian, OLED Pitch, Cobalt, Daylight and High Contrast, and added Carbon Amber, Phosphor, and Arctic Slate — switchable live from the top bar. Subsystem meters now match each card's channel color and shift cleanly to alert colors only when thresholds trigger.
- **Lighter and faster rendering.** Rewrote all live charts and the 24 h timeline onto DPR-scaled `<canvas>` with zero-redraw hover crosshairs, cached `Intl` formatters, eliminated continuous CSS bar animations, and added duplicate-sample skipping on `/dados`.
- **Seamless upgrade from 0.7.0.** Existing settings, themes, custom profiles, thresholds, fan curves, port, 24 h history, energy stats, game sessions, and black box records carry over unchanged via Settings -> Check for updates -> Update now (or AppImage / Arch / RPM packages).

## 0.7.0: Power

- **Power card.** What the processor and the graphics card draw now, the **normal value of this PC**
  (median of the last 24 h) and the peak of the day. The bar compares now with the highest peak of
  24 h with a mark at the normal value; the badge says idle, normal, above normal or near the peak.
  A line under it gives the idle, gaming and 24 h peak values.
- **Power view** (details button, or `#energia`): chart of total, processor and graphics card with
  the normal value as a dashed line (1 h and 24 h show the peak of each minute); a table of idle,
  normal, gaming, high and peak values for each part; the biggest peaks of 24 h with what was
  running; energy per day for 30 days, today and this month; graphics card power limit in force,
  factory default and accepted range, time at the power limit and hardware brake.
- **Processor power without root on AMD Ryzen with integrated graphics** (Ryzen 7000, 9000 and the
  APUs): the chip reports its whole socket power through the `amdgpu` sensor. Checked on a Ryzen 7
  9800X3D: about 40 W idle and 126 W with all 16 threads busy. Some of these chips hand over the
  value in mW where the kernel expects µW; the panel corrects that. RAPL is still used when readable.
- **Exact graphics card energy (NVIDIA)** from the driver energy counter, so a spike between two
  samples still counts. The power limit is read every sample, so a limit changed by another tool
  shows at once.
- **Cost**: type the price of one kWh (and the currency, taken from your locale by default) in
  Settings, Power, and the card and view show the cost of today, the month and each day.
- **Power alert** (processor + graphics card, 10 s average): its recommended levels are 60, 75 and
  90 % of the power supply rating typed in Settings, Power; without it the alert stays quiet.
- Game sessions keep the average power and the energy used; the 24 h history has power and processor
  power peaks; the CSV log gets `cpu_watts` and `total_watts` (a log file of the same day started by an
  older version is kept as `-antes.csv`); the tray tooltip shows the power.
- AMD integrated graphics no longer show the whole chip power as the graphics card power.
- Same cost as 0.6.0: measured side by side over 4 minutes with the page closed, 91 and 93 processor
  ticks (0.38 % of one core both); working out the normal values takes about 1 ms once a minute.

## 0.6.0: longer charts, program details, why the graphics card slows down

- **Chart periods**: a click on the period label under a chart switches it from the last 10 minutes to
  the last hour or the last 24 h, built from the per minute history plus the newest live samples.
  Stretches sampled slowly while the page was closed are shaded instead of drawn as loose dots.
- **Program details**: a click on a program in the Programs card lists its processes with RAM, swap,
  CPU, start time, service and command line. Read only.
- **Scripts get their own name**: a program run by Python, Node, Perl, Ruby, Lua, PHP, Deno or Bun is
  listed under the script or module name (a generic file such as main.py takes its folder name).
- **Crashed programs are named**: a game that crashed under Proton shows as "Game (wine64-preloader)"
  from its Steam app, instead of only the executable.
- **Graphics card (NVIDIA)**: the share of busy time the card held its clock back for heat, for the
  hardware or at its power limit, the memory clock, and the PCIe link against the maximum of the slot
  and card. New alerts when the card slows down for heat or hardware, and when the PCIe link runs
  narrower than it can (a loose card or a wrong slot). The idle drop of the PCIe generation is normal
  and is not reported.
- **Processor**: a strip with every core, so one busy core stands out, and the busiest core in text.
- **Disks**: SSDs with a Phison controller (Kingston A400 and many others) show the life left and the
  amount written from their own attributes, as listed in the smartmontools drive database, instead of
  a reserve count that read as low health. The wear forecast is marked rough until it has 14 days of
  readings and 5 % of wear.
- **Events**: a click on an event opens the 24 h history on the right metric with the moment marked.
- **Game sessions**: FPS, 1 % low and the share of time held for heat or power are columns; tick two
  sessions to compare them side by side, with what got better or worse.
- **24 h history**: the page fetches only the new minutes, the chart uses the whole width of the
  window, and the panel memory is a metric. The temperature tooltip says when the 24 h peak happened.
- **Lighter page**: text and bars are written only when they change and charts are drawn only when
  their data changed. One update of the page went from about 5.8 ms to 3.8 ms on the development
  machine, and the browser tab from 1.2 % to 0.9 % of one core. Settings shows what the page costs.
  The page itself is cached by the browser (ETag).
- "RAM LEFT zero" on the RAM chart reads "RAM LEFT runs out at".

## 0.5.3: every disk on short windows

- When the Disks card is too short for all disks, the health and activity line under each disk is dropped
  first, so no disk disappears from the list. It comes back when there is room (hover a disk for everything).

## 0.5.2: notebooks, integrated graphics, battery

- **Intel integrated graphics** (i915 and xe drivers): usage and video engine use from the programs'
  DRM statistics, clock, and video memory per program. The card is called "Video memory" and counts
  GiB taken from RAM, with no alert limit of its own (the RAM alert covers it).
- **AMD integrated graphics** (APUs) are told apart from graphics cards. Their memory is the small
  reserved part plus the shared part from RAM, so the card no longer shows only 0.5 GiB. Programs
  using the video memory are listed for AMD too.
- **Battery card** (module on by default, hidden on PCs without a battery): charge, time left or time
  to full (from the average of the last 2 minutes, and up to the charge limit when one is set), power
  drawn or charging, health against the design capacity, cycles, chemistry, age from the manufacture
  date, charge limits, voltage and temperature when the kernel gives them. A low battery alert while
  unplugged, and battery % and watts in the 24 h history and in the CSV log. Headset and mouse
  batteries stay in the System card.
- **Notebook fans** from other fan chips (ThinkPad, Dell, ASUS and others) are shown read only in
  Temperatures, and the fan control buttons hide when there is nothing to control.
- **Small screens**: checked at 1366x768 and 1280x720; empty fields hide instead of leaving gaps.
- Processor names are shorter for Intel mobile chips (i5-1235U, Ultra 7 155H, Celeron N4020).
- Tested on Fedora 45 (Python 3.15): the RPM builds, installs and runs.

## 0.5.1: alerts that stand out, disks, bottleneck

- **Alerts stand out again.** Metric colors were moved away from the alert colors (no more pink or
  green lines that look like a status). A card in alert gets a filled badge (HIGH, CRITICAL), its
  chart line turns the level color, the part of the chart above the alert limit is shaded red, and a
  critical card pulses slowly (it stays still when the system asks for reduced motion). The processor and
  graphics card cards also follow their temperature level. VRAM, processor and ping charts show
  their alert limit, and a limit just above the data is pulled into view.
- **Disks on two lines**: name and free space, then health, years left, temperature, read and write
  speed and busy share. The model moved to the tooltip, and the activity line no longer disappears.
- **Game bottleneck.** The Game card says whether the game is limited by the graphics card (above
  95 % use), by the processor (a game thread above 85 % of one core) or by an FPS cap (very steady
  frames with neither busy). The game's threads are read every 10 s.
- **Frame time chart** next to the FPS chart: the worst frame of each reading, where stutters show.
- **Temperatures**: the bar now fills up to the first alert limit, and the highest reading of the last
  24 h is shown next to each sensor (kept across restarts).
- **System card**: two lines with power, internet used today (download and upload, kept across
  restarts), battery, kernel and driver.
- **Events strip** is taller and draws the processor temperature of each minute over the 24 h.
- Measured with VRChat open and the page closed: 0.09 % of one core.

## 0.5.0: game FPS, livelier charts, 24 h strip

- **Game FPS from MangoHud.** When MangoHud logging is on (see the README), the Game card shows FPS,
  frame time and the worst frame of the last reading, the session average and 1 % low, and a 10 minute
  FPS chart where the tooltip gives the worst frame of each point. The panel reads only the new lines
  of the log the game is writing, and deletes its old logs when they sit in a temporary folder. FPS
  also goes into the 24 h history (average and lowest per minute) and into game sessions.
- **Charts zoom to the data.** RAM, VRAM, graphics card and processor charts fit their range to what
  happened in the last 10 minutes instead of 0 to 100 %, so small changes are visible. Each metric
  has its own color (with a gradient under the line) and a matching mark next to the card title;
  a limit line outside the range turns into a small note.
- **Numbers change color by level**: the big number on RAM, VRAM, graphics card, processor and
  network turns yellow, orange or red with the alert level.
- **Idle modules become chips.** With the OBS or Project Zomboid module on but OBS closed or the
  server off, the card is replaced by a small chip in the top bar, leaving room for the rest.
- **Events card with the last 24 h**: a strip with the time a game was open and the minutes with an
  alert in the level color, plus one line with time gaming and the peak temperatures. Fetched every
  5 minutes, only while the card is visible.
- **Power estimate.** The System line shows the graphics card power, and the processor plus graphics
  card total when the processor energy counter (RAPL) is readable by your user.
- **Narrow windows**: the compact Game card shows "game · FPS" in one line, chips hide below 700 px,
  and chart axis labels drop the ones that would overlap.

## 0.4.3: packages outside the repositories

- **The update check now says what it cannot check.** On Arch, packages from outside the official
  repositories (AUR, built by hand) are listed in System health, "Outside the repositories", with
  their names in the tooltip and in Settings. The panel never contacts the AUR; it only reads the
  local package list (`pacman -Qm`) when you click check updates.

## 0.4.2: network view, SSD forecast, incident report

- **Network view.** The Network card says in one line whether the connection is good and where the
  trouble is; its details button opens a full screen view. The router is pinged next to the internet
  target, so the view tells "between this PC and the router" (cable, Wi-Fi, the router) from "past
  the router" (the provider), and says when the PC itself dropped UDP packets. Ping chart for the
  internet and the router (10 minutes, lost pings marked), traffic chart, a quality table (now,
  median, worst 5 %, jitter, loss), programs on the network (TCP download and upload per program,
  TCP and UDP socket counts) and the connection details (link, duplex, MTU, Wi-Fi signal, card
  errors, TCP resent, UDP dropped, totals since boot).
- **Costs nothing while closed.** The per-program list is read only while the view is open (every
  5 s, 10 s while gaming). Measured over 120 s each, against 0.4.1 on the same PC: page closed 0.108 %
  of one core in both; page open 0.592 % in both; network view open 0.675 % (0.08 % more). Memory
  about 1.5 MiB more.
- **Jitter alert** (recommended 20/40/80 ms). The 24 h history now keeps worst packet loss, jitter,
  download and upload, and game sessions keep average ping, worst loss and jitter.
- **SSD life forecast** for NVMe drives: terabytes per 1 % of wear, terabytes left to 100 % of the
  rated wear and, after a day of measured writes, the years left at your pace. Marked rough while
  the life used is under 5 %.
- **Incident report.** Each unexpected stop in the black box comes with a short list of what changed
  in the final 2 minutes (temperatures, processor clock, free RAM, swap, disk waits, lost pings).
- **Desktop notifications are off by default** on new installs; the tray icon and the page already
  show every alert. A choice already saved in Settings is kept.

## 0.4.1: black box writes 27 times less

- **The black box wrote far more than it should.** Each 512 byte record plus sync went through the
  page cache, and on recent kernels that dirties a whole large folio: measured about 1.3 MB a minute
  on ext4 instead of a few KiB. Records now go straight to the disk (O_DIRECT, one 4 KiB block):
  measured 48 KiB a minute with the page open. File systems without O_DIRECT keep the old way.

## 0.4.0: black box, 24 h history, game sessions, SSD health

- **Black box.** A summary of every sample goes to a small file of fixed size (180 KiB, the last 30
  to 60 minutes) that is written in place and synced, so it survives a freeze or a power cut. When
  the PC stops without a normal shutdown, the next boot raises an alert with the time it stopped and
  History, Black box shows the last minutes (temperatures, clocks, power, VRAM, free RAM, swap, RAM
  pressure, disk wait, ping, top program, game).
- **24 h history.** One row per minute, saved every 15 minutes, as a chart per metric (processor,
  graphics card, temperatures, power, VRAM, free RAM, swap, ping) with the minutes a game ran marked.
- **Game sessions.** When a game closes its duration, average use, peak temperatures and power, VRAM
  peak, lowest free RAM, game RAM and alerts are saved; the Game card shows the running session.
- **SSD health** through SMART (UDisks2, no root): NVMe life used, spare, data written, hours, unsafe
  shutdowns and media errors; SATA SMART status, spare, bad sectors. New alerts for life used, a
  health problem reported by the drive, and any new read/write error.
- **Gaming thresholds.** A second set of thresholds applies while a game runs (VRAM 95/98 %,
  processor 95/99 % recommended), edited in the same table with a Normal / Gaming switch.
- **Silence alerts** for 15 min, 1 h or 3 h, one alert or all, from the banner or the Events window.
- **Tray tooltip readings** (processor, graphics card, VRAM, free RAM, ping, game time), at most
  every 30 s and only when they changed. Optional.
- **Full screen shows everything**: on a 4 column window rows get shorter before any card is hidden;
  smaller windows still keep the most important cards. List rows that do not fit whole are hidden
  instead of cut in half.
- **Never competes with a game.** The service now runs with the SCHED_IDLE processor class and the
  idle disk class (only idle time), and with a game running the open page refreshes every 5 s at
  most and the program list every 10 s.
- **Measured cost** (120 s runs, share of one processor core): page closed 0.075 % before and after,
  memory 66 to 68 MiB; page open 0.45 % before, 0.30 % now (partly run to run noise); page open with
  a game running 0.16 %. The black box writes one record every 5 to 15 s (see 0.4.1 for its real disk cost).

## 0.3.3: fix

- **Programs card kept losing the "CPU by program" column** when the window got narrower. Now the
  three lists stay side by side and only the bars are left out to make room; on a very narrow card
  the lists stack.

## 0.3.2: fixes

- **Tray icon could turn into a blank page on an alert.** Plasma did not load the colored icon by
  its name and showed its "unknown" icon instead. The tray now sends the four icons as small images
  built into the program (read only memory, 16 to 48 px), the same way Electron apps do, so it no
  longer depends on an icon lookup.
- **Alert colors follow the theme.** Each theme has its own yellow, orange and red, all readable:
  darker on the light theme (the old yellow was hard to read there), brighter on high contrast.
- **Headset or mouse battery** is now in the thresholds table (recommended 15, 8 and 3 %), instead of
  a fixed 15 % warning.

## 0.3.1: lighter

The dashboard now sleeps until its next task is due, and the page opening wakes it at once,
instead of checking twice a second. Measured on the same PC over 2 minutes with the page closed:

| | 0.3.0 | 0.3.1 |
|---|---|---|
| Background watch on (default, every 10 s) | 7.5 wakeups/s, 0.10 % of one core | 1.9 wakeups/s, 0.08 % of one core |
| Background watch off | 6.7 wakeups/s | 0.35 wakeups/s, 0.00 % |

Memory is unchanged (about 34 MiB, or about 60 MiB once the NVIDIA library is loaded). Opening the
page now also refreshes the program list and fans at once instead of up to 30 s later.

## Alerts you can see

The tray icon now changes color when something needs attention: **yellow** for a warning,
**orange** for serious, **red** for critical. Its tooltip lists the problems. The icon stays static,
with no animation, and still uses no timers: the dashboard writes one tiny file and the icon is
woken by inotify only when the level changes.

Watched: low free RAM, VRAM use, processor use (30 s average), a single program using the processor,
processor, graphics card, SSD, memory and motherboard temperatures, disk space, ping, packet loss,
kernel errors and crashed programs.

## Configurable thresholds with a hardware based "Recommended"

Settings, Alerts has a table with warning, serious and critical values for every alert. Each row has
**Recommended**, which reads the limits of your own hardware:

- Graphics card: NVIDIA max operating and slowdown temperatures from the driver, AMD critical from hwmon
- Processor: AMD Tjmax per model, Intel coretemp critical
- SSDs: every NVMe drive's own warning and critical temperatures, per drive
- Memory: the DDR5 SPD sensor critical temperature
- Free RAM: scaled to the installed RAM

Untick Recommended to type your own values; an empty box turns that level off. "Reset everything to
recommended" undoes all custom values. Kernel errors and crashes can be turned off or given a level.

## Also

- With the page closed the dashboard keeps a light watch (every 10 s by default, configurable or off),
  so the tray icon and desktop notifications work without the page open.
- Desktop notifications can start from warning, serious or critical, and a problem that gets worse
  now notifies when it crosses that level.

## Files

| File | For |
|---|---|
| `pc-panel-*-x86_64.pkg.tar.zst` | Arch Linux: `sudo pacman -U ./pc-panel-*.pkg.tar.zst` |
| `pc-panel-*.x86_64.rpm` | Fedora: `sudo dnf install ./pc-panel-*.rpm` |
| `pc-panel-*-x86_64.AppImage` | Any distribution with systemd and Python 3.12+ |
| `pc-panel-*-x86_64.tar.gz` | Used by the curl installer and the self-updater |
| `pc-panel-*.tar.gz` | Source |

Already installed? Settings, "Check for a new version", then "Update now".

Quick install for one user, no root:

```sh
curl -fsSL https://raw.githubusercontent.com/Kxinha/Pc-panel/main/install.sh | sh
```

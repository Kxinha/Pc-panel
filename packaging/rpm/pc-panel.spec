%global debug_package %{nil}
# Qt 6 is only for the update window, which falls back on notifications without it
%global __requires_exclude ^libQt6
Name:           pc-panel
Version:        0.17.1
Release:        1
Summary:        Native 2D Wayland hardware monitor for Linux (pure C, zero browser), with tray icon
License:        MIT
URL:            https://github.com/Kxinha/Pc-panel
Source0:        %{name}-%{version}.tar.gz
BuildRequires:  make
BuildRequires:  gcc
BuildRequires:  gcc-c++
BuildRequires:  qt6-qtbase-devel
BuildRequires:  pkgconf-pkg-config
BuildRequires:  systemd-devel
BuildRequires:  wayland-devel
BuildRequires:  freetype-devel
BuildRequires:  libxkbcommon-devel
Requires:       systemd-libs
Requires:       libwayland-client
Requires:       freetype
Requires:       curl
Requires:       libxkbcommon
Recommends:     polkit
Recommends:     qt6-qtbase-gui
Recommends:     fontconfig

%description
PC Panel is a 100% pure C standalone 2D Wayland hardware monitor (wl_shm
pixel engine, zero browser, zero Python, zero Cairo/Pango, zero GPU context).
When closed, only the ~0.5 MiB tray icon remains at 0.00% CPU.

%prep
%autosetup

%build
make CFLAGS="%{optflags}" CXXFLAGS="%{optflags}" LDFLAGS="%{build_ldflags}"

%install
make DESTDIR=%{buildroot} PREFIX=%{_prefix} install

%files
%license LICENSE
%doc README.md
%{_bindir}/pc-panel-tray
%{_bindir}/pc-panel-monitor
%{_bindir}/pc-panel-update
%{_prefix}/lib/pc-panel/pc-panel-fand
%{_prefix}/lib/pc-panel/update-dialog
%{_datadir}/applications/pc-panel.desktop
%{_datadir}/icons/hicolor/scalable/apps/pc-panel*.svg

%changelog
* Sun Dec 20 2026 PC Panel contributors - 0.17.1-1
- Correct Ryzen PPT readings and show the scope of the power total

* Sun Dec 20 2026 PC Panel contributors - 0.17.0-1
- Scrollable dashboard, numeric view, power sensors, alert history and update channel

* Sat Dec 19 2026 PC Panel contributors - 0.16.0-1
- Portrait screens (1080x1920): every panel shown in two columns, charts no longer stretched
- Short layout buttons and the light/dark button in the top bar on windows 1000 px wide and up
- Memory line shows swap and pressure whenever they fit
- Fans menu keeps one choice per fan; Check for updates opens one Qt window
* Thu Dec 10 2026 PC Panel contributors - 0.15.0-1
- Fan control again: board, notebook and NVIDIA fans from the tray menu (automatic, three
  curves, fixed, maximum), run by a small root service that gives every fan back when stopped
- Fonts found through fontconfig (Fedora showed no text), a clear message when none exists
- A notification when the window cannot open (X11 session, missing font) instead of nothing
- Intel integrated graphics: usage and clock

* Thu Dec 10 2026 PC Panel contributors - 0.14.0-1
- Check for updates in the tray menu downloads, checks and installs the new release

* Wed Dec 09 2026 PC Panel contributors - 0.13.0-1
- Tray icon freeze-risk watchdog and animated alerts (CPU, RAM, memory/CPU/IO stalls, disk
  saturation, GPU temperature and VRAM) with part badges (C, R, V, G, D) at ~0.54 MiB PSS
- Choice to keep running in the tray or quit completely when the monitor window closes, plus
  toggleable alert animation and --open launch mode for app menus
* Sun Dec 06 2026 PC Panel contributors - 0.12.0-1
- Disk saturation and storage wait alerts: tinted disk row, busy badge with request time,
  the program moving the most data, and disks shown on narrow windows while saturated

* Sun Dec 06 2026 PC Panel contributors - 0.11.0-1
- Readings every second, kept up under full processor load; slow sensors, NVIDIA and the
  process list read by a background thread; pings no longer block or cap at 35 ms

* Sat Dec 05 2026 PC Panel contributors - 0.10.0-1
- Prioritized alerts, RAM and swap file monitoring, and alert details in all layouts

* Thu Dec 03 2026 PC Panel contributors - 0.9.2-1
- No cut off numbers on narrow windows (graphics card fan, chart stats, legend overlap)
- Memory safety fixes (tray autostart file, font atlas allocation); old 0.8.0 files removed

* Thu Dec 03 2026 PC Panel contributors - 0.9.1-1
- Narrow window layout (below 1280 px, such as half of a 1080p screen) with only the main panels
- Headset and other wireless device battery in the top bar, with a low battery alert

* Thu Dec 03 2026 PC Panel contributors - 0.9.0-1
- Native C Wayland monitor window (wl_shm, own 2D renderer, no browser, no Python) replaces the web dashboard
- Readings every 5 s (2 s while a game runs), only changed parts are redrawn: about 0.04 % of one core
- Tray icon opens and closes the monitor; fan control, history, alerts and self update are not in this version

* Thu Dec 03 2026 PC Panel contributors - 0.8.0-1
- Complete 1080p UI overhaul: Command Deck, Wide Focus & Instrument HUD layouts, 8 themes, DPR canvas charts, seamless upgrade

* Wed Nov 18 2026 PC Panel contributors - 0.7.0-1
- Power card and view: processor and graphics card watts, normal values, peaks, energy per day, cost, power alert

* Sun Nov 15 2026 PC Panel contributors - 0.6.0-1
- 1 h and 24 h chart periods, program details, GPU throttle reasons, session comparison, lighter page

* Thu Nov 12 2026 PC Panel contributors - 0.5.3-1
- Disks card shows every disk on short windows (detail line drops first)

* Thu Nov 12 2026 PC Panel contributors - 0.5.2-1
- Notebooks: Intel and AMD integrated graphics, optional battery card with time left and health, notebook fans

* Thu Nov 12 2026 PC Panel contributors - 0.5.1-1
- Stronger alert look, two line disks, game bottleneck and frame time chart, 24 h max temperatures, internet used today

* Wed Nov 11 2026 PC Panel contributors - 0.5.0-1
- Game FPS from MangoHud logs, zoomed charts with per metric colors, 24 h strip in Events, idle modules as chips

* Wed Nov 11 2026 PC Panel contributors - 0.4.3-1
- Update check lists packages from outside the official repositories

* Wed Nov 11 2026 PC Panel contributors - 0.4.2-1
- Network view (router vs internet diagnosis, quality table, programs on the network), jitter alert
- SSD life forecast, incident report, desktop notifications off by default

* Wed Nov 11 2026 PC Panel contributors - 0.4.1-1
- Black box writes one 4 KiB block straight to disk instead of a large page cache folio

* Wed Nov 11 2026 PC Panel contributors - 0.4.0-1
- Black box, 24 h history, game sessions, SSD health, gaming thresholds, silence alerts
- Tray tooltip readings, lowest priority (SCHED_IDLE), lighter page while gaming

* Tue Nov 10 2026 PC Panel contributors - 0.3.3-1
- Programs card keeps the CPU column when the window gets narrower

* Tue Nov 10 2026 PC Panel contributors - 0.3.2-1
- Tray icon sent as images, alert colors per theme, configurable battery alert

* Tue Nov 10 2026 PC Panel contributors - 0.3.1-1
- Lighter: the dashboard sleeps until the next task instead of checking twice a second

* Tue Nov 10 2026 PC Panel contributors - 0.3.0-1
- Alerts: tray icon turns yellow, orange or red, configurable thresholds with hardware based recommended values

* Tue Nov 10 2026 PC Panel contributors - 0.2.0-1
- Tray icon: change port, start with system, quit
- Self-update for every install type

* Tue Nov 10 2026 PC Panel contributors - 0.1.0-1
- First release

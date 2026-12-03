%global debug_package %{nil}
Name:           pc-panel
Version:        0.8.0
Release:        1
Summary:        Local web dashboard to monitor and control a Linux PC, with a tray icon
License:        MIT
URL:            https://github.com/Kxinha/Pc-panel
Source0:        %{name}-%{version}.tar.gz
BuildRequires:  make
BuildRequires:  gcc
BuildRequires:  systemd-devel
BuildRequires:  systemd-rpm-macros
Requires:       python3 >= 3.12
Requires:       systemd
Recommends:     (zenity or kdialog)

%description
PC Panel shows RAM, VRAM, graphics card, processor, network, programs,
temperatures, disks and system health on a local web page, and can control
fans on supported hardware. The service sleeps when the page is closed.
A small tray icon starts and stops it, changes its port and turns
start with system on or off.

%prep
%autosetup

%build
make CFLAGS="%{optflags}" LDFLAGS="%{build_ldflags}"

%install
make DESTDIR=%{buildroot} PREFIX=%{_prefix} install

%post
%systemd_post pc-panel-fans.path pc-panel-fans.service
%systemd_user_post pc-panel.service

%preun
%systemd_preun pc-panel-fans.path pc-panel-fans.service
%systemd_user_preun pc-panel.service

%postun
%systemd_postun pc-panel-fans.path pc-panel-fans.service

%files
%license LICENSE
%doc README.md
%{_bindir}/pc-panel
%{_bindir}/pc-panel-tray
%{_datadir}/applications/pc-panel.desktop
%{_datadir}/icons/hicolor/scalable/apps/pc-panel*.svg
%{_datadir}/pc-panel/
%{_prefix}/lib/pc-panel/
%{_userunitdir}/pc-panel.service
%{_unitdir}/pc-panel-fans.path
%{_unitdir}/pc-panel-fans.service

%changelog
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

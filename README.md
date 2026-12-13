# Xplora DE

**A lightweight Wayland desktop that looks and feels like Windows 11.** Written in C on top of
[wlroots](https://gitlab.freedesktop.org/wlroots/wlroots) 0.20, with no GUI toolkit (pixman + fcft),
and made to use less memory than IceWM + Xorg.

> **Beta.** Xplora DE is young and far from perfect. I use it every day, but expect rough edges
> and bugs (see [Known issues](#known-issues)). If you want to try it, you are very welcome:
> open an [issue](../../issues) with what broke, or send a pull/merge request.

![Desktop](docs/screenshots/03-start.png)

## Why

- **Windows 11 look.** Centered taskbar, Start menu with Pinned and All apps, quick settings,
  Windows 11 title bars, snap layouts, Alt+Tab cards, Win+V clipboard history and a Windows 11 style
  lock and login screen. Light, dark and a third "Dark" theme.
- **Pure Wayland.** There is no X server in the session. Xwayland only starts when an X11 app
  (Steam, games, older apps) connects and stops about 10 s after the last one closes.
- **Light.** One compositor process and one shell process (`xde-bar`), single threaded, 0 CPU when
  idle. Measured against IceWM + Xorg in the same VM (see [Performance](#performance)).
- **Native pieces, no extra daemons.** Notifications, tray (StatusNotifierItem), PipeWire volume
  mixer, NetworkManager and BlueZ panels, xdg-desktop-portal backend, screenshots and a Settings app
  are all part of the desktop.

## Screenshots

| | |
|---|---|
| ![Desktop](docs/screenshots/01-desktop.png) Desktop with icons and pinned apps | ![Windows](docs/screenshots/02-windows.png) Windows 11 style title bars |
| ![Snap](docs/screenshots/05-snap.png) Snap (Win+arrows or drag to an edge) | ![Alt+Tab](docs/screenshots/06-alttab.png) Alt+Tab |
| ![Clipboard](docs/screenshots/07-clipboard.png) Win+V clipboard history | ![Settings](docs/screenshots/08-settings.png) Settings app |
| ![Lock](docs/screenshots/10-lock.png) Lock screen (Win+L) | ![Sign in](docs/screenshots/11-lock-signin.png) Sign in |
| ![Light theme](docs/screenshots/09-light-start.png) Windows 11 light theme | |

The screenshots are made by [`docs/screenshots.sh`](docs/screenshots.sh) in a headless session
(made up apps, generated wallpaper), so you can reproduce them.

## Features

**Windows and shortcuts**
- Server side Windows 11 title bars with minimize, maximize and close; resize from every edge, or
  Alt/Super + right drag.
- Snap: drag to an edge or a corner (with a preview), Win+Left/Right/Up/Down, quarters like
  Windows 11.
- Alt+Tab, Win+D (show desktop), Win+E (file manager), Win+L (lock), Win+V (clipboard),
  Win+A (quick settings), Print (screenshot), Alt+F4. Custom shortcuts in Settings > Keyboard.
- Real fullscreen for games with tearing (`wp_tearing_control_v1`) and VRR.

**Taskbar and Start**
- Taskbar at any edge, centered or left aligned, on every screen or only the main one.
- Pinned apps you can reorder by dragging, auto hide, transparent bar (no blur, costs nothing),
  lock the taskbar.
- Start menu in Windows 11 style or KDE style (Favorites first), search, All apps, Pin to Start,
  Add to Desktop, power button (lock, sign out, restart, shut down).
- System tray with drag to hide or reorder, notifications with history, calendar.

**Quick settings and Settings app**
- Wi-Fi, wired, VPN, hidden networks, mobile hotspot, known networks with IPv4/IPv6 settings.
- Bluetooth pairing, output and microphone volume, per app volume mixer (PipeWire).
- Displays: arrange, rotate, resolution, refresh rate, scale, main display, Identify.
- Personalization (theme, wallpaper, lock screen picture), Taskbar, Keyboard, Mouse & touchpad,
  Clipboard and Accounts (profile photo) pages.

**Session**
- `xde-lock` lock screen and `xde-greeter`, a Windows 11 style login screen for greetd (optional).
- Desktop icons with a right click menu, rename, Trash.
- xdg-desktop-portal backend for screenshots and screen sharing.

## Performance

Measured in the same KVM VM (Arch, virtio-gpu, session idle for 60 s) by
[`tests/vm-session.sh`](tests/vm-session.sh):

| Session | Memory (PSS) | Idle CPU |
|---|---|---|
| **Xplora DE** (compositor + shell) | **17.6 MB** | **0 ticks/min** |
| IceWM + Xorg (default, glamor) | 89.4 MB | 6 ticks/min |
| IceWM + Xorg without acceleration (its best case) | 45.3 MB | 5 ticks/min |

With an X11 app open Xwayland adds about 28 MB (it only exists while X apps are running). With no
real GPU Xplora DE draws with pixman instead of software GL; `WLR_RENDERER=gles2` or `vulkan`
forces another renderer. The history of every measurement is in [`bench/results.tsv`](bench/results.tsv).

## Install

For now there are packages for **Arch Linux** only. Other distributions can build from source if
they ship wlroots 0.20.

| You want | Command |
|---|---|
| Install the latest release (Arch) | `sudo pacman -U https://github.com/Kxinha/XploraDE/releases/download/v0.7.0/xplora-de-0.7.0-1-x86_64.pkg.tar.zst` |
| Same, from the GitLab mirror | download the package from the [GitLab release](https://gitlab.com/kxinha/XploraDE/-/releases), then `sudo pacman -U xplora-de-0.7.0-1-x86_64.pkg.tar.zst` |
| Build the Arch package yourself | `git clone https://github.com/Kxinha/XploraDE && cd XploraDE/packaging && makepkg -si` |
| Build from source (any distro with wlroots 0.20) | `meson setup build && ninja -C build && sudo ninja -C build install` |
| Remove it | `sudo pacman -R xplora-de` |

Needed: `wlroots0.20 wayland pixman libxkbcommon fcft fontconfig libdrm libpng libjpeg-turbo
systemd-libs libpipewire pam dbus nanosvg papirus-icon-theme`.
Recommended: `xorg-xwayland` (Steam, games), `foot` (terminal), `networkmanager`, `bluez`,
`xdg-desktop-portal`, `wl-clipboard`, `xdg-utils`, `greetd` (login screen).

After installing, **Xplora DE** shows up in the session list of SDDM or any display manager.
Nothing of your current desktop is changed.

### Optional: the Windows 11 style login screen (greetd)

| You want | Command |
|---|---|
| Use the Xplora DE login screen | `sudo pacman -S greetd && sudo cp /usr/share/xplora-de/greetd/config.toml /etc/greetd/config.toml && sudo chown greeter: /var/cache/xde-greeter && sudo systemctl disable sddm && sudo systemctl enable greetd` |
| Go back to SDDM | `sudo systemctl disable greetd && sudo systemctl enable sddm` |

It takes effect on the next boot. Click or press a key to open the sign in card, Up/Down or a click
changes the user, F2 changes the session.

## Configuration

Everything can be changed in the Settings app. The files live in `~/.config/xplora-de/`:

| File | What |
|---|---|
| `xde.conf` | theme, wallpaper, lock screen picture, main display, menu style, keyboard, mouse, shortcuts |
| `bar.conf` | taskbar position and alignment, pinned apps, tray order and visibility |
| `outputs.conf` | monitor layout, mode, scale, rotation |

Logs: `~/.local/state/xplora-de/xde.log` (session) and `/var/cache/xde-greeter/greeter.log` (login screen).

## Known issues

Xplora DE is in beta. Things already known in 0.7.0:

- Games can open on a secondary monitor instead of the main one.
- Steam's own minimize button does not minimize it.
- Snap on a portrait (rotated) monitor still offers left/right halves instead of top/bottom.
- X11 games and Wine apps without a desktop file show a letter instead of their icon.
- Some Chromium/Electron tray icons (Chrome, Discord based apps) can show up twice, without an icon,
  or not respond to clicks.

Fixes for these are being worked on. Please open an issue for anything else.

## Contributing

Issues and pull/merge requests are welcome on [GitHub](https://github.com/Kxinha/XploraDE) and
[GitLab](https://gitlab.com/kxinha/XploraDE).

- Code: `src/compositor` (wlroots compositor `xde`), `src/bar` (taskbar, Start, tray, quick
  settings, notifications, clipboard), `src/settings`, `src/lock` (lock screen and greeter),
  `src/portal`, `src/shot`, `src/common`.
- Build and test in a throwaway container, so your session is never touched:
  `tests/dev.sh 'meson setup build && ninja -C build'`, then for example
  `tests/dev.sh 'bash tests/t27-keys.sh'`. Every test runs a headless session, clicks through the UI
  and saves screenshots in `tests/out/`. Run each test in its own container.
- `tests/vm-session.sh` boots a real Arch VM with greetd, logs in, runs the session and compares
  it with IceWM.
- Keep it light: no toolkit in the shell, no new always running processes, 0 CPU when idle.

## License

[MIT](LICENSE). The bundled Selawik font is under the SIL Open Font License ([data/fonts/OFL.txt](data/fonts/OFL.txt)).
Xplora DE is an independent project and is not affiliated with Microsoft. "Windows" is a trademark
of Microsoft Corporation; it is only used here to describe the look.

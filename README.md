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

Packages for every big family. Each one is tested on clean containers of the distros below
(install, session start, lock screen password, removal) by [`tests/packages.sh`](tests/packages.sh).

| You want | Command |
|---|---|
| Debian 13, Ubuntu 24.04 / 26.04, Mint 22, Pop!_OS 24.04 | `wget https://github.com/Kxinha/XploraDE/releases/download/v0.7.1/xplora-de_0.7.1-1_amd64.deb && sudo apt install ./xplora-de_0.7.1-1_amd64.deb` |
| Fedora 44 / 45 | `sudo dnf install https://github.com/Kxinha/XploraDE/releases/download/v0.7.1/xplora-de-0.7.1-1.x86_64.rpm` |
| openSUSE Tumbleweed / Slowroll | `wget https://github.com/Kxinha/XploraDE/releases/download/v0.7.1/xplora-de-0.7.1-1.x86_64.rpm && sudo zypper install --allow-unsigned-rpm ./xplora-de-0.7.1-1.x86_64.rpm` |
| Arch, Manjaro, EndeavourOS, CachyOS | `sudo pacman -U https://github.com/Kxinha/XploraDE/releases/download/v0.7.1/xplora-de-0.7.1-1-x86_64.pkg.tar.zst` |
| Try it without installing (any distro, glibc 2.38+) | `wget https://github.com/Kxinha/XploraDE/releases/download/v0.7.1/Xplora-DE-0.7.1-x86_64.AppImage && chmod +x Xplora-DE-0.7.1-x86_64.AppImage && ./Xplora-DE-0.7.1-x86_64.AppImage` |
| Put the AppImage on the login screen | `./Xplora-DE-0.7.1-x86_64.AppImage --install-session` (undo with `--remove-session`) |
| Same files from the GitLab mirror | [GitLab release](https://gitlab.com/kxinha/XploraDE/-/releases) |
| Check the download | `sha256sum -c SHA256SUMS --ignore-missing` |
| Remove it (Debian/Ubuntu) | `sudo apt purge xplora-de` |
| Remove it (Fedora / openSUSE) | `sudo dnf remove xplora-de` / `sudo zypper rm xplora-de` |
| Remove it (Arch) | `sudo pacman -R xplora-de` |
| Build every package yourself (needs podman) | `git clone https://github.com/Kxinha/XploraDE && cd XploraDE && packaging/build.sh` |
| Build from source (distro with wlroots 0.20) | `meson setup build && ninja -C build && sudo ninja -C build install` |

The AppImage opened inside KDE, GNOME or Sway runs Xplora DE in a window to try it. Started from a
text console (Ctrl+Alt+F3) it becomes the whole desktop. Its lock screen uses the system's `login`
PAM rules, and screenshot/screen share portals need the installed package.

### Safe next to what you already have

* Only new files, all named `xde*` or `xplora-de*`. The tests check every file against every package
  in the Debian, Ubuntu, Fedora, openSUSE and Arch repositories: none is shared.
* Debian, Ubuntu, Fedora and openSUSE ship wlroots 0.20 and fcft too old or not at all. The .deb and
  .rpm carry their own copies in `/usr/lib/xplora-de/lib`, reached only through Xplora DE's own
  programs (RUNPATH). Nothing goes into the system library path, no distro library is replaced, and
  apps you open from the desktop use the system's libraries as always.
* Everything else comes from your distro's official repositories as normal dependencies.
* Your display manager, current desktop, portals and settings are not touched. The portal backend
  and the settings app only apply inside an `XploraDE` session.
* Removing the package removes everything it added (`apt purge` also removes the per user photo
  folder `/var/lib/xplora-de`).

Arch package needs: `wlroots0.20 wayland pixman libxkbcommon fcft fontconfig libdrm libpng libjpeg-turbo
systemd-libs libpipewire pam dbus nanosvg papirus-icon-theme`.
Recommended everywhere: Xwayland (Steam, games), `foot` (terminal), NetworkManager, BlueZ,
`xdg-desktop-portal`, `wl-clipboard`, `greetd` (login screen), Papirus icons.

After installing, **Xplora DE** shows up in the session list of SDDM or any display manager.
Nothing of your current desktop is changed.

### Optional: the Windows 11 style login screen (greetd)

| You want | Command |
|---|---|
| Use the Xplora DE login screen (Arch example, use your package manager) | `sudo pacman -S greetd && sudo cp /usr/share/xplora-de/greetd/config.toml /etc/greetd/config.toml && sudo chown greeter: /var/cache/xde-greeter && sudo systemctl disable sddm && sudo systemctl enable greetd` |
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

Xplora DE is in beta. Things already known in 0.7.1:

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

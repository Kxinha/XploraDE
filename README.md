# Xplora DE

**A lightweight, pure Wayland desktop with the look of KDE's Breeze and Dolphin.** Three themes, Dark,
White and Void. Written in C on top of
[wlroots](https://gitlab.freedesktop.org/wlroots/wlroots) 0.20, with no GUI toolkit (pixman + fcft),
and made to use less memory than IceWM + Xorg.

> **Beta.** Xplora DE is young and far from perfect. I use it every day, but expect rough edges
> and bugs (see [Known issues](#known-issues)). If you want to try it, you are very welcome:
> open an [issue](../../issues) with what broke, or send a pull/merge request.

> **The pictures and the features on this page are the next version**, which is being tested on real
> hardware right now. The packages under [Install](#install) are still 0.7.1, with the older Windows 11
> look and without the items listed under [Known issues](#known-issues).

![Desktop](docs/screenshots/dark-03-menu.png)

## Why

- **The look of KDE.** Flat panels, thin lines and tinted selections like Breeze: centered titles
  with the app icon and arrow buttons, a menu with favorites and categories, a Settings app laid out
  like Dolphin, and the same style on the lock screen, the login screen, the password window and
  notices. **Dark** (Breeze Dark), **White** (Breeze Light) and **Void** (black with white and grey).
- **Pure Wayland.** There is no X server in the session. Xwayland is only a bridge for
  apps that are not on Wayland yet (Steam, many games): it starts when one connects and stops about
  10 s after the last one closes.
- **Light.** One compositor process and one shell process (`xde-bar`), single threaded, 0 CPU when
  idle. Measured against KDE Plasma and IceWM + Xorg (see [Performance](#performance)).
- **Native pieces, no extra daemons.** Notifications, tray (StatusNotifierItem), PipeWire volume
  mixer, NetworkManager and BlueZ panels, administrator password window, idle and suspend handling,
  night light, xdg-desktop-portal backend, screenshots and a Settings app are all part of the desktop.

## Screenshots

| | |
|---|---|
| ![White theme](docs/screenshots/white-03-menu.png) White | ![Void theme](docs/screenshots/void-03-menu.png) Void |
| ![Windows](docs/screenshots/dark-02-windows.png) Windows | ![Snap](docs/screenshots/dark-05-snap.png) Snap (Super+arrows or drag to an edge) |
| ![Settings in Dark](docs/screenshots/dark-08-settings.png) Settings in Dark | ![Settings in White](docs/screenshots/white-08-settings.png) Settings in White |
| ![Alt+Tab](docs/screenshots/void-06-alttab.png) Alt+Tab in Void | ![Clipboard](docs/screenshots/dark-07-clipboard.png) Super+V clipboard history |
| ![Lock](docs/screenshots/dark-10-lock.png) Lock screen (Super+L) | ![Sign in](docs/screenshots/dark-11-lock-signin.png) Sign in |

The screenshots are made by [`docs/screenshots.sh`](docs/screenshots.sh) in a headless session
(made up apps, generated wallpaper).

## Features

**Windows and shortcuts**
- Server side title bars with the app icon, minimize, maximize and close; resize from every edge, or
  Alt/Super + right drag.
- Snap: drag to an edge or a corner (with a preview), Super+Left/Right/Up/Down, halves and quarters. It works
  on the border between two screens too (stop there for a quarter of a second), and Super+arrow again
  carries the window to the next screen.
- Magnet: while you move or resize a window its edges stick to the screen, the taskbar and other windows.
- Alt+Tab, Super+D (show desktop), Super+E (file manager), Super+L (lock), Super+V (clipboard),
  Super+A (quick settings), Print (screenshot), Alt+F4. Custom shortcuts in Settings > Keyboard.
- Real fullscreen for games with tearing (`wp_tearing_control_v1`) and VRR, pointer lock and relative
  motion (native games and games running through Xwayland), explicit sync (`linux-drm-syncobj-v1`) when the GPU driver has it.
- Drag and drop between apps (Esc cancels), middle click paste.
- Virtual desktops (4 by default, 1 turns them off): Super+Ctrl+Left/Right or a number switches, add
  Shift to take the window along. The taskbar shows them and lists only the windows of the current one.
- Fractional scale: bar, menus, Settings, title bars and lock screen are drawn at the real pixels of
  the screen, so 125 % or 150 % stays sharp (apps that come through Xwayland are stretched).

**Taskbar and menu**
- Taskbar at any edge, left aligned or centered, on every screen or only the main one.
- Pinned apps you can reorder by dragging, auto hide, transparent bar (no blur, costs nothing),
  lock the taskbar.
- Application menu with Favorites first, categories, search, Add to Favorites, Add to Desktop, and
  Leave (lock, sleep, sign out, restart, shut down).
- System tray with drag to hide or reorder, notifications with history, calendar.

**Quick settings and Settings app**
- Wi-Fi, wired, VPN, hidden networks, mobile hotspot, known networks with IPv4/IPv6 settings.
- Bluetooth pairing, output and microphone volume, per app volume mixer (PipeWire).
- Search field that finds a page by what is on it.
- Displays: arrange, rotate, resolution, refresh rate, scale, main display, Identify.
- Default apps: browser, email, file manager, terminal, text editor, pictures, videos, music, PDF and
  archives. The choice belongs to Xplora DE only, your other desktops keep theirs.
- Startup apps: what opens by itself after you sign in (the standard XDG autostart folders), with a
  switch for each one and a button to add more.
- Power & lock: when the screen turns off, locks and the PC sleeps. Video and calls keep it on.
- Night light: always on or by the clock, 2000 K to 6500 K, done by the graphics card.
- Appearance (theme, wallpaper, lock screen picture), Taskbar, Keyboard, Mouse & touchpad,
  Clipboard and User account (profile photo) pages.
- About: version, project links, session, kernel and hardware details, and
  [updates](#updates) with their log on the screen.

**Session**
- `xde-lock` lock screen and `xde-greeter`, a login screen for greetd (optional). It shows each user
  with their own theme, picture and photo.
- Administrator password window (polkit agent), so `pkexec`, package managers and disk tools can ask.
  It only runs while a question is open.
- Sleep locks first and only then lets the PC suspend. `loginctl lock-session` works too.
- Media, volume, microphone and brightness keys. Media keys talk to whatever is playing (MPRIS).
- Desktop icons with a right click menu, rename, Trash.
- xdg-desktop-portal backend for screenshots and screen sharing.

## Performance

Measured in the same KVM VM (Arch, virtio-gpu, session idle for 60 s) by
[`tests/vm-session.sh`](tests/vm-session.sh):

| Session | Memory (PSS) | Idle CPU |
|---|---|---|
| **Xplora DE** 0.7 (compositor + shell) | **17.6 MB** | **0 ticks/min** |
| IceWM + Xorg (default, glamor) | 89.4 MB | 6 ticks/min |
| IceWM + Xorg without acceleration (its best case) | 45.3 MB | 5 ticks/min |

Against KDE Plasma 6.8.4, both installed in one VM (2 cores, 3 GB, 1280x800, no GPU), medians of four
runs. The desktop is every process Plasma starts for itself, or `xde` + `xde-bar`:

| | **Xplora DE** (next version) | KDE Plasma |
|---|---|---|
| Memory of the desktop, idle (PSS) | **21.6 MB** | 690 MB |
| Memory in use in the whole VM, three terminals open | **374 MB** | 917 MB |
| CPU, idle for 60 s | **4 M cycles** | 213 M cycles |
| CPU, moving the mouse for 8 s | **269 M cycles** | 1665 M cycles |
| CPU, text scrolling in a terminal for 10 s | **457 M cycles** | 9055 M cycles |

Plasma does much more than Xplora DE, and without a GPU it draws with software OpenGL, which costs it
more memory and CPU than on a real graphics card. In that same VM 0.7.1 uses 20.9 MB.

With an app that needs it open, Xwayland adds about 28 MB (it only exists while one is running). With no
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

### Updates

From 0.8.0 on you install it once, and updates come from this repository (GitHub, or the GitLab mirror when
GitHub does not answer).

| You want | Do |
|---|---|
| Update from the desktop | Settings > About > **Check for updates**. It shows what is new, waits for **Install now**, asks for the administrator password, shows the log of the package manager and ends with **Restart now** |
| Update from a terminal | `xde-update` |
| Only look | `xde-update check` |

Nothing is checked in the background. The packages are in [`update/`](update) next to `update.txt`, which has the
SHA-256 of each one. The part that runs as root reads that list again by itself and installs nothing but the
package named there. Copies built from source are told about a new version, but not touched.

### Safe next to what you already have

* Only new files, all named `xde*`, `xplora-de*` or `xplorade-*`. The tests check every file against every package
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
xcb-util-wm systemd-libs libpipewire pam dbus curl nanosvg papirus-icon-theme` and any `ttf-font`.
Recommended everywhere: Xwayland (Steam, games), `foot` (terminal), NetworkManager, BlueZ,
`xdg-desktop-portal`, `polkit` (administrator password window, updates from Settings), `wl-clipboard`, `greetd` (login
screen), Papirus icons, Noto Sans (the font of the screenshots, else your system's sans font is used).

After installing, **Xplora DE** shows up in the session list of SDDM or any display manager.
Nothing of your current desktop is changed.

### Optional: the Xplora DE login screen (greetd)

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
| `xde.conf` | theme, wallpaper, lock screen picture, main display, keyboard, mouse, shortcuts, desktops, idle times, night light, terminal |
| `bar.conf` | taskbar position and alignment, pinned apps, tray order and visibility |
| `outputs.conf` | monitor layout, mode, scale, rotation |
| `autostart.off` | startup apps you turned off (only here, your other desktops still open them) |

Default apps go to `~/.config/xplorade-mimeapps.list`, the standard per desktop file.

Logs: `~/.local/state/xplora-de/xde.log` (session) and `/var/cache/xde-greeter/greeter.log` (login screen).

## Known issues

Xplora DE is in beta. Known in 0.7.1, already done and coming in the next release:

- Games can open on a secondary monitor instead of the main one.
- Steam's own minimize button does not minimize it.
- Snap on a portrait (rotated) monitor still offers left/right halves instead of top/bottom.
- Games and Wine apps running through Xwayland show a letter instead of their icon when they have no
  desktop file.
- Some Chromium/Electron tray icons (Chrome, Discord based apps) can show up twice, without an icon,
  or not respond to clicks.
- No drag and drop between apps, no pointer lock (3D games cannot turn the camera freely), no
  explicit sync, and the taskbar does not come back if it crashes.
- Alt+F4 on a window that came through Xwayland closes the whole session.
- No startup apps, no password window for admin tasks, no suspend, no screen off or lock when idle, no
  default apps page.
- The old look: 0.7.1 still looks like Windows 11. The new one replaces it for good; `win11-light` and
  `win11-dark` in an old `xde.conf` become White and Dark by themselves.
- No virtual desktops, middle click paste, media and brightness keys or night light, and a blurry bar
  on screens with fractional scale.
- Windows do not snap on the border between two screens, and the mouse pointer can show up in screenshots or
  keep the shape of a window border.
- No mouse pointer in the menus of some games running through Xwayland (Minecraft and other GLFW games).
- No updates from Settings: going from 0.7.1 to the next version is the last one to install by hand.

Still missing:

- Dropping files on the desktop icons.
- Sharp apps through Xwayland on scaled screens.
- Night light needs a graphics driver with a gamma table. Virtual machines usually have none.

Please open an issue for anything else.

## Contributing

Issues and pull/merge requests are welcome on [GitHub](https://github.com/Kxinha/XploraDE) and
[GitLab](https://gitlab.com/kxinha/XploraDE).

- Code: `src/compositor` (wlroots compositor `xde`), `src/bar` (taskbar, menu, tray, quick
  settings, notifications, clipboard, session), `src/settings`, `src/lock` (lock screen and greeter), `src/auth` (password window),
  `src/portal`, `src/shot`, `src/common`.
- Build and test in a throwaway container, so your session is never touched:
  `tests/dev.sh 'meson setup build && ninja -C build'`, then for example
  `tests/dev.sh 'bash tests/t27-keys.sh'`. Every test runs a headless session, clicks through the UI
  and saves screenshots in `tests/out/`. Run each test in its own container.
- `tests/vm-session.sh` boots a real Arch VM with greetd, logs in, runs the session and compares
  it with IceWM.
- Keep it light: no toolkit in the shell, no new always running processes, 0 CPU when idle.

## License

[MIT](LICENSE). Xplora DE is an independent project and is not part of KDE. The Dark and White themes
follow the colors of KDE's Breeze; no KDE code or artwork is included. Version 0.7.1 bundles the
Selawik font, which is under the SIL Open Font License; the next version bundles no font.

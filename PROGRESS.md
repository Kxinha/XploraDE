# Xplora DE progress

## Done
### 1.1 Dev container + compositor skeleton (2026-12-12)
- Container `localhost/xplora-de-dev` (container/Containerfile, Arch, wlroots0.20 0.20.2 = latest upstream release, checked on gitlab.freedesktop.org). Run anything with `tests/dev.sh '<cmd>'` (rootless, --network=none, repo at /proj).
- `src/compositor/xde.c` started from wlroots 0.20.2 tinywl. Added: own focus tracking (works without keyboard), centered + cascaded placement, focus next window on unmap, Alt+left drag move, Alt+right drag resize, screencopy + xdg-output (grim works), headless outputs via XDE_HEADLESS_SIZE / XDE_HEADLESS_OUTPUTS (sets WLR_HEADLESS_OUTPUTS=0 so wlroots adds none of its own), log level ERROR unless XDE_DEBUG.
- Test control fifo `$XDE_CTL`: `cursor X Y`, `press N`/`release N` (0 left 1 right), `alt 0|1`, `focus T`, `close T`, `dump PATH` (win<TAB>title x y w h focused), `quit`.
- tests/lib.sh helpers, tests/t11-windows.sh 12/12 PASS, screenshot tests/out/t11.png checked by eye.
- Quick numbers: xde alone 12.1 MB PSS idle, 14.0 MB with 3 foot windows, 0 CPU ticks idle, 1 thread.

### 1.2 Benchmark vs IceWM + Xorg (2026-12-12)
- `bench/run.sh` (RUNS, IDLE, STEP, NOTE env; flock /tmp/xde-bench.lock so two never run at once) starts a fresh container per run and runs `bench/in.sh xde|icewm`, median goes to bench/results.tsv.
- Session = every desktop process (xde | Xorg + icewm-session + icewm, + icewmbg/icewmtray if they ever start). Clients (foot vs xterm) are not counted. Xorg runs as /usr/lib/Xorg directly with bench/xorg-dummy.conf via -configdir (Xorg.wrap refuses non console users).
- Startup: xde = until wayland socket; IceWM = Xorg start until _NET_SUPPORTING_WM_CHECK.
- Medians (3 runs, 60 s idle): xde 12.0 MB / 13.3 MB with 3 windows, 0 ticks, 1 thread, 6 ms. IceWM+Xorg 62.3 MB / 59.5 MB, 1 tick, 4 threads, 39 ms.
- Caveat: pixman headless has no GPU driver mapped; on real DRM + NVIDIA/Mesa the compositor will grow (Xorg dummy also has no GPU, so both sides are equally unfair). PSS of shared libs shifts to clients when windows open (why IceWM 3 windows < 0 windows).

### 1.3 Win11 decorations + 3 themes (2026-12-12)
- Code split: src/compositor/xde.h (structs), deco.c (title bar painter), theme.c (themes + inotify), xde.c.
- xdg-decoration: every client that supports it gets server side decorations (foot does; GTK 4 apps stay CSD, nothing drawn then).
- Title bar 32 px, caption buttons 46 px (min, max/restore, close with #c42b1c hover), 8 px rounded top corners with 1 px border, all AA, drawn on the CPU into a plain ARGB wlr_buffer only when width, focus, title, hover, press, maximize or theme change. Side and bottom borders are 1 px scene rects. Title text with fcft (Selawik shipped in data/fonts, OFL, added with FcConfigAppFontAddDir), ellipsis free clip before the buttons.
- Frame model: toplevel->scene_tree = frame root (title bar top left), xdg_tree child at (-geo.x, 32 - geo.y). dump now prints frame x y, content w h, focused ssd maximized minimized hover_btn.
- Behaviour: drag title moves, double click title maximizes/restores, maximized window restores only after a real 5 px drag (Win11), buttons act on release over the same button, 6 px invisible resize band outside SSD windows with resize cursors, minimize hides + focuses next (ctl restore T brings back until the bar exists), maximize fills the output (bar space reserved in 1.4).
- Themes data/themes/{win11-light,win11-dark,dark}.theme (palettes from Xplora main.c), chosen by `theme = NAME` in $XDG_CONFIG_HOME/xplora-de/xde.conf, live via inotify; names with / are sanitized, unknown falls back to win11-light. Desktop color comes from the theme.
- Tests: t13-deco.sh 15/15, t11 12/12. Screens tests/out/t13-{win11-light,win11-dark,dark,max}.png checked by eye.
- Bench: xde 15.9 MB idle / 14.9 MB with 3 windows (was 12.0 / 13.3), IceWM+Xorg 57.5 / 54.8. The +3.9 MB is harfbuzz (+glib/gobject it links), freetype, fontconfig: shared libs every GTK/Qt app maps too (PSS drops once windows open), IceWM uses Xft/freetype as well. Accepted for that reason. Biggest single item is the 3.6 MB headless swapchain in /dev/shm (same before).

### 1.4 Taskbar (2026-12-12)
- Compositor: wlr-layer-shell v4 (4 layer trees, exclusive zones, usable area per output,
  maximized windows refit), wlr-foreign-toplevel-management (title, app_id, activated,
  minimized, maximized; activate/minimize/maximize/close requests), spawns `xde-bar`
  (XDE_BAR env, `none` to skip) as a separate process so a bar crash never kills the session.
- Seat always advertises POINTER (headless had caps 0, clients never bound wl_pointer).
- `xde-bar` (src/bar/bar.c): plain wayland-client, pixman + fcft, 48 px, centered Start mark
  (own diamond X, not the Windows logo) + letter tiles per app_id, Win11 pills (accent when
  active, grey when open), click active = minimize, otherwise restore + activate; clock
  HH:MM over date via minute aligned timerfd; theme live via inotify. 1 thread, 0 idle ticks.
- common/paint + common/themefile shared by compositor and bar.
- Tests: t14-bar.sh 12/12, t11 12/12, t13 15/15 (maximize now 1280x(672-32)).
- Bench (median of 3): xde+bar PSS 19.9 MB idle / 18.7 MB with 3 windows, 0 ticks, 2 threads,
  28 ms to bar on screen. IceWM+Xorg 57.6 / 54.9 MB, 2 ticks, 4 threads, 37 ms.
  +4 MB vs 1.3 is the new bar process (its own fcft/fontconfig/libwayland-client copies of
  private dirty pages); accepted, still ~2.9x lighter than IceWM.

## Notes / problems
- Clicks land on a window's invisible CSD resize border, so test points must be well inside the visible area.

## Next
1.5 Start menu: layer-shell popup from the bar (overlay layer, keyboard exclusive while open),
pinned apps grid + search over .desktop files (XDG_DATA_DIRS/applications), launch via
fork/exec with field codes stripped, icons from icon theme (rasterized once, cached in
$XDG_RUNTIME_DIR). Consider merging the menu into xde-bar process to avoid a 3rd process.

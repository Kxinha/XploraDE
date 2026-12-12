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

## Notes / problems
- Clicks land on a window's invisible CSD resize border, so test points must be well inside the visible area.

## Next
1.4 Bar: separate layer-shell client (src/bar), wlr-layer-shell in the compositor (exclusive zone so maximize leaves room), wlr-foreign-toplevel-management for the window list (activate, minimize toggle like Win11), centered Start button + window buttons, clock on the right, theme colors from the same .theme files. Bar draws with pixman + fcft, no toolkit. Measure: whole session = xde + bar.
- Later: rounded bottom corners of client content need clipping the scene supports (wlroots scene has no corner radius); maybe draw corner masks with the desktop color under no window, or skip.

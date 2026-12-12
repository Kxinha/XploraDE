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

## Notes / problems
- foot client side decorations make `dump` y about 26 px above the visible title bar (geometry vs CSD subsurface). Revisit in 1.3 with server side decorations.
- Clicks land on a window's invisible CSD resize border, so test points must be well inside the visible area.

## Next
1.3 Server side decorations Win11 style (xdg-decoration, title bar 32 px, rounded 8 px corners, min/max/close buttons with red close hover) + 3 themes (Win11 light, Win11 dark, Dark) in ~/.config/xplora-de/theme.conf style text file, reloaded without restart. Fix the 26 px CSD dump offset at the same time. Rerun bench/run.sh after.

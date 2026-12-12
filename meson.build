project('xplora-de', 'c', version: '0.1.0',
  default_options: ['c_std=c11', 'warning_level=2', 'buildtype=release', 'b_ndebug=if-release'])
add_project_arguments('-DWLR_USE_UNSTABLE', '-D_POSIX_C_SOURCE=200809L',
  '-Wno-unused-parameter', language: 'c')
wlroots = dependency('wlroots-0.20')
wayland_server = dependency('wayland-server')
xkb = dependency('xkbcommon')
wl_protocol_dir = dependency('wayland-protocols').get_variable('pkgdatadir')
wayland_scanner = find_program('wayland-scanner')
xdg_shell_xml = wl_protocol_dir / 'stable/xdg-shell/xdg-shell.xml'
xdg_shell_h = custom_target('xdg-shell-protocol.h', input: xdg_shell_xml,
  output: 'xdg-shell-protocol.h', command: [wayland_scanner, 'server-header', '@INPUT@', '@OUTPUT@'])
executable('xde', 'src/compositor/xde.c', xdg_shell_h,
  dependencies: [wlroots, wayland_server, xkb], install: true)

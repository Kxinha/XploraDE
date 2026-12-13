project('xplora-de', 'c', version: '0.7.1',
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
proto_srv = []
proto_cli = [custom_target('xdg-shell-protocol.c', input: xdg_shell_xml,
  output: 'xdg-shell-protocol.c', command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'])]
foreach p : ['wlr-layer-shell-unstable-v1', 'wlr-foreign-toplevel-management-unstable-v1', 'wlr-screencopy-unstable-v1']
  x = 'protocol' / p + '.xml'
  proto_srv += custom_target(p + '-protocol.h', input: x, output: p + '-protocol.h',
    command: [wayland_scanner, 'server-header', '@INPUT@', '@OUTPUT@'])
  proto_cli += custom_target(p + '-client-protocol.h', input: x, output: p + '-client-protocol.h',
    command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'])
  proto_cli += custom_target(p + '-protocol.c', input: x, output: p + '-protocol.c',
    command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'])
endforeach
dc_xml = wl_protocol_dir / 'staging/ext-data-control/ext-data-control-v1.xml'
proto_clip = [custom_target('ext-data-control-client.h', input: dc_xml, output: 'ext-data-control-v1-client-protocol.h',
    command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@']),
  custom_target('ext-data-control.c', input: dc_xml, output: 'ext-data-control-v1-protocol.c',
    command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'])]
vp_xml = wl_protocol_dir / 'stable/viewporter/viewporter.xml'
proto_cli += [custom_target('viewporter-client.h', input: vp_xml, output: 'viewporter-client-protocol.h',
    command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@']),
  custom_target('viewporter.c', input: vp_xml, output: 'viewporter-protocol.c',
    command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'])]
xo_xml = wl_protocol_dir / 'unstable/xdg-output/xdg-output-unstable-v1.xml'
proto_portal = [custom_target('xdg-output-client.h', input: xo_xml, output: 'xdg-output-unstable-v1-client-protocol.h',
    command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@']),
  custom_target('xdg-output.c', input: xo_xml, output: 'xdg-output-unstable-v1-protocol.c',
    command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'])]
datadir = get_option('prefix') / get_option('datadir') / 'xplora-de'
add_project_arguments('-DXDE_DATADIR="@0@"'.format(datadir), language: 'c')
add_project_arguments('-DXDE_LIBEXECDIR="@0@"'.format(get_option('prefix') / get_option('libexecdir')), language: 'c')
cc = meson.get_compiler('c')
nanosvg = [cc.find_library('nanosvg'), cc.find_library('nanosvgrast')]
executable('xde',
  'src/compositor/xde.c', 'src/compositor/deco.c', 'src/compositor/theme.c',
  'src/compositor/layers.c', 'src/compositor/lock.c', 'src/compositor/outputs.c', 'src/compositor/output_copy.c', 'src/compositor/shotsrv.c', 'src/compositor/game.c', 'src/compositor/xwl.c', 'src/compositor/wallpaper.c', 'src/common/image.c', 'src/common/paint.c', 'src/common/themefile.c', xdg_shell_h, proto_srv,
  dependencies: [wlroots, wayland_server, xkb, dependency('libinput'), dependency('xcb'), dependency('pixman-1'), dependency('fcft'),
    dependency('fontconfig'), dependency('libdrm'), dependency('libpng'), dependency('libjpeg'), cc.find_library('m')],
  install: true)
executable('xde-bar', 'src/bar/bar.c', 'src/bar/panel.c', 'src/bar/menu.c', 'src/bar/notify.c', 'src/bar/audio.c', 'src/bar/qs.c', 'src/bar/tray.c', 'src/bar/net.c', 'src/bar/bt.c', 'src/bar/desktop.c', 'src/bar/pins.c', 'src/bar/clip.c', 'src/common/paint.c', 'src/common/themefile.c', 'src/common/icons.c', proto_cli, proto_clip,
  dependencies: [dependency('wayland-client'), xkb, dependency('libsystemd'), dependency('libpipewire-0.3'), dependency('pixman-1'), dependency('fcft'),
    dependency('fontconfig'), dependency('libpng'), nanosvg, cc.find_library('m')],
  install: true)
install_subdir('data/themes', install_dir: datadir)
install_data('data/fonts/selawk.ttf', 'data/fonts/selawksb.ttf', 'data/fonts/OFL.txt',
  install_dir: datadir / 'fonts')
executable('xde-portal', 'src/portal/portal.c', 'src/common/paint.c', 'src/common/themefile.c', proto_cli, proto_portal,
  dependencies: [dependency('wayland-client'), dependency('libsystemd'), dependency('libpipewire-0.3'),
    dependency('pixman-1'), dependency('fcft'), dependency('fontconfig'), dependency('libpng'), cc.find_library('m')],
  install: true, install_dir: get_option('libexecdir'))
conf_portal = configuration_data()
conf_portal.set('libexecdir', get_option('prefix') / get_option('libexecdir'))
configure_file(input: 'data/portal/org.freedesktop.impl.portal.desktop.xde.service.in',
  output: 'org.freedesktop.impl.portal.desktop.xde.service', configuration: conf_portal,
  install_dir: get_option('datadir') / 'dbus-1/services')
install_data('data/portal/xde.portal', install_dir: get_option('datadir') / 'xdg-desktop-portal/portals')
install_data('data/portal/xplorade-portals.conf', install_dir: get_option('datadir') / 'xdg-desktop-portal')
sl_xml = wl_protocol_dir / 'staging/ext-session-lock/ext-session-lock-v1.xml'
proto_lock = [custom_target('ext-session-lock-client.h', input: sl_xml, output: 'ext-session-lock-v1-client-protocol.h',
    command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@']),
  custom_target('ext-session-lock.c', input: sl_xml, output: 'ext-session-lock-v1-protocol.c',
    command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'])]
executable('xde-shot', 'src/shot/shot.c', 'src/common/paint.c', proto_cli, proto_portal,
  dependencies: [dependency('wayland-client'), dependency('wayland-cursor'), xkb, dependency('libsystemd'),
    dependency('pixman-1'), dependency('fcft'), dependency('fontconfig'), dependency('libpng'), cc.find_library('m')],
  install: true)
executable('xde-lock', 'src/lock/lock.c', 'src/common/paint.c', 'src/common/themefile.c', 'src/common/image.c', proto_lock,
  dependencies: [dependency('wayland-client'), xkb, dependency('pam'), dependency('pixman-1'),
    dependency('fcft'), dependency('fontconfig'), dependency('libpng'), dependency('libjpeg'), cc.find_library('m')],
  install: true)
executable('xde-greeter', 'src/lock/lock.c', 'src/common/paint.c', 'src/common/themefile.c', 'src/common/image.c', proto_lock,
  c_args: ['-DXDE_GREETER'],
  dependencies: [dependency('wayland-client'), xkb, dependency('pixman-1'),
    dependency('fcft'), dependency('fontconfig'), dependency('libpng'), dependency('libjpeg'), cc.find_library('m')],
  install: true)
install_data('data/pam/xde-lock', install_dir: get_option('sysconfdir') / 'pam.d')
xdeco_xml = wl_protocol_dir / 'unstable/xdg-decoration/xdg-decoration-unstable-v1.xml'
om_xml = 'protocol/wlr-output-management-unstable-v1.xml'
proto_settings = []
foreach pair : [['xdg-decoration-unstable-v1', xdeco_xml], ['wlr-output-management-unstable-v1', om_xml]]
  proto_settings += custom_target(pair[0] + '-client.h', input: pair[1], output: pair[0] + '-client-protocol.h',
    command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'])
  proto_settings += custom_target(pair[0] + '-s.c', input: pair[1], output: pair[0] + '-protocol.c',
    command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'])
endforeach
proto_settings += custom_target('xdg-shell-client.h', input: xdg_shell_xml, output: 'xdg-shell-client-protocol.h',
  command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'])
executable('xde-settings', 'src/settings/settings.c', 'src/bar/audio.c', 'src/bar/net.c', 'src/bar/bt.c',
  'src/common/paint.c', 'src/common/themefile.c', 'src/common/image.c', proto_cli, proto_settings,
  dependencies: [dependency('wayland-client'), xkb, dependency('libsystemd'), dependency('libpipewire-0.3'),
    dependency('pixman-1'), dependency('fcft'), dependency('fontconfig'), dependency('libpng'),
    dependency('libjpeg'), cc.find_library('m')],
  install: true)
install_data('data/xde-settings.desktop', install_dir: get_option('datadir') / 'applications')
tc_xml = wl_protocol_dir / 'staging/tearing-control/tearing-control-v1.xml'
executable('xde-gameclient', 'tests/tools/gameclient.c', proto_cli, proto_settings,
  custom_target('tearing-client.h', input: tc_xml, output: 'tearing-control-v1-client-protocol.h',
    command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@']),
  custom_target('tearing-client.c', input: tc_xml, output: 'tearing-control-v1-protocol.c',
    command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@']),
  dependencies: [dependency('wayland-client')], install: false)
install_data('data/session/xplora-de.desktop', install_dir: get_option('datadir') / 'wayland-sessions')
install_data('data/session/xplora-de-session', install_dir: get_option('bindir'), install_mode: 'rwxr-xr-x')
install_data('data/greetd/config.toml', install_dir: datadir / 'greetd')
install_emptydir(get_option('localstatedir') / 'cache/xde-greeter', install_mode: 'rwx------')
# per user face + lock picture the greeter can read (the homes are private)
install_emptydir(get_option('localstatedir') / 'lib/xplora-de/users', install_mode: 'rwxrwxrwt')
install_data('data/xwayland/xde-xwayland-nogl', install_dir: get_option('libexecdir'), install_mode: 'rwxr-xr-x')

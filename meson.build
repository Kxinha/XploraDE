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
xo_xml = wl_protocol_dir / 'unstable/xdg-output/xdg-output-unstable-v1.xml'
proto_portal = [custom_target('xdg-output-client.h', input: xo_xml, output: 'xdg-output-unstable-v1-client-protocol.h',
    command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@']),
  custom_target('xdg-output.c', input: xo_xml, output: 'xdg-output-unstable-v1-protocol.c',
    command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'])]
datadir = get_option('prefix') / get_option('datadir') / 'xplora-de'
add_project_arguments('-DXDE_DATADIR="@0@"'.format(datadir), language: 'c')
cc = meson.get_compiler('c')
executable('xde',
  'src/compositor/xde.c', 'src/compositor/deco.c', 'src/compositor/theme.c',
  'src/compositor/layers.c', 'src/compositor/lock.c', 'src/compositor/outputs.c', 'src/compositor/game.c', 'src/compositor/wallpaper.c', 'src/common/image.c', 'src/common/paint.c', 'src/common/themefile.c', xdg_shell_h, proto_srv,
  dependencies: [wlroots, wayland_server, xkb, dependency('pixman-1'), dependency('fcft'),
    dependency('fontconfig'), dependency('libdrm'), dependency('libpng'), dependency('libjpeg'), cc.find_library('m')],
  install: true)
executable('xde-bar', 'src/bar/bar.c', 'src/bar/menu.c', 'src/bar/notify.c', 'src/bar/audio.c', 'src/bar/qs.c', 'src/bar/tray.c', 'src/bar/net.c', 'src/bar/bt.c', 'src/common/paint.c', 'src/common/themefile.c', proto_cli,
  dependencies: [dependency('wayland-client'), xkb, dependency('libsystemd'), dependency('libpipewire-0.3'), dependency('pixman-1'), dependency('fcft'),
    dependency('fontconfig'), dependency('libpng'), cc.find_library('m')],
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
install_data('data/portal/xde-portals.conf', install_dir: get_option('datadir') / 'xdg-desktop-portal')
sl_xml = wl_protocol_dir / 'staging/ext-session-lock/ext-session-lock-v1.xml'
proto_lock = [custom_target('ext-session-lock-client.h', input: sl_xml, output: 'ext-session-lock-v1-client-protocol.h',
    command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@']),
  custom_target('ext-session-lock.c', input: sl_xml, output: 'ext-session-lock-v1-protocol.c',
    command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'])]
executable('xde-lock', 'src/lock/lock.c', 'src/common/paint.c', 'src/common/themefile.c', proto_lock,
  dependencies: [dependency('wayland-client'), xkb, dependency('pam'), dependency('pixman-1'),
    dependency('fcft'), dependency('fontconfig'), cc.find_library('m')],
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

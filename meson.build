project(
  'xfce4-dashboard',
  'c',
  version : '1.0.0',
  license : 'GPL-2.0-or-later',
  meson_version : '>= 0.54.0',
  default_options : ['c_std=gnu11', 'buildtype=debugoptimized', 'warning_level=2']
)

cc = meson.get_compiler('c')
gnome = import('gnome')
i18n = import('i18n')

dependency_versions = {
  'glib': '>= 2.66',
  'gtk': '>= 3.24.0',
  'xfce4': '>= 4.16.0',
  'x11': '>= 1.6.7',
  'xcomposite': '>= 0.2',
}

x11_backend = dependency('gdk-x11-3.0', required: get_option('x11'))
gdk_wayland = dependency('gdk-wayland-3.0', required: get_option('wayland'))
gtk_layer_shell = dependency('gtk-layer-shell-0', version: '>= 0.6', required: get_option('wayland'))
enable_wayland = gdk_wayland.found() and gtk_layer_shell.found()
windowing = dependency('libxfce4windowing-0', version: '>= 4.20.0')
windowing_ui = dependency('libxfce4windowingui-0', version: '>= 4.20.0')
windowing_x11 = dependency('libxfce4windowing-x11-0', required: get_option('x11'))
gio_unix = dependency('gio-unix-2.0', version: dependency_versions['glib'])
gtk = dependency('gtk+-3.0', version: dependency_versions['gtk'])
xfconf = dependency('libxfconf-0', version: dependency_versions['xfce4'])
libxfce4ui = dependency('libxfce4ui-2', version: dependency_versions['xfce4'])
libxfce4util = dependency('libxfce4util-1.0', version: dependency_versions['xfce4'])
x11 = dependency('x11', version: dependency_versions['x11'], required: get_option('x11'))

enable_x11 = x11_backend.found() and windowing_x11.found() and x11.found()
if enable_x11
  xcomposite = dependency('xcomposite', version: dependency_versions['xcomposite'], required: get_option('xcomposite'))
  if xcomposite.found()
    xdamage = dependency('xdamage', required: get_option('xcomposite'))
  endif
endif
if not enable_x11 and not enable_wayland
  error('Enable at least one of the X11 and Wayland backends')
endif

feature_cflags = []
if enable_wayland
  feature_cflags += '-DHAVE_GTK_WAYLAND=1'
endif
if enable_x11
  feature_cflags += '-DHAVE_GTK_X11=1'
endif

if enable_x11 and xcomposite.found() and xdamage.found()
  feature_cflags += '-DHAVE_XCOMPOSITE=1'
endif
extra_cflags = []
extra_cflags_check = [
  '-Wmissing-declarations',
  '-Wmissing-noreturn',
  '-Wold-style-definition',
  '-Wredundant-decls',
  '-Wpointer-arith',
  '-Wcast-align',
  '-Winit-self',
  '-Wshadow',
  '-Wmissing-include-dirs',
  '-Wundef',
  '-Wformat',
  '-Wformat-security',
  '-Wformat-y2k',
  '-Wnested-externs',
  '-Wno-unused-parameter',
  '-Wno-declaration-after-statement',
  '-Wno-missing-field-initializers',
  '-Werror=implicit-function-declaration',
  '-Wno-error=deprecated-declarations',
]

optimization = get_option('optimization')
if get_option('debug') and optimization in ['0', 'g']
  extra_cflags_check += '-fstack-protector-strong'
  extra_cflags += [
    '-DG_ENABLE_DEBUG',
  ]
elif optimization in ['3', 's']
  extra_cflags += [
    '-DNDEBUG',
    '-DG_DISABLE_CAST_CHECKS',
    '-DG_DISABLE_ASSERT',
  ]
endif

extra_cflags += [
  '-DGLIB_VERSION_MIN_REQUIRED=GLIB_VERSION_2_66',
  '-DGLIB_VERSION_MAX_ALLOWED=GLIB_VERSION_2_66',
  '-DG_LOG_USE_STRUCTURED=1',
  '-DPACKAGE_STRING="@0@ @1@"'.format(meson.project_name(), meson.project_version()),
  '-DPACKAGE_LOCALE_DIR="@0@"'.format(get_option('prefix') / get_option('localedir')),
  '-DGETTEXT_PACKAGE="@0@"'.format(meson.project_name()),
]

add_project_arguments(cc.get_supported_arguments(extra_cflags_check), language: 'c')
add_project_arguments(extra_cflags, language: 'c')
add_project_arguments(feature_cflags, language: 'c')

subdir('data')
subdir('settings')
subdir('src')
subdir('panel-plugin')
subdir('po')

# Both commands must work on build machines without a compositor or a session bus.
foreach program : [dashboard, settings]
  test(program.name() + ' version', program, args: ['--version'],
    env: ['DISPLAY=', 'WAYLAND_DISPLAY=', 'DBUS_SESSION_BUS_ADDRESS=disabled:'])
endforeach

summary({'GTK X11': enable_x11, 'GTK Wayland': enable_wayland})

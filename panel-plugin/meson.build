libxfce4panel = dependency('libxfce4panel-2.0', version: dependency_versions['xfce4'], required: get_option('panel-plugin'))
if libxfce4panel.found()
  plugin_dir = 'xfce4' / 'panel' / 'plugins'
  shared_module('dashboard', 'button.c',
    dependencies: [libxfce4panel, libxfce4ui, xfconf],
    c_args: ['-DBINDIR="@0@"'.format(get_option('prefix') / get_option('bindir'))],
    gnu_symbol_visibility: 'hidden',
    install: true,
    install_dir: get_option('libdir') / plugin_dir)

  i18n.merge_file(input: 'dashboard.desktop.in', output: 'dashboard.desktop',
    type: 'desktop', po_dir: '..' / 'po',
    install: true, install_dir: get_option('datadir') / plugin_dir)
endif
summary({'Xfce panel button': libxfce4panel.found()})

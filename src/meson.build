garcon = dependency('garcon-1', version: dependency_versions['xfce4'])
gtk_dashboard_deps = [garcon, gtk, gio_unix, windowing, windowing_ui, libxfce4util, xfconf]
gtk_dashboard_sources = ['main.c', 'dashboard.c', 'window-overview.c', 'providers.c', 'corners.c', 'categories.c']
gtk_dashboard_sources += gnome.compile_resources('dashboard-resources', 'resources.xml')
if enable_x11
  gtk_dashboard_deps += [x11_backend, windowing_x11, x11]
  if xcomposite.found() and xdamage.found()
    gtk_dashboard_deps += [xcomposite, xdamage]
  endif
  gtk_dashboard_sources += ['x11.c', 'x11-workspace.c']
endif
if enable_wayland
  gtk_dashboard_deps += [gdk_wayland, gtk_layer_shell]
endif

enable_wayland_previews = false
enable_workspace_capture = false
if enable_wayland and not get_option('wayland-previews').disabled()
  protocols = dependency('wayland-protocols', version: '>= 1.37', required: get_option('wayland-previews'))
  wl_client = dependency('wayland-client', required: get_option('wayland-previews'))
  scanner = find_program('wayland-scanner', required: get_option('wayland-previews'))
  enable_wayland_previews = protocols.found() and wl_client.found() and scanner.found()
  if enable_wayland_previews
    protocol_dir = protocols.get_variable(pkgconfig: 'pkgdatadir') / 'staging'
    capture_protocols = {}
    foreach protocol : ['ext-foreign-toplevel-list', 'ext-image-capture-source', 'ext-image-copy-capture']
      name = protocol + '-v1'
      capture_protocols += {name: protocol_dir / protocol / (name + '.xml')}
    endforeach
    # ext-workspace joined wayland-protocols in 1.39. Older installations still build window capture.
    enable_workspace_capture = protocols.version().version_compare('>= 1.39')
    if enable_workspace_capture
      capture_protocols += {
        'ext-workspace-v1': protocol_dir / 'ext-workspace' / 'ext-workspace-v1.xml',
        'cosmic-image-capture-source-unstable-v1': 'protocols/cosmic-image-capture-source-unstable-v1.xml',
      }
      gtk_dashboard_sources += 'wayland-workspaces.c'
    endif
    foreach name, xml : capture_protocols
      foreach mode : ['client-header', 'private-code']
        suffix = mode == 'client-header' ? '.h' : '.c'
        gtk_dashboard_sources += custom_target(name + suffix, input: xml, output: name + suffix,
          command: [scanner, mode, '@INPUT@', '@OUTPUT@'])
      endforeach
    endforeach
    gtk_dashboard_sources += ['wayland-preview.c', 'wayland-frames.c']
    gtk_dashboard_deps += wl_client
  endif
elif not enable_wayland and get_option('wayland-previews').enabled()
  error('Wayland previews require the Wayland backend')
endif
summary({'Wayland window previews': enable_wayland_previews, 'Wayland workspace previews': enable_workspace_capture})

provider_dir = get_option('gnome-shell-search-provider-path')
if provider_dir == ''
  provider_dir = get_option('prefix') / get_option('datadir') / 'gnome-shell' / 'search-providers'
endif
dashboard_cflags = ['-DSEARCH_PROVIDER_DIR="' + provider_dir + '"']
if enable_wayland_previews
  dashboard_cflags += '-DHAVE_WAYLAND_PREVIEWS'
endif
if enable_workspace_capture
  dashboard_cflags += '-DHAVE_WORKSPACE_CAPTURE'
endif
dashboard = executable('xfce4-dashboard', gtk_dashboard_sources, c_args: dashboard_cflags, dependencies: gtk_dashboard_deps, install: true)

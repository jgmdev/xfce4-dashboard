[![License](https://img.shields.io/badge/License-GPL%20v2-blue.svg)](COPYING)

# xfce4-dashboard

**Dashboard** is a simplified GTK 3 reimplementation of Xfdashboard for Xfce.
It provides a single overview for switching windows and workspaces, searching
for applications, and launching favourites on X11 and Wayland. GTK 3 widgets
replace the original Clutter and Cogl rendering stack and follow the desktop's
GTK theme.

![Window overview with favourite apps and four workspace previews][overview]

[overview]: docs/dashboard-overview.png

## Usage

Run `xfce4-dashboard` to open the overview. Type to search across workspaces.
Matching windows appear above applications.
The Applications and Recent files tabs limit the search to their own results.

Bind `xfce4-dashboard --toggle` to a shortcut or add **Dashboard** from the
Xfce panel’s **Add New Items** dialog. Run `xfce4-dashboard-settings` to adjust
previews, transparency and fades. By default, the Windows overview gives fewer
windows larger previews. Turn off **Fit window previews to the available space**
for compact tiles.

For instant dashboard toggling and hot corner support, run
`xfce4-dashboard --daemonize`. To start it in daemon mode whenever you log in,
open Xfce’s **Session and Startup** settings and enable **Dashboard** in the
**Application Autostart** tab.

### Keyboard shortcuts

- **Ctrl+W** opens the Windows view.
- **Ctrl+A** opens the Applications view. If the search field has focus and contains text, it selects the text.
- **Ctrl+S** focuses the search field.
- **Down** in the search field focuses the first result. Use the **arrow keys** to move between results.
- **Enter** activates the focused result, or the first result when the search field has focus.
- **Escape** clears the search. If the search is empty, it dismisses Dashboard.
- **Ctrl+Q** dismisses Dashboard even when a search is active.

## Build and install

Install the development libraries for at least one display backend. Meson
detects available backends, preview support and the optional panel button.

| Component | Dependencies and purpose |
| --- | --- |
| Build tools | GNU C11 compiler, Meson ≥ 0.54, Ninja and pkg-config to build. GNU gettext and `glib-compile-resources` for translations and embedded resources. |
| Interface and launching | GTK ≥ 3.24 for widgets, GLib/GIO ≥ 2.66 (including `gio-unix-2.0`) for desktop entries and D-Bus. |
| Xfce integration | libxfce4windowing ≥ 4.20 and its UI library for windows, workspaces and action menus. libxfce4ui, libxfce4util, Garcon and Xfconf ≥ 4.16 for dialogs, localization, application menus and preferences. |
| X11 | GDK X11, `libxfce4windowing-x11-0` and Xlib ≥ 1.6.7 for native windows. Optional XComposite ≥ 0.2 and XDamage for live previews. |
| Wayland | GDK Wayland and gtk-layer-shell ≥ 0.6 for the overlay. Optional previews use wayland-client, wayland-scanner and wayland-protocols ≥ 1.37 for windows or ≥ 1.39 for workspaces. |
| Panel button | Optional `libxfce4panel-2.0` ≥ 4.16 for the Xfce panel plugin. |

```sh
meson setup build
meson compile -C build
meson test -C build
meson install -C build
```

### Wayfire setup

Full window and workspace support on Wayfire requires two additional plugins.
Install both and add their names to the `plugins` list under `[core]` in
`wayfire.ini`.

- [`xfce-foreign-toplevel-manager`][xfce-toplevel] lets Dashboard show windows
  on the workspaces they belong to and move them between workspaces.
- [`ext-image-capture-extras`][capture-extras] provides live previews of
  windows and workspaces, including covered windows and inactive workspaces.

Also enable `foreign-toplevel`, `ext-toplevel`, and one workspace provider
(`ext-workspace` or `ext-workspace-manager`). Restart Wayfire after updating
the plugin list.

[xfce-toplevel]: https://github.com/jgmdev/wayfire-xfce-foreign-toplevel-manager
[capture-extras]: https://github.com/jgmdev/wayfire-ext-image-capture-extras

## Wayland protocols

Run `wayland-info` to see which interfaces your compositor provides.
When capture is unavailable, Dashboard shows window icons and workspace buttons.

| Feature | Compositor interfaces |
| --- | --- |
| Place the overlay and hot corners | `zwlr_layer_shell_v1` |
| List and activate windows | `zwlr_foreign_toplevel_manager_v1` |
| List and switch workspaces | `ext_workspace_manager_v1` |
| Identify a window’s workspace and request moves | `xfce_foreign_toplevel_manager_private_v1` |
| Select a window to preview | `ext_foreign_toplevel_list_v1` and `ext_foreign_toplevel_image_capture_source_manager_v1` |
| Select a workspace to preview | `ext_workspace_manager_v1` and `zcosmic_workspace_image_capture_source_manager_v1` |
| Copy preview frames into shared memory | `ext_image_copy_capture_manager_v1` and `wl_shm` |

See [NEWS](NEWS) for release notes.

## Thank you

Thanks to Stephan Haller for creating the original Xfdashboard and inspiring
this GTK 3 reimplementation.

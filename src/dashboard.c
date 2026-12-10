/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <string.h>
#include <gio/gdesktopappinfo.h>
#include <glib/gi18n-lib.h>
#include <libxfce4windowingui/libxfce4windowingui.h>

#include "categories.h"
#include "dashboard.h"
#include "providers.h"
#include "../settings/defaults.h"
#ifdef HAVE_WAYLAND_PREVIEWS
#include "wayland-preview.h"
#endif
#ifdef HAVE_GTK_WAYLAND
#include <gtk-layer-shell.h>
#endif
#ifdef HAVE_GTK_X11
#include <gdk/gdkx.h>
#include <libxfce4windowing/xfw-x11.h>
#endif

struct _DashboardWindow {
    GtkApplicationWindow parent;
    GtkWidget *surface, *entry, *settings_manager_button, *stack, *apps, *windows, *workspaces, *favourites;
    GtkWidget *clock, *recent, *external, *categories, *error, *drag_hint;
    GtkWidget *results, *window_heading, *app_heading, *favourites_scroll;
    GtkEventController *workspace_scroll;
    guint32 last_wheel_time;
    GCancellable *search_request;
    guint search_timer;
    GPtrArray *corners;
    GHashTable *pinned;
    XfwScreen *screen;
#ifdef HAVE_WAYLAND_PREVIEWS
    DashboardCapture *capture;
#endif
    XfconfChannel *settings;
    GtkCssProvider *background_css;
    GAppInfoMonitor *app_monitor;
    gchar **plugins;
    guint fade, refresh, clock_timer, present_idle;
    gint64 fade_start, fade_duration_us;
    gdouble opacity_from, opacity_to;
    gboolean daemon, presented;
    guint sidebar_resize;
    gint favourite_size, workspace_width, workspace_height;
    gboolean fit_previews;
    guint window_order;
};
G_DEFINE_TYPE(DashboardWindow, dashboard_window, GTK_TYPE_APPLICATION_WINDOW)

static gboolean
enabled(DashboardWindow *self, const gchar *id) {
    return self->plugins && g_strv_contains((const gchar *const *)self->plugins, id);
}

static void
clear_children(GtkWidget *parent) {
    GList *children = gtk_container_get_children(GTK_CONTAINER(parent));
    for (GList *l = children; l; l = l->next) {
        gtk_widget_destroy(l->data);
    }
    g_list_free(children);
}

static GtkWidget *
image_for(GIcon *icon, gint size) {
    GtkWidget *image = icon ? gtk_image_new_from_gicon(icon, GTK_ICON_SIZE_DIALOG)
                            : gtk_image_new_from_icon_name("application-x-executable", GTK_ICON_SIZE_DIALOG);
    gtk_image_set_pixel_size(GTK_IMAGE(image), size);
    return image;
}

static void
size_workspace_preview(DashboardWindow *self, GtkWidget *image) {
    /* On Wayland only the captured frame needs space. The other stack
     * child is empty so a workspace without capture keeps its plain button. */
    GtkWidget *canvas = GTK_IS_STACK(image) ? gtk_stack_get_child_by_name(GTK_STACK(image), "frame") : image;
    gtk_widget_set_size_request(canvas, self->workspace_width, self->workspace_height);
}

static gboolean
resize_sidebars(gpointer data) {
    DashboardWindow *self = data;
    self->sidebar_resize = 0;
    g_autoptr(GList) favourites = gtk_container_get_children(GTK_CONTAINER(self->favourites));
    for (GList *l = favourites; l; l = l->next) {
        GtkWidget *image = gtk_bin_get_child(GTK_BIN(l->data));
        gtk_image_set_pixel_size(GTK_IMAGE(image), self->favourite_size);
    }
    g_autoptr(GList) buttons = gtk_container_get_children(GTK_CONTAINER(self->workspaces));
    for (GList *l = buttons; l; l = l->next) {
        GtkWidget *image = gtk_button_get_image(GTK_BUTTON(l->data));
        if (image) {
            size_workspace_preview(self, image);
        }
    }
    return G_SOURCE_REMOVE;
}

static void
dashboard_allocated(GtkWidget *widget, GtkAllocation *area, DashboardWindow *self) {
    gint icon = CLAMP(MIN(area->width / 36, area->height / 20), 24, 76);
    gint width = CLAMP(area->width / 7, 96, 480);
    gint height = CLAMP(area->height / 7, 54, 320);
    if (icon != self->favourite_size || width != self->workspace_width || height != self->workspace_height) {
        self->favourite_size = icon;
        self->workspace_width = width;
        self->workspace_height = height;
        if (!self->sidebar_resize) {
            self->sidebar_resize = g_idle_add(resize_sidebars, self);
        }
    }
}

static GtkWidget *
sidebar_scroller(GtkWidget *items) {
    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_propagate_natural_width(GTK_SCROLLED_WINDOW(scroll), TRUE);
    gtk_container_add(GTK_CONTAINER(scroll), items);
    return scroll;
}

static void
report_error(DashboardWindow *self, const GError *error) {
    gtk_label_set_text(GTK_LABEL(self->error), error ? error->message : _("The operation could not be completed."));
    gtk_widget_show(self->error);
}

static gboolean
use_animations(DashboardWindow *self) {
    gboolean animations = TRUE;
    g_object_get(gtk_widget_get_settings(GTK_WIDGET(self)), "gtk-enable-animations", &animations, NULL);
    return animations && xfconf_channel_get_bool(self->settings, "/enable-animations", TRUE);
}

static void
finish_hide(DashboardWindow *self) {
    if (self->daemon) {
        gtk_widget_hide(GTK_WIDGET(self));
    } else {
        gtk_widget_destroy(GTK_WIDGET(self));
    }
}

static gboolean
fade_frame(GtkWidget *widget, GdkFrameClock *clock, gpointer data) {
    DashboardWindow *self = DASHBOARD_WINDOW(widget);
    gint64 now = gdk_frame_clock_get_frame_time(clock);
    if (self->fade_start == 0) {
        self->fade_start = now;
    }
    gdouble progress = CLAMP((gdouble)(now - self->fade_start) / self->fade_duration_us, 0.0, 1.0);
    gtk_widget_set_opacity(self->surface, self->opacity_from + (self->opacity_to - self->opacity_from) * progress);
    if (progress < 1.0) {
        return G_SOURCE_CONTINUE;
    }
    self->fade = 0;
    if (!self->presented) {
        finish_hide(self);
    }
    return G_SOURCE_REMOVE;
}

static void
fade_to(DashboardWindow *self, gdouble opacity) {
    if (self->fade) {
        gtk_widget_remove_tick_callback(GTK_WIDGET(self), self->fade);
        self->fade = 0;
    }
    self->opacity_from = gtk_widget_get_opacity(self->surface);
    self->opacity_to = opacity;
    guint duration = xfconf_channel_get_uint(self->settings, "/fade-duration-ms", DEFAULT_FADE_DURATION_MS);
    self->fade_duration_us = MIN(duration, MAX_FADE_DURATION_MS) * G_TIME_SPAN_MILLISECOND;
    if (!self->fade_duration_us || self->opacity_from == opacity || !use_animations(self)) {
        gtk_widget_set_opacity(self->surface, opacity);
        if (!self->presented) {
            finish_hide(self);
        }
        return;
    }
    self->fade_start = 0;
    self->fade = gtk_widget_add_tick_callback(GTK_WIDGET(self), fade_frame, NULL, NULL);
}

void
dashboard_window_dismiss(DashboardWindow *self) {
    if (!self->presented) {
        return;
    }
    self->presented = FALSE;
    if (self->present_idle) {
        g_clear_handle_id(&self->present_idle, g_source_remove);
        finish_hide(self);
    } else {
        fade_to(self, 0.0);
    }
}

gboolean
dashboard_window_is_presented(DashboardWindow *self) {
    return self->presented;
}

static GdkAppLaunchContext *
launch_context(DashboardWindow *self) {
    GdkAppLaunchContext *context = gdk_display_get_app_launch_context(gtk_widget_get_display(GTK_WIDGET(self)));
    gdk_app_launch_context_set_timestamp(context, gtk_get_current_event_time());
    return context;
}

static void
activate_window(DashboardWindow *self, XfwWindow *window) {
    g_autoptr(GError) error = NULL;
    XfwWorkspace *workspace = xfw_window_get_workspace(window);
    if (workspace && !(xfw_workspace_get_state(workspace) & XFW_WORKSPACE_STATE_ACTIVE) &&
        (xfw_workspace_get_capabilities(workspace) & XFW_WORKSPACE_CAPABILITIES_ACTIVATE)) {
        xfw_workspace_activate(workspace, NULL);
    }
    if (xfw_window_activate(window, NULL, gtk_get_current_event_time(), &error)) {
        dashboard_window_dismiss(self);
    } else {
        report_error(self, error);
    }
}

static void
launch_app(DashboardWindow *self, GAppInfo *app) {
    if (!xfconf_channel_get_bool(self->settings, "/always-launch-new-instance", TRUE)) {
        const gchar *desktop_id = g_app_info_get_id(app);
        for (GList *l = xfw_screen_get_windows(self->screen); desktop_id && l; l = l->next) {
            const gchar *const *ids = xfw_window_get_class_ids(l->data);
            for (; ids && *ids; ids++) {
                g_autofree gchar *id = g_strconcat(*ids, ".desktop", NULL);
                if (g_ascii_strcasecmp(desktop_id, id) == 0 || g_ascii_strcasecmp(desktop_id, *ids) == 0) {
                    activate_window(self, l->data);
                    return;
                }
            }
        }
    }
    g_autoptr(GdkAppLaunchContext) context = launch_context(self);
    g_autoptr(GError) error = NULL;
    if (g_app_info_launch(app, NULL, G_APP_LAUNCH_CONTEXT(context), &error)) {
        dashboard_window_dismiss(self);
    } else {
        report_error(self, error);
    }
}

static void
open_settings(DashboardWindow *self) {
    g_autoptr(GAppInfo) app = G_APP_INFO(g_desktop_app_info_new("org.xfce.dashboard-settings.desktop"));
    if (!app) {
        g_autoptr(GError) error = NULL;
        app = g_app_info_create_from_commandline("xfce4-dashboard-settings", _("Dashboard Settings"),
                                                 G_APP_INFO_CREATE_SUPPORTS_STARTUP_NOTIFICATION, &error);
        if (!app) {
            report_error(self, error);
            return;
        }
    }
    launch_app(self, app);
}

static void
tile_clicked(GtkButton *button, DashboardWindow *self) {
    GObject *item = g_object_get_data(G_OBJECT(button), "item");
    if (XFW_IS_WINDOW(item)) {
        activate_window(self, XFW_WINDOW(item));
    } else if (G_IS_APP_INFO(item)) {
        launch_app(self, G_APP_INFO(item));
    } else {
        const gchar *uri = g_object_get_data(G_OBJECT(button), "uri");
        g_autoptr(GdkAppLaunchContext) context = launch_context(self);
        g_autoptr(GError) error = NULL;
        if (uri && g_app_info_launch_default_for_uri(uri, G_APP_LAUNCH_CONTEXT(context), &error)) {
            dashboard_window_dismiss(self);
        } else {
            report_error(self, error);
        }
    }
}

static gchar **
get_favourites(DashboardWindow *self) {
    if (xfconf_channel_has_property(self->settings, "/favourites")) {
        return xfconf_channel_get_string_list(self->settings, "/favourites");
    }
    const gchar *defaults[] = { "xfce4-web-browser.desktop", "xfce4-mail-reader.desktop",
                                "xfce4-file-manager.desktop", "xfce4-terminal-emulator.desktop", NULL };
    return g_strdupv((gchar **)defaults);
}

static void
toggle_favourite(GtkMenuItem *item, DashboardWindow *self) {
    const gchar *id = g_object_get_data(G_OBJECT(item), "id");
    g_auto(GStrv) favourites = get_favourites(self);
    g_autoptr(GPtrArray) result = g_ptr_array_new();
    gboolean found = FALSE;
    for (guint i = 0; favourites && favourites[i]; i++) {
        if (g_str_equal(favourites[i], id)) {
            found = TRUE;
        } else {
            g_ptr_array_add(result, favourites[i]);
        }
    }
    if (!found) {
        g_ptr_array_add(result, (gpointer)id);
    }
    g_ptr_array_add(result, NULL);
    xfconf_channel_set_string_list(self->settings, "/favourites", (const gchar *const *)result->pdata);
}

static void
launch_desktop_action(GtkMenuItem *item, DashboardWindow *self) {
    GDesktopAppInfo *app = g_object_get_data(G_OBJECT(item), "app");
    const gchar *action = g_object_get_data(G_OBJECT(item), "desktop-action");
    g_autoptr(GdkAppLaunchContext) context = launch_context(self);
    g_desktop_app_info_launch_action(app, action, G_APP_LAUNCH_CONTEXT(context));
    dashboard_window_dismiss(self);
}

static gboolean
tile_menu(GtkWidget *button, DashboardWindow *self, GdkEvent *event) {
    GObject *item = g_object_get_data(G_OBJECT(button), "item");
    GtkWidget *menu;
    if (XFW_IS_WINDOW(item)) {
        menu = xfw_window_action_menu_new(XFW_WINDOW(item));
    } else if (G_IS_APP_INFO(item)) {
        const gchar *id = g_object_get_data(G_OBJECT(button), "favourite-id");
        if (!id) {
            id = g_app_info_get_id(G_APP_INFO(item));
        }
        if (!id) {
            return FALSE;
        }
        g_auto(GStrv) list = get_favourites(self);
        gboolean favourite = list && g_strv_contains((const gchar *const *)list, id);
        menu = gtk_menu_new();
        GtkWidget *action = gtk_menu_item_new_with_label(favourite ? _("Remove from favourites") : _("Add to favourites"));
        g_object_set_data_full(G_OBJECT(action), "id", g_strdup(id), g_free);
        g_signal_connect_object(action, "activate", G_CALLBACK(toggle_favourite), self, 0);
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), action);
        if (G_IS_DESKTOP_APP_INFO(item)) {
            GDesktopAppInfo *app = G_DESKTOP_APP_INFO(item);
            const gchar *const *actions = g_desktop_app_info_list_actions(app);
            for (guint i = 0; actions && actions[i]; i++) {
                if (i == 0) {
                    gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());
                }
                g_autofree gchar *name = g_desktop_app_info_get_action_name(app, actions[i]);
                GtkWidget *entry = gtk_menu_item_new_with_label(name);
                g_object_set_data_full(G_OBJECT(entry), "app", g_object_ref(app), g_object_unref);
                g_object_set_data_full(G_OBJECT(entry), "desktop-action", g_strdup(actions[i]), g_free);
                g_signal_connect_object(entry, "activate", G_CALLBACK(launch_desktop_action), self, 0);
                gtk_menu_shell_append(GTK_MENU_SHELL(menu), entry);
            }
        }
    } else {
        return FALSE;
    }
    gtk_menu_attach_to_widget(GTK_MENU(menu), button, NULL);
    g_signal_connect_swapped(menu, "selection-done", G_CALLBACK(gtk_widget_destroy), menu);
    gtk_widget_show_all(menu);
    if (event) {
        gtk_menu_popup_at_pointer(GTK_MENU(menu), event);
    } else {
        gtk_menu_popup_at_widget(GTK_MENU(menu), button, GDK_GRAVITY_SOUTH_WEST, GDK_GRAVITY_NORTH_WEST, NULL);
    }
    return TRUE;
}

static gboolean
button_press(GtkWidget *button, GdkEventButton *event, DashboardWindow *self) {
    if (gdk_event_triggers_context_menu((GdkEvent *)event)) {
        return tile_menu(button, self, (GdkEvent *)event);
    }
    XfwWindow *window = g_object_get_data(G_OBJECT(button), "item");
    if (event->button == 2 && XFW_IS_WINDOW(window) && enabled(self, "middle-click-window-close")) {
        g_autoptr(GError) error = NULL;
        if (!xfw_window_close(window, event->time, &error)) {
            report_error(self, error);
        }
        return TRUE;
    }
    return FALSE;
}

static gboolean
popup_menu(GtkWidget *button, DashboardWindow *self) {
    return tile_menu(button, self, NULL);
}

static GtkWidget *
tile_new(DashboardWindow *self, GObject *item, const gchar *name, GtkWidget *image) {
    GtkWidget *button = gtk_button_new();
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    GtkWidget *label = gtk_label_new(name);
    gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
    gtk_label_set_max_width_chars(GTK_LABEL(label), 22);
    gtk_container_add(GTK_CONTAINER(button), box);
    gtk_box_pack_start(GTK_BOX(box), image, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(box), label, FALSE, FALSE, 0);
    gtk_widget_set_tooltip_text(button, name);
    atk_object_set_name(gtk_widget_get_accessible(button), name);
    gtk_button_set_relief(GTK_BUTTON(button), GTK_RELIEF_NONE);
    if (item) {
        g_object_set_data_full(G_OBJECT(button), "item", g_object_ref(item), g_object_unref);
    }
    g_signal_connect_object(button, "clicked", G_CALLBACK(tile_clicked), self, 0);
    g_signal_connect_object(button, "button-press-event", G_CALLBACK(button_press), self, 0);
    g_signal_connect_object(button, "popup-menu", G_CALLBACK(popup_menu), self, 0);
    return button;
}

static GtkWidget *
result_flow(GtkWidget *column) {
    GtkWidget *flow = gtk_flow_box_new();
    gtk_flow_box_set_selection_mode(GTK_FLOW_BOX(flow), GTK_SELECTION_NONE);
    gtk_flow_box_set_min_children_per_line(GTK_FLOW_BOX(flow), 1);
    gtk_flow_box_set_max_children_per_line(GTK_FLOW_BOX(flow), 7);
    gtk_flow_box_set_row_spacing(GTK_FLOW_BOX(flow), 8);
    gtk_flow_box_set_column_spacing(GTK_FLOW_BOX(flow), 8);
    gtk_widget_set_valign(flow, GTK_ALIGN_START);
    gtk_box_pack_start(GTK_BOX(column), flow, FALSE, FALSE, 0);
    return flow;
}

void
dashboard_add_result(GtkWidget *flow, GtkWidget *button) {
    gtk_flow_box_insert(GTK_FLOW_BOX(flow), button, -1);
    GtkWidget *child = gtk_widget_get_parent(button);
    /* The button is the tile's keyboard focus stop. */
    gtk_widget_set_can_focus(child, FALSE);
    gtk_widget_show_all(child);
}

static GtkWidget *
result_heading(GtkWidget *column, const gchar *text) {
    GtkWidget *label = gtk_label_new(text);
    gtk_widget_set_halign(label, GTK_ALIGN_START);
    gtk_style_context_add_class(gtk_widget_get_style_context(label), "heading");
    gtk_box_pack_start(GTK_BOX(column), label, FALSE, FALSE, 0);
    return label;
}

static GtkWidget *
first_result(GtkWidget *flow) {
    g_autoptr(GList) children = gtk_container_get_children(GTK_CONTAINER(flow));
    for (GList *l = children; l; l = l->next) {
        if (gtk_widget_get_child_visible(l->data) && gtk_widget_get_visible(l->data)) {
            return gtk_bin_get_child(GTK_BIN(l->data));
        }
    }
    return NULL;
}

static const gchar *
search_text(DashboardWindow *self) {
    return gtk_entry_get_text(GTK_ENTRY(self->entry));
}

static gboolean
view_is(DashboardWindow *self, const gchar *name) {
    return g_strcmp0(gtk_stack_get_visible_child_name(GTK_STACK(self->stack)), name) == 0;
}

static XfwWorkspaceGroup *
overview_workspace_group(DashboardWindow *self) {
    XfwWorkspaceManager *manager = xfw_screen_get_workspace_manager(self->screen);
    GList *groups = xfw_workspace_manager_list_workspace_groups(manager);
    if (!groups || !groups->next) {
        return groups ? groups->data : NULL;
    }
    GdkWindow *window = gtk_widget_get_window(GTK_WIDGET(self));
    if (window) {
        GdkMonitor *output = gdk_display_get_monitor_at_window(gdk_window_get_display(window), window);
        for (GList *g = groups; g; g = g->next) {
            for (GList *m = xfw_workspace_group_get_monitors(g->data); m; m = m->next) {
                if (xfw_monitor_get_gdk_monitor(m->data) == output) {
                    return g->data;
                }
            }
        }
    }
    return NULL;
}

static XfwWorkspace *
workspace_scroll_target(XfwWorkspaceGroup *group, gint steps) {
    GList *workspaces = xfw_workspace_group_list_workspaces(group);
    GList *link = g_list_find(workspaces, xfw_workspace_group_get_active_workspace(group));
    XfwWorkspace *target = NULL;
    while (link && steps) {
        link = steps < 0 ? link->prev : link->next;
        if (link && !(xfw_workspace_get_state(link->data) & XFW_WORKSPACE_STATE_HIDDEN) &&
            (xfw_workspace_get_capabilities(link->data) & XFW_WORKSPACE_CAPABILITIES_ACTIVATE)) {
            target = link->data;
            steps += steps < 0 ? 1 : -1;
        }
    }
    return target;
}

static void
scroll_workspace(GtkEventControllerScroll *controller, gdouble dx, gdouble dy, DashboardWindow *self) {
    /* GDK can report the same notch first as a wheel event, then as a smooth delta. */
    g_autoptr(GdkEvent) event = gtk_get_current_event();
    if (event && event->type == GDK_SCROLL) {
        if (event->scroll.direction != GDK_SCROLL_SMOOTH) {
            self->last_wheel_time = event->scroll.time;
        } else if (self->last_wheel_time && self->last_wheel_time == event->scroll.time) {
            return;
        }
    }
    XfwWorkspaceGroup *group = overview_workspace_group(self);
    XfwWorkspace *target = group ? workspace_scroll_target(group, (gint)dy) : NULL;
    g_autoptr(GError) error = NULL;
    if (target && !xfw_workspace_activate(target, &error)) {
        report_error(self, error);
    }
}

static void
update_workspace_scroll(DashboardWindow *self) {
    XfwWorkspaceGroup *group = NULL;
    if (gtk_widget_get_mapped(GTK_WIDGET(self)) && view_is(self, "windows") && !*search_text(self) &&
        xfconf_channel_get_bool(self->settings, WORKSPACE_SCROLL_KEY, FALSE)) {
        group = overview_workspace_group(self);
    }
    if (!group || !(workspace_scroll_target(group, 1) || workspace_scroll_target(group, -1))) {
        g_clear_object(&self->workspace_scroll);
    } else if (!self->workspace_scroll) {
        self->last_wheel_time = 0;
        self->workspace_scroll = gtk_event_controller_scroll_new(GTK_WIDGET(self),
            GTK_EVENT_CONTROLLER_SCROLL_VERTICAL | GTK_EVENT_CONTROLLER_SCROLL_DISCRETE);
        gtk_event_controller_set_propagation_phase(self->workspace_scroll, GTK_PHASE_CAPTURE);
        g_signal_connect(self->workspace_scroll, "scroll", G_CALLBACK(scroll_workspace), self);
    }
}

static void
update_result_sections(DashboardWindow *self) {
    gboolean apps = view_is(self, "applications");
    gboolean recent = view_is(self, "recent");
    gboolean windows = view_is(self, "windows");
    gboolean mixed = *search_text(self) && !apps && !recent;
    gboolean show_results = mixed || apps || recent || windows;

    gtk_widget_set_visible(self->stack, !show_results);
    gtk_widget_set_visible(self->results, show_results);
    gtk_widget_set_visible(self->windows, mixed || windows);
    gtk_widget_set_visible(self->apps, mixed || apps);
    gtk_widget_set_visible(self->recent, recent);
    gtk_widget_set_visible(self->external, mixed && enabled(self, "gnome-shell-search-provider"));
    gtk_widget_set_visible(self->window_heading, mixed && first_result(self->windows));
    gtk_widget_set_visible(self->app_heading, mixed && first_result(self->apps));
    dashboard_overview_fit(GTK_FLOW_BOX(self->windows), self->fit_previews && windows && !mixed);
    update_workspace_scroll(self);
}

static gboolean
window_matches(DashboardWindow *self, XfwWindow *window) {
    if (!*search_text(self)) {
        XfwWorkspace *workspace = xfw_window_get_workspace(window);
        return !workspace || xfw_window_is_pinned(window) || (xfw_workspace_get_state(workspace) & XFW_WORKSPACE_STATE_ACTIVE);
    }

    XfwApplication *app = xfw_window_get_application(window);
    const gchar *const *ids = xfw_window_get_class_ids(window);
    g_autofree gchar *classes = ids ? g_strjoinv(" ", (gchar **)ids) : NULL;
    g_autofree gchar *text = g_strjoin(" ", xfw_window_get_name(window) ?: "",
                                       (app ? xfw_application_get_name(app) : NULL) ?: "", classes ?: "", NULL);
    return g_str_match_string(search_text(self), text, TRUE);
}

static gboolean
matches_query(GtkFlowBoxChild *child, gpointer data) {
    DashboardWindow *self = data;
    GtkWidget *button = gtk_bin_get_child(GTK_BIN(child));
    GObject *item = g_object_get_data(G_OBJECT(button), "item");
    if (XFW_IS_WINDOW(item)) {
        return window_matches(self, XFW_WINDOW(item));
    }
    const gchar *text = g_object_get_data(G_OBJECT(button), "search");
    if (!*search_text(self)) {
        if (gtk_widget_get_parent(GTK_WIDGET(child)) != self->apps ||
            !gtk_widget_get_visible(self->categories)) {
            return TRUE;
        }
        return dashboard_category_contains(GTK_COMBO_BOX_TEXT(self->categories), g_app_info_get_id(G_APP_INFO(item)));
    }
    return text && g_str_match_string(search_text(self), text, TRUE);
}

static gint
app_order(gconstpointer left, gconstpointer right) {
    return g_utf8_collate(g_app_info_get_display_name((GAppInfo *)left), g_app_info_get_display_name((GAppInfo *)right));
}

static void
update_settings_manager_button(GtkWidget *button) {
    GAppInfo *manager = G_APP_INFO(g_desktop_app_info_new("xfce4-settings-manager.desktop"));
    g_object_set_data_full(G_OBJECT(button), "item", manager, g_object_unref);
    gtk_widget_set_visible(button, manager != NULL);
    if (manager) {
        const gchar *name = g_app_info_get_name(manager);
        GIcon *icon = g_app_info_get_icon(manager);
        GtkWidget *image = icon ? gtk_image_new_from_gicon(icon, GTK_ICON_SIZE_LARGE_TOOLBAR)
                                : gtk_image_new_from_icon_name("org.xfce.settings.manager", GTK_ICON_SIZE_LARGE_TOOLBAR);
        gtk_button_set_image(GTK_BUTTON(button), image);
        gtk_widget_set_tooltip_text(button, name);
        atk_object_set_name(gtk_widget_get_accessible(button), name);
    }
}

static void
load_apps(DashboardWindow *self) {
    update_settings_manager_button(self->settings_manager_button);
    clear_children(self->apps);
    dashboard_categories_load(GTK_COMBO_BOX_TEXT(self->categories));
    GList *apps = g_list_sort(g_app_info_get_all(), app_order);
    for (GList *l = apps; l; l = l->next) {
        GAppInfo *app = l->data;
        if (!g_app_info_should_show(app)) {
            continue;
        }
        const gchar *name = g_app_info_get_display_name(app);
        GtkWidget *tile = tile_new(self, G_OBJECT(app), name, image_for(g_app_info_get_icon(app), 48));
        const gchar *const *keywords = G_IS_DESKTOP_APP_INFO(app) ? g_desktop_app_info_get_keywords(G_DESKTOP_APP_INFO(app)) : NULL;
        g_autofree gchar *words = keywords ? g_strjoinv(" ", (gchar **)keywords) : NULL;
        gchar *text = g_strjoin(" ", name, g_app_info_get_executable(app) ?: "", g_app_info_get_description(app) ?: "", words ?: "", NULL);
        g_object_set_data_full(G_OBJECT(tile), "search", text, g_free);
        dashboard_add_result(self->apps, tile);
    }
    g_list_free_full(apps, g_object_unref);
    update_result_sections(self);
}

static const GtkTargetEntry window_target = { "application/x-dashboard-window", GTK_TARGET_SAME_APP, 0 };
static const GtkTargetEntry favourite_target = { "application/x-dashboard-favourite", GTK_TARGET_SAME_APP, 0 };

static gboolean
can_move_window(XfwWindow *window) {
    return XFW_IS_WINDOW(window) && (xfw_window_get_capabilities(window) & XFW_WINDOW_CAPABILITIES_CAN_CHANGE_WORKSPACE);
}

static void
drag_begin(GtkWidget *button, GdkDragContext *context, GtkWidget *hint) {
    GObject *item = g_object_get_data(G_OBJECT(button), "item");
    gboolean window_tile = XFW_IS_WINDOW(item);
    gint width = gtk_widget_get_allocated_width(button);
    gint height = gtk_widget_get_allocated_height(button);
    gint scale = gtk_widget_get_scale_factor(button);
    gdouble zoom = MIN(1.0, MIN(180.0 / width, 112.0 / height));
    cairo_surface_t *icon = cairo_image_surface_create(CAIRO_FORMAT_ARGB32,
        MAX(1, (gint)(width * zoom * scale)), MAX(1, (gint)(height * zoom * scale)));
    cairo_surface_set_device_scale(icon, scale, scale);
    cairo_t *cr = cairo_create(icon);
    cairo_scale(cr, zoom, zoom);
    gtk_widget_draw(button, cr);
    cairo_destroy(cr);
    /* Keep the copy toward the inside of the overview at either sidebar. */
    gboolean preview_on_left = window_tile == (gtk_widget_get_direction(button) != GTK_TEXT_DIR_RTL);
    gint offset = preview_on_left ? -cairo_image_surface_get_width(icon) - 8 * scale : 8 * scale;
    cairo_surface_set_device_offset(icon, offset, -cairo_image_surface_get_height(icon) / 2);
    gtk_drag_set_icon_surface(context, icon);
    cairo_surface_destroy(icon);
    gtk_style_context_add_class(gtk_widget_get_style_context(button), "drag-source");

    gtk_widget_set_visible(hint, window_tile && !can_move_window(XFW_WINDOW(item)));
}

static void
drag_end(GtkWidget *button, GdkDragContext *context, GtkWidget *hint) {
    gtk_style_context_remove_class(gtk_widget_get_style_context(button), "drag-source");
    gtk_widget_hide(hint);
}

static void
drag_data_get(GtkWidget *button, GdkDragContext *context, GtkSelectionData *selection,
              guint info, guint timestamp, gpointer data) {
    /* The actual model belongs to the in-process source button. */
    gtk_selection_data_set(selection, gtk_selection_data_get_target(selection), 8, (const guchar *)"1", 1);
}

static void
set_drag_source(GtkWidget *button, const GtkTargetEntry *target, DashboardWindow *self) {
    gtk_drag_source_set(button, GDK_BUTTON1_MASK, target, 1, GDK_ACTION_MOVE);
    g_signal_connect_object(button, "drag-begin", G_CALLBACK(drag_begin), self->drag_hint, 0);
    g_signal_connect_object(button, "drag-end", G_CALLBACK(drag_end), self->drag_hint, 0);
    g_signal_connect(button, "drag-data-get", G_CALLBACK(drag_data_get), NULL);
}

static gboolean
request_drop(GtkWidget *widget, GdkDragContext *context, gint x, gint y, guint time, gpointer data) {
    GdkAtom target = gtk_drag_dest_find_target(widget, context, NULL);
    if (target == GDK_NONE) {
        return FALSE;
    }
    gtk_drag_get_data(widget, context, target, time);
    return TRUE;
}

static GtkWidget *
favourite_at_y(GtkWidget *box, gint y, gboolean *after) {
    g_autoptr(GList) children = gtk_container_get_children(GTK_CONTAINER(box));
    GtkWidget *button = NULL;
    for (GList *l = children; l; l = l->next) {
        button = l->data;
        gint top;
        gtk_widget_translate_coordinates(button, box, 0, 0, NULL, &top);
        gint height = gtk_widget_get_allocated_height(button);
        *after = y >= top + height / 2;
        if (y < top + height) {
            break;
        }
    }
    return button;
}

static void
mark_insertion(GtkWidget *box, GtkWidget *target, gboolean after) {
    g_autoptr(GList) children = gtk_container_get_children(GTK_CONTAINER(box));
    for (GList *l = children; l; l = l->next) {
        GtkStyleContext *style = gtk_widget_get_style_context(l->data);
        if (l->data == target) {
            gtk_style_context_remove_class(style, after ? "insert-before" : "insert-after");
            gtk_style_context_add_class(style, after ? "insert-after" : "insert-before");
        } else {
            gtk_style_context_remove_class(style, "insert-before");
            gtk_style_context_remove_class(style, "insert-after");
        }
    }
}

static gboolean
favourite_drag_motion(GtkWidget *box, GdkDragContext *context, gint x, gint y, guint time, gpointer data) {
    GtkWidget *source = gtk_drag_get_source_widget(context);
    gboolean after = FALSE;
    GtkWidget *target = source && gtk_widget_get_parent(source) == box ? favourite_at_y(box, y, &after) : NULL;
    mark_insertion(box, target, after);
    gdk_drag_status(context, target ? GDK_ACTION_MOVE : 0, time);
    return target != NULL;
}

static void
favourite_drag_leave(GtkWidget *box, GdkDragContext *context, guint time, gpointer data) {
    mark_insertion(box, NULL, FALSE);
}

static gboolean
move_favourite(DashboardWindow *self, GtkWidget *source, GtkWidget *target, gboolean after) {
    g_auto(GStrv) ids = get_favourites(self);
    guint count = ids ? g_strv_length(ids) : 0;
    guint from = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(source), "favourite-position"));
    guint to = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(target), "favourite-position"));
    if (from >= count || to >= count ||
        g_strcmp0(ids[from], g_object_get_data(G_OBJECT(source), "favourite-id")) != 0 ||
        g_strcmp0(ids[to], g_object_get_data(G_OBJECT(target), "favourite-id")) != 0) {
        return FALSE;
    }
    to += after;
    if (from < to) {
        to--;
    }
    if (from == to) {
        return TRUE;
    }
    gchar *moved = ids[from];
    if (from < to) {
        memmove(&ids[from], &ids[from + 1], (to - from) * sizeof(*ids));
    } else {
        memmove(&ids[to + 1], &ids[to], (from - to) * sizeof(*ids));
    }
    ids[to] = moved;
    return xfconf_channel_set_string_list(self->settings, "/favourites", (const gchar *const *)ids);
}

static void
drop_favourite(GtkWidget *box, GdkDragContext *context, gint x, gint y,
               GtkSelectionData *selection, guint info, guint time, DashboardWindow *self) {
    gboolean after = FALSE;
    GtkWidget *source = gtk_drag_get_source_widget(context);
    GtkWidget *target = favourite_at_y(box, y, &after);
    gboolean moved = gtk_selection_data_get_length(selection) > 0 && source && target &&
                     gtk_widget_get_parent(source) == box && move_favourite(self, source, target, after);
    gtk_drag_finish(context, moved, FALSE, time);
}

/* Reuse buttons across model updates so an active drag keeps its source and destination. */
static GtkWidget *
take_button(GList **buttons, const gchar *key, gconstpointer id, GEqualFunc equal) {
    for (GList *l = *buttons; l; l = l->next) {
        GtkWidget *button = l->data;
        if (equal(g_object_get_data(G_OBJECT(button), key), id)) {
            *buttons = g_list_delete_link(*buttons, l);
            return button;
        }
    }
    return NULL;
}

static void
load_favourites(DashboardWindow *self) {
    if (xfconf_channel_get_bool(self->settings, HIDE_FAVOURITES_KEY, FALSE)) {
        gtk_widget_hide(self->favourites_scroll);
        return;
    }
    GList *unused = gtk_container_get_children(GTK_CONTAINER(self->favourites));
    g_auto(GStrv) ids = get_favourites(self);
    gint position = 0;
    for (guint i = 0; ids && ids[i]; i++) {
        g_autoptr(GDesktopAppInfo) app = g_path_is_absolute(ids[i]) ? g_desktop_app_info_new_from_filename(ids[i]) : g_desktop_app_info_new(ids[i]);
        if (!app) {
            continue;
        }
        GtkWidget *button = take_button(&unused, "favourite-id", ids[i], g_str_equal);
        GIcon *icon = g_app_info_get_icon(G_APP_INFO(app));
        if (!button) {
            button = gtk_button_new();
            gtk_button_set_relief(GTK_BUTTON(button), GTK_RELIEF_NONE);
            gtk_container_add(GTK_CONTAINER(button), image_for(icon, self->favourite_size));
            g_object_set_data_full(G_OBJECT(button), "favourite-id", g_strdup(ids[i]), g_free);
            g_signal_connect_object(button, "clicked", G_CALLBACK(tile_clicked), self, 0);
            g_signal_connect_object(button, "button-press-event", G_CALLBACK(button_press), self, 0);
            g_signal_connect_object(button, "popup-menu", G_CALLBACK(popup_menu), self, 0);
            set_drag_source(button, &favourite_target, self);
            gtk_box_pack_start(GTK_BOX(self->favourites), button, FALSE, FALSE, 0);
        } else {
            GtkImage *image = GTK_IMAGE(gtk_bin_get_child(GTK_BIN(button)));
            if (icon) {
                gtk_image_set_from_gicon(image, icon, GTK_ICON_SIZE_DIALOG);
            } else {
                gtk_image_set_from_icon_name(image, "application-x-executable", GTK_ICON_SIZE_DIALOG);
            }
        }
        gtk_widget_set_tooltip_text(button, g_app_info_get_display_name(G_APP_INFO(app)));
        atk_object_set_name(gtk_widget_get_accessible(button), g_app_info_get_display_name(G_APP_INFO(app)));
        g_object_set_data_full(G_OBJECT(button), "item", g_object_ref(app), g_object_unref);
        g_object_set_data(G_OBJECT(button), "favourite-position", GUINT_TO_POINTER(i));
        gtk_box_reorder_child(GTK_BOX(self->favourites), button, position++);
    }
    g_list_free_full(unused, (GDestroyNotify)gtk_widget_destroy);
    gtk_widget_show_all(self->favourites_scroll);
}

static gboolean
window_is_ready(XfwWindow *window) {
    /* On Wayland the screen list can include a window before window-opened.
     * Xfw assigns its application (including the fallback) before that signal. */
    return xfw_windowing_get() != XFW_WINDOWING_WAYLAND || xfw_window_get_application(window) != NULL;
}

static gboolean
window_listed(DashboardWindow *self, XfwWindow *window) {
    if (!window_is_ready(window) || xfw_window_is_skip_tasklist(window) || xfw_window_is_skip_pager(window)) {
        return FALSE;
    }
#ifdef HAVE_GTK_X11
    if (xfw_windowing_get() == XFW_WINDOWING_X11 && gtk_widget_get_realized(GTK_WIDGET(self)) &&
        xfw_window_x11_get_xid(window) == GDK_WINDOW_XID(gtk_widget_get_window(GTK_WIDGET(self)))) {
        return FALSE;
    }
#endif
    return TRUE;
}

static void
workspace_clicked(GtkButton *button, DashboardWindow *self) {
    XfwWorkspace *workspace = g_object_get_data(G_OBJECT(button), "workspace");
    g_autoptr(GError) error = NULL;
    if (!xfw_workspace_activate(workspace, &error)) {
        report_error(self, error);
    }
}

static XfwWindow *
window_for_drop(GtkWidget *button, GdkDragContext *context) {
    GtkWidget *source = gtk_drag_get_source_widget(context);
    XfwWindow *window = source ? g_object_get_data(G_OBJECT(source), "item") : NULL;
    XfwWorkspace *workspace = g_object_get_data(G_OBJECT(button), "workspace");
    return can_move_window(window) && workspace && workspace != xfw_window_get_workspace(window) ? window : NULL;
}

static gboolean
workspace_drag_motion(GtkWidget *button, GdkDragContext *context, gint x, gint y, guint time, gpointer data) {
    gboolean allowed = window_for_drop(button, context) != NULL;
    GtkStyleContext *style = gtk_widget_get_style_context(button);
    if (allowed) {
        gtk_style_context_add_class(style, "workspace-drop");
    } else {
        gtk_style_context_remove_class(style, "workspace-drop");
    }
    gdk_drag_status(context, allowed ? GDK_ACTION_MOVE : 0, time);
    return allowed;
}

static void
workspace_drag_leave(GtkWidget *button, GdkDragContext *context, guint time, gpointer data) {
    gtk_style_context_remove_class(gtk_widget_get_style_context(button), "workspace-drop");
}

static void
drop_window(GtkWidget *button, GdkDragContext *context, gint x, gint y,
            GtkSelectionData *selection, guint info, guint timestamp, DashboardWindow *self) {
    XfwWindow *window = window_for_drop(button, context);
    XfwWorkspace *workspace = g_object_get_data(G_OBJECT(button), "workspace");
    g_autoptr(GError) error = NULL;
    gboolean moved = gtk_selection_data_get_length(selection) > 0 && window &&
                     xfw_window_move_to_workspace(window, workspace, &error);
    if (error) {
        report_error(self, error);
    }
    gtk_drag_finish(context, moved, FALSE, timestamp);
}

static void
release_model(GtkWidget *button, const gchar *key) {
    /* A key event or accessibility client can retain a destroyed button. */
    g_object_set_data(G_OBJECT(button), key, NULL);
}

static void
refresh_workspaces(DashboardWindow *self) {
    GList *unused = gtk_container_get_children(GTK_CONTAINER(self->workspaces));
    gboolean previews = xfconf_channel_get_bool(self->settings, WORKSPACE_PREVIEWS_KEY, TRUE);
#ifdef HAVE_GTK_X11
    if (xfw_windowing_get() == XFW_WINDOWING_X11) {
        previews = previews && dashboard_x11_can_preview();
    }
#endif
    gint position = 0;
    XfwWorkspaceManager *manager = xfw_screen_get_workspace_manager(self->screen);
    for (GList *l = xfw_workspace_manager_list_workspaces(manager); l; l = l->next) {
        XfwWorkspace *workspace = l->data;
        if (xfw_workspace_get_state(workspace) & XFW_WORKSPACE_STATE_HIDDEN) {
            continue;
        }
        const gchar *name = xfw_workspace_get_name(workspace);
        g_autofree gchar *fallback = g_strdup_printf(_("Workspace %u"), xfw_workspace_get_number(workspace) + 1);
        GtkWidget *button = take_button(&unused, "workspace", workspace, g_direct_equal);
        if (!button) {
            button = gtk_toggle_button_new();
            g_object_set_data_full(G_OBJECT(button), "workspace", g_object_ref(workspace), g_object_unref);
            g_signal_connect(button, "destroy", G_CALLBACK(release_model), "workspace");
            gtk_drag_dest_set(button, 0, &window_target, 1, GDK_ACTION_MOVE);
            g_signal_connect(button, "drag-motion", G_CALLBACK(workspace_drag_motion), NULL);
            g_signal_connect(button, "drag-leave", G_CALLBACK(workspace_drag_leave), NULL);
            g_signal_connect(button, "drag-drop", G_CALLBACK(request_drop), NULL);
            g_signal_connect_object(button, "drag-data-received", G_CALLBACK(drop_window), self, 0);
            g_signal_connect_object(button, "clicked", G_CALLBACK(workspace_clicked), self, 0);
            gtk_box_pack_start(GTK_BOX(self->workspaces), button, FALSE, FALSE, 0);
        }
        const gchar *label = name && *name ? name : fallback;
        if (g_strcmp0(gtk_button_get_label(GTK_BUTTON(button)), label) != 0) {
            gtk_button_set_label(GTK_BUTTON(button), label);
            atk_object_set_name(gtk_widget_get_accessible(button), label);
        }
        GtkWidget *image = gtk_button_get_image(GTK_BUTTON(button));
#ifdef HAVE_GTK_X11
        if (previews && xfw_windowing_get() == XFW_WINDOWING_X11) {
            if (!image) {
                image = dashboard_x11_workspace_new(workspace);
            }
            dashboard_x11_workspace_refresh(image, self->screen, workspace);
        }
#endif
#ifdef HAVE_WORKSPACE_CAPTURE
        if (previews && self->capture && !image) {
            GtkWidget *frame = gtk_drawing_area_new();
            image = dashboard_capture_preview(self->capture, G_OBJECT(workspace), gtk_box_new(GTK_ORIENTATION_VERTICAL, 0), frame);
        }
#endif
        if (!previews) {
            image = NULL;
        }
        if (image != gtk_button_get_image(GTK_BUTTON(button))) {
            if (image) {
                size_workspace_preview(self, image);
                gtk_widget_show_all(image);
            }
            gtk_button_set_always_show_image(GTK_BUTTON(button), TRUE);
            gtk_button_set_image_position(GTK_BUTTON(button), GTK_POS_TOP);
            gtk_button_set_image(GTK_BUTTON(button), image);
        }
        g_signal_handlers_block_by_func(button, workspace_clicked, self);
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(button), !!(xfw_workspace_get_state(workspace) & XFW_WORKSPACE_STATE_ACTIVE));
        g_signal_handlers_unblock_by_func(button, workspace_clicked, self);
        gtk_widget_set_sensitive(button, !!(xfw_workspace_get_capabilities(workspace) & XFW_WORKSPACE_CAPABILITIES_ACTIVATE));
        gtk_box_reorder_child(GTK_BOX(self->workspaces), button, position++);
    }
    g_list_free_full(unused, (GDestroyNotify)gtk_widget_destroy);
    gtk_widget_show_all(self->workspaces);
}

static void queue_refresh(DashboardWindow *self);

static void
overview_changed(DashboardWindow *self) {
    if (self->fit_previews && !gtk_widget_in_destruction(GTK_WIDGET(self))) {
        queue_refresh(self);
    }
}

static GtkWidget *
window_image(DashboardWindow *self, XfwWindow *window, gboolean live) {
#ifdef HAVE_GTK_X11
    if (live && xfw_windowing_get() == XFW_WINDOWING_X11) {
        return dashboard_x11_preview_new(window, 160, 96);
    }
#endif
    GtkWidget *icon = image_for(xfw_window_get_gicon(window), 64);
    g_object_bind_property(window, "gicon", icon, "gicon", G_BINDING_DEFAULT);
#ifdef HAVE_WAYLAND_PREVIEWS
    if (live && self->capture) {
        GtkWidget *frame = gtk_drawing_area_new();
        gtk_widget_set_size_request(frame, 160, 96);
        GtkWidget *preview = dashboard_capture_preview(self->capture, G_OBJECT(window), icon, frame);
        g_signal_connect_object(preview, "notify::visible-child", G_CALLBACK(overview_changed), self, G_CONNECT_SWAPPED);
        return preview;
    }
#endif
    return icon;
}

static void
refresh_windows(DashboardWindow *self) {
    gboolean live = xfconf_channel_get_bool(self->settings, WINDOW_PREVIEWS_KEY, TRUE);
#ifdef HAVE_GTK_X11
    if (xfw_windowing_get() == XFW_WINDOWING_X11) {
        live = live && dashboard_x11_can_preview();
    }
#endif
    /* Keep each tile (and keyboard focus) across unrelated window updates. */
    GList *children = gtk_container_get_children(GTK_CONTAINER(self->windows));
    GHashTable *tiles = g_hash_table_new(g_direct_hash, g_direct_equal);
    for (GList *l = children; l; l = l->next) {
        GtkWidget *button = gtk_bin_get_child(GTK_BIN(l->data));
        g_hash_table_insert(tiles, g_object_get_data(G_OBJECT(button), "item"), l->data);
    }
    g_list_free(children);
    for (GList *l = xfw_screen_get_windows(self->screen); l; l = l->next) {
        XfwWindow *window = l->data;
        if (!window_listed(self, window)) {
            continue;
        }
        GtkWidget *child = g_hash_table_lookup(tiles, window);
        if (child) {
            g_hash_table_remove(tiles, window);
            GtkWidget *button = gtk_bin_get_child(GTK_BIN(child));
            if (GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "live-preview")) != live) {
                GtkBox *box = GTK_BOX(gtk_bin_get_child(GTK_BIN(button)));
                g_autoptr(GList) content = gtk_container_get_children(GTK_CONTAINER(box));
                gtk_widget_destroy(content->data);
                GtkWidget *image = window_image(self, window, live);
                g_object_set_data(G_OBJECT(button), "window-preview", image);
                gtk_box_pack_start(box, image, TRUE, TRUE, 0);
                gtk_box_reorder_child(box, image, 0);
                gtk_widget_show_all(image);
                g_object_set_data(G_OBJECT(button), "live-preview", GINT_TO_POINTER(live));
            }
            continue;
        }
        GtkWidget *image = window_image(self, window, live);
        GtkWidget *button = tile_new(self, G_OBJECT(window), xfw_window_get_name(window), image);
        g_object_set_data(G_OBJECT(button), "window-preview", image);
        g_object_set_data(G_OBJECT(button), "window-order", GUINT_TO_POINTER(++self->window_order));
        g_object_set_data(G_OBJECT(button), "live-preview", GINT_TO_POINTER(live));
        g_signal_connect(button, "destroy", G_CALLBACK(release_model), "item");
        set_drag_source(button, &window_target, self);
        GtkWidget *box = gtk_bin_get_child(GTK_BIN(button));
        GList *content = gtk_container_get_children(GTK_CONTAINER(box));
        g_object_bind_property(window, "name", g_list_last(content)->data, "label", G_BINDING_DEFAULT);
        g_object_bind_property(window, "name", button, "tooltip-text", G_BINDING_DEFAULT);
        g_object_bind_property(window, "name", gtk_widget_get_accessible(button), "accessible-name", G_BINDING_DEFAULT);
        g_list_free(content);
        dashboard_add_result(self->windows, button);
    }
    GHashTableIter iter;
    gpointer child;
    g_hash_table_iter_init(&iter, tiles);
    while (g_hash_table_iter_next(&iter, NULL, &child)) {
        gtk_widget_destroy(child);
    }
    g_hash_table_unref(tiles);
#ifdef HAVE_WAYLAND_PREVIEWS
    dashboard_capture_refresh(self->capture);
#endif
    gtk_flow_box_invalidate_filter(GTK_FLOW_BOX(self->windows));
    update_result_sections(self);
}

static gboolean
refresh_idle(gpointer data) {
    DashboardWindow *self = data;
    self->refresh = 0;
    refresh_workspaces(self);
    refresh_windows(self);
    return G_SOURCE_REMOVE;
}

static void
queue_refresh(DashboardWindow *self) {
    if (!self->refresh) {
        self->refresh = g_idle_add(refresh_idle, self);
    }
}

static void
update_pin(XfwWindow *window, GParamSpec *spec, DashboardWindow *self) {
    if (!self->daemon || !enabled(self, "autopin-windows") ||
        xfw_window_is_skip_tasklist(window) || xfw_window_is_skip_pager(window)) {
        return;
    }
    GList *monitors = xfw_window_get_monitors(window);
    if (!monitors) {
        return;
    }
    if (g_list_find(monitors, xfw_screen_get_primary_monitor(self->screen))) {
        if (g_hash_table_remove(self->pinned, window)) {
            xfw_window_set_pinned(window, FALSE, NULL);
        }
    } else if (!xfw_window_is_pinned(window) && !g_hash_table_contains(self->pinned, window) &&
               xfw_window_set_pinned(window, TRUE, NULL)) {
        g_hash_table_add(self->pinned, g_object_ref(window));
    }
}

static void
forget_window(XfwScreen *screen, XfwWindow *window, DashboardWindow *self) {
    g_hash_table_remove(self->pinned, window);
    queue_refresh(self);
}

static void
unpin_all(DashboardWindow *self) {
    GHashTableIter iter;
    gpointer window;
    g_hash_table_iter_init(&iter, self->pinned);
    while (g_hash_table_iter_next(&iter, &window, NULL)) {
        xfw_window_set_pinned(window, FALSE, NULL);
        g_hash_table_iter_remove(&iter);
    }
}

static void
update_corners(DashboardWindow *self) {
    g_clear_pointer(&self->corners, g_ptr_array_unref);
    if (self->daemon && enabled(self, "hot-corner")) {
        self->corners = dashboard_corners_new(self, self->screen, self->settings);
    }
}

static void
watch_window(XfwScreen *screen, XfwWindow *window, DashboardWindow *self) {
    if (!window_is_ready(window)) {
        return;
    }
    update_pin(window, NULL, self);
    g_signal_connect_object(window, "notify::monitors", G_CALLBACK(update_pin), self, 0);
    g_signal_connect_object(window, "notify::name", G_CALLBACK(queue_refresh), self, G_CONNECT_SWAPPED);
    g_signal_connect_object(window, "notify::class-ids", G_CALLBACK(queue_refresh), self, G_CONNECT_SWAPPED);
    g_signal_connect_object(window, "notify::application", G_CALLBACK(queue_refresh), self, G_CONNECT_SWAPPED);
    g_signal_connect_object(window, "notify::state", G_CALLBACK(queue_refresh), self, G_CONNECT_SWAPPED);
    g_signal_connect_object(window, "workspace-changed", G_CALLBACK(queue_refresh), self, G_CONNECT_SWAPPED);
    if (xfw_windowing_get() == XFW_WINDOWING_X11) {
        g_signal_connect_object(window, "geometry-changed", G_CALLBACK(overview_changed), self, G_CONNECT_SWAPPED);
    }
    queue_refresh(self);
}

static void
watch_workspace(XfwWorkspaceManager *manager, XfwWorkspace *workspace, DashboardWindow *self) {
    g_signal_connect_object(workspace, "notify", G_CALLBACK(queue_refresh), self, G_CONNECT_SWAPPED);
    queue_refresh(self);
}

static void
select_output(DashboardWindow *self) {
    update_corners(self);
    for (GList *l = xfw_screen_get_windows(self->screen); l; l = l->next) {
        update_pin(l->data, NULL, self);
    }
#ifdef HAVE_GTK_WAYLAND
    if (gtk_layer_is_layer_window(GTK_WINDOW(self))) {
        XfwMonitor *primary = xfw_screen_get_primary_monitor(self->screen);
        gtk_layer_set_monitor(GTK_WINDOW(self), primary ? xfw_monitor_get_gdk_monitor(primary) : NULL);
    }
#endif
}

static gboolean
start_provider_search(gpointer data) {
    DashboardWindow *self = data;
    self->search_timer = 0;
    self->search_request = g_cancellable_new();
    dashboard_providers_search(self->external, search_text(self), self->search_request, self);
    return G_SOURCE_REMOVE;
}

static void
cancel_provider_search(DashboardWindow *self) {
    if (self->search_timer) {
        g_source_remove(self->search_timer);
        self->search_timer = 0;
    }
    if (self->search_request) {
        g_cancellable_cancel(self->search_request);
        g_clear_object(&self->search_request);
    }
}

static void
update_search(DashboardWindow *self) {
    gboolean apps = view_is(self, "applications");
    gboolean recent = view_is(self, "recent");
    const gchar *placeholder = _("Search windows and applications");
    if (recent) {
        placeholder = _("Search recent files");
    } else if (apps) {
        placeholder = _("Search applications");
    }
    gtk_entry_set_placeholder_text(GTK_ENTRY(self->entry), placeholder);
    gtk_widget_set_visible(self->categories, apps && !*search_text(self) &&
                           !xfconf_channel_get_bool(self->settings, "/components/applications-view/show-all-apps", FALSE));
    if (recent) {
        gtk_flow_box_invalidate_filter(GTK_FLOW_BOX(self->recent));
    } else {
        if (!apps) {
            gtk_flow_box_invalidate_filter(GTK_FLOW_BOX(self->windows));
        }
        gtk_flow_box_invalidate_filter(GTK_FLOW_BOX(self->apps));
    }
    update_result_sections(self);
    GtkAdjustment *scroll = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(self->results));
    gtk_adjustment_set_value(scroll, gtk_adjustment_get_lower(scroll));

    cancel_provider_search(self);
    clear_children(self->external);
    if (gtk_widget_get_visible(self->external)) {
        self->search_timer = g_timeout_add(MAX(1, xfconf_channel_get_uint(self->settings, "/components/search-view/delay-search-timeout", 160)), start_provider_search, self);
    }
}

static void
view_changed(DashboardWindow *self) {
    const gchar *view = gtk_stack_get_visible_child_name(GTK_STACK(self->stack));
    if (*search_text(self) && g_strcmp0(view, "clock") == 0) {
        gtk_entry_set_text(GTK_ENTRY(self->entry), "");
    } else {
        update_search(self);
    }
}

static GtkWidget *
first_visible_result(DashboardWindow *self) {
    if (gtk_widget_get_visible(self->results)) {
        GtkWidget *flows[] = { self->windows, self->external, self->recent, self->apps };
        for (guint i = 0; i < G_N_ELEMENTS(flows); i++) {
            if (gtk_widget_get_visible(flows[i])) {
                GtkWidget *button = first_result(flows[i]);
                if (button) {
                    return button;
                }
            }
        }
    }
    return NULL;
}

static void
launch_first(GtkEntry *entry, DashboardWindow *self) {
    GtkWidget *button = first_visible_result(self);
    if (button) {
        gtk_button_clicked(GTK_BUTTON(button));
    }
}

static void
select_view(DashboardWindow *self, const gchar *view) {
    if (!view || !*view) {
        return;
    }
    if (g_str_equal(view, "search")) {
        gtk_widget_grab_focus(self->entry);
        return;
    }
    if (g_str_equal(view, "clock-view")) {
        view = "clock";
    }
    GtkWidget *page = gtk_stack_get_child_by_name(GTK_STACK(self->stack), view);
    if (page && gtk_widget_get_visible(page)) {
        gtk_stack_set_visible_child(GTK_STACK(self->stack), page);
    }
}

static gboolean
key_pressed(GtkWidget *widget, GdkEventKey *event, DashboardWindow *self) {
    if (event->keyval == GDK_KEY_Escape) {
        if (*gtk_entry_get_text(GTK_ENTRY(self->entry))) {
            gtk_entry_set_text(GTK_ENTRY(self->entry), "");
        } else {
            dashboard_window_dismiss(self);
        }
        return TRUE;
    }
    GtkWidget *focus = gtk_window_get_focus(GTK_WINDOW(self));
    if (focus != self->entry && GTK_IS_EDITABLE(focus)) {
        return FALSE;
    }
    if (event->state & GDK_CONTROL_MASK) {
        switch (event->keyval) {
            case GDK_KEY_q:
                dashboard_window_dismiss(self);
                return TRUE;
            case GDK_KEY_w:
                select_view(self, "windows");
                return TRUE;
            case GDK_KEY_a:
                if (gtk_widget_has_focus(self->entry) && *gtk_entry_get_text(GTK_ENTRY(self->entry))) {
                    return FALSE;
                }
                select_view(self, "applications");
                return TRUE;
            case GDK_KEY_s:
                select_view(self, "search");
                return TRUE;
            default:
                return FALSE;
        }
    }
    if (gtk_widget_has_focus(self->entry) && event->keyval == GDK_KEY_Down) {
        GtkWidget *button = first_visible_result(self);
        if (button) {
            gtk_widget_grab_focus(button);
            return TRUE;
        }
        return view_is(self, "recent");
    }
    if (!gtk_widget_has_focus(self->entry) && !(event->state & GDK_MOD1_MASK) &&
        g_unichar_isgraph(gdk_keyval_to_unicode(event->keyval))) {
        gtk_widget_grab_focus(self->entry);
        gtk_editable_set_position(GTK_EDITABLE(self->entry), -1);
        return gtk_widget_event(self->entry, (GdkEvent *)event);
    }
    return FALSE;
}

static void
load_recent(DashboardWindow *self) {
    clear_children(self->recent);
    if (!enabled(self, "recently-used-search-provider")) {
        return;
    }
    GList *items = gtk_recent_manager_get_items(gtk_recent_manager_get_default());
    for (GList *l = items; l; l = l->next) {
        GtkRecentInfo *item = l->data;
        if (gtk_recent_info_get_private_hint(item)) {
            continue;
        }
        g_autoptr(GIcon) icon = gtk_recent_info_get_gicon(item);
        const gchar *name = gtk_recent_info_get_display_name(item);
        GtkWidget *tile = tile_new(self, NULL, name, image_for(icon, 48));
        g_object_set_data_full(G_OBJECT(tile), "uri", g_strdup(gtk_recent_info_get_uri(item)), g_free);
        g_object_set_data_full(G_OBJECT(tile), "search", g_strdup(name), g_free);
        dashboard_add_result(self->recent, tile);
    }
    g_list_free_full(items, (GDestroyNotify)gtk_recent_info_unref);
    update_result_sections(self);
}

static gboolean
update_clock(gpointer data) {
    DashboardWindow *self = data;
    g_autoptr(GDateTime) now = g_date_time_new_now_local();
    g_autofree gchar *text = g_date_time_format(now, "%X");
    gtk_label_set_text(GTK_LABEL(self->clock), text);
    return G_SOURCE_CONTINUE;
}

static void
settings_changed(XfconfChannel *channel, const gchar *key, const GValue *value, DashboardWindow *self) {
    if (!key || g_str_equal(key, FIT_WINDOW_PREVIEWS_KEY)) {
        self->fit_previews = xfconf_channel_get_bool(channel, FIT_WINDOW_PREVIEWS_KEY, DEFAULT_FIT_WINDOW_PREVIEWS);
        update_result_sections(self);
    }
    if (g_strcmp0(key, WINDOW_PREVIEWS_KEY) == 0 || g_strcmp0(key, WORKSPACE_PREVIEWS_KEY) == 0) {
        queue_refresh(self);
    }
    if (g_strcmp0(key, WORKSPACE_SCROLL_KEY) == 0) {
        update_workspace_scroll(self);
    }
    if (!key || g_str_equal(key, "/enabled-plugins")) {
        g_strfreev(self->plugins);
        self->plugins = xfconf_channel_get_string_list(self->settings, "/enabled-plugins");
        gtk_widget_set_visible(self->clock, enabled(self, "clock-view"));
        gtk_widget_set_visible(gtk_stack_get_child_by_name(GTK_STACK(self->stack), "recent"), enabled(self, "recently-used-search-provider"));
        if (self->clock_timer) {
            g_source_remove(self->clock_timer);
            self->clock_timer = 0;
        }
        if (enabled(self, "clock-view")) {
            update_clock(self);
            self->clock_timer = g_timeout_add_seconds(1, update_clock, self);
        }
        load_recent(self);
        if (self->daemon) {
            if (enabled(self, "autopin-windows")) {
                for (GList *l = xfw_screen_get_windows(self->screen); l; l = l->next) {
                    update_pin(l->data, NULL, self);
                }
            } else {
                unpin_all(self);
            }
        }
    }
    if (!key || g_str_equal(key, "/enabled-plugins") || g_str_has_prefix(key, "/plugins/hot-corner/")) {
        update_corners(self);
    }
    if (!key || g_str_equal(key, "/enabled-plugins") || g_str_equal(key, "/components/applications-view/show-all-apps")) {
        update_search(self);
    }
    if (!key || g_str_equal(key, "/background-transparency")) {
        guint percent = xfconf_channel_get_uint(channel, "/background-transparency", DEFAULT_BACKGROUND_TRANSPARENCY);
        gchar alpha[G_ASCII_DTOSTR_BUF_SIZE];
        g_ascii_dtostr(alpha, sizeof(alpha), (100 - MIN(percent, 100u)) / 100.0);
        g_autofree gchar *rule = g_strdup_printf("#dashboard-surface { background-color: alpha(@theme_bg_color, %s); }", alpha);
        gtk_css_provider_load_from_data(self->background_css, rule, -1, NULL);
    }
    if (!key || g_str_equal(key, "/favourites") || g_str_equal(key, HIDE_FAVOURITES_KEY)) {
        load_favourites(self);
    }
}

static void
apps_changed(DashboardWindow *self) {
    load_apps(self);
    load_favourites(self);
}

static gboolean
delete_window(GtkWidget *widget, GdkEvent *event, gpointer data) {
    dashboard_window_dismiss(DASHBOARD_WINDOW(widget));
    return TRUE;
}

static void
dashboard_window_init(DashboardWindow *self) {
    self->favourite_size = 24;
    self->workspace_width = 96;
    self->workspace_height = 54;
    self->pinned = g_hash_table_new_full(g_direct_hash, g_direct_equal, g_object_unref, NULL);
    self->screen = xfw_screen_get_default();
#ifdef HAVE_WAYLAND_PREVIEWS
    self->capture = dashboard_capture_new(gtk_widget_get_display(GTK_WIDGET(self)), self->screen);
#endif
    self->settings = g_object_ref(xfconf_channel_get("dashboard"));
    gtk_window_set_title(GTK_WINDOW(self), _("Dashboard"));
    gtk_window_set_icon_name(GTK_WINDOW(self), "org.xfce.dashboard");
    gtk_window_set_decorated(GTK_WINDOW(self), FALSE);
    gtk_window_set_skip_taskbar_hint(GTK_WINDOW(self), TRUE);
    gtk_window_set_skip_pager_hint(GTK_WINDOW(self), TRUE);
    GdkScreen *screen = gtk_widget_get_screen(GTK_WIDGET(self));
    GdkVisual *visual = gdk_screen_get_rgba_visual(screen);
    if (visual) {
        gtk_widget_set_visual(GTK_WIDGET(self), visual);
    }
    gtk_widget_set_name(GTK_WIDGET(self), "dashboard");
#ifdef HAVE_GTK_WAYLAND
    if (xfw_windowing_get() == XFW_WINDOWING_WAYLAND && gtk_layer_is_supported()) {
        gtk_layer_init_for_window(GTK_WINDOW(self));
        gtk_layer_set_namespace(GTK_WINDOW(self), "dashboard");
        gtk_layer_set_layer(GTK_WINDOW(self), GTK_LAYER_SHELL_LAYER_OVERLAY);
        gtk_layer_set_keyboard_mode(GTK_WINDOW(self), GTK_LAYER_SHELL_KEYBOARD_MODE_EXCLUSIVE);
        for (gint edge = 0; edge < GTK_LAYER_SHELL_EDGE_ENTRY_NUMBER; edge++) {
            gtk_layer_set_anchor(GTK_WINDOW(self), edge, TRUE);
        }
        select_output(self);
    } else
#endif
    {
#ifdef HAVE_GTK_X11
        /* Keep the overlay mapped while a search result switches workspaces. */
        if (xfw_windowing_get() == XFW_WINDOWING_X11) {
            gtk_window_stick(GTK_WINDOW(self));
        }
#endif
        gtk_window_set_keep_above(GTK_WINDOW(self), TRUE);
    }
    self->surface = gtk_box_new(GTK_ORIENTATION_VERTICAL, 16);
    gtk_widget_set_name(self->surface, "dashboard-surface");

    gtk_container_add(GTK_CONTAINER(self), self->surface);
    GtkWidget *header = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_box_pack_start(GTK_BOX(self->surface), header, FALSE, FALSE, 0);
    self->stack = gtk_stack_new();
    GtkWidget *switcher = gtk_stack_switcher_new();
    gtk_stack_switcher_set_stack(GTK_STACK_SWITCHER(switcher), GTK_STACK(self->stack));
    gtk_box_pack_start(GTK_BOX(header), switcher, FALSE, FALSE, 0);
    GtkWidget *settings_button = gtk_button_new_with_label(_("Settings"));
    gtk_box_pack_start(GTK_BOX(header), settings_button, FALSE, FALSE, 0);
    g_signal_connect_swapped(settings_button, "clicked", G_CALLBACK(open_settings), self);
    self->entry = gtk_search_entry_new();
    gtk_box_pack_start(GTK_BOX(header), self->entry, TRUE, TRUE, 0);
    self->settings_manager_button = gtk_button_new();
    gtk_widget_set_no_show_all(self->settings_manager_button, TRUE);
    gtk_box_pack_start(GTK_BOX(header), self->settings_manager_button, FALSE, FALSE, 0);
    g_signal_connect_object(self->settings_manager_button, "clicked", G_CALLBACK(tile_clicked), self, 0);

    GtkWidget *body = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 18);
    gtk_box_pack_start(GTK_BOX(self->surface), body, TRUE, TRUE, 0);
    self->favourites = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    self->favourites_scroll = sidebar_scroller(self->favourites);
    gtk_box_pack_start(GTK_BOX(body), self->favourites_scroll, FALSE, FALSE, 0);
    gtk_drag_dest_set(self->favourites, 0, &favourite_target, 1, GDK_ACTION_MOVE);
    g_signal_connect(self->favourites, "drag-motion", G_CALLBACK(favourite_drag_motion), NULL);
    g_signal_connect(self->favourites, "drag-leave", G_CALLBACK(favourite_drag_leave), NULL);
    g_signal_connect(self->favourites, "drag-drop", G_CALLBACK(request_drop), NULL);
    g_signal_connect_object(self->favourites, "drag-data-received", G_CALLBACK(drop_favourite), self, 0);
    gtk_box_pack_start(GTK_BOX(body), self->stack, TRUE, TRUE, 0);
    self->results = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(self->results), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_box_pack_start(GTK_BOX(body), self->results, TRUE, TRUE, 0);
    self->workspaces = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_box_pack_end(GTK_BOX(body), sidebar_scroller(self->workspaces), FALSE, FALSE, 0);
    self->error = gtk_label_new(NULL);
    gtk_box_pack_end(GTK_BOX(self->surface), self->error, FALSE, FALSE, 0);
    self->drag_hint = gtk_label_new(_("This window cannot be moved between workspaces."));
    gtk_widget_set_no_show_all(self->drag_hint, TRUE);
    gtk_box_pack_end(GTK_BOX(self->surface), self->drag_hint, FALSE, FALSE, 0);
    /* These tabs share the result grids, so switching scope preserves the query and tiles. */
    gtk_stack_add_titled(GTK_STACK(self->stack), gtk_box_new(GTK_ORIENTATION_VERTICAL, 0), "windows", _("Windows"));
    gtk_stack_add_titled(GTK_STACK(self->stack), gtk_box_new(GTK_ORIENTATION_VERTICAL, 0), "applications", _("Applications"));
    gtk_stack_add_titled(GTK_STACK(self->stack), gtk_box_new(GTK_ORIENTATION_VERTICAL, 0), "recent", _("Recent files"));
    GtkWidget *column = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_container_add(GTK_CONTAINER(self->results), column);
    self->window_heading = result_heading(column, _("Open windows"));
    self->windows = result_flow(column);
    g_signal_connect_after(self->windows, "size-allocate", G_CALLBACK(dashboard_overview_allocated), NULL);
    self->external = result_flow(column);
    self->recent = result_flow(column);
    self->app_heading = result_heading(column, _("Applications"));
    self->categories = gtk_combo_box_text_new();
    gtk_widget_set_halign(self->categories, GTK_ALIGN_START);
    gtk_box_pack_start(GTK_BOX(column), self->categories, FALSE, FALSE, 0);
    self->apps = result_flow(column);
    self->clock = gtk_label_new(NULL);
    gtk_widget_set_name(self->clock, "dashboard-clock");
    gtk_stack_add_titled(GTK_STACK(self->stack), self->clock, "clock", _("Clock"));

    GtkCssProvider *css = gtk_css_provider_new();
    gtk_css_provider_load_from_resource(css, "/org/xfce/dashboard/dashboard.css");
    gtk_style_context_add_provider_for_screen(screen, GTK_STYLE_PROVIDER(css), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_set_data_full(G_OBJECT(self), "css", css, g_object_unref);
    self->background_css = gtk_css_provider_new();
    gtk_style_context_add_provider(gtk_widget_get_style_context(self->surface), GTK_STYLE_PROVIDER(self->background_css),
                                   GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    gtk_flow_box_set_filter_func(GTK_FLOW_BOX(self->windows), matches_query, self, NULL);
    gtk_flow_box_set_filter_func(GTK_FLOW_BOX(self->apps), matches_query, self, NULL);
    gtk_flow_box_set_filter_func(GTK_FLOW_BOX(self->recent), matches_query, self, NULL);
    g_signal_connect_swapped(self->categories, "changed", G_CALLBACK(gtk_flow_box_invalidate_filter), self->apps);
    g_signal_connect_swapped(self->entry, "changed", G_CALLBACK(update_search), self);
    g_signal_connect(self->entry, "activate", G_CALLBACK(launch_first), self);
    g_signal_connect(self, "key-press-event", G_CALLBACK(key_pressed), self);
    g_signal_connect(self, "delete-event", G_CALLBACK(delete_window), NULL);
    g_signal_connect(self, "size-allocate", G_CALLBACK(dashboard_allocated), self);
    g_signal_connect_swapped(self, "map", G_CALLBACK(update_workspace_scroll), self);
    g_signal_connect_swapped(self, "unmap", G_CALLBACK(update_workspace_scroll), self);
    self->app_monitor = g_app_info_monitor_get();
    g_signal_connect_object(self->app_monitor, "changed", G_CALLBACK(apps_changed), self, G_CONNECT_SWAPPED);
    g_signal_connect_object(gtk_recent_manager_get_default(), "changed", G_CALLBACK(load_recent), self, G_CONNECT_SWAPPED);
    g_signal_connect_object(self->settings, "property-changed", G_CALLBACK(settings_changed), self, 0);
#ifdef HAVE_GTK_X11
    if (xfw_windowing_get() == XFW_WINDOWING_X11) {
        g_signal_connect_object(self->screen, "window-stacking-changed", G_CALLBACK(queue_refresh), self, G_CONNECT_SWAPPED);
        g_signal_connect_object(screen, "composited-changed", G_CALLBACK(queue_refresh), self, G_CONNECT_SWAPPED);
    }
#endif
    g_signal_connect_object(self->screen, "window-opened", G_CALLBACK(watch_window), self, 0);
    g_signal_connect_object(self->screen, "window-closed", G_CALLBACK(forget_window), self, 0);
    g_signal_connect_object(self->screen, "monitors-changed", G_CALLBACK(select_output), self, G_CONNECT_SWAPPED);
    for (GList *l = xfw_screen_get_windows(self->screen); l; l = l->next) {
        watch_window(self->screen, l->data, self);
    }
    XfwWorkspaceManager *manager = xfw_screen_get_workspace_manager(self->screen);
    g_signal_connect_object(manager, "workspace-created", G_CALLBACK(watch_workspace), self, 0);
    g_signal_connect_object(manager, "workspace-destroyed", G_CALLBACK(queue_refresh), self, G_CONNECT_SWAPPED);
    for (GList *l = xfw_workspace_manager_list_workspaces(manager); l; l = l->next) {
        watch_workspace(manager, l->data, self);
    }

    load_apps(self);
    refresh_workspaces(self);
    refresh_windows(self);
    gtk_widget_show_all(self->surface);
    gtk_widget_hide(self->error);
    g_signal_connect_object(self->stack, "notify::visible-child", G_CALLBACK(view_changed), self, G_CONNECT_SWAPPED);
    settings_changed(self->settings, NULL, NULL, self);
}

static void
dashboard_window_dispose(GObject *object) {
    DashboardWindow *self = DASHBOARD_WINDOW(object);
    self->fit_previews = FALSE;
    g_clear_handle_id(&self->sidebar_resize, g_source_remove);
    g_clear_object(&self->workspace_scroll);
    cancel_provider_search(self);
    g_clear_handle_id(&self->present_idle, g_source_remove);
    if (self->refresh) {
        g_source_remove(self->refresh);
        self->refresh = 0;
    }
    if (self->clock_timer) {
        g_source_remove(self->clock_timer);
        self->clock_timer = 0;
    }
    GtkCssProvider *css = g_object_get_data(object, "css");
    if (css) {
        gtk_style_context_remove_provider_for_screen(gtk_widget_get_screen(GTK_WIDGET(self)), GTK_STYLE_PROVIDER(css));
        g_object_set_data(object, "css", NULL);
    }
    g_clear_object(&self->background_css);
    g_clear_pointer(&self->corners, g_ptr_array_unref);
    if (self->pinned) {
        unpin_all(self);
    }
    g_clear_pointer(&self->pinned, g_hash_table_unref);
    g_clear_object(&self->settings);
    g_clear_object(&self->app_monitor);

    g_clear_pointer(&self->plugins, g_strfreev);
    /* Tiles and workspace buttons release their Xfw objects during GTK
     * teardown. Their screen and capture connection must outlive them. */
    G_OBJECT_CLASS(dashboard_window_parent_class)->dispose(object);
#ifdef HAVE_WAYLAND_PREVIEWS
    g_clear_pointer(&self->capture, dashboard_capture_unref);
#endif
    g_clear_object(&self->screen);
}

static void
dashboard_window_class_init(DashboardWindowClass *klass) {
    G_OBJECT_CLASS(klass)->dispose = dashboard_window_dispose;
}

DashboardWindow *
dashboard_window_new(GtkApplication *app, gboolean daemon) {
    DashboardWindow *self = g_object_new(DASHBOARD_TYPE_WINDOW, "application", app, NULL);
    self->daemon = daemon;
    if (daemon) {
        select_output(self);
    }
    return self;
}

static void
present_overlay(DashboardWindow *self, GtkWidget *focus) {
    if (!gtk_widget_get_visible(GTK_WIDGET(self))) {
        gtk_widget_set_opacity(self->surface, 0.0);
    }
    gtk_widget_grab_focus(focus);
#ifdef HAVE_GTK_X11
    if (xfw_windowing_get() == XFW_WINDOWING_X11) {
        /* A shell shortcut or remote toggle may carry no GTK event timestamp. */
        gtk_widget_show(GTK_WIDGET(self));
        guint32 time = gdk_x11_get_server_time(gtk_widget_get_window(GTK_WIDGET(self)));
        gtk_window_present_with_time(GTK_WINDOW(self), time);
    } else
#endif
    {
        gtk_window_present(GTK_WINDOW(self));
    }
    fade_to(self, 1.0);
}

static gboolean
present_windows(gpointer data) {
    DashboardWindow *self = data;
    self->present_idle = 0;
    GtkWidget *focus = self->entry;
    XfwWindow *active = xfw_screen_get_active_window(self->screen);
    if (active) {
        if (self->refresh) {
            refresh_windows(self);
        }
        g_autoptr(GList) children = gtk_container_get_children(GTK_CONTAINER(self->windows));
        for (GList *l = children; l; l = l->next) {
            GtkWidget *button = gtk_bin_get_child(GTK_BIN(l->data));
            if (gtk_widget_get_child_visible(l->data) && g_object_get_data(G_OBJECT(button), "item") == active) {
                focus = button;
                break;
            }
        }
    }
    present_overlay(self, focus);
    return G_SOURCE_REMOVE;
}

static void
set_presentation_area(GtkWindow *window, gboolean from_panel) {
#ifdef HAVE_GTK_WAYLAND
    if (gtk_layer_is_layer_window(window)) {
        gtk_layer_set_exclusive_zone(window, from_panel ? 0 : -1);
        return;
    }
#endif
    if (from_panel) {
        gtk_window_unfullscreen(window);
        gtk_window_maximize(window);
    } else {
        gtk_window_unmaximize(window);
        gtk_window_fullscreen(window);
    }
}

void
dashboard_window_present(DashboardWindow *self, const gchar *view, gboolean from_panel) {
    g_autofree gchar *default_view = NULL;
    if (!self->presented) {
        set_presentation_area(GTK_WINDOW(self), from_panel);
        if (xfconf_channel_get_bool(self->settings, "/reset-search-on-resume", TRUE)) {
            gtk_entry_set_text(GTK_ENTRY(self->entry), "");
        }
        if (!view) {
            default_view = xfconf_channel_get_string(self->settings, "/switch-to-view-on-resume", NULL);
        }
    }
    const gchar *requested_view = view ? view : default_view;
    select_view(self, requested_view);
    gboolean opening = !self->presented || self->present_idle;
    g_clear_handle_id(&self->present_idle, g_source_remove);
    self->presented = TRUE;
    if (opening && g_strcmp0(requested_view, "search") != 0 && !*search_text(self) &&
        g_strcmp0(gtk_stack_get_visible_child_name(GTK_STACK(self->stack)), "windows") == 0) {
        /* Xfw's X11 backend collects its initial window list in an idle handler.
         * Let it finish before the new overlay takes the active window's place. */
        if (!gtk_widget_get_realized(GTK_WIDGET(self)) && !xfw_screen_get_active_window(self->screen)) {
            self->present_idle = g_idle_add_full(G_PRIORITY_LOW, present_windows, self, NULL);
        } else {
            present_windows(self);
        }
    } else {
        present_overlay(self, self->entry);
    }
}

/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "dashboard.h"
#include "../settings/defaults.h"
#ifdef HAVE_GTK_WAYLAND
#include <gtk-layer-shell.h>
#endif

typedef struct {
    DashboardWindow *dashboard;
    guint timeout, delay;
} Corner;

static gboolean
trigger(gpointer data) {
    Corner *corner = data;
    corner->timeout = 0;
    if (dashboard_window_is_presented(corner->dashboard)) {
        dashboard_window_dismiss(corner->dashboard);
    } else {
        dashboard_window_present(corner->dashboard, NULL, FALSE);
    }
    return G_SOURCE_REMOVE;
}

static gboolean
enter_corner(GtkWidget *widget, GdkEventCrossing *event, Corner *corner) {
    if (!corner->timeout) {
        corner->timeout = g_timeout_add(corner->delay, trigger, corner);
    }
    return FALSE;
}

static gboolean
leave_corner(GtkWidget *widget, GdkEventCrossing *event, Corner *corner) {
    if (corner->timeout) {
        g_source_remove(corner->timeout);
        corner->timeout = 0;
    }
    return FALSE;
}

static void
free_corner(gpointer data) {
    Corner *corner = data;
    if (corner->timeout) {
        g_source_remove(corner->timeout);
    }
    g_free(corner);
}

GPtrArray *
dashboard_corners_new(DashboardWindow *dashboard, XfwScreen *screen, XfconfChannel *channel) {
    GPtrArray *corners = g_ptr_array_new_with_free_func((GDestroyNotify)gtk_widget_destroy);
    gboolean primary_only = xfconf_channel_get_bool(channel, "/plugins/hot-corner/primary-monitor-only", TRUE);
    g_autofree gchar *position = xfconf_channel_get_string(channel, HOT_CORNER_POSITION_KEY, DEFAULT_HOT_CORNER_POSITION);
    gboolean right = g_str_equal(position, "top-right") || g_str_equal(position, "bottom-right");
    gboolean bottom = g_str_equal(position, "bottom-left") || g_str_equal(position, "bottom-right");
    gint radius = xfconf_channel_get_int(channel, "/plugins/hot-corner/activation-radius", 4);
    guint delay = MIN(xfconf_channel_get_uint64(channel, "/plugins/hot-corner/activation-duration", 300), G_MAXUINT);
    if (radius <= 0) {
        return corners;
    }
    for (GList *l = xfw_screen_get_monitors(screen); l; l = l->next) {
        XfwMonitor *monitor = l->data;
        if (primary_only && monitor != xfw_screen_get_primary_monitor(screen)) {
            continue;
        }
        GdkRectangle rect;
        xfw_monitor_get_logical_geometry(monitor, &rect);
        gint size = MIN(radius, MIN(rect.width, rect.height));
        if (size <= 0) {
            continue;
        }
        GtkWidget *widget = gtk_window_new(GTK_WINDOW_POPUP);
        GtkWindow *window = GTK_WINDOW(widget);
        gtk_window_set_accept_focus(window, FALSE);
        gtk_widget_set_size_request(widget, size, size);
        gtk_widget_set_opacity(widget, 0.0);
#ifdef HAVE_GTK_WAYLAND
        if (xfw_windowing_get() == XFW_WINDOWING_WAYLAND) {
            if (!gtk_layer_is_supported()) {
                gtk_widget_destroy(widget);
                continue;
            }
            gtk_layer_init_for_window(window);
            gtk_layer_set_namespace(window, "dashboard-hot-corner");
            gtk_layer_set_layer(window, GTK_LAYER_SHELL_LAYER_OVERLAY);
            gtk_layer_set_monitor(window, xfw_monitor_get_gdk_monitor(monitor));
            gtk_layer_set_anchor(window, right ? GTK_LAYER_SHELL_EDGE_RIGHT : GTK_LAYER_SHELL_EDGE_LEFT, TRUE);
            gtk_layer_set_anchor(window, bottom ? GTK_LAYER_SHELL_EDGE_BOTTOM : GTK_LAYER_SHELL_EDGE_TOP, TRUE);
            gtk_layer_set_keyboard_mode(window, GTK_LAYER_SHELL_KEYBOARD_MODE_NONE);
            gtk_layer_set_exclusive_zone(window, -1);
        } else
#endif
        {
            gtk_window_set_keep_above(window, TRUE);
            gtk_window_move(window, right ? rect.x + rect.width - size : rect.x,
                            bottom ? rect.y + rect.height - size : rect.y);
        }
        Corner *corner = g_new0(Corner, 1);
        corner->dashboard = dashboard;
        corner->delay = delay;
        g_object_set_data_full(G_OBJECT(widget), "corner", corner, free_corner);
        gtk_widget_add_events(widget, GDK_ENTER_NOTIFY_MASK | GDK_LEAVE_NOTIFY_MASK);
        g_signal_connect(widget, "enter-notify-event", G_CALLBACK(enter_corner), corner);
        g_signal_connect(widget, "leave-notify-event", G_CALLBACK(leave_corner), corner);
        gtk_widget_show(widget);
        g_ptr_array_add(corners, widget);
    }
    return corners;
}

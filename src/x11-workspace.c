/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "dashboard.h"

static gboolean
position_window(GtkOverlay *overlay, GtkWidget *child, GdkRectangle *allocation, XfwWorkspace *workspace) {
    XfwWindow *window = g_object_get_data(G_OBJECT(child), "workspace-window");
    GdkRectangle *bounds = xfw_workspace_get_geometry(workspace);
    GdkRectangle *rect = xfw_window_get_geometry(window);
    if (!bounds || bounds->width <= 0 || bounds->height <= 0 || !rect) {
        *allocation = (GdkRectangle){ -1, -1, 1, 1 };
        return TRUE;
    }
    gint width = gtk_widget_get_allocated_width(GTK_WIDGET(overlay));
    gint height = gtk_widget_get_allocated_height(GTK_WIDGET(overlay));
    gdouble scale = MIN((gdouble)width / bounds->width, (gdouble)height / bounds->height);
    /* X11 window coordinates are relative to the workspace's current viewport. */
    allocation->x = (gint)((width - bounds->width * scale) / 2 + (bounds->x + (gdouble)rect->x) * scale);
    allocation->y = (gint)((height - bounds->height * scale) / 2 + (bounds->y + (gdouble)rect->y) * scale);
    allocation->width = MAX(1, (gint)(rect->width * scale));
    allocation->height = MAX(1, (gint)(rect->height * scale));
    return TRUE;
}

GtkWidget *
dashboard_x11_workspace_new(XfwWorkspace *workspace) {
    GtkWidget *overlay = gtk_overlay_new();
    GtkWidget *background = gtk_event_box_new();
    gtk_style_context_add_class(gtk_widget_get_style_context(background), "workspace-miniature");
    gtk_container_add(GTK_CONTAINER(overlay), background);
    g_signal_connect_object(overlay, "get-child-position", G_CALLBACK(position_window), workspace, 0);
    return overlay;
}

void
dashboard_x11_workspace_refresh(GtkWidget *overlay, XfwScreen *screen, XfwWorkspace *workspace) {
    g_autoptr(GHashTable) existing = g_hash_table_new(g_direct_hash, g_direct_equal);
    g_autoptr(GList) children = gtk_container_get_children(GTK_CONTAINER(overlay));
    for (GList *l = children; l; l = l->next) {
        XfwWindow *window = g_object_get_data(G_OBJECT(l->data), "workspace-window");
        if (window) {
            g_hash_table_insert(existing, window, l->data);
        }
    }
    gint position = 0;
    for (GList *l = xfw_screen_get_windows_stacked(screen); l; l = l->next) {
        XfwWindow *window = l->data;
        gboolean desktop = xfw_window_get_window_type(window) == XFW_WINDOW_TYPE_DESKTOP;
        if ((!desktop && xfw_window_is_skip_pager(window)) || xfw_window_is_minimized(window) ||
            (!xfw_window_is_pinned(window) && xfw_window_get_workspace(window) != workspace)) {
            continue;
        }
        GtkWidget *image = g_hash_table_lookup(existing, window);
        if (image) {
            g_hash_table_remove(existing, window);
        } else {
            image = dashboard_x11_preview_new(window, 1, 1);
            g_object_set_data(G_OBJECT(image), "workspace-window", window);
            gtk_overlay_add_overlay(GTK_OVERLAY(overlay), image);
            gtk_overlay_set_overlay_pass_through(GTK_OVERLAY(overlay), image, TRUE);
            g_signal_connect_object(window, "geometry-changed", G_CALLBACK(gtk_widget_queue_resize), image, G_CONNECT_SWAPPED);
            gtk_widget_show(image);
        }
        gint index;
        gtk_container_child_get(GTK_CONTAINER(overlay), image, "index", &index, NULL);
        if (index != position) {
            gtk_overlay_reorder_overlay(GTK_OVERLAY(overlay), image, position);
        }
        position++;
    }
    GHashTableIter iter;
    gpointer widget;
    g_hash_table_iter_init(&iter, existing);
    while (g_hash_table_iter_next(&iter, NULL, &widget)) {
        gtk_widget_destroy(widget);
    }
}

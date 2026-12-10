/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <gdk/gdkx.h>
#include <libxfce4windowing/xfw-x11.h>

#include "dashboard.h"
#ifdef HAVE_XCOMPOSITE
#include <X11/extensions/Xcomposite.h>
#include <X11/extensions/Xdamage.h>
#include <cairo-xlib.h>

typedef struct {
    GtkWidget *widget;
    XfwWindow *window;
    Damage damage;
    int damage_event;
    gboolean redirected, dirty;
    cairo_surface_t *thumbnail;
    gint width, height, scale;
} X11Preview;

static GdkFilterReturn
damage_event(GdkXEvent *native, GdkEvent *event, gpointer data) {
    X11Preview *preview = data;
    XDamageNotifyEvent *notify = native;
    if (notify->type != preview->damage_event || notify->damage != preview->damage ||
        notify->display != GDK_DISPLAY_XDISPLAY(gtk_widget_get_display(preview->widget))) {
        return GDK_FILTER_CONTINUE;
    }
    preview->dirty = TRUE;
    gtk_widget_queue_draw(preview->widget);
    return GDK_FILTER_REMOVE;
}

/* A reparenting window manager may redirect only the decoration frame. Ask
 * for the client's own backing pixmap while its thumbnail is visible. */
static void
map_preview(GtkWidget *widget, X11Preview *preview) {
    GdkDisplay *display = gtk_widget_get_display(widget);
    Display *xdisplay = GDK_DISPLAY_XDISPLAY(display);
    Window xid = xfw_window_x11_get_xid(preview->window);
    /* Window tiles and workspace miniatures can share the same client redirection. */
    guint users = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(preview->window), "dashboard-redirect-users"));
    if (users == 0) {
        gdk_x11_display_error_trap_push(display);
        XCompositeRedirectWindow(xdisplay, xid, CompositeRedirectAutomatic);
        preview->redirected = gdk_x11_display_error_trap_pop(display) == 0;
    } else {
        preview->redirected = TRUE;
    }
    if (preview->redirected) {
        g_object_set_data(G_OBJECT(preview->window), "dashboard-redirect-users", GUINT_TO_POINTER(users + 1));
    }
    preview->dirty = TRUE;
    int event_base, error_base;
    if (XDamageQueryExtension(xdisplay, &event_base, &error_base)) {
        gdk_x11_display_error_trap_push(display);
        Damage damage = XDamageCreate(xdisplay, xid, XDamageReportNonEmpty);
        if (gdk_x11_display_error_trap_pop(display) == 0 && damage != None) {
            preview->damage = damage;
            preview->damage_event = event_base + XDamageNotify;
            gdk_window_add_filter(NULL, damage_event, preview);
        }
    }
}

static void
unmap_preview(GtkWidget *widget, X11Preview *preview) {
    GdkDisplay *display = gtk_widget_get_display(widget);
    gdk_x11_display_error_trap_push(display);
    if (preview->damage != None) {
        gdk_window_remove_filter(NULL, damage_event, preview);
        XDamageDestroy(GDK_DISPLAY_XDISPLAY(display), preview->damage);
        preview->damage = None;
    }
    if (preview->redirected) {
        guint users = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(preview->window), "dashboard-redirect-users")) - 1;
        g_object_set_data(G_OBJECT(preview->window), "dashboard-redirect-users", GUINT_TO_POINTER(users));
        if (!users) {
            XCompositeUnredirectWindow(GDK_DISPLAY_XDISPLAY(display), xfw_window_x11_get_xid(preview->window), CompositeRedirectAutomatic);
        }
        preview->redirected = FALSE;
    }
    gdk_x11_display_error_trap_pop_ignored(display);
    g_clear_pointer(&preview->thumbnail, cairo_surface_destroy);
}

static gboolean
paint_window(GtkWidget *widget, cairo_t *cr, XfwWindow *window) {
    GdkDisplay *display = gtk_widget_get_display(widget);
    Display *xdisplay = gdk_x11_display_get_xdisplay(display);
    Window xid = xfw_window_x11_get_xid(window);
    XWindowAttributes attr;
    Pixmap pixmap = None;
    gdk_x11_display_error_trap_push(display);
    if (XGetWindowAttributes(xdisplay, xid, &attr) && attr.map_state == IsViewable) {
        pixmap = XCompositeNameWindowPixmap(xdisplay, xid);
    }
    if (gdk_x11_display_error_trap_pop(display) || pixmap == None) {
        return FALSE;
    }

    gdk_x11_display_error_trap_push(display);
    cairo_surface_t *surface = cairo_xlib_surface_create(xdisplay, pixmap, attr.visual, attr.width, attr.height);
    gdouble width = gtk_widget_get_allocated_width(widget);
    gdouble height = gtk_widget_get_allocated_height(widget);
    gdouble scale = MIN(width / attr.width, height / attr.height);
    cairo_save(cr);
    cairo_translate(cr, (width - attr.width * scale) / 2, (height - attr.height * scale) / 2);
    cairo_scale(cr, scale, scale);
    cairo_set_source_surface(cr, surface, 0, 0);
    cairo_paint(cr);
    cairo_restore(cr);
    cairo_surface_destroy(surface);
    XFreePixmap(xdisplay, pixmap);
    return gdk_x11_display_error_trap_pop(display) == 0;
}

static gboolean
draw_preview(GtkWidget *widget, cairo_t *cr, X11Preview *preview) {
    gint width = gtk_widget_get_allocated_width(widget);
    gint height = gtk_widget_get_allocated_height(widget);
    gint scale = gtk_widget_get_scale_factor(widget);
    if (width != preview->width || height != preview->height || scale != preview->scale) {
        g_clear_pointer(&preview->thumbnail, cairo_surface_destroy);
        preview->width = width;
        preview->height = height;
        preview->scale = scale;
        preview->dirty = TRUE;
    }
    if (preview->dirty) {
        preview->dirty = FALSE;
        if (preview->damage != None) {
            /* Rearm before sampling, so damage arriving during the capture is
             * left pending for the next paint. */
            GdkDisplay *display = gtk_widget_get_display(widget);
            gdk_x11_display_error_trap_push(display);
            XDamageSubtract(GDK_DISPLAY_XDISPLAY(display), preview->damage, None, None);
            gdk_x11_display_error_trap_pop_ignored(display);
        }
        if (!preview->thumbnail) {
            preview->thumbnail = gdk_window_create_similar_surface(gtk_widget_get_window(widget), CAIRO_CONTENT_COLOR_ALPHA, width, height);
        }
        cairo_t *snapshot = cairo_create(preview->thumbnail);
        cairo_set_operator(snapshot, CAIRO_OPERATOR_CLEAR);
        cairo_paint(snapshot);
        cairo_set_operator(snapshot, CAIRO_OPERATOR_OVER);
        gboolean captured = paint_window(widget, snapshot, preview->window) && cairo_status(snapshot) == CAIRO_STATUS_SUCCESS;
        cairo_destroy(snapshot);
        if (!captured) {
            g_clear_pointer(&preview->thumbnail, cairo_surface_destroy);
        }
    }
    if (preview->thumbnail) {
        cairo_set_source_surface(cr, preview->thumbnail, 0, 0);
        cairo_paint(cr);
    } else {
        GdkPixbuf *icon = xfw_window_get_icon(preview->window, CLAMP(MIN(width, height), 1, 64), 1);
        if (icon) {
            gdk_cairo_set_source_pixbuf(cr, icon,
                                        (gtk_widget_get_allocated_width(widget) - gdk_pixbuf_get_width(icon)) / 2,
                                        (gtk_widget_get_allocated_height(widget) - gdk_pixbuf_get_height(icon)) / 2);
            cairo_paint(cr);
        }
    }
    return FALSE;
}

static void
window_state_changed(XfwWindow *window, XfwWindowState changed, XfwWindowState state, GtkWidget *widget) {
    if ((changed & XFW_WINDOW_STATE_MINIMIZED) && gtk_widget_get_mapped(widget)) {
        X11Preview *preview = g_object_get_data(G_OBJECT(widget), "x11-preview");
        preview->dirty = TRUE;
        gtk_widget_queue_draw(widget);
    }
}

static void
free_preview(gpointer data) {
    X11Preview *preview = data;
    g_object_unref(preview->window);
    g_clear_pointer(&preview->thumbnail, cairo_surface_destroy);
    g_free(preview);
}
#endif

gboolean
dashboard_x11_can_preview(void) {
#ifdef HAVE_XCOMPOSITE
    int event_base, error_base;
    return gdk_screen_is_composited(gdk_screen_get_default()) &&
           XCompositeQueryExtension(GDK_DISPLAY_XDISPLAY(gdk_display_get_default()), &event_base, &error_base);
#else
    return FALSE;
#endif
}

GtkWidget *
dashboard_x11_preview_new(XfwWindow *window, gint width, gint height) {
#ifdef HAVE_XCOMPOSITE
    GtkWidget *preview = gtk_drawing_area_new();
    gtk_widget_set_size_request(preview, width, height);
    X11Preview *state = g_new0(X11Preview, 1);
    state->widget = preview;
    state->window = g_object_ref(window);
    g_object_set_data_full(G_OBJECT(preview), "x11-preview", state, free_preview);
    g_signal_connect(preview, "map", G_CALLBACK(map_preview), state);
    g_signal_connect(preview, "unmap", G_CALLBACK(unmap_preview), state);
    g_signal_connect(preview, "draw", G_CALLBACK(draw_preview), state);
    g_signal_connect_object(window, "state-changed", G_CALLBACK(window_state_changed), preview, 0);
    return preview;
#else
    return NULL;
#endif
}

/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <gdk/gdkwayland.h>

#include "ext-foreign-toplevel-list-v1.h"
#include "ext-image-capture-source-v1.h"
#include "wayland-frames.h"
#include "wayland-preview.h"

#ifdef HAVE_WORKSPACE_CAPTURE
#include "wayland-workspaces.h"
#endif

struct _DashboardCapture {
#ifdef HAVE_WORKSPACE_CAPTURE
    WorkspaceSources *workspaces;
#endif
    XfwScreen *screen;
    struct wl_registry *registry;
    struct wl_shm *shm;
    struct ext_foreign_toplevel_list_v1 *list;
    struct ext_foreign_toplevel_image_capture_source_manager_v1 *sources;
    struct ext_image_copy_capture_manager_v1 *copier;
    uint32_t shm_id, list_id, sources_id, copier_id;
    GList *toplevels, *previews;
    guint refresh;
};

typedef struct {
    DashboardCapture *capture;
    struct ext_foreign_toplevel_handle_v1 *handle;
    gchar *app_id, *title, *pending_app_id, *pending_title;
} Toplevel;

typedef struct {
    DashboardCapture *capture;
    GtkStack *stack;
    GObject *item;
    gpointer target, identity;
    DashboardFrames *frames;
} Preview;

static void
stop_preview(Preview *preview) {
    if (preview->frames) {
        g_clear_pointer(&preview->frames, dashboard_frames_free);
        dashboard_frames_clear(preview->stack);
    }
    preview->target = NULL;
}

static gboolean
same_window(const Toplevel *top, XfwWindow *window) {
    const gchar *const *ids = xfw_window_get_class_ids(window);
    return top->app_id && *top->app_id && top->title && *top->title && ids &&
           g_strcmp0(top->title, xfw_window_get_name(window)) == 0 && g_strv_contains(ids, top->app_id);
}

static Toplevel *
match_window(Preview *preview) {
    DashboardCapture *capture = preview->capture;
    XfwWindow *window = XFW_WINDOW(preview->item);
    Toplevel *match = NULL;
    /* Xfw's public API does not expose the ext handle or its identifier. Require
     * a one-to-one match in both window lists, including windows without tiles. */
    for (GList *l = capture->toplevels; l; l = l->next) {
        if (same_window(l->data, window)) {
            if (match) {
                return NULL;
            }
            match = l->data;
        }
    }
    if (match) {
        gboolean found = FALSE;
        for (GList *l = xfw_screen_get_windows(capture->screen); l; l = l->next) {
            if (l->data == window) {
                found = TRUE;
            } else if (same_window(match, l->data)) {
                return NULL;
            }
        }
        if (!found) {
            return NULL;
        }
    }
    return match;
}

static gboolean
refresh_previews(gpointer data) {
    DashboardCapture *capture = data;
    capture->refresh = 0;
    for (GList *l = capture->previews; l; l = l->next) {
        Preview *preview = l->data;
        gpointer target = NULL;
        gboolean window = XFW_IS_WINDOW(preview->item);
        if (capture->shm && capture->copier && gtk_widget_get_mapped(GTK_WIDGET(preview->stack))) {
            if (window && capture->list && capture->sources) {
                Toplevel *top = match_window(preview);
                target = top ? top->handle : NULL;
            }
#ifdef HAVE_WORKSPACE_CAPTURE
            if (!window) {
                target = workspace_sources_match(capture->workspaces, XFW_WORKSPACE(preview->item));
            }
#endif
            /* Independently delivered metadata must never reassign an existing tile. */
            if (preview->identity && target != preview->identity) {
                target = NULL;
            }
        }
        if (target == preview->target) {
            if (!target || !dashboard_frames_needs_resize(preview->frames)) {
                continue;
            }
            /* Keep the displayed frame until the sharper first frame arrives.
             * The compositor may own the pending capture buffer during resize. */
            g_clear_pointer(&preview->frames, dashboard_frames_free);
        } else {
            stop_preview(preview);
        }
        if (target) {
            struct ext_image_capture_source_v1 *source;
#ifdef HAVE_WORKSPACE_CAPTURE
            if (!window) {
                source = workspace_sources_create(capture->workspaces, target);
            } else
#endif
            {
                source = ext_foreign_toplevel_image_capture_source_manager_v1_create_source(capture->sources, target);
            }
            struct ext_image_copy_capture_session_v1 *session =
                ext_image_copy_capture_manager_v1_create_session(capture->copier, source, 0);
            ext_image_capture_source_v1_destroy(source);
            preview->target = target;
            preview->identity = target;
            preview->frames = dashboard_frames_new(capture->shm, session, preview->stack);
        }
    }
    return G_SOURCE_REMOVE;
}

void
dashboard_capture_refresh(DashboardCapture *capture) {
    if (capture && !capture->refresh && capture->previews) {
        capture->refresh = g_idle_add(refresh_previews, capture);
    }
}

void
dashboard_capture_forget_handle(DashboardCapture *capture, gpointer handle) {
    for (GList *l = capture->previews; l; l = l->next) {
        Preview *preview = l->data;
        if (preview->target == handle) {
            stop_preview(preview);
        }
        if (preview->identity == handle) {
            preview->identity = NULL;
        }
    }
}

static void
toplevel_closed(void *data, struct ext_foreign_toplevel_handle_v1 *handle) {
    Toplevel *top = data;
    DashboardCapture *capture = top->capture;
    dashboard_capture_forget_handle(capture, handle);
    capture->toplevels = g_list_remove(capture->toplevels, top);
    ext_foreign_toplevel_handle_v1_destroy(handle);
    g_free(top->title);
    g_free(top->app_id);
    g_free(top->pending_title);
    g_free(top->pending_app_id);
    g_free(top);
    dashboard_capture_refresh(capture);
}

static void
toplevel_done(void *data, struct ext_foreign_toplevel_handle_v1 *handle) {
    Toplevel *top = data;
    if (top->pending_app_id) {
        g_free(top->app_id);
        top->app_id = g_steal_pointer(&top->pending_app_id);
    }
    if (top->pending_title) {
        g_free(top->title);
        top->title = g_steal_pointer(&top->pending_title);
    }
    dashboard_capture_refresh(top->capture);
}

static void
toplevel_title(void *data, struct ext_foreign_toplevel_handle_v1 *handle, const char *title) {
    Toplevel *top = data;
    g_free(top->pending_title);
    top->pending_title = g_strdup(title);
}

static void
toplevel_app_id(void *data, struct ext_foreign_toplevel_handle_v1 *handle, const char *id) {
    Toplevel *top = data;
    g_free(top->pending_app_id);
    top->pending_app_id = g_strdup(id);
}

static void
toplevel_identifier(void *data, struct ext_foreign_toplevel_handle_v1 *handle, const char *id) {}

static const struct ext_foreign_toplevel_handle_v1_listener handle_listener = {
    .closed = toplevel_closed, .done = toplevel_done, .title = toplevel_title,
    .app_id = toplevel_app_id, .identifier = toplevel_identifier,
};

static void
list_toplevel(void *data, struct ext_foreign_toplevel_list_v1 *list, struct ext_foreign_toplevel_handle_v1 *handle) {
    DashboardCapture *capture = data;
    Toplevel *top = g_new0(Toplevel, 1);
    top->capture = capture;
    top->handle = handle;
    capture->toplevels = g_list_prepend(capture->toplevels, top);
    ext_foreign_toplevel_handle_v1_add_listener(handle, &handle_listener, top);
}

static void
clear_list(DashboardCapture *capture) {
    while (capture->toplevels) {
        Toplevel *top = capture->toplevels->data;
        toplevel_closed(top, top->handle);
    }
    g_clear_pointer(&capture->list, ext_foreign_toplevel_list_v1_destroy);
}

static void
list_finished(void *data, struct ext_foreign_toplevel_list_v1 *list) {
    DashboardCapture *capture = data;
    capture->list_id = 0;
    clear_list(capture);
}

static const struct ext_foreign_toplevel_list_v1_listener list_listener = {
    .toplevel = list_toplevel, .finished = list_finished,
};

static void
global_added(void *data, struct wl_registry *registry, uint32_t id, const char *name, uint32_t version) {
    DashboardCapture *capture = data;
#ifdef HAVE_WORKSPACE_CAPTURE
    workspace_sources_global(capture->workspaces, registry, id, name);
#endif
    if (g_str_equal(name, wl_shm_interface.name) && !capture->shm) {
        capture->shm_id = id;
        capture->shm = wl_registry_bind(registry, id, &wl_shm_interface, 1);
    } else if (g_str_equal(name, ext_image_copy_capture_manager_v1_interface.name) && !capture->copier) {
        capture->copier_id = id;
        capture->copier = wl_registry_bind(registry, id, &ext_image_copy_capture_manager_v1_interface, 1);
    } else if (g_str_equal(name, ext_foreign_toplevel_image_capture_source_manager_v1_interface.name) && !capture->sources) {
        capture->sources_id = id;
        capture->sources = wl_registry_bind(registry, id, &ext_foreign_toplevel_image_capture_source_manager_v1_interface, 1);
    } else if (g_str_equal(name, ext_foreign_toplevel_list_v1_interface.name)) {
        capture->list_id = id;
    }
    if (capture->list_id && !capture->list && capture->sources && capture->copier && capture->shm) {
        capture->list = wl_registry_bind(registry, capture->list_id, &ext_foreign_toplevel_list_v1_interface, 1);
        ext_foreign_toplevel_list_v1_add_listener(capture->list, &list_listener, capture);
    }
    dashboard_capture_refresh(capture);
}

static void
global_removed(void *data, struct wl_registry *registry, uint32_t id) {
    DashboardCapture *capture = data;
#ifdef HAVE_WORKSPACE_CAPTURE
    workspace_sources_remove(capture->workspaces, id);
#endif
    if (id == capture->shm_id || id == capture->copier_id) {
        for (GList *l = capture->previews; l; l = l->next) {
            stop_preview(l->data);
        }
    }
    if (id == capture->list_id) {
        capture->list_id = 0;
    } else if (id == capture->shm_id) {
        capture->shm_id = 0;
        g_clear_pointer(&capture->shm, wl_shm_destroy);
    } else if (id == capture->copier_id) {
        capture->copier_id = 0;
        g_clear_pointer(&capture->copier, ext_image_copy_capture_manager_v1_destroy);
    } else if (id == capture->sources_id) {
        capture->sources_id = 0;
        g_clear_pointer(&capture->sources, ext_foreign_toplevel_image_capture_source_manager_v1_destroy);
    } else {
        return;
    }
    clear_list(capture);
}

static const struct wl_registry_listener registry_listener = {
    .global = global_added, .global_remove = global_removed,
};

DashboardCapture *
dashboard_capture_new(GdkDisplay *display, XfwScreen *screen) {
    if (!GDK_IS_WAYLAND_DISPLAY(display)) {
        return NULL;
    }
    DashboardCapture *capture = g_rc_box_new0(DashboardCapture);
    capture->screen = g_object_ref(screen);
#ifdef HAVE_WORKSPACE_CAPTURE
    capture->workspaces = workspace_sources_new(capture);
#endif
    capture->registry = wl_display_get_registry(gdk_wayland_display_get_wl_display(display));
    wl_registry_add_listener(capture->registry, &registry_listener, capture);
    return capture;
}

static void
free_capture(gpointer data) {
    DashboardCapture *capture = data;
    g_clear_handle_id(&capture->refresh, g_source_remove);
    clear_list(capture);
    g_clear_pointer(&capture->shm, wl_shm_destroy);
    g_clear_pointer(&capture->copier, ext_image_copy_capture_manager_v1_destroy);
    g_clear_pointer(&capture->sources, ext_foreign_toplevel_image_capture_source_manager_v1_destroy);
#ifdef HAVE_WORKSPACE_CAPTURE
    workspace_sources_free(capture->workspaces);
#endif
    wl_registry_destroy(capture->registry);
    g_object_unref(capture->screen);
}

void
dashboard_capture_unref(DashboardCapture *capture) {
    g_rc_box_release_full(capture, free_capture);
}

static void
destroy_preview(GtkWidget *widget, Preview *preview) {
    g_signal_handlers_disconnect_by_data(widget, preview);
    g_clear_pointer(&preview->frames, dashboard_frames_free);
    preview->capture->previews = g_list_remove(preview->capture->previews, preview);
    g_object_unref(preview->item);
    dashboard_capture_unref(preview->capture);
    g_free(preview);
}

static void
preview_mapped(GtkWidget *widget, Preview *preview) {
    dashboard_capture_refresh(preview->capture);
}

static void
preview_allocated(GtkWidget *widget, GtkAllocation *area, Preview *preview) {
    if (preview->frames && dashboard_frames_needs_resize(preview->frames)) {
        dashboard_capture_refresh(preview->capture);
    }
}

GtkWidget *
dashboard_capture_preview(DashboardCapture *capture, GObject *item, GtkWidget *fallback, GtkWidget *frame) {
    Preview *preview = g_new0(Preview, 1);
    preview->capture = g_rc_box_acquire(capture);
    preview->item = g_object_ref(item);
    GtkWidget *stack = gtk_stack_new();
    preview->stack = GTK_STACK(stack);
    gtk_stack_set_homogeneous(preview->stack, FALSE);
    gtk_stack_add_named(preview->stack, fallback, "icon");
    gtk_widget_set_halign(frame, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(frame, GTK_ALIGN_CENTER);
    g_signal_connect(frame, "draw", G_CALLBACK(dashboard_frames_draw), NULL);
    gtk_stack_add_named(preview->stack, frame, "frame");
    capture->previews = g_list_prepend(capture->previews, preview);
    g_signal_connect(stack, "map", G_CALLBACK(preview_mapped), preview);
    g_signal_connect(stack, "size-allocate", G_CALLBACK(preview_allocated), preview);
    g_signal_connect_swapped(stack, "unmap", G_CALLBACK(stop_preview), preview);
    g_signal_connect(stack, "destroy", G_CALLBACK(destroy_preview), preview);
    return stack;
}

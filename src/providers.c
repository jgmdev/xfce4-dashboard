/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <gio/gdesktopappinfo.h>

#include "providers.h"

#define SEARCH_INTERFACE "org.gnome.Shell.SearchProvider2"

typedef struct {
    gchar *bus, *path;
    gchar **terms;
    GIcon *icon;
    GWeakRef results, owner;
    GCancellable *cancel;
} Request;

static Request *
request_copy(const Request *request) {
    Request *copy = g_new0(Request, 1);
    copy->bus = g_strdup(request->bus);
    copy->path = g_strdup(request->path);
    copy->terms = g_strdupv(request->terms);
    g_set_object(&copy->icon, request->icon);
    return copy;
}

static void
request_free(gpointer data) {
    Request *request = data;
    g_free(request->bus);
    g_free(request->path);
    g_strfreev(request->terms);
    g_clear_object(&request->icon);
    g_clear_object(&request->cancel);
    g_weak_ref_clear(&request->owner);
    g_weak_ref_clear(&request->results);
    g_free(request);
}

static void
activate_finished(GObject *connection, GAsyncResult *result, gpointer data) {
    g_autoptr(GError) error = NULL;
    g_autoptr(GVariant) reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(connection), result, &error);
    GtkWidget *button = data;
    if (reply) {
        Request *request = g_object_get_data(G_OBJECT(button), "provider");
        g_autoptr(GObject) owner = g_weak_ref_get(&request->owner);
        if (owner) {
            dashboard_window_dismiss(DASHBOARD_WINDOW(owner));
        }
    } else {
        g_warning("Could not activate search result: %s", error->message);
    }
    g_object_unref(button);
}

static void
result_clicked(GtkButton *button, gpointer data) {
    Request *request = data;
    GApplication *app = g_application_get_default();
    const gchar *id = g_object_get_data(G_OBJECT(button), "result-id");
    g_dbus_connection_call(g_application_get_dbus_connection(app), request->bus, request->path,
                           SEARCH_INTERFACE, "ActivateResult", g_variant_new("(s^asu)", id, request->terms, gtk_get_current_event_time()),
                           G_VARIANT_TYPE_UNIT, G_DBUS_CALL_FLAGS_NONE, 5000, NULL, activate_finished, g_object_ref(button));
}

static void
metadata_ready(GObject *connection, GAsyncResult *result, gpointer data) {
    Request *request = data;
    g_autoptr(GVariant) reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(connection), result, NULL);
    g_autoptr(GtkWidget) results = g_weak_ref_get(&request->results);
    g_autoptr(GObject) owner = g_weak_ref_get(&request->owner);
    if (reply && results && owner && !g_cancellable_is_cancelled(request->cancel)) {
        g_autoptr(GVariant) array = g_variant_get_child_value(reply, 0);
        GVariantIter iter;
        g_variant_iter_init(&iter, array);
        GVariant *meta;
        while ((meta = g_variant_iter_next_value(&iter))) {
            const gchar *name, *id;
            if (g_variant_lookup(meta, "name", "&s", &name) && g_variant_lookup(meta, "id", "&s", &id)) {
                GtkWidget *button = gtk_button_new_with_label(name);
                gtk_label_set_ellipsize(GTK_LABEL(gtk_bin_get_child(GTK_BIN(button))), PANGO_ELLIPSIZE_END);
                gtk_label_set_max_width_chars(GTK_LABEL(gtk_bin_get_child(GTK_BIN(button))), 22);
                g_autoptr(GVariant) value = g_variant_lookup_value(meta, "icon", NULL);
                g_autoptr(GIcon) icon = value ? g_icon_deserialize(value) : NULL;
                if (icon || request->icon) {
                    gtk_button_set_image(GTK_BUTTON(button), gtk_image_new_from_gicon(icon ? icon : request->icon, GTK_ICON_SIZE_BUTTON));
                    gtk_button_set_always_show_image(GTK_BUTTON(button), TRUE);
                }
                const gchar *description = NULL;
                if (g_variant_lookup(meta, "description", "&s", &description)) {
                    gtk_widget_set_tooltip_text(button, description);
                }
                Request *action = request_copy(request);
                g_weak_ref_init(&action->owner, owner);
                g_weak_ref_init(&action->results, NULL);
                g_object_set_data_full(G_OBJECT(button), "provider", action, request_free);
                g_object_set_data_full(G_OBJECT(button), "result-id", g_strdup(id), g_free);
                g_signal_connect(button, "clicked", G_CALLBACK(result_clicked), action);
                dashboard_add_result(results, button);
            }
            g_variant_unref(meta);
        }
    }
    request_free(request);
}

static void
results_ready(GObject *connection, GAsyncResult *result, gpointer data) {
    Request *request = data;
    g_autoptr(GVariant) reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(connection), result, NULL);
    if (reply && !g_cancellable_is_cancelled(request->cancel)) {
        g_autoptr(GVariant) ids = g_variant_get_child_value(reply, 0);
        if (g_variant_n_children(ids) > 0) {
            g_dbus_connection_call(G_DBUS_CONNECTION(connection), request->bus, request->path,
                                   SEARCH_INTERFACE, "GetResultMetas", g_variant_new("(@as)", g_variant_ref(ids)),
                                   G_VARIANT_TYPE("(aa{sv})"), G_DBUS_CALL_FLAGS_NONE, 5000, request->cancel, metadata_ready, request);
            return;
        }
    }
    request_free(request);
}

void
dashboard_providers_search(GtkWidget *results, const gchar *query, GCancellable *cancel,
                           DashboardWindow *dashboard) {
    g_auto(GStrv) terms = g_strsplit_set(query, " \t", -1);
    g_autoptr(GDir) dir = g_dir_open(SEARCH_PROVIDER_DIR, 0, NULL);
    GDBusConnection *connection = g_application_get_dbus_connection(g_application_get_default());
    if (!dir || !connection) {
        return;
    }

    const gchar *file;
    while ((file = g_dir_read_name(dir))) {
        if (!g_str_has_suffix(file, ".ini")) {
            continue;
        }
        g_autofree gchar *path = g_build_filename(SEARCH_PROVIDER_DIR, file, NULL);
        g_autoptr(GKeyFile) key = g_key_file_new();
        const gchar *group = "Shell Search Provider";
        if (!g_key_file_load_from_file(key, path, G_KEY_FILE_NONE, NULL) ||
            g_key_file_get_integer(key, group, "Version", NULL) != 2) {
            continue;
        }
        g_autofree gchar *bus = g_key_file_get_string(key, group, "BusName", NULL);
        g_autofree gchar *object = g_key_file_get_string(key, group, "ObjectPath", NULL);
        if (!bus || !g_dbus_is_name(bus) || !object || !g_variant_is_object_path(object)) {
            continue;
        }
        g_autofree gchar *desktop = g_key_file_get_string(key, group, "DesktopId", NULL);
        g_autoptr(GDesktopAppInfo) app = desktop ? g_desktop_app_info_new(desktop) : NULL;
        Request *request = g_new0(Request, 1);
        request->bus = g_steal_pointer(&bus);
        request->path = g_steal_pointer(&object);
        request->terms = g_strdupv(terms);
        if (app) {
            g_set_object(&request->icon, g_app_info_get_icon(G_APP_INFO(app)));
        }
        g_weak_ref_init(&request->owner, dashboard);
        g_weak_ref_init(&request->results, results);
        request->cancel = g_object_ref(cancel);
        g_dbus_connection_call(connection, request->bus, request->path, SEARCH_INTERFACE,
                               "GetInitialResultSet", g_variant_new("(^as)", terms), G_VARIANT_TYPE("(as)"),
                               G_DBUS_CALL_FLAGS_NONE, 5000, cancel, results_ready, request);
    }
}

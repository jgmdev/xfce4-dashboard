/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <glib/gi18n-lib.h>
#include <libxfce4ui/libxfce4ui.h>
#include <libxfce4util/libxfce4util.h>
#include <xfconf/xfconf.h>

#include "settings.h"

static void
show_settings(GtkApplication *app, gpointer user_data) {
    GtkWidget *dialog = xfce_titled_dialog_new_with_mixed_buttons(
        _("Dashboard Settings"), NULL, 0, "window-close-symbolic", _("_Close"), GTK_RESPONSE_CLOSE, NULL);
    gtk_window_set_application(GTK_WINDOW(dialog), app);
    gtk_window_set_icon_name(GTK_WINDOW(dialog), "org.xfce.dashboard");
    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scroll), TRUE);
    gtk_container_add(GTK_CONTAINER(scroll), dashboard_settings_content());
    gtk_box_pack_start(GTK_BOX(gtk_dialog_get_content_area(GTK_DIALOG(dialog))), scroll, TRUE, TRUE, 0);
    g_signal_connect(dialog, "response", G_CALLBACK(gtk_widget_destroy), NULL);
    gtk_widget_show_all(dialog);
}

int
main(int argc, char **argv) {
    gboolean version = FALSE;
    GOptionEntry options[] = {
        { "version", 'v', 0, G_OPTION_ARG_NONE, &version, N_("Show version"), NULL },
        { NULL }
    };
    xfce_textdomain(GETTEXT_PACKAGE, PACKAGE_LOCALE_DIR, "UTF-8");
    g_autoptr(GError) error = NULL;
    g_autoptr(GOptionContext) context = g_option_context_new(NULL);
    g_option_context_add_main_entries(context, options, GETTEXT_PACKAGE);
    g_option_context_add_group(context, gtk_get_option_group(FALSE));
    if (!g_option_context_parse(context, &argc, &argv, &error)) {
        g_printerr("%s\n", error->message);
        return 1;
    }
    if (version) {
        g_print("%s\n", PACKAGE_STRING);
        return 0;
    }
    if (!gtk_init_check(&argc, &argv)) {
        g_printerr("%s\n", _("Cannot open display"));
        return 1;
    }
    if (!xfconf_init(&error)) {
        g_printerr("%s\n", error->message);
        return 1;
    }
    g_autoptr(GtkApplication) app = gtk_application_new("org.xfce.dashboard-settings", G_APPLICATION_NON_UNIQUE);
    g_signal_connect(app, "activate", G_CALLBACK(show_settings), NULL);
    int status = g_application_run(G_APPLICATION(app), 0, NULL);
    xfconf_shutdown();
    return status;
}

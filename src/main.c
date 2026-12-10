/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <glib/gi18n-lib.h>
#include <libxfce4util/libxfce4util.h>

#include "dashboard.h"
#ifdef HAVE_GTK_WAYLAND
#include <gtk-layer-shell.h>
#endif

typedef struct {
    DashboardWindow *window;
    gboolean daemon;
} Session;

static const GOptionEntry options[] = {
    { "daemonize", 'd', 0, G_OPTION_ARG_NONE, NULL, N_("Start in the background"), NULL },
    { "quit", 'q', 0, G_OPTION_ARG_NONE, NULL, N_("Quit running instance"), NULL },
    { "restart", 'r', 0, G_OPTION_ARG_NONE, NULL, N_("Restart running instance"), NULL },
    { "toggle", 't', 0, G_OPTION_ARG_NONE, NULL, N_("Toggle dashboard visibility"), NULL },
    { "from-panel", 0, G_OPTION_FLAG_HIDDEN, G_OPTION_ARG_NONE, NULL, NULL, NULL },
    { "view", 0, 0, G_OPTION_ARG_STRING, NULL, N_("View to show"), "ID" },
    { "version", 'v', 0, G_OPTION_ARG_NONE, NULL, N_("Show version"), NULL },
    { NULL }
};

static void
ensure_window(GtkApplication *app, Session *session) {
    if (!session->window) {
        session->window = dashboard_window_new(app, session->daemon);
        g_object_add_weak_pointer(G_OBJECT(session->window), (gpointer *)&session->window);
    }
}

static void
show_dashboard(GtkApplication *app, Session *session, const gchar *view, gboolean from_panel) {
    ensure_window(app, session);
    dashboard_window_present(session->window, view, from_panel);
}

static void
startup(GApplication *app, gpointer data) {
    g_autoptr(GError) error = NULL;
    if (!xfconf_init(&error)) {
        g_error(_("Could not initialize Xfconf: %s"), error->message);
    }
}

static void
activate(GtkApplication *app, Session *session) {
    show_dashboard(app, session, NULL, FALSE);
}

static gint
command_line(GtkApplication *app, GApplicationCommandLine *command, Session *session) {
    GVariantDict *args = g_application_command_line_get_options_dict(command);
    const gchar *view = NULL;
    g_variant_dict_lookup(args, "view", "&s", &view);
    if (g_variant_dict_contains(args, "quit")) {
        g_application_quit(G_APPLICATION(app));
        return 0;
    }

    if (g_variant_dict_contains(args, "daemonize") && !session->window && !session->daemon) {
        session->daemon = TRUE;
        ensure_window(app, session);
        return 0;
    }
    if (g_variant_dict_contains(args, "toggle") && session->window && dashboard_window_is_presented(session->window)) {
        dashboard_window_dismiss(session->window);
        return 0;
    }
    show_dashboard(app, session, view, g_variant_dict_contains(args, "from-panel"));
    return 0;
}

static gint
local_options(GApplication *app, GVariantDict *args, gpointer data) {
    if (g_variant_dict_contains(args, "restart")) {
        g_application_set_flags(app, g_application_get_flags(app) | G_APPLICATION_REPLACE);
    }
    if (!g_variant_dict_contains(args, "version")) {
        return -1;
    }
    g_print("%s\n", PACKAGE_STRING);
    return 0;
}

static void
quit_action(GSimpleAction *action, GVariant *parameter, gpointer app) {
    g_application_quit(G_APPLICATION(app));
}

int
main(int argc, char **argv) {
    xfce_textdomain(GETTEXT_PACKAGE, PACKAGE_LOCALE_DIR, "UTF-8");
    const gchar *backend = g_getenv("DASHBOARD_BACKEND");
#if defined(HAVE_GTK_WAYLAND) && defined(HAVE_GTK_X11)
    if (g_strcmp0(backend, "x11") == 0 || g_strcmp0(backend, "wayland") == 0) {
        gdk_set_allowed_backends(backend);
    }
#else
#ifdef HAVE_GTK_WAYLAND
    const gchar *supported = "wayland";
#else
    const gchar *supported = "x11";
#endif
    if (backend && g_strcmp0(backend, "gdk") != 0 && g_strcmp0(backend, supported) != 0) {
        g_printerr(_("This build supports the %s backend.\n"), supported);
        return 1;
    }
    gdk_set_allowed_backends(supported);
#endif
    GApplicationFlags flags = G_APPLICATION_HANDLES_COMMAND_LINE | G_APPLICATION_ALLOW_REPLACEMENT;
    if (g_getenv("DASHBOARD_FORCE_NEW_INSTANCE")) {
        flags |= G_APPLICATION_NON_UNIQUE;
    }
    g_autoptr(GtkApplication) app = gtk_application_new("org.xfce.dashboard", flags);
    g_object_set(app, "register-session", TRUE, NULL);
    Session session = { 0 };
    g_application_add_main_option_entries(G_APPLICATION(app), options);
    g_signal_connect(app, "handle-local-options", G_CALLBACK(local_options), NULL);
    g_signal_connect(app, "startup", G_CALLBACK(startup), NULL);
    g_signal_connect(app, "activate", G_CALLBACK(activate), &session);
    g_signal_connect(app, "command-line", G_CALLBACK(command_line), &session);
    g_autoptr(GSimpleAction) quit = g_simple_action_new("Quit", NULL);
    g_signal_connect(quit, "activate", G_CALLBACK(quit_action), app);
    g_action_map_add_action(G_ACTION_MAP(app), G_ACTION(quit));
    return g_application_run(G_APPLICATION(app), argc, argv);
}

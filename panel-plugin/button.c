/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <glib/gi18n-lib.h>
#include <libxfce4panel/libxfce4panel.h>
#include <libxfce4ui/libxfce4ui.h>
#include <xfconf/xfconf.h>

#define DASHBOARD_ICON "org.xfce.dashboard"

typedef struct {
    XfcePanelPlugin *plugin;
    XfconfChannel *channel;
    GtkWidget *box, *image, *label, *dialog;
} PanelButton;

typedef struct {
    const gchar *id;
    const gchar *label;
} Choice;

static const Choice appearances[] = {
    { "icon", N_("Icon only") },
    { "label", N_("Label only") },
    { "both", N_("Icon and label") },
    { NULL, NULL }
};

static const Choice views[] = {
    { "default", N_("Dashboard default") },
    { "windows", N_("Windows") },
    { "applications", N_("Applications") },
    { "recent", N_("Recent files") },
    { "clock", N_("Clock") },
    { NULL, NULL }
};

static const gchar *
read_choice(PanelButton *panel, const gchar *property, const Choice *choices) {
    g_autofree gchar *value = panel->channel ? xfconf_channel_get_string(panel->channel, property, NULL) : NULL;
    for (const Choice *choice = choices; choice->id; choice++) {
        if (g_strcmp0(value, choice->id) == 0) {
            return choice->id;
        }
    }
    return choices[0].id;
}

static void
launch(GtkWidget *source, gchar **argv, gboolean startup_notify) {
    g_autoptr(GError) error = NULL;
    if (!xfce_spawn(gtk_widget_get_screen(source), NULL, argv, NULL, 0, startup_notify,
                    gtk_get_current_event_time(), DASHBOARD_ICON, FALSE, &error)) {
        xfce_dialog_show_error(NULL, error, "%s", _("The operation could not be completed."));
    }
}

static void
toggle_dashboard(GtkButton *button, PanelButton *panel) {
    const gchar *view = read_choice(panel, "/opening-view", views);
    gchar *argv[] = { BINDIR "/xfce4-dashboard", "--toggle", "--from-panel", NULL, NULL, NULL };
    if (!g_str_equal(view, "default")) {
        argv[3] = "--view";
        argv[4] = (gchar *)view;
    }
    launch(GTK_WIDGET(button), argv, FALSE);
}

static void
open_settings(GtkMenuItem *item, gpointer data) {
    gchar *argv[] = { BINDIR "/xfce4-dashboard-settings", NULL };
    launch(GTK_WIDGET(item), argv, TRUE);
}

static void
update_layout(PanelButton *panel) {
    const gchar *appearance = read_choice(panel, "/appearance", appearances);
    gboolean icon_only = g_str_equal(appearance, "icon");
    XfcePanelPluginMode mode = xfce_panel_plugin_get_mode(panel->plugin);
    gint size = xfce_panel_plugin_get_size(panel->plugin) / xfce_panel_plugin_get_nrows(panel->plugin);

    gtk_orientable_set_orientation(GTK_ORIENTABLE(panel->box), mode == XFCE_PANEL_PLUGIN_MODE_HORIZONTAL
                                   ? GTK_ORIENTATION_HORIZONTAL : GTK_ORIENTATION_VERTICAL);
    gtk_label_set_angle(GTK_LABEL(panel->label), mode == XFCE_PANEL_PLUGIN_MODE_VERTICAL ? 270 : 0);
    gtk_widget_set_visible(panel->image, !g_str_equal(appearance, "label"));
    gtk_widget_set_visible(panel->label, !icon_only);
    gtk_image_set_pixel_size(GTK_IMAGE(panel->image), xfce_panel_plugin_get_icon_size(panel->plugin));
    xfce_panel_plugin_set_small(panel->plugin, mode != XFCE_PANEL_PLUGIN_MODE_DESKBAR || icon_only);
    gtk_widget_set_size_request(GTK_WIDGET(panel->plugin), icon_only ? size : -1, icon_only ? size : -1);
}

static gboolean
size_changed(XfcePanelPlugin *plugin, gint size, PanelButton *panel) {
    update_layout(panel);
    return TRUE;
}

static void
update_label(PanelButton *panel) {
    g_autofree gchar *text = panel->channel ? xfconf_channel_get_string(panel->channel, "/label-text", NULL) : NULL;
    gtk_label_set_text(GTK_LABEL(panel->label), text && *text ? text : _("Dashboard"));
}

static void
save_choice(GtkComboBox *combo, XfconfChannel *channel) {
    const gchar *id = gtk_combo_box_get_active_id(combo);
    if (id) {
        xfconf_channel_set_string(channel, g_object_get_data(G_OBJECT(combo), "property"), id);
    }
}

static void
sync_choice(XfconfChannel *channel, const gchar *property, const GValue *value, GtkComboBox *combo) {
    g_signal_handlers_block_by_func(combo, save_choice, channel);
    const gchar *id = value && G_VALUE_HOLDS_STRING(value) ? g_value_get_string(value) : NULL;
    if (!id || !gtk_combo_box_set_active_id(combo, id)) {
        gtk_combo_box_set_active(combo, 0);
    }
    g_signal_handlers_unblock_by_func(combo, save_choice, channel);
}

static void
add_field(GtkGrid *grid, gint row, const gchar *title, GtkWidget *widget) {
    GtkWidget *label = gtk_label_new(title);
    gtk_label_set_mnemonic_widget(GTK_LABEL(label), widget);
    gtk_widget_set_halign(label, GTK_ALIGN_START);
    gtk_grid_attach(grid, label, 0, row, 1, 1);
    gtk_grid_attach(grid, widget, 1, row, 1, 1);
}

static void
add_choice(GtkGrid *grid, gint row, PanelButton *panel, const gchar *title,
           const gchar *property, const Choice *choices) {
    GtkWidget *combo = gtk_combo_box_text_new();
    for (const Choice *choice = choices; choice->id; choice++) {
        gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(combo), choice->id, _(choice->label));
    }
    gtk_combo_box_set_active_id(GTK_COMBO_BOX(combo), read_choice(panel, property, choices));
    add_field(grid, row, title, combo);

    g_object_set_data(G_OBJECT(combo), "property", (gpointer)property);
    g_signal_connect_object(combo, "changed", G_CALLBACK(save_choice), panel->channel, 0);
    g_autofree gchar *signal = g_strconcat("property-changed::", property, NULL);
    g_signal_connect_object(panel->channel, signal, G_CALLBACK(sync_choice), combo, 0);
}

static void
configure(XfcePanelPlugin *plugin, PanelButton *panel) {
    if (panel->dialog) {
        gtk_window_present(GTK_WINDOW(panel->dialog));
        return;
    }
    GtkWidget *dialog = xfce_titled_dialog_new();
    panel->dialog = dialog;
    xfce_panel_plugin_take_window(plugin, GTK_WINDOW(dialog));
    gtk_window_set_title(GTK_WINDOW(dialog), _("Dashboard"));
    gtk_window_set_icon_name(GTK_WINDOW(dialog), DASHBOARD_ICON);
    gtk_dialog_add_button(GTK_DIALOG(dialog), _("_Close"), GTK_RESPONSE_CLOSE);
    GtkWidget *grid = gtk_grid_new();
    gtk_container_set_border_width(GTK_CONTAINER(grid), 12);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
    gtk_grid_set_row_spacing(GTK_GRID(grid), 8);
    add_choice(GTK_GRID(grid), 0, panel, _("Opening view"), "/opening-view", views);
    add_choice(GTK_GRID(grid), 1, panel, _("Appearance"), "/appearance", appearances);
    GtkWidget *entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(entry), _("Dashboard"));
    add_field(GTK_GRID(grid), 2, _("Label text"), entry);
    xfconf_g_property_bind(panel->channel, "/label-text", G_TYPE_STRING, entry, "text");
    gtk_container_add(GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(dialog))), grid);
    g_signal_connect(dialog, "response", G_CALLBACK(gtk_widget_destroy), NULL);
    g_signal_connect(dialog, "destroy", G_CALLBACK(gtk_widget_destroyed), &panel->dialog);
    gtk_widget_show_all(dialog);
}

static void
free_panel(gpointer data) {
    PanelButton *panel = data;
    if (panel->channel) {
        g_signal_handlers_disconnect_by_data(panel->channel, panel);
        g_object_unref(panel->channel);
        xfconf_shutdown();
    }
    g_free(panel);
}

static void
construct(XfcePanelPlugin *plugin) {
    bindtextdomain(GETTEXT_PACKAGE, PACKAGE_LOCALE_DIR);
    bind_textdomain_codeset(GETTEXT_PACKAGE, "UTF-8");

    PanelButton *panel = g_new0(PanelButton, 1);
    panel->plugin = plugin;
    g_object_set_data_full(G_OBJECT(plugin), "dashboard-button", panel, free_panel);
    g_autoptr(GError) error = NULL;
    if (xfconf_init(&error)) {
        panel->channel = xfconf_channel_new_with_property_base("xfce4-panel", xfce_panel_plugin_get_property_base(plugin));
        xfce_panel_plugin_menu_show_configure(plugin);
        g_signal_connect(plugin, "configure-plugin", G_CALLBACK(configure), panel);
        g_signal_connect_swapped(panel->channel, "property-changed::/appearance", G_CALLBACK(update_layout), panel);
    } else {
        g_warning("%s", error->message);
    }

    GtkWidget *button = xfce_panel_create_button();
    panel->box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    panel->image = gtk_image_new_from_icon_name(DASHBOARD_ICON, GTK_ICON_SIZE_BUTTON);
    panel->label = gtk_label_new(NULL);
    if (panel->channel) {
        g_signal_connect_swapped(panel->channel, "property-changed::/label-text", G_CALLBACK(update_label), panel);
    }
    update_label(panel);
    gtk_box_pack_start(GTK_BOX(panel->box), panel->image, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(panel->box), panel->label, TRUE, TRUE, 0);
    gtk_container_add(GTK_CONTAINER(button), panel->box);
    gtk_container_add(GTK_CONTAINER(plugin), button);
    g_object_bind_property(panel->label, "label", gtk_widget_get_accessible(button), "accessible-name", G_BINDING_SYNC_CREATE);
    xfce_panel_plugin_add_action_widget(plugin, button);
    g_signal_connect(button, "clicked", G_CALLBACK(toggle_dashboard), panel);
    g_signal_connect(plugin, "size-changed", G_CALLBACK(size_changed), panel);
    g_signal_connect_swapped(plugin, "mode-changed", G_CALLBACK(update_layout), panel);
    gtk_widget_show_all(button);
    update_layout(panel);

    GtkWidget *settings = gtk_menu_item_new_with_label(_("Dashboard Settings"));
    g_signal_connect(settings, "activate", G_CALLBACK(open_settings), NULL);
    xfce_panel_plugin_menu_insert_item(plugin, GTK_MENU_ITEM(settings));
    gtk_widget_show(settings);
}

XFCE_PANEL_PLUGIN_REGISTER(construct)

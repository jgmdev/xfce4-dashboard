/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <glib/gi18n-lib.h>
#include <xfconf/xfconf.h>

#include "defaults.h"
#include "settings.h"

static void
save_adjustment(GtkAdjustment *adjustment, XfconfChannel *channel) {
    const gchar *key = g_object_get_data(G_OBJECT(adjustment), "xfconf-key");
    xfconf_channel_set_uint(channel, key, (guint)(gtk_adjustment_get_value(adjustment) + 0.5));
}

static void
load_adjustment(XfconfChannel *channel, const gchar *key, const GValue *value, GtkAdjustment *adjustment) {
    guint fallback = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(adjustment), "xfconf-default"));
    g_signal_handlers_block_by_func(adjustment, save_adjustment, channel);
    gtk_adjustment_set_value(adjustment, xfconf_channel_get_uint(channel, key, fallback));
    g_signal_handlers_unblock_by_func(adjustment, save_adjustment, channel);
}

/* Xfconf's generic binding resets to GtkAdjustment:value's default of zero.
 * A removed setting should restore the same default the dashboard uses. */
static void
bind_adjustment(XfconfChannel *channel, const gchar *key, guint fallback, GtkAdjustment *adjustment) {
    g_object_set_data(G_OBJECT(adjustment), "xfconf-key", (gpointer)key);
    g_object_set_data(G_OBJECT(adjustment), "xfconf-default", GUINT_TO_POINTER(fallback));
    g_autofree gchar *signal = g_strconcat("property-changed::", key, NULL);
    g_signal_connect_object(channel, signal, G_CALLBACK(load_adjustment), adjustment, 0);
    g_signal_connect_object(adjustment, "value-changed", G_CALLBACK(save_adjustment), channel, 0);
    load_adjustment(channel, key, NULL, adjustment);
}

static void
save_switch(GtkToggleButton *button, XfconfChannel *channel) {
    const gchar *key = g_object_get_data(G_OBJECT(button), "xfconf-key");
    xfconf_channel_set_bool(channel, key, gtk_toggle_button_get_active(button));
}

static void
load_switch(XfconfChannel *channel, const gchar *key, const GValue *value, GtkToggleButton *button) {
    gboolean fallback = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "xfconf-default"));
    g_signal_handlers_block_by_func(button, save_switch, channel);
    gtk_toggle_button_set_active(button, xfconf_channel_get_bool(channel, key, fallback));
    g_signal_handlers_unblock_by_func(button, save_switch, channel);
}

static GtkWidget *
add_switch(GtkBox *box, XfconfChannel *channel, const gchar *key, const gchar *label, gboolean initial) {
    GtkWidget *button = gtk_check_button_new_with_mnemonic(label);
    g_object_set_data(G_OBJECT(button), "xfconf-key", (gpointer)key);
    g_object_set_data(G_OBJECT(button), "xfconf-default", GINT_TO_POINTER(initial));
    g_autofree gchar *signal = g_strconcat("property-changed::", key, NULL);
    g_signal_connect_object(channel, signal, G_CALLBACK(load_switch), button, 0);
    g_signal_connect_object(button, "toggled", G_CALLBACK(save_switch), channel, 0);
    load_switch(channel, key, NULL, GTK_TOGGLE_BUTTON(button));
    gtk_box_pack_start(box, button, FALSE, FALSE, 0);
    return button;
}

static void
plugin_set(GtkToggleButton *button, XfconfChannel *channel) {
    const gchar *id = g_object_get_data(G_OBJECT(button), "plugin");
    g_auto(GStrv) plugins = xfconf_channel_get_string_list(channel, "/enabled-plugins");
    gboolean active = gtk_toggle_button_get_active(button);
    gboolean stored = plugins && g_strv_contains((const gchar *const *)plugins, id);
    if (active == stored) {
        return;
    }
    g_autoptr(GPtrArray) result = g_ptr_array_new();
    for (guint i = 0; plugins && plugins[i]; i++) {
        if (!g_str_equal(plugins[i], id)) {
            g_ptr_array_add(result, plugins[i]);
        }
    }
    if (active) {
        g_ptr_array_add(result, (gpointer)id);
    }
    if (result->len == 0) {
        /* The string-list setter requires at least one entry. */
        xfconf_channel_set_arrayv(channel, "/enabled-plugins", result);
        return;
    }
    g_ptr_array_add(result, NULL);
    xfconf_channel_set_string_list(channel, "/enabled-plugins", (const gchar *const *)result->pdata);
}

static void
plugin_sync(XfconfChannel *channel, const gchar *key, const GValue *value, GtkToggleButton *button) {
    const gchar *id = g_object_get_data(G_OBJECT(button), "plugin");
    g_auto(GStrv) plugins = xfconf_channel_get_string_list(channel, "/enabled-plugins");
    gtk_toggle_button_set_active(button, plugins && g_strv_contains((const gchar *const *)plugins, id));
}

static GtkWidget *
add_plugin(GtkBox *box, XfconfChannel *channel, const gchar *id, const gchar *label) {
    GtkWidget *button = gtk_check_button_new_with_label(label);
    g_object_set_data(G_OBJECT(button), "plugin", (gpointer)id);
    plugin_sync(channel, NULL, NULL, GTK_TOGGLE_BUTTON(button));
    g_signal_connect(button, "toggled", G_CALLBACK(plugin_set), channel);
    g_signal_connect_object(channel, "property-changed::/enabled-plugins", G_CALLBACK(plugin_sync), button, 0);
    gtk_box_pack_start(box, button, FALSE, FALSE, 0);
    return button;
}

static void
save_corner_position(GtkComboBox *combo, XfconfChannel *channel) {
    const gchar *position = gtk_combo_box_get_active_id(combo);
    if (position) {
        xfconf_channel_set_string(channel, HOT_CORNER_POSITION_KEY, position);
    }
}

static void
load_corner_position(XfconfChannel *channel, const gchar *key, const GValue *value, GtkComboBox *combo) {
    g_autofree gchar *position = xfconf_channel_get_string(channel, HOT_CORNER_POSITION_KEY, DEFAULT_HOT_CORNER_POSITION);
    g_signal_handlers_block_by_func(combo, save_corner_position, channel);
    if (!gtk_combo_box_set_active_id(combo, position)) {
        gtk_combo_box_set_active_id(combo, DEFAULT_HOT_CORNER_POSITION);
    }
    g_signal_handlers_unblock_by_func(combo, save_corner_position, channel);
}

static void
add_hot_corner(GtkBox *box, XfconfChannel *channel) {
    GtkWidget *toggle = add_plugin(box, channel, "hot-corner", _("Activate the dashboard from a hot corner in daemon mode"));
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    GtkWidget *label = gtk_label_new(_("Activation corner"));
    GtkWidget *combo = gtk_combo_box_text_new();
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(combo), DEFAULT_HOT_CORNER_POSITION, _("Top left"));
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(combo), "top-right", _("Top right"));
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(combo), "bottom-left", _("Bottom left"));
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(combo), "bottom-right", _("Bottom right"));
    gtk_label_set_mnemonic_widget(GTK_LABEL(label), combo);
    gtk_widget_set_margin_start(row, 24);
    gtk_box_pack_start(GTK_BOX(row), label, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(row), combo, FALSE, FALSE, 0);
    gtk_box_pack_start(box, row, FALSE, FALSE, 0);
    g_object_bind_property(toggle, "active", row, "sensitive", G_BINDING_SYNC_CREATE);
    g_signal_connect_object(combo, "changed", G_CALLBACK(save_corner_position), channel, 0);
    g_signal_connect_object(channel, "property-changed::" HOT_CORNER_POSITION_KEY, G_CALLBACK(load_corner_position), combo, 0);
    load_corner_position(channel, HOT_CORNER_POSITION_KEY, NULL, GTK_COMBO_BOX(combo));
}

GtkWidget *
dashboard_settings_content(void) {
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
    gtk_container_set_border_width(GTK_CONTAINER(box), 16);
    XfconfChannel *channel = xfconf_channel_get("dashboard");
    GtkWidget *appearance = gtk_grid_new();
    gtk_grid_set_column_spacing(GTK_GRID(appearance), 12);
    gtk_grid_set_row_spacing(GTK_GRID(appearance), 6);
    gtk_box_pack_start(GTK_BOX(box), appearance, FALSE, FALSE, 0);

    GtkWidget *label = gtk_label_new_with_mnemonic(_("_Background transparency (%)"));
    GtkWidget *scale = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 0, 100, 1);
    gtk_scale_set_digits(GTK_SCALE(scale), 0);
    gtk_widget_set_size_request(scale, 140, -1);
    gtk_widget_set_hexpand(scale, TRUE);
    gtk_widget_set_halign(label, GTK_ALIGN_START);
    gtk_label_set_mnemonic_widget(GTK_LABEL(label), scale);
    atk_object_set_name(gtk_widget_get_accessible(scale), gtk_label_get_text(GTK_LABEL(label)));
    gtk_grid_attach(GTK_GRID(appearance), label, 0, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(appearance), scale, 1, 0, 1, 1);
    bind_adjustment(channel, "/background-transparency", DEFAULT_BACKGROUND_TRANSPARENCY, gtk_range_get_adjustment(GTK_RANGE(scale)));

    label = gtk_label_new_with_mnemonic(_("_Fade duration (ms)"));
    GtkWidget *duration = gtk_spin_button_new_with_range(0, MAX_FADE_DURATION_MS, 1);
    gtk_spin_button_set_numeric(GTK_SPIN_BUTTON(duration), TRUE);
    gtk_widget_set_halign(duration, GTK_ALIGN_START);
    gtk_widget_set_halign(label, GTK_ALIGN_START);
    gtk_label_set_mnemonic_widget(GTK_LABEL(label), duration);
    atk_object_set_name(gtk_widget_get_accessible(duration), gtk_label_get_text(GTK_LABEL(label)));
    gtk_grid_attach(GTK_GRID(appearance), label, 0, 1, 1, 1);
    gtk_grid_attach(GTK_GRID(appearance), duration, 1, 1, 1, 1);
    bind_adjustment(channel, "/fade-duration-ms", DEFAULT_FADE_DURATION_MS, gtk_spin_button_get_adjustment(GTK_SPIN_BUTTON(duration)));

    add_switch(GTK_BOX(box), channel, "/enable-animations", _("Fade the dashboard in and out"), TRUE);
    add_switch(GTK_BOX(box), channel, "/reset-search-on-resume", _("Clear search when reopening the dashboard"), TRUE);
    add_switch(GTK_BOX(box), channel, HIDE_FAVOURITES_KEY, _("Hide favourites"), FALSE);
    add_switch(GTK_BOX(box), channel, "/components/applications-view/show-all-apps", _("Show all applications without a category selector"), FALSE);
    add_switch(GTK_BOX(box), channel, "/always-launch-new-instance", _("Always launch a new application instance"), TRUE);
    GtkWidget *live = add_switch(GTK_BOX(box), channel, WINDOW_PREVIEWS_KEY, _("Show live window previews"), TRUE);
    GtkWidget *fit = add_switch(GTK_BOX(box), channel, FIT_WINDOW_PREVIEWS_KEY, _("Fit window previews to the available space"), DEFAULT_FIT_WINDOW_PREVIEWS);
    gtk_widget_set_margin_start(fit, 24);
    g_object_bind_property(live, "active", fit, "sensitive", G_BINDING_SYNC_CREATE);
    add_switch(GTK_BOX(box), channel, WORKSPACE_PREVIEWS_KEY, _("Show live workspace previews"), TRUE);
    add_switch(GTK_BOX(box), channel, WORKSPACE_SCROLL_KEY, _("Scroll through workspaces in the window overview"), FALSE);
    add_plugin(GTK_BOX(box), channel, "middle-click-window-close", _("Middle-click a window to close it"));
    add_plugin(GTK_BOX(box), channel, "recently-used-search-provider", _("Show recent files"));
    add_plugin(GTK_BOX(box), channel, "gnome-shell-search-provider", _("Include GNOME Shell search providers"));
    add_plugin(GTK_BOX(box), channel, "clock-view", _("Show clock view"));
    add_plugin(GTK_BOX(box), channel, "autopin-windows", _("Pin windows on secondary monitors in daemon mode"));
    add_hot_corner(GTK_BOX(box), channel);
    return box;
}

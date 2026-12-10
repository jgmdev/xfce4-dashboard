/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <garcon/garcon.h>
#include <glib/gi18n-lib.h>

#include "categories.h"

static void
collect_items(GarconMenu *menu, GHashTable *items) {
    GList *elements = garcon_menu_get_elements(menu);
    for (GList *l = elements; l; l = l->next) {
        if (!garcon_menu_element_get_visible(l->data)) {
            continue;
        }
        if (GARCON_IS_MENU(l->data)) {
            collect_items(l->data, items);
        } else if (GARCON_IS_MENU_ITEM(l->data)) {
            const gchar *id = garcon_menu_item_get_desktop_id(l->data);
            if (id) {
                g_hash_table_add(items, g_strdup(id));
            }
        }
    }
    g_list_free(elements);
}

void
dashboard_categories_load(GtkComboBoxText *combo) {
    g_autofree gchar *active = g_strdup(gtk_combo_box_get_active_id(GTK_COMBO_BOX(combo)));
    GHashTable *groups = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)g_hash_table_unref);
    g_object_set_data_full(G_OBJECT(combo), "categories", groups, (GDestroyNotify)g_hash_table_unref);
    gtk_combo_box_text_remove_all(combo);
    gtk_combo_box_text_append(combo, "", _("All applications"));
    GarconMenu *root = garcon_menu_new_applications();
    if (root && garcon_menu_load(root, NULL, NULL)) {
        GList *menus = garcon_menu_get_menus(root);
        for (GList *l = menus; l; l = l->next) {
            if (!garcon_menu_element_get_visible(l->data)) {
                continue;
            }
            const gchar *name = garcon_menu_element_get_name(l->data);
            if (!name || !*name) {
                continue;
            }
            GHashTable *items = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
            collect_items(l->data, items);
            if (g_hash_table_size(items)) {
                gtk_combo_box_text_append(combo, name, name);
                g_hash_table_insert(groups, g_strdup(name), items);
            } else {
                g_hash_table_unref(items);
            }
        }
        g_list_free(menus);
    }
    g_clear_object(&root);
    if (!active || !gtk_combo_box_set_active_id(GTK_COMBO_BOX(combo), active)) {
        gtk_combo_box_set_active(GTK_COMBO_BOX(combo), 0);
    }
}

gboolean
dashboard_category_contains(GtkComboBoxText *combo, const gchar *desktop_id) {
    const gchar *id = gtk_combo_box_get_active_id(GTK_COMBO_BOX(combo));
    if (!id || !*id) {
        return TRUE;
    }
    GHashTable *groups = g_object_get_data(G_OBJECT(combo), "categories");
    GHashTable *items = g_hash_table_lookup(groups, id);
    return items && desktop_id && g_hash_table_contains(items, desktop_id);
}

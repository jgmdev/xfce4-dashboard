/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include <gtk/gtk.h>

void dashboard_categories_load(GtkComboBoxText *combo);
gboolean dashboard_category_contains(GtkComboBoxText *combo, const gchar *desktop_id);

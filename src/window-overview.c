/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "dashboard.h"

typedef struct {
    GtkWidget *button;
    gint x, y;
    guint order;
} Slot;

static gint
compare_position(gconstpointer a, gconstpointer b, gpointer horizontal) {
    const Slot *left = a, *right = b;
    gint p = horizontal ? left->x : left->y;
    gint q = horizontal ? right->x : right->y;
    if (p != q) {
        return p < q ? -1 : 1;
    }
    return (left->order > right->order) - (left->order < right->order);
}

static gint
compare_rank(GtkFlowBoxChild *a, GtkFlowBoxChild *b, gpointer key) {
    guint left = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(gtk_bin_get_child(GTK_BIN(a))), key));
    guint right = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(gtk_bin_get_child(GTK_BIN(b))), key));
    return (left > right) - (left < right);
}

/* GtkFlowBox already lays out equal rows and handles keyboard focus. Give a
 * partially filled last row the same horizontal span as a complete row. */
void
dashboard_overview_allocated(GtkFlowBox *flow, GtkAllocation *allocation, gpointer data) {
    if (!gtk_flow_box_get_homogeneous(flow)) {
        return;
    }
    g_autoptr(GList) children = gtk_container_get_children(GTK_CONTAINER(flow));
    GList *last_row = NULL;
    gint row_y = G_MININT, count = 0, max_columns = 0, left = G_MAXINT, right = G_MININT;
    for (GList *l = children; l; l = l->next) {
        GtkWidget *child = l->data;
        if (!gtk_widget_get_child_visible(child) || !gtk_widget_get_visible(child)) {
            continue;
        }
        GtkAllocation cell;
        gtk_widget_get_allocation(child, &cell);
        if (cell.y != row_y) {
            max_columns = MAX(max_columns, count);
            count = 0;
            row_y = cell.y;
            last_row = l;
        }
        count++;
        left = MIN(left, cell.x);
        right = MAX(right, cell.x + cell.width);
    }
    if (!count || count >= max_columns) {
        return;
    }
    gint gap = gtk_flow_box_get_column_spacing(flow);
    gint available = right - left - (count - 1) * gap;
    gboolean rtl = gtk_widget_get_direction(GTK_WIDGET(flow)) == GTK_TEXT_DIR_RTL;
    gint index = 0;
    for (GList *l = last_row; l; l = l->next) {
        GtkWidget *child = l->data;
        if (gtk_widget_get_child_visible(child) && gtk_widget_get_visible(child)) {
            gint col = rtl ? count - 1 - index : index;
            GtkAllocation cell;
            gtk_widget_get_allocation(child, &cell);
            cell.x = left + col * gap + col * available / count;
            cell.width = (col + 1) * available / count - col * available / count;
            gtk_widget_size_allocate(child, &cell);
            index++;
        }
    }
}

void
dashboard_overview_fit(GtkFlowBox *flow, gboolean requested) {
    gboolean was_fitted = gtk_flow_box_get_homogeneous(flow);
    if (!requested && !was_fitted) {
        return;
    }

    g_autoptr(GList) children = gtk_container_get_children(GTK_CONTAINER(flow));
    g_autoptr(GArray) slots = g_array_new(FALSE, FALSE, sizeof(Slot));
    gboolean has_preview = FALSE;
    gboolean spatial = xfw_windowing_get() == XFW_WINDOWING_X11;
    for (GList *l = children; requested && l; l = l->next) {
        if (!gtk_widget_get_child_visible(l->data) || !gtk_widget_get_visible(l->data)) {
            continue;
        }
        GtkWidget *button = gtk_bin_get_child(GTK_BIN(l->data));
        GtkWidget *image = g_object_get_data(G_OBJECT(button), "window-preview");
        has_preview |= GTK_IS_DRAWING_AREA(image) ||
            (GTK_IS_STACK(image) && g_strcmp0(gtk_stack_get_visible_child_name(GTK_STACK(image)), "frame") == 0);
        Slot slot = { .button = button, .order = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(button), "window-order")) };
        if (spatial) {
            XfwWindow *window = g_object_get_data(G_OBJECT(button), "item");
            const GdkRectangle *rect = xfw_window_get_geometry(window);
            if (rect) {
                slot.x = rect->x;
                slot.y = rect->y;
            }
        }
        g_array_append_val(slots, slot);
    }

    if (!has_preview && !was_fitted) {
        return;
    }
    guint columns = 7;
    if (has_preview) {
        guint rows = 1;
        while ((rows + 1) <= (slots->len + 1) / (rows + 1)) {
            rows++;
        }
        columns = (slots->len + rows - 1) / rows;
        /* Wayfire orders rows by desktop Y, then each row by X. Xfw has
         * no window positions on Wayland, so use the dashboard's tile order. */
        g_array_sort_with_data(slots, compare_position, NULL);
        if (spatial) {
            for (guint i = 0; i < slots->len; i += columns) {
                g_qsort_with_data(&g_array_index(slots, Slot, i), MIN(columns, slots->len - i),
                                  sizeof(Slot), compare_position, GINT_TO_POINTER(TRUE));
            }
        }
        gboolean changed = FALSE;
        for (guint i = 0; i < slots->len; i++) {
            GObject *button = G_OBJECT(g_array_index(slots, Slot, i).button);
            gpointer rank = GUINT_TO_POINTER(i + 1);
            if (g_object_get_data(button, "overview-rank") != rank) {
                g_object_set_data(button, "overview-rank", rank);
                changed = TRUE;
            }
        }
        if (!was_fitted) {
            gtk_flow_box_set_sort_func(flow, compare_rank, "overview-rank", NULL);
        } else if (changed) {
            gtk_flow_box_invalidate_sort(flow);
        }
    } else {
        gtk_flow_box_set_sort_func(flow, compare_rank, "window-order", NULL);
        gtk_flow_box_set_sort_func(flow, NULL, NULL, NULL);
    }
    gtk_flow_box_set_max_children_per_line(flow, columns);
    if (has_preview != was_fitted) {
        gtk_flow_box_set_homogeneous(flow, has_preview);
        gtk_widget_set_valign(GTK_WIDGET(flow), has_preview ? GTK_ALIGN_FILL : GTK_ALIGN_START);
        GtkBox *column = GTK_BOX(gtk_widget_get_parent(GTK_WIDGET(flow)));
        gtk_box_set_child_packing(column, GTK_WIDGET(flow), has_preview, has_preview, 0, GTK_PACK_START);
    }
    for (GList *l = children; l; l = l->next) {
        GtkWidget *button = gtk_bin_get_child(GTK_BIN(l->data));
        GtkWidget *image = g_object_get_data(G_OBJECT(button), "window-preview");
        if (GTK_IS_STACK(image)) {
            GtkWidget *frame = gtk_stack_get_child_by_name(GTK_STACK(image), "frame");
            gtk_widget_set_halign(frame, has_preview ? GTK_ALIGN_FILL : GTK_ALIGN_CENTER);
            gtk_widget_set_valign(frame, has_preview ? GTK_ALIGN_FILL : GTK_ALIGN_CENTER);
            gtk_widget_set_size_request(frame, has_preview ? 64 : 160, has_preview ? 40 : 96);
        } else if (GTK_IS_DRAWING_AREA(image)) {
            gtk_widget_set_size_request(image, has_preview ? 64 : 160, has_preview ? 40 : 96);
        }
    }
}

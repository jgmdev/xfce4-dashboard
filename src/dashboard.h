/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include <gtk/gtk.h>
#include <libxfce4windowing/libxfce4windowing.h>
#include <xfconf/xfconf.h>

#define DASHBOARD_TYPE_WINDOW (dashboard_window_get_type())
G_DECLARE_FINAL_TYPE(DashboardWindow, dashboard_window, DASHBOARD, WINDOW, GtkApplicationWindow)

DashboardWindow *dashboard_window_new(GtkApplication *app, gboolean daemon);
void dashboard_window_present(DashboardWindow *self, const gchar *view, gboolean from_panel);
void dashboard_window_dismiss(DashboardWindow *self);
gboolean dashboard_window_is_presented(DashboardWindow *self);
void dashboard_add_result(GtkWidget *flow, GtkWidget *button);
void dashboard_overview_fit(GtkFlowBox *flow, gboolean requested);
void dashboard_overview_allocated(GtkFlowBox *flow, GtkAllocation *allocation, gpointer data);

GPtrArray *dashboard_corners_new(DashboardWindow *dashboard, XfwScreen *screen, XfconfChannel *channel);
#ifdef HAVE_GTK_X11
gboolean dashboard_x11_can_preview(void);
GtkWidget *dashboard_x11_preview_new(XfwWindow *window, gint width, gint height);
GtkWidget *dashboard_x11_workspace_new(XfwWorkspace *workspace);
void dashboard_x11_workspace_refresh(GtkWidget *overlay, XfwScreen *screen, XfwWorkspace *workspace);
#endif

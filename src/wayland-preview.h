/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <gtk/gtk.h>
#include <libxfce4windowing/libxfce4windowing.h>

typedef struct _DashboardCapture DashboardCapture;

DashboardCapture *dashboard_capture_new(GdkDisplay *display, XfwScreen *screen);
void dashboard_capture_unref(DashboardCapture *capture);
void dashboard_capture_refresh(DashboardCapture *capture);
GtkWidget *dashboard_capture_preview(DashboardCapture *capture, GObject *item, GtkWidget *fallback, GtkWidget *frame);
void dashboard_capture_forget_handle(DashboardCapture *capture, gpointer handle);

/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <gtk/gtk.h>
#include <wayland-client.h>
#include "ext-image-copy-capture-v1.h"

typedef struct _DashboardFrames DashboardFrames;

DashboardFrames *dashboard_frames_new(struct wl_shm *shm, struct ext_image_copy_capture_session_v1 *session, GtkStack *stack);
gboolean dashboard_frames_draw(GtkWidget *widget, cairo_t *cr, gpointer data);
void dashboard_frames_clear(GtkStack *stack);
gboolean dashboard_frames_needs_resize(DashboardFrames *frames);
void dashboard_frames_free(DashboardFrames *frames);

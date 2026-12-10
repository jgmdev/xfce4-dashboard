/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "wayland-preview.h"
#include "ext-image-capture-source-v1.h"
#include "cosmic-image-capture-source-unstable-v1.h"
#include "ext-workspace-v1.h"

typedef struct _WorkspaceSources WorkspaceSources;
WorkspaceSources *workspace_sources_new(DashboardCapture *capture);
void workspace_sources_free(WorkspaceSources *sources);
void workspace_sources_global(WorkspaceSources *sources, struct wl_registry *registry, uint32_t id, const char *name);
void workspace_sources_remove(WorkspaceSources *sources, uint32_t id);
struct ext_workspace_handle_v1 *workspace_sources_match(WorkspaceSources *sources, XfwWorkspace *workspace);
struct ext_image_capture_source_v1 *workspace_sources_create(WorkspaceSources *sources, struct ext_workspace_handle_v1 *handle);

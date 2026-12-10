/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "wayland-workspaces.h"

typedef struct {
    WorkspaceSources *sources;
    struct ext_workspace_handle_v1 *handle;
    gchar *id, *name;
} Workspace;

struct _WorkspaceSources {
    DashboardCapture *capture;
    struct zcosmic_workspace_image_capture_source_manager_v1 *factory;
    struct ext_workspace_manager_v1 *manager;
    uint32_t factory_id, manager_id;
    GList *workspaces;
    gboolean done;
};

static void
workspace_removed(void *data, struct ext_workspace_handle_v1 *handle) {
    Workspace *workspace = data;
    WorkspaceSources *sources = workspace->sources;
    sources->done = FALSE;
    dashboard_capture_forget_handle(sources->capture, handle);
    sources->workspaces = g_list_remove(sources->workspaces, workspace);
    ext_workspace_handle_v1_destroy(handle);
    g_free(workspace->id);
    g_free(workspace->name);
    g_free(workspace);
}

static void
workspace_id(void *data, struct ext_workspace_handle_v1 *handle, const char *id) {
    Workspace *workspace = data;
    workspace->sources->done = FALSE;
    workspace->id = g_strdup(id);
}

static void
workspace_name(void *data, struct ext_workspace_handle_v1 *handle, const char *name) {
    Workspace *workspace = data;
    workspace->sources->done = FALSE;
    g_free(workspace->name);
    workspace->name = g_strdup(name);
}

static void ignore_coordinates(void *data, struct ext_workspace_handle_v1 *handle, struct wl_array *coordinates) {}
static void ignore_flags(void *data, struct ext_workspace_handle_v1 *handle, uint32_t flags) {}

static const struct ext_workspace_handle_v1_listener workspace_listener = {
    .id = workspace_id, .name = workspace_name, .coordinates = ignore_coordinates,
    .capabilities = ignore_flags, .state = ignore_flags, .removed = workspace_removed,
};

static void
workspace_added(void *data, struct ext_workspace_manager_v1 *manager, struct ext_workspace_handle_v1 *handle) {
    WorkspaceSources *sources = data;
    sources->done = FALSE;
    Workspace *workspace = g_new0(Workspace, 1);
    workspace->sources = sources;
    workspace->handle = handle;
    sources->workspaces = g_list_prepend(sources->workspaces, workspace);
    ext_workspace_handle_v1_add_listener(handle, &workspace_listener, workspace);
}

static void
group_added(void *data, struct ext_workspace_manager_v1 *manager, struct ext_workspace_group_handle_v1 *group) {
    /* Xfw owns the group and output model. We only need the workspace handles. */
    ext_workspace_group_handle_v1_destroy(group);
}

static void
workspace_done(void *data, struct ext_workspace_manager_v1 *manager) {
    WorkspaceSources *sources = data;
    sources->done = TRUE;
    dashboard_capture_refresh(sources->capture);
}

static void
clear_workspaces(WorkspaceSources *sources) {
    sources->done = FALSE;
    while (sources->workspaces) {
        Workspace *workspace = sources->workspaces->data;
        workspace_removed(workspace, workspace->handle);
    }
}

static void
manager_finished(void *data, struct ext_workspace_manager_v1 *manager) {
    WorkspaceSources *sources = data;
    clear_workspaces(sources);
    sources->manager_id = 0;
    g_clear_pointer(&sources->manager, ext_workspace_manager_v1_destroy);
}

static const struct ext_workspace_manager_v1_listener manager_listener = {
    .workspace_group = group_added, .workspace = workspace_added, .done = workspace_done, .finished = manager_finished,
};

WorkspaceSources *
workspace_sources_new(DashboardCapture *capture) {
    WorkspaceSources *sources = g_new0(WorkspaceSources, 1);
    sources->capture = capture;
    return sources;
}

static void
stop_manager(WorkspaceSources *sources) {
    if (sources->manager) {
        ext_workspace_manager_v1_stop(sources->manager);
        g_clear_pointer(&sources->manager, ext_workspace_manager_v1_destroy);
    }
    clear_workspaces(sources);
}

void
workspace_sources_global(WorkspaceSources *sources, struct wl_registry *registry, uint32_t id, const char *name) {
    if (g_str_equal(name, zcosmic_workspace_image_capture_source_manager_v1_interface.name) && !sources->factory) {
        sources->factory_id = id;
        sources->factory = wl_registry_bind(registry, id, &zcosmic_workspace_image_capture_source_manager_v1_interface, 1);
    } else if (g_str_equal(name, ext_workspace_manager_v1_interface.name)) {
        sources->manager_id = id;
    }
    if (sources->manager_id && !sources->manager && sources->factory) {
        sources->manager = wl_registry_bind(registry, sources->manager_id, &ext_workspace_manager_v1_interface, 1);
        ext_workspace_manager_v1_add_listener(sources->manager, &manager_listener, sources);
    }
}

void
workspace_sources_remove(WorkspaceSources *sources, uint32_t id) {
    if (id == sources->manager_id) {
        sources->manager_id = 0;
        stop_manager(sources);
    } else if (id == sources->factory_id) {
        sources->factory_id = 0;
        g_clear_pointer(&sources->factory, zcosmic_workspace_image_capture_source_manager_v1_destroy);
        stop_manager(sources);
    }
}

void
workspace_sources_free(WorkspaceSources *sources) {
    stop_manager(sources);
    g_clear_pointer(&sources->factory, zcosmic_workspace_image_capture_source_manager_v1_destroy);
    g_free(sources);
}

struct ext_workspace_handle_v1 *
workspace_sources_match(WorkspaceSources *sources, XfwWorkspace *workspace) {
    if (!sources->done || !sources->factory) {
        return NULL;
    }
    const gchar *id = xfw_workspace_get_id(workspace);
    const gchar *name = xfw_workspace_get_name(workspace);
    struct ext_workspace_handle_v1 *match = NULL;
    for (GList *l = sources->workspaces; l; l = l->next) {
        Workspace *remote = l->data;
        if (id && *id) {
            if (g_strcmp0(remote->id, id) == 0) {
                return remote->handle;
            }
        } else if (!remote->id && name && *name && g_strcmp0(remote->name, name) == 0) {
            if (match) {
                return NULL;
            }
            match = remote->handle;
        }
    }
    if (match) {
        XfwWorkspaceGroup *group = xfw_workspace_get_workspace_group(workspace);
        XfwWorkspaceManager *manager = group ? xfw_workspace_group_get_workspace_manager(group) : NULL;
        if (!manager) {
            return NULL;
        }
        for (GList *l = xfw_workspace_manager_list_workspaces(manager); l; l = l->next) {
            if (l->data != workspace && g_strcmp0(xfw_workspace_get_name(l->data), name) == 0) {
                return NULL;
            }
        }
    }
    return match;
}

struct ext_image_capture_source_v1 *
workspace_sources_create(WorkspaceSources *sources, struct ext_workspace_handle_v1 *handle) {
    return zcosmic_workspace_image_capture_source_manager_v1_create_source(sources->factory, handle);
}

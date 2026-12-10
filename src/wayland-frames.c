/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <errno.h>
#include <fcntl.h>
#include <glib/gstdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "wayland-frames.h"

/* The compositor requires a source-sized buffer. Keep only a scaled copy in GTK. */
#define MAX_BUFFER_BYTES (128u * 1024u * 1024u)
#define NO_FORMAT UINT32_MAX

typedef struct {
    uint32_t width, height, format;
} Constraints;

typedef struct {
    Constraints size;
    int stride;
    size_t length;
    void *pixels;
    struct wl_buffer *proxy;
    gboolean valid;
} CaptureBuffer;

struct _DashboardFrames {
    GtkStack *stack;
    struct wl_shm *shm;
    struct ext_image_copy_capture_session_v1 *session;
    struct ext_image_copy_capture_frame_v1 *frame;
    Constraints pending, current;
    CaptureBuffer buffer;
    uint32_t transform;
    guint tick;
    gdouble rendered_ratio;
    gboolean changed, retried;
};

static void request_frame(DashboardFrames *frames);

static void
free_buffer(CaptureBuffer *buffer) {
    if (buffer->proxy) {
        wl_buffer_destroy(buffer->proxy);
        munmap(buffer->pixels, buffer->length);
        *buffer = (CaptureBuffer){ 0 };
    }
}

static gboolean
prepare_buffer(DashboardFrames *frames) {
    Constraints size = frames->current;
    CaptureBuffer *buffer = &frames->buffer;
    if (buffer->proxy && buffer->size.width == size.width && buffer->size.height == size.height &&
        buffer->size.format == size.format) {
        return TRUE;
    }
    free_buffer(buffer);
    if (!size.width || !size.height || size.format == NO_FORMAT ||
        size.width > MAX_BUFFER_BYTES / 4 / size.height) {
        return FALSE;
    }
    int stride = size.width * 4;
    int length = stride * size.height;
    g_autofree gchar *path = NULL;
    int fd = g_file_open_tmp("dashboard-preview-XXXXXX", &path, NULL);
    if (fd < 0) {
        return FALSE;
    }
    if (g_unlink(path) < 0 || ftruncate(fd, length) < 0) {
        close(fd);
        return FALSE;
    }
#ifdef __linux__
    /* Avoid a SIGBUS in either process if the backing store fills up. */
    int err;
    do {
        err = posix_fallocate(fd, 0, length);
    } while (err == EINTR);
    if (err != 0) {
        close(fd);
        return FALSE;
    }
#endif
    void *pixels = mmap(NULL, length, PROT_READ, MAP_SHARED, fd, 0);
    if (pixels == MAP_FAILED) {
        close(fd);
        return FALSE;
    }
    struct wl_shm_pool *pool = wl_shm_create_pool(frames->shm, fd, length);
    close(fd);
    struct wl_buffer *proxy = wl_shm_pool_create_buffer(pool, 0, size.width, size.height, stride, size.format);
    wl_shm_pool_destroy(pool);
    *buffer = (CaptureBuffer){ size, stride, length, pixels, proxy, FALSE };
    return TRUE;
}

void
dashboard_frames_clear(GtkStack *stack) {
    gtk_stack_set_visible_child_name(stack, "icon");
    g_object_set_data(G_OBJECT(gtk_stack_get_child_by_name(stack, "frame")), "thumbnail", NULL);
}

static void
stop_frames(DashboardFrames *frames) {
    if (frames->tick) {
        gtk_widget_remove_tick_callback(GTK_WIDGET(frames->stack), frames->tick);
        frames->tick = 0;
    }
    g_clear_pointer(&frames->frame, ext_image_copy_capture_frame_v1_destroy);
    g_clear_pointer(&frames->session, ext_image_copy_capture_session_v1_destroy);
    free_buffer(&frames->buffer);
}

void
dashboard_frames_free(DashboardFrames *frames) {
    stop_frames(frames);
    g_free(frames);
}

gboolean
dashboard_frames_draw(GtkWidget *widget, cairo_t *cr, gpointer data) {
    cairo_surface_t *thumb = g_object_get_data(G_OBJECT(widget), "thumbnail");
    if (thumb) {
        gint width = gtk_widget_get_allocated_width(widget);
        gint height = gtk_widget_get_allocated_height(widget);
        gint pixels_w = cairo_image_surface_get_width(thumb);
        gint pixels_h = cairo_image_surface_get_height(thumb);
        gdouble ratio = MIN((gdouble)width / pixels_w, (gdouble)height / pixels_h);
        cairo_translate(cr, (width - pixels_w * ratio) / 2, (height - pixels_h * ratio) / 2);
        cairo_scale(cr, ratio, ratio);
        cairo_set_source_surface(cr, thumb, 0, 0);
        cairo_paint(cr);
    }
    return FALSE;
}

static void
display_thumbnail(GtkWidget *widget, cairo_surface_t *thumb) {
    cairo_surface_t *previous = g_object_get_data(G_OBJECT(widget), "thumbnail");
    /* Workspace captures may include the dashboard layer. Repainting identical
     * thumbnails would damage that layer and wake the capture session again. */
    if (previous) {
        int stride = cairo_image_surface_get_stride(thumb);
        int height = cairo_image_surface_get_height(thumb);
        gboolean same_size = cairo_image_surface_get_width(previous) == cairo_image_surface_get_width(thumb) &&
                             cairo_image_surface_get_height(previous) == height &&
                             cairo_image_surface_get_stride(previous) == stride;
        cairo_surface_flush(previous);
        cairo_surface_flush(thumb);
        gboolean unchanged = same_size && memcmp(cairo_image_surface_get_data(previous), cairo_image_surface_get_data(thumb),
                                                 (gsize)stride * height) == 0;
        if (unchanged) {
            return;
        }
    }
    g_object_set_data_full(G_OBJECT(widget), "thumbnail", cairo_surface_reference(thumb), (GDestroyNotify)cairo_surface_destroy);
    gtk_widget_queue_draw(widget);
}

static gdouble
thumbnail_ratio(DashboardFrames *frames) {
    GtkWidget *view = gtk_stack_get_child_by_name(frames->stack, "frame");
    gint width, height;
    if (gtk_widget_get_halign(view) == GTK_ALIGN_FILL) {
        width = gtk_widget_get_allocated_width(GTK_WIDGET(frames->stack));
        height = gtk_widget_get_allocated_height(GTK_WIDGET(frames->stack));
    } else {
        gtk_widget_get_size_request(view, &width, &height);
    }
    Constraints size = frames->buffer.size;
    gboolean swap = frames->transform & 1;
    gdouble ratio = MIN((gdouble)width / (swap ? size.height : size.width),
                        (gdouble)height / (swap ? size.width : size.height));
    return MIN(1.0, ratio * gtk_widget_get_scale_factor(view));
}

gboolean
dashboard_frames_needs_resize(DashboardFrames *frames) {
    return frames->session && frames->buffer.valid && frames->rendered_ratio > 0.0 &&
           thumbnail_ratio(frames) > frames->rendered_ratio;
}

static void
show_thumbnail(DashboardFrames *frames) {
    CaptureBuffer *buffer = &frames->buffer;
    uint32_t fmt = buffer->size.format;
    gboolean alpha = fmt == WL_SHM_FORMAT_ARGB8888 || fmt == WL_SHM_FORMAT_ABGR8888;
    cairo_surface_t *source = cairo_image_surface_create_for_data(buffer->pixels, alpha ? CAIRO_FORMAT_ARGB32 : CAIRO_FORMAT_RGB24,
                                                                  buffer->size.width, buffer->size.height, buffer->stride);
    GtkWidget *view = gtk_stack_get_child_by_name(frames->stack, "frame");
    gboolean swap_axes = (frames->transform & 1) != 0;
    int source_width = swap_axes ? buffer->size.height : buffer->size.width;
    int source_height = swap_axes ? buffer->size.width : buffer->size.height;
    double ratio = thumbnail_ratio(frames);
    /* Keep the content alone so a static frame can fit a new allocation
     * without copying another frame or scaling old letterbox margins. */
    int width = MAX(1, (int)(source_width * ratio + 0.5));
    int height = MAX(1, (int)(source_height * ratio + 0.5));
    cairo_surface_t *thumb = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height);
    if (cairo_surface_status(source) != CAIRO_STATUS_SUCCESS || cairo_surface_status(thumb) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(source);
        cairo_surface_destroy(thumb);
        dashboard_frames_clear(frames->stack);
        return;
    }
    cairo_t *cr = cairo_create(thumb);
    cairo_translate(cr, width / 2., height / 2.);
    cairo_scale(cr, ratio, ratio);
    /* Undo the compositor's buffer transform, including the initial reflection. */
    if (frames->transform & WL_OUTPUT_TRANSFORM_FLIPPED) {
        cairo_scale(cr, -1, 1);
    }
    cairo_rotate(cr, (frames->transform % 4) * G_PI_2);
    cairo_translate(cr, -(double)buffer->size.width / 2, -(double)buffer->size.height / 2);
    cairo_set_source_surface(cr, source, 0, 0);
    cairo_paint(cr);
    cairo_destroy(cr);
    cairo_surface_destroy(source);
    if (fmt == WL_SHM_FORMAT_ABGR8888 || fmt == WL_SHM_FORMAT_XBGR8888) {
        /* Swizzle the small thumbnail instead of traversing the entire source. */
        cairo_surface_flush(thumb);
        for (int y = 0; y < height; y++) {
            uint32_t *row = (uint32_t *)(cairo_image_surface_get_data(thumb) + y * cairo_image_surface_get_stride(thumb));
            for (int x = 0; x < width; x++) {
                uint32_t p = row[x];
                row[x] = (p & 0xff00ff00u) | ((p & 0xffu) << 16) | ((p >> 16) & 0xffu);
            }
        }
        cairo_surface_mark_dirty(thumb);
    }
    display_thumbnail(view, thumb);
    frames->rendered_ratio = ratio;
    cairo_surface_destroy(thumb);
    gtk_stack_set_visible_child_name(frames->stack, "frame");
}

static void
frame_transform(void *data, struct ext_image_copy_capture_frame_v1 *frame, uint32_t transform) {
    DashboardFrames *frames = data;
    if (frames->transform != transform) {
        frames->changed = TRUE;
        frames->transform = transform;
    }
}

static void
frame_damage(void *data, struct ext_image_copy_capture_frame_v1 *frame, int32_t x, int32_t y, int32_t width, int32_t height) {
    DashboardFrames *frames = data;
    if (width > 0 && height > 0) {
        frames->changed = TRUE;
    }
}

static void
frame_time(void *data, struct ext_image_copy_capture_frame_v1 *frame, uint32_t hi, uint32_t lo, uint32_t ns) {}

static gboolean
next_paint(GtkWidget *widget, GdkFrameClock *clock, gpointer data) {
    DashboardFrames *frames = data;
    frames->tick = 0;
    if (frames->changed && frames->buffer.valid) {
        show_thumbnail(frames);
    }
    request_frame(frames);
    return G_SOURCE_REMOVE;
}

static void
schedule_next_frame(DashboardFrames *frames) {
    frames->tick = gtk_widget_add_tick_callback(GTK_WIDGET(frames->stack), next_paint, frames, NULL);
}

static void
frame_ready(void *data, struct ext_image_copy_capture_frame_v1 *frame) {
    DashboardFrames *frames = data;
    g_clear_pointer(&frames->frame, ext_image_copy_capture_frame_v1_destroy);
    frames->buffer.valid = TRUE;
    frames->retried = FALSE;
    schedule_next_frame(frames);
}

static void
frame_failed(void *data, struct ext_image_copy_capture_frame_v1 *frame, uint32_t reason) {
    DashboardFrames *frames = data;
    g_clear_pointer(&frames->frame, ext_image_copy_capture_frame_v1_destroy);
    dashboard_frames_clear(frames->stack);
    free_buffer(&frames->buffer);
    if (reason == EXT_IMAGE_COPY_CAPTURE_FRAME_V1_FAILURE_REASON_BUFFER_CONSTRAINTS) {
        if (!frames->retried) {
            frames->retried = TRUE;
            schedule_next_frame(frames);
        }
    } else {
        stop_frames(frames);
    }
}

static const struct ext_image_copy_capture_frame_v1_listener frame_listener = {
    .transform = frame_transform, .damage = frame_damage, .presentation_time = frame_time,
    .ready = frame_ready, .failed = frame_failed,
};

static void
request_frame(DashboardFrames *frames) {
    if (!prepare_buffer(frames)) {
        dashboard_frames_clear(frames->stack);
        return;
    }
    frames->frame = ext_image_copy_capture_session_v1_create_frame(frames->session);
    ext_image_copy_capture_frame_v1_add_listener(frames->frame, &frame_listener, frames);
    ext_image_copy_capture_frame_v1_attach_buffer(frames->frame, frames->buffer.proxy);
    /* A successfully captured buffer still holds the previous frame. wlroots
     * or another compositor supplies the source damage on the next capture. */
    frames->changed = !frames->buffer.valid;
    if (!frames->buffer.valid) {
        ext_image_copy_capture_frame_v1_damage_buffer(frames->frame, 0, 0, frames->current.width, frames->current.height);
    }
    ext_image_copy_capture_frame_v1_capture(frames->frame);
}

static void
session_size(void *data, struct ext_image_copy_capture_session_v1 *session, uint32_t width, uint32_t height) {
    DashboardFrames *frames = data;
    frames->pending.width = width;
    frames->pending.height = height;
}

static void
session_format(void *data, struct ext_image_copy_capture_session_v1 *session, uint32_t format) {
    DashboardFrames *frames = data;
    if (format == WL_SHM_FORMAT_ARGB8888 || format == WL_SHM_FORMAT_XRGB8888 ||
        (frames->pending.format == NO_FORMAT && (format == WL_SHM_FORMAT_ABGR8888 || format == WL_SHM_FORMAT_XBGR8888))) {
        frames->pending.format = format;
    }
}

static void
session_device(void *data, struct ext_image_copy_capture_session_v1 *session, struct wl_array *device) {}

static void
session_dmabuf(void *data, struct ext_image_copy_capture_session_v1 *session, uint32_t format, struct wl_array *modifiers) {}

static void
session_done(void *data, struct ext_image_copy_capture_session_v1 *session) {
    DashboardFrames *frames = data;
    frames->current = frames->pending;
    frames->pending = (Constraints){ .format = NO_FORMAT };
    frames->retried = FALSE;
    if (!frames->frame && !frames->tick) {
        request_frame(frames);
    }
}

static void
session_stopped(void *data, struct ext_image_copy_capture_session_v1 *session) {
    DashboardFrames *frames = data;
    stop_frames(frames);
    dashboard_frames_clear(frames->stack);
}

static const struct ext_image_copy_capture_session_v1_listener session_listener = {
    .buffer_size = session_size, .shm_format = session_format, .dmabuf_device = session_device,
    .dmabuf_format = session_dmabuf, .done = session_done, .stopped = session_stopped,
};

DashboardFrames *
dashboard_frames_new(struct wl_shm *shm, struct ext_image_copy_capture_session_v1 *session, GtkStack *stack) {
    DashboardFrames *frames = g_new0(DashboardFrames, 1);
    frames->stack = stack;
    frames->shm = shm;
    frames->session = session;
    frames->pending.format = NO_FORMAT;
    ext_image_copy_capture_session_v1_add_listener(session, &session_listener, frames);
    return frames;
}

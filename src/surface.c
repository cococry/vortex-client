/*
 * Copyright (c) 2026 Luca Machiedo
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */

#define _POSIX_C_SOURCE 200809L

#include "internal.h"
#include "vt-surface-v2-client-protocol.h"
#include "vt_shm_mapping.h"

#include "vt-shell-v2-client-protocol.h"
#include "vt-window-list-v2-client-protocol.h"
#include <errno.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <unistd.h>
#include <wayland-client.h>

struct storage_t {
  const void             *mapping;
  struct vt_buffer_info_t info;
  unsigned                refs;
};

struct vt_surface_t {
  struct storage_t           *storage[4];
  struct vt_window_t         *window;
  struct vt_surface_t        *parent;
  struct wl_list              link;
  struct vt_surface_view_v2  *proxy;
  enum vt_surface_role_t      role;
  struct vt_geometry_t        geometry;
  struct vt_surface_mapping_t mapping;
  uint32_t                    order;
  bool                        pending_opaque, opaque;
  uint64_t                    last_frame;
  struct vt_buffer_t         *buffer;
};

struct vt_buffer_t {
  struct storage_t            *storage;
  const void                  *mapping;
  struct vt_surface_buffer_v2 *proxy;
  struct vt_surface_t         *surface;
  struct vt_buffer_info_t      info;
  uint64_t                     frame_id, previous_id, namespace_id;
  unsigned                     refs;
};

static void _surface(void *data, struct vt_surface_stream_v2 *stream,
                     struct vt_surface_view_v2 *view,
                     struct vt_surface_view_v2 *parent, uint32_t role);
static void _geometry(void *data, struct vt_surface_view_v2 *view, int32_t x,
                      int32_t y, int32_t width, int32_t height, uint32_t order);
static void _mapping(void *data, struct vt_surface_view_v2 *view, wl_fixed_t x,
                     wl_fixed_t y, wl_fixed_t width, wl_fixed_t height,
                     uint32_t transform, uint32_t alpha);
static void _frame(void *data, struct vt_surface_view_v2 *view,
                   struct vt_surface_buffer_v2 *proxy, int32_t x, int32_t y,
                   int32_t width, int32_t height);
static void _closed(void *data, struct vt_surface_view_v2 *view);
static void _opaque(void *data, struct vt_surface_view_v2 *view,
                    uint32_t value);
static void _dmabuf(void *data, struct vt_surface_buffer_v2 *proxy,
                    uint32_t width, uint32_t height, uint32_t format,
                    uint32_t hi, uint32_t lo, uint32_t storage_hi,
                    uint32_t storage_lo);
static void _plane(void *data, struct vt_surface_buffer_v2 *proxy, int fd,
                   uint32_t offset, uint32_t stride);
static void _shm_pool(void *data, struct vt_surface_buffer_v2 *proxy, int fd,
                      uint32_t size);
static void _shm_layout(struct vt_buffer_t *buffer, uint32_t size,
                        uint32_t offset, uint32_t width, uint32_t height,
                        uint32_t stride, uint32_t format);
static void _shm_region(void *data, struct vt_surface_buffer_v2 *proxy,
                        uint32_t slot, uint32_t offset, uint32_t width,
                        uint32_t height, uint32_t stride, uint32_t format);
static void _shm(void *data, struct vt_surface_buffer_v2 *proxy, int fd,
                 uint32_t width, uint32_t height, uint32_t stride,
                 uint32_t format, uint32_t size);
static void _acquire(void *data, struct vt_surface_buffer_v2 *proxy, int fd);
static void _unref_storage(struct storage_t *storage);
static void _clear_storage(struct vt_surface_t *surface);
static void _store(void *data, struct vt_surface_buffer_v2 *proxy,
                   uint32_t slot);
static void _reuse(void *data, struct vt_surface_buffer_v2 *proxy,
                   uint32_t slot);
static void _ready(void *data, struct vt_surface_buffer_v2 *proxy);
static void _notify(struct vt_surface_t *surface, bool closed);

static const struct vt_surface_stream_v2_listener stream_listener = {
    .surface = _surface,
};

static const struct vt_surface_view_v2_listener view_listener = {
    .geometry = _geometry,
    .mapping = _mapping,
    .frame = _frame,
    .closed = _closed,
    .opaque = _opaque,
};

static const struct vt_surface_buffer_v2_listener buffer_listener = {
    .dmabuf = _dmabuf,
    .plane = _plane,
    .shm = _shm,
    .shm_pool = _shm_pool,
    .shm_region = _shm_region,
    .acquire_fence = _acquire,
    .ready = _ready,
    .store = _store,
    .reuse = _reuse,
};

static void _surface(void *data, struct vt_surface_stream_v2 *stream,
                     struct vt_surface_view_v2 *view,
                     struct vt_surface_view_v2 *parent, uint32_t role) {
  (void)stream;
  struct vt_window_t  *window = data;
  struct vt_surface_t *surface = calloc(1, sizeof(*surface));
  if (!surface) {
    vt_surface_view_v2_destroy(view);
    window->shell->error = ENOMEM;
    return;
  }

  surface->window = window;
  surface->proxy = view;
  surface->role = role;
  surface->parent = parent ? vt_surface_view_v2_get_user_data(parent) : NULL;
  wl_list_insert(window->surfaces.prev, &surface->link);
  vt_surface_view_v2_add_listener(view, &view_listener, surface);
}

static void _geometry(void *data, struct vt_surface_view_v2 *view, int32_t x,
                      int32_t y, int32_t width, int32_t height,
                      uint32_t order) {
  (void)view;
  struct vt_surface_t *surface = data;
  surface->geometry = (struct vt_geometry_t){x, y, width, height};
  surface->order = order;
  if (surface->last_frame)
    _notify(surface, false);
}

static void _mapping(void *data, struct vt_surface_view_v2 *view, wl_fixed_t x,
                     wl_fixed_t y, wl_fixed_t width, wl_fixed_t height,
                     uint32_t transform, uint32_t alpha) {
  (void)view;
  struct vt_surface_t *surface = data;
  surface->mapping = (struct vt_surface_mapping_t){wl_fixed_to_double(x),
                                                   wl_fixed_to_double(y),
                                                   wl_fixed_to_double(width),
                                                   wl_fixed_to_double(height),
                                                   transform,
                                                   alpha};
}

static void _opaque(void *data, struct vt_surface_view_v2 *view,
                    uint32_t value) {
  (void)view;
  struct vt_surface_t *surface = data;
  surface->pending_opaque = value != 0;
}

static void _frame(void *data, struct vt_surface_view_v2 *view,
                   struct vt_surface_buffer_v2 *proxy, int32_t x, int32_t y,
                   int32_t width, int32_t height) {
  (void)view;
  struct vt_surface_t *surface = data;
  struct vt_buffer_t  *buffer = calloc(1, sizeof(*buffer));
  if (!buffer) {
    vt_surface_buffer_v2_destroy(proxy);
    surface->window->shell->error = ENOMEM;
    return;
  }

  buffer->surface = surface;
  buffer->proxy = proxy;
  buffer->refs = 1;
  buffer->info.acquire_fence = -1;
  buffer->info.damage = (struct vt_geometry_t){x, y, width, height};
  vt_surface_buffer_v2_add_listener(proxy, &buffer_listener, buffer);
}

static void _closed(void *data, struct vt_surface_view_v2 *view) {
  struct vt_surface_t *surface = data;
  wl_list_remove(&surface->link);
  _notify(surface, true);
  vt_buffer_unref(surface->buffer);
  vt_surface_view_v2_destroy(view);
  _clear_storage(surface);
  free(surface);
}

static void _dmabuf(void *data, struct vt_surface_buffer_v2 *proxy,
                    uint32_t width, uint32_t height, uint32_t format,
                    uint32_t hi, uint32_t lo, uint32_t storage_hi,
                    uint32_t storage_lo) {
  (void)proxy;
  struct vt_buffer_t *buffer = data;
  buffer->info.dmabuf = true;
  buffer->info.width = width;
  buffer->info.height = height;
  buffer->info.format = format;
  buffer->info.modifier = ((uint64_t)hi << 32) | lo;
  buffer->info.storage_id = ((uint64_t)storage_hi << 32) | storage_lo;
}

static void _plane(void *data, struct vt_surface_buffer_v2 *proxy, int fd,
                   uint32_t offset, uint32_t stride) {
  (void)proxy;
  struct vt_buffer_t      *buffer = data;
  struct vt_buffer_info_t *info = &buffer->info;
  if (info->planes >= 4) {
    close(fd);
    buffer->surface->window->shell->error = EPROTO;
    return;
  }

  uint32_t i = info->planes++;
  info->fds[i] = fd;
  info->offsets[i] = offset;
  info->strides[i] = stride;
}

static void _shm_pool(void *data, struct vt_surface_buffer_v2 *proxy, int fd,
                      uint32_t size) {
  struct vt_buffer_t *buffer = data;

  if (buffer->info.planes || !size) {
    close(fd);
    buffer->surface->window->shell->error = EPROTO;
    return;
  }

  buffer->info.size = size;
  _plane(data, proxy, fd, 0, 0);
}

static void _shm_layout(struct vt_buffer_t *buffer, uint32_t size,
                        uint32_t offset, uint32_t width, uint32_t height,
                        uint32_t stride, uint32_t format) {
  uint64_t row = (uint64_t)width * 4;

  /* the last row can end right at the end of the pool */
  if (!width || !height || stride < row ||
      (format != WL_SHM_FORMAT_ARGB8888 && format != WL_SHM_FORMAT_XRGB8888) ||
      offset > size || (uint64_t)(height - 1) * stride + row > size - offset) {
    buffer->surface->window->shell->error = EPROTO;
    return;
  }

  buffer->info.width = width;
  buffer->info.height = height;
  buffer->info.format = format;
  buffer->info.size = (height - 1) * stride + row;
  buffer->info.offsets[0] = offset;
  buffer->info.strides[0] = stride;
}

static void _shm_region(void *data, struct vt_surface_buffer_v2 *proxy,
                        uint32_t slot, uint32_t offset, uint32_t width,
                        uint32_t height, uint32_t stride, uint32_t format) {
  (void)proxy;
  struct vt_buffer_t  *buffer = data;
  struct vt_surface_t *surface = buffer->surface;
  struct storage_t    *pool = slot < 4 ? surface->storage[slot] : NULL;

  if (!pool || pool->info.dmabuf || pool->info.width ||
      (buffer->info.planes && buffer->storage != pool)) {
    surface->window->shell->error = EPROTO;
    return;
  }

  /* store already took a reference on the first frame */
  if (!buffer->storage) {
    buffer->storage = pool;
    pool->refs++;
    buffer->info.fds[0] = pool->info.fds[0];
    buffer->info.planes = 1;
  }

  _shm_layout(buffer, pool->info.size, offset, width, height, stride, format);
}

static void _shm(void *data, struct vt_surface_buffer_v2 *proxy, int fd,
                 uint32_t width, uint32_t height, uint32_t stride,
                 uint32_t format, uint32_t size) {
  _shm_pool(data, proxy, fd, size);
  _shm_layout(data, size, 0, width, height, stride, format);
}

static void _acquire(void *data, struct vt_surface_buffer_v2 *proxy, int fd) {
  (void)proxy;
  struct vt_buffer_t *buffer = data;
  buffer->info.acquire_fence = fd;
}

static void _unref_storage(struct storage_t *storage) {
  if (!storage || --storage->refs)
    return;

  for (uint32_t i = 0; i < storage->info.planes; i++)
    close(storage->info.fds[i]);

  vt_shm_unmap(storage->mapping);
  free(storage);
}

static void _clear_storage(struct vt_surface_t *surface) {
  for (unsigned i = 0; i < 4; i++)
    _unref_storage(surface->storage[i]);
}

static void _store(void *data, struct vt_surface_buffer_v2 *proxy,
                   uint32_t slot) {
  (void)proxy;
  struct vt_buffer_t  *buffer = data;
  struct vt_surface_t *surface = buffer->surface;

  if (slot >= 4 || buffer->storage || !buffer->info.planes) {
    surface->window->shell->error = EPROTO;
    return;
  }

  struct storage_t *storage = malloc(sizeof(*storage));

  if (!storage) {
    surface->window->shell->error = ENOMEM;
    return;
  }

  /* surface->storage[slot] and buffer->storage are the two references */
  storage->refs = 2;
  storage->info = buffer->info;
  storage->mapping = NULL;

  /* unref the old storage at the slot */
  _unref_storage(surface->storage[slot]);

  surface->storage[slot] = storage;
  buffer->storage = storage;
}

static void _reuse(void *data, struct vt_surface_buffer_v2 *proxy,
                   uint32_t slot) {
  (void)proxy;
  struct vt_buffer_t  *buffer = data;
  struct vt_surface_t *surface = buffer->surface;

  if (slot >= 4 || !surface->storage[slot] || buffer->info.planes) {
    surface->window->shell->error = EPROTO;
    return;
  }

  struct vt_geometry_t damage = buffer->info.damage;
  buffer->storage = surface->storage[slot];
  buffer->storage->refs++;
  buffer->info = buffer->storage->info;
  buffer->info.damage = damage;
  buffer->info.acquire_fence = -1;
}

static void _ready(void *data, struct vt_surface_buffer_v2 *proxy) {
  (void)proxy;
  struct vt_buffer_t  *buffer = data;
  struct vt_surface_t *surface = buffer->surface;

  static _Atomic uint64_t next_frame;
  buffer->frame_id =
      atomic_fetch_add_explicit(&next_frame, 1, memory_order_relaxed) + 1;

  /* storage IDs are local to a session. the first frame supplies a unique
   * namespace which remains valid after the window or session disappears. */
  struct vt_session_t *session = surface->window->shell;
  if (!session->buffer_namespace)
    session->buffer_namespace = buffer->frame_id;
  buffer->namespace_id = session->buffer_namespace;

  buffer->previous_id = surface->last_frame;
  surface->last_frame = buffer->frame_id;

  vt_buffer_unref(surface->buffer);
  surface->buffer = buffer;
  surface->opaque = surface->pending_opaque;
  vt_surface_view_v2_ack(surface->proxy);

  _notify(surface, false);
}

static void _notify(struct vt_surface_t *surface, bool closed) {
  struct vt_window_t  *window = surface->window;
  struct vt_session_t *shell = window->shell;
  if (shell->listener.surface_changed)
    shell->listener.surface_changed(window, surface, closed, shell->data);
}

void vt_surface_finish(struct vt_window_t *window) {
  struct vt_surface_t *surface, *next;
  wl_list_for_each_safe(surface, next, &window->surfaces, link) {
    wl_list_remove(&surface->link);
    vt_buffer_unref(surface->buffer);
    vt_surface_view_v2_destroy(surface->proxy);
    _clear_storage(surface);
    free(surface);
  }

  if (window->stream)
    vt_surface_stream_v2_destroy(window->stream);
}

bool vt_window_watch_surfaces(struct vt_window_t *window) {
  if (!window || !window->announced) {
    errno = EINVAL;
    return false;
  }

  if (window->stream)
    return true;

  window->stream = window->proxy
                       ? vt_shell_window_v2_get_surfaces(window->proxy)
                       : vt_window_info_v2_get_surfaces(window->info);

  if (!window->stream)
    return false;

  vt_surface_stream_v2_add_listener(window->stream, &stream_listener, window);
  return true;
}

struct vt_surface_t *vt_get_next_surface(const struct vt_window_t  *window,
                                         const struct vt_surface_t *after) {
  if (!window || (after && after->window != window))
    return NULL;

  const struct wl_list *link = after ? after->link.next : window->surfaces.next;
  struct vt_surface_t  *surface;
  return link == &window->surfaces ? NULL
                                   : wl_container_of(link, surface, link);
}

struct vt_surface_t *vt_surface_get_parent(const struct vt_surface_t *surface) {
  return surface ? surface->parent : NULL;
}

enum vt_surface_role_t vt_surface_get_role(const struct vt_surface_t *surface) {
  return surface ? surface->role : VT_SURFACE_TOPLEVEL;
}

struct vt_geometry_t
vt_surface_get_geometry(const struct vt_surface_t *surface) {
  return surface ? surface->geometry : (struct vt_geometry_t){0};
}

uint32_t vt_surface_get_order(const struct vt_surface_t *surface) {
  return surface ? surface->order : 0;
}

struct vt_surface_mapping_t
vt_surface_get_mapping(const struct vt_surface_t *surface) {
  return surface ? surface->mapping : (struct vt_surface_mapping_t){0};
}

struct vt_buffer_t *vt_surface_get_buffer(const struct vt_surface_t *surface) {
  return surface ? surface->buffer : NULL;
}

bool vt_surface_drop_buffer(struct vt_surface_t *surface) {
  if (!surface)
    return false;
  vt_buffer_unref(surface->buffer);
  surface->buffer = NULL;
  return true;
}

bool vt_surface_request_buffer(struct vt_surface_t *surface) {
  if (!surface)
    return false;
  vt_surface_view_v2_refresh(surface->proxy);
  return true;
}

bool vt_surface_is_opaque(const struct vt_surface_t *surface) {
  return surface && surface->opaque;
}

struct vt_buffer_t *vt_buffer_ref(struct vt_buffer_t *buffer) {
  if (buffer)
    buffer->refs++;

  return buffer;
}

const struct vt_buffer_info_t *
vt_buffer_get_info(const struct vt_buffer_t *buffer) {
  return buffer ? &buffer->info : NULL;
}

const void *vt_buffer_get_shm_data(struct vt_buffer_t *buffer) {
  if (!buffer || buffer->info.dmabuf || buffer->info.planes != 1)
    return NULL;

  /* a reused lease borrows both the fd and the mapping from its slot */
  struct storage_t *storage = buffer->storage;
  const void      **mapping = storage ? &storage->mapping : &buffer->mapping;

  if (!*mapping) {
    size_t size = storage ? storage->info.size : buffer->info.size;
    *mapping = vt_shm_map(buffer->info.fds[0], size);

    if (!*mapping)
      return NULL;
  }

  return (const uint8_t *)*mapping + buffer->info.offsets[0];
}

bool vt_buffer_follows(const struct vt_buffer_t *buffer,
                       const struct vt_buffer_t *previous) {
  return buffer->previous_id && buffer->previous_id == previous->frame_id;
}

uint64_t vt_buffer_namespace(const struct vt_buffer_t *buffer) {
  return buffer->namespace_id;
}

bool vt_buffer_add_release_fence(struct vt_buffer_t *buffer, int fence) {
  if (!buffer || !buffer->info.dmabuf || fence < 0) {
    errno = EINVAL;
    return false;
  }

  vt_surface_buffer_v2_release_fence(buffer->proxy, fence);
  return true;
}

void vt_buffer_unref(struct vt_buffer_t *buffer) {
  if (!buffer || --buffer->refs)
    return;

  if (buffer->storage) {
    _unref_storage(buffer->storage);
  } else {
    vt_shm_unmap(buffer->mapping);

    for (uint32_t i = 0; i < buffer->info.planes; i++)
      close(buffer->info.fds[i]);
  }

  if (buffer->info.acquire_fence >= 0)
    close(buffer->info.acquire_fence);

  vt_surface_buffer_v2_destroy(buffer->proxy);
  free(buffer);
}

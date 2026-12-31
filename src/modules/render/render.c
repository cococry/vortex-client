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

#define _GNU_SOURCE
#include "render.h"
#include "../../internal.h"

#include <errno.h>
#include <fcntl.h>
#include <linux/dma-buf.h>
#include <poll.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <wayland-client-protocol.h>

struct cached_image_t {
  struct wl_list    link;
  uint64_t          namespace_id, storage_id;
  struct rn_image_t image;
  unsigned          users;
};

enum { MAX_IDLE_IMAGES = 32 };

static void *_render_map_shm(struct vt_render_t *renderer, int fd,
                             const struct stat *st, size_t size, bool *cached);

static void *_render_map_shm(struct vt_render_t *renderer, int fd,
                             const struct stat *st, size_t size, bool *cached) {
  for (size_t i = 0; i < MAX_SHM_MAPPINGS; i++) {
    struct shm_mapping_t *m = &renderer->mappings[i];

    if (m->size == size && m->device == st->st_dev && m->inode == st->st_ino) {
      *cached = true;
      return m->pixels;
    }
  }

  void *pixels = mmap(NULL, size, PROT_READ, MAP_SHARED, fd, 0);
  if (pixels == MAP_FAILED || size > 4 * 1024 * 1024)
    return pixels;

  int seals = fcntl(fd, F_GET_SEALS);
  if (seals < 0 || !(seals & F_SEAL_FUTURE_WRITE) || !(seals & F_SEAL_SHRINK))
    return pixels;

  /* the mapping pins the inode. only sample it with a matching live lease. */
  struct shm_mapping_t *m =
      &renderer->mappings[renderer->next_mapping++ % MAX_SHM_MAPPINGS];

  if (m->pixels)
    munmap(m->pixels, m->size);

  *m = (struct shm_mapping_t){st->st_dev, st->st_ino, size, pixels};
  *cached = true;
  return pixels;
}

static struct cached_image_t *_lookup(struct vt_render_t       *renderer,
                                      const struct vt_buffer_t *buffer) {
  const struct vt_buffer_info_t *info = vt_buffer_get_info(buffer);
  if (!info->dmabuf || !info->storage_id)
    return NULL;

  uint64_t               namespace_id = vt_buffer_namespace(buffer);
  struct cached_image_t *entry;
  wl_list_for_each(entry, &renderer->cache, link) {
    if (entry->namespace_id == namespace_id &&
        entry->storage_id == info->storage_id)
      return entry;
  }
  return NULL;
}

static void _evict(struct vt_render_t *renderer, struct cached_image_t *entry) {
  wl_list_remove(&entry->link);
  rn_texture_release(renderer->state, &entry->image);
  free(entry);
  renderer->idle_count--;
}

static void _return_entry(struct vt_render_t    *renderer,
                          struct cached_image_t *entry) {
  if (--entry->users)
    return;

  /* limit only idle storage, live views can outnumber the cache budget. */
  if (++renderer->idle_count <= MAX_IDLE_IMAGES)
    return;
  struct cached_image_t *candidate;
  wl_list_for_each_reverse(candidate, &renderer->cache, link) {
    if (!candidate->users) {
      _evict(renderer, candidate);
      return;
    }
  }
}

static void _cache(struct vt_render_image_t *image) {
  struct vt_render_t            *renderer = image->renderer;
  const struct vt_buffer_info_t *info = vt_buffer_get_info(image->buffer);
  if (!info->dmabuf || !info->storage_id)
    return;

  struct cached_image_t *entry = calloc(1, sizeof(*entry));
  if (!entry)
    return;
  entry->namespace_id = vt_buffer_namespace(image->buffer);
  entry->storage_id = info->storage_id;
  entry->image = image->image;
  entry->users = 1;
  wl_list_insert(&renderer->cache, &entry->link);
}

#ifdef VT_HAS_VULKAN
#include <runara/vulkan.h>

static rn_result_t _vk_import(struct vt_render_image_t      *out,
                              const struct vt_buffer_info_t *info,
                              const void                    *pixels,
                              const struct rn_box_u32_t     *damage) {
  if (!info->dmabuf) {
    const struct rn_vk_shm_desc_t desc = {
        .width = info->width,
        .height = info->height,
        .stride = info->strides[0],
        .size = info->size,
        .data = pixels,
        .opaque = info->format == WL_SHM_FORMAT_XRGB8888,
    };
    /* upload SHM into the existing image with runara and provide damage region
     * when available */
    return rn_vk_image_upload_shm(out->renderer->state, &desc, damage,
                                  damage ? 1 : 0, &out->image);
  }

  struct rn_vk_dmabuf_desc_t desc = {
      .width = info->width,
      .height = info->height,
      .format = info->format,
      .modifier = info->modifier,
      .plane_count = info->planes,
      .acquire_fence_fd = info->acquire_fence,
      .premultiplied = true,
  };
  /* build DMA-BUF desc from info */
  for (uint32_t i = 0; i < info->planes; i++)
    desc.planes[i] = (struct rn_vk_dmabuf_plane_t){
        info->fds[i], info->offsets[i], info->strides[i]};

  /* import DMA-BUF into image */
  return rn_vk_image_from_dmabuf(out->renderer->state, &desc, &out->image);
}
#endif

#ifdef VT_HAS_OPENGL
static rn_result_t _gl_import(struct vt_render_image_t      *out,
                              const struct vt_buffer_info_t *info,
                              const void                    *pixels,
                              const struct rn_box_u32_t     *damage) {
  struct rn_state_t *state = out->renderer->state;
  rn_result_t        result;
  if (info->dmabuf) {
    struct rn_gl_dmabuf_desc_t desc = {
        .width = info->width,
        .height = info->height,
        .format = info->format,
        .modifier = info->modifier,
        .plane_count = info->planes,
        .acquire_fence_fd = info->acquire_fence,
        .premultiplied = true,
    };
  /* build DMA-BUF desc from info */
    for (uint32_t i = 0; i < info->planes; i++)
      desc.planes[i] = (struct rn_gl_dmabuf_plane_t){
          info->fds[i], info->offsets[i], info->strides[i]};

  /* import DMA-BUF into image */
    result = rn_gl_image_from_dmabuf(state, &desc, &out->image);
  } else {
    const struct rn_gl_shm_desc_t desc = {
        .width = info->width,
        .height = info->height,
        .stride = info->strides[0],
        .size = info->size,
        .data = pixels,
        .opaque = info->format == WL_SHM_FORMAT_XRGB8888,
    };
    /* upload SHM into the existing image with runara and provide damage region
     * when available */
    result = rn_gl_image_upload_shm(state, &desc, damage, damage ? 1 : 0,
                                    &out->image);
  }

  /* get raw OpenGL texture ID */
  if (result == RN_OK)
    out->gl_texture = rn_gl_image_texture(state, &out->image);
  return result;
}
#endif

struct vt_render_t *
vt_render_init_impl(struct rn_state_t                *runara,
                    const struct rn_import_options_t *external) {
  if (!!runara == !!external) {
    errno = EINVAL;
    return NULL;
  }
  struct vt_render_t *renderer = calloc(1, sizeof(*renderer));
  if (!renderer)
    return NULL;

  wl_list_init(&renderer->cache);
  renderer->fence_fd = -1;
  renderer->owns_state = external != NULL;

  /* when we already have a runara state, we use the present state for
   * importing. if the application uses an external rendering engine, we
   * initialize a runara context for importing only. */
  renderer->state = runara ? runara : rn_state_init_for_importing(external);
  if (!renderer->state) {
    free(renderer);
    errno = EINVAL;
    return NULL;
  }
  renderer->backend = rn_state_get_backend(renderer->state);
#ifdef VT_HAS_OPENGL
  if (renderer->backend == RN_RENDER_BACKEND_OPENGL &&
      /* prepare caches EGL/OpenGL proc addresses for importing DMA-BUFs */
      rn_gl_prepare_imports(renderer->state) != RN_OK) {
    if (renderer->owns_state)
      rn_state_fini(renderer->state);
    free(renderer);
    errno = EINVAL;
    return NULL;
  }
#endif
  return renderer;
}

struct rn_state_t *vt_render_get_state(const struct vt_render_t *renderer) {
  return renderer ? renderer->state : NULL;
}

static bool _current(const struct vt_render_t *renderer) {
#ifdef VT_HAS_OPENGL
  if (renderer->backend == RN_RENDER_BACKEND_OPENGL)
    return rn_gl_import_context_current(renderer->state);
#else
  (void)renderer;
#endif
  return true;
}

bool vt_render_fini(struct vt_render_t *renderer) {
  if (!renderer)
    return true;
  if (renderer->images || rn_state_frame_active(renderer->state)) {
    errno = EBUSY;
    return false;
  }
  if (!_current(renderer)) {
    errno = EINVAL;
    return false;
  }

  for (size_t i = 0; i < MAX_SHM_MAPPINGS; i++) {
    struct shm_mapping_t *m = &renderer->mappings[i];

    if (m->pixels)
      munmap(m->pixels, m->size);
  }

  struct cached_image_t *entry, *next;
  wl_list_for_each_safe(entry, next, &renderer->cache, link)
      _evict(renderer, entry);
  if (renderer->fence_fd >= 0)
    close(renderer->fence_fd);
  if (renderer->owns_state)
    rn_state_fini(renderer->state);
  free(renderer);
  return true;
}

static bool _release_fence(struct vt_buffer_t *buffer, int fd) {
  const struct vt_buffer_info_t *info = vt_buffer_get_info(buffer);
  if (info->acquire_fence < 0) {
    struct dma_buf_import_sync_file sync = {.flags = DMA_BUF_SYNC_READ,
                                            .fd = fd};
    for (uint32_t i = 0; i < info->planes; i++) {
      if (ioctl(info->fds[i], DMA_BUF_IOCTL_IMPORT_SYNC_FILE, &sync) < 0)
        return false;
    }
  }
  return vt_buffer_add_release_fence(buffer, fd);
}

static bool _protect_reads(struct vt_render_image_t *image) {
  const struct vt_buffer_info_t *info = vt_buffer_get_info(image->buffer);
  if (!info || !info->dmabuf)
    return true;

  struct vt_render_t *renderer = image->renderer;
#ifdef VT_HAS_VULKAN
  if (renderer->backend == RN_RENDER_BACKEND_VULKAN) {
    int fd;

    if (vt_render_get_fence(renderer, &fd) &&
        (fd < 0 || _release_fence(image->buffer, fd)))
      return true;

    /* TODO: FIX!!! foreign devices may lack sync-file export. Wait only for
     * this queue and preserve imports already queued for the next frame. */
    struct rn_vk_native_handles_t handles;
    return rn_vk_get_native_handles(renderer->state, &handles) == RN_OK &&
           vkQueueWaitIdle(handles.graphics_queue) == VK_SUCCESS;
  }
#endif
#ifdef VT_HAS_OPENGL
  int fd = rn_gl_export_release_fence(renderer->state);
  if (fd < 0)
    return true; /* runara already finished the reads synchronously. */

  bool ok = _release_fence(image->buffer, fd);
  /* block and wait for the release fence if attaching the to buffer lease
   * failed */
  if (!ok) {
    struct pollfd wait = {.fd = fd, .events = POLLIN};
    int           status;
    do {
      status = poll(&wait, 1, -1);
    } while (status < 0 && errno == EINTR);
    ok = status > 0 && (wait.revents & POLLIN);
  }
  close(fd);
  return ok;
#else
  return false;
#endif
}

static void _drop_image(struct vt_render_image_t *image) {
  struct vt_render_t    *renderer = image->renderer;
  struct cached_image_t *entry = _lookup(renderer, image->buffer);
  if (entry && entry->image.texture == image->image.texture)
    _return_entry(renderer, entry);
  else
    rn_texture_release(renderer->state, &image->image);
  vt_buffer_unref(image->buffer);
  *image = (struct vt_render_image_t){0};
}

bool vt_render_get_fence(struct vt_render_t *renderer, int *fd) {
#ifdef VT_HAS_VULKAN
  uint64_t submitted, completed;

  if (!renderer || !fd || renderer->backend != RN_RENDER_BACKEND_VULKAN ||
      rn_vk_submission_status(renderer->state, &submitted, &completed) != RN_OK)
    return false;

  if (submitted == completed) {
    *fd = -1;
    return true;
  }

  /* the same submission protects both the output and all sampled leases */
  if (renderer->fence_submission != submitted) {
    if (renderer->fence_fd >= 0)
      close(renderer->fence_fd);

    renderer->fence_fd = -1;

    if (rn_vk_export_render_fence(renderer->state, &renderer->fence_fd) !=
        RN_OK)
      return false;

    renderer->fence_submission = submitted;
  }

  *fd = renderer->fence_fd;
  return true;
#else
  (void)renderer;
  (void)fd;
  return false;
#endif
}

bool vt_render_release(struct vt_render_image_t *image) {
  if (!image || !image->renderer)
    return true;
  if (rn_state_frame_active(image->renderer->state)) {
    errno = EBUSY;
    return false;
  }
  if (!_current(image->renderer)) {
    errno = EINVAL;
    return false;
  }

  if (!_protect_reads(image)) {
    errno = EIO;
    return false;
  }
  image->renderer->images--;
  _drop_image(image);
  return true;
}

rn_result_t vt_render_import(struct vt_render_t       *renderer,
                             struct vt_buffer_t       *buffer,
                             struct vt_render_image_t *out) {
  const struct vt_buffer_info_t *info = vt_buffer_get_info(buffer);
  if (!renderer || !out || !info || !info->width || !info->height ||
      !info->planes || info->planes > 4 ||
      (out->renderer && out->renderer != renderer))
    return RN_ERROR_INVALID_ARGUMENT;

  if (!_current(renderer) || rn_state_frame_active(renderer->state))
    return RN_ERROR_BAD_STATE;

  if (out->buffer == buffer) {
#ifdef VT_HAS_VULKAN
    /* reaquire the dmabuf when vulkan is used because runara releases ownership
     * of the images after each submission. */
    if (renderer->backend == RN_RENDER_BACKEND_VULKAN && info->dmabuf)
      return rn_vk_image_acquire_dmabuf(renderer->state, &out->image,
                                        info->acquire_fence);
#endif
    return RN_OK;
  }

  if (!_protect_reads(out))
    return RN_ERROR_BACKEND;

  const struct vt_buffer_info_t *old = vt_buffer_get_info(out->buffer);
  bool                           reuse = old && !old->dmabuf && !info->dmabuf &&
               old->width == info->width && old->height == info->height &&
               old->format == info->format;

  /* Damage is relative to the preceding frame of this surface. */
  const struct vt_geometry_t rect = info->damage;
  const struct rn_box_u32_t  box = {rect.x, rect.y, rect.width, rect.height};
  const struct rn_box_u32_t *damage = NULL;

  /* supply damage if the buffer has been reused and we are certain that the
   * contents of the last frame have already been persisted. */
  if (reuse && vt_buffer_follows(buffer, out->buffer) && rect.x >= 0 &&
      rect.y >= 0 && rect.width > 0 && rect.height > 0 &&
      box.x + box.width <= info->width && box.y + box.height <= info->height)
    damage = &box;

  struct vt_render_image_t next = reuse ? *out : (struct vt_render_image_t){0};
  next.renderer = renderer;
  next.buffer = vt_buffer_ref(buffer);

  struct cached_image_t *entry = _lookup(renderer, buffer);
  rn_result_t            result = RN_ERROR_INVALID_ARGUMENT;
  if (entry) {
    /* this should not happen for cache hits. */
    if (entry->image.width != info->width ||
        entry->image.height != info->height)
      goto fail;

    next.image = entry->image;

    /* only reacquire the cached DMA-BUF without re-importing it */
#ifdef VT_HAS_VULKAN
    if (renderer->backend == RN_RENDER_BACKEND_VULKAN)
      result = rn_vk_image_acquire_dmabuf(renderer->state, &next.image,
                                          info->acquire_fence);
#endif
#ifdef VT_HAS_OPENGL
    if (renderer->backend == RN_RENDER_BACKEND_OPENGL) {
      result = rn_gl_image_acquire_dmabuf(renderer->state, &next.image,
                                          info->acquire_fence);
      next.gl_texture = rn_gl_image_texture(renderer->state, &next.image);
    }
#endif

    if (result != RN_OK)
      goto fail;

    if (!entry->users)
      renderer->idle_count--;
    entry->users++;

    wl_list_remove(&entry->link);
    wl_list_insert(&renderer->cache, &entry->link);
  } else {
    bool  cached = false;
    void *pixels = NULL;
    if (!info->dmabuf) {
      /* TODO: SHM importing needs to be reworked completely. */
      struct stat st;
      if (info->planes != 1 || !info->size ||
          (info->format != WL_SHM_FORMAT_ARGB8888 &&
           info->format != WL_SHM_FORMAT_XRGB8888) ||
          fstat(info->fds[0], &st) < 0 || st.st_size < info->size)
        goto fail;
      pixels =
          _render_map_shm(renderer, info->fds[0], &st, info->size, &cached);
      if (pixels == MAP_FAILED) {
        result = RN_ERROR_BACKEND;
        goto fail;
      }
    }

    result = RN_ERROR_BACKEND;

    /* import uncached DMA-BUFs */
#ifdef VT_HAS_VULKAN
    if (renderer->backend == RN_RENDER_BACKEND_VULKAN)
      result = _vk_import(&next, info, pixels, damage);
#endif
#ifdef VT_HAS_OPENGL
    if (renderer->backend == RN_RENDER_BACKEND_OPENGL)
      result = _gl_import(&next, info, pixels, damage);
#endif

    if (pixels && !cached)
      munmap(pixels, info->size);
    if (result != RN_OK)
      goto fail;

    /* cache the imported DMA-BUF */
    _cache(&next);
  }

  /* unref the old buffer on reuse */
  if (reuse) {
    vt_buffer_unref(out->buffer);
  } else if (out->renderer) {
    /* drop the old image if it is not being reused */
    _drop_image(out);
  } else {
    renderer->images++;
  }

  /* assign the new image */
  *out = next;
  return RN_OK;

fail:
  if (!reuse && !entry && next.image.width)
    rn_texture_release(renderer->state, &next.image);
  vt_buffer_unref(next.buffer);
  return result;
}

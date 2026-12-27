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

#include "render.h"
#include "../../internal.h"

#include <errno.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <wayland-client-protocol.h>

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
  for (uint32_t i = 0; i < info->planes; i++)
    desc.planes[i] = (struct rn_vk_dmabuf_plane_t){
        info->fds[i], info->offsets[i], info->strides[i]};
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
    for (uint32_t i = 0; i < info->planes; i++)
      desc.planes[i] = (struct rn_gl_dmabuf_plane_t){
          info->fds[i], info->offsets[i], info->strides[i]};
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
    result = rn_gl_image_upload_shm(state, &desc, damage, damage ? 1 : 0,
                                    &out->image);
  }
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

  renderer->owns_state = external != NULL;
  renderer->state = runara ? runara : rn_state_init_for_importing(external);
  if (!renderer->state) {
    free(renderer);
    errno = EINVAL;
    return NULL;
  }
  renderer->backend = rn_state_get_backend(renderer->state);
#ifdef VT_HAS_OPENGL
  if (renderer->backend == RN_RENDER_BACKEND_OPENGL &&
      rn_gl_prepare_imports(renderer->state) != RN_OK) {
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

  if (renderer->owns_state)
    rn_state_fini(renderer->state);
  free(renderer);
  return true;
}

static void _clear_image(struct vt_render_image_t *image) {
#ifdef VT_HAS_OPENGL
  if (image->gl_texture && vt_buffer_get_info(image->buffer)->dmabuf) {
    int fd = rn_gl_export_release_fence(image->renderer->state);
    if (fd >= 0) {
      vt_buffer_add_release_fence(image->buffer, fd);
      close(fd);
    }
  }
#endif
  if (image->image.width)
    rn_texture_release(image->renderer->state, &image->image);
  vt_buffer_unref(image->buffer);
  *image = (struct vt_render_image_t){0};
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

  image->renderer->images--;
  _clear_image(image);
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
    /* Runara releases ownership of imported images after each submission. */
    if (renderer->backend == RN_RENDER_BACKEND_VULKAN && info->dmabuf)
      return rn_vk_image_acquire_dmabuf(renderer->state, &out->image,
                                        info->acquire_fence);
#endif
    return RN_OK;
  }

  const struct vt_buffer_info_t *old = vt_buffer_get_info(out->buffer);
  bool                           reuse = old && !old->dmabuf && !info->dmabuf &&
               old->width == info->width && old->height == info->height &&
               old->format == info->format;
  /* Damage is relative to the preceding frame of this surface. */
  const struct vt_geometry_t rect = info->damage;
  const struct rn_box_u32_t  box = {rect.x, rect.y, rect.width, rect.height};
  const struct rn_box_u32_t *damage = NULL;
  if (reuse && vt_buffer_follows(buffer, out->buffer) && rect.x >= 0 &&
      rect.y >= 0 && rect.width > 0 && rect.height > 0 &&
      box.x + box.width <= info->width && box.y + box.height <= info->height)
    damage = &box;

  struct vt_render_image_t next = reuse ? *out : (struct vt_render_image_t){0};
  next.renderer = renderer;
  next.buffer = vt_buffer_ref(buffer);

  void       *pixels = NULL;
  rn_result_t result = RN_ERROR_INVALID_ARGUMENT;
  if (!info->dmabuf) {
    struct stat st;
    if (info->planes != 1 || !info->size ||
        (info->format != WL_SHM_FORMAT_ARGB8888 &&
         info->format != WL_SHM_FORMAT_XRGB8888) ||
        fstat(info->fds[0], &st) < 0 || st.st_size < info->size)
      goto fail;
    pixels = mmap(NULL, info->size, PROT_READ, MAP_SHARED, info->fds[0], 0);
    if (pixels == MAP_FAILED) {
      result = RN_ERROR_BACKEND;
      goto fail;
    }
  }

  result = RN_ERROR_BACKEND;
#ifdef VT_HAS_VULKAN
  if (renderer->backend == RN_RENDER_BACKEND_VULKAN)
    result = _vk_import(&next, info, pixels, damage);
#endif
#ifdef VT_HAS_OPENGL
  if (renderer->backend == RN_RENDER_BACKEND_OPENGL)
    result = _gl_import(&next, info, pixels, damage);
#endif
  if (pixels)
    munmap(pixels, info->size);
  if (result != RN_OK)
    goto fail;

  if (reuse) {
    vt_buffer_unref(out->buffer);
  } else if (out->renderer) {
    _clear_image(out);
  } else {
    renderer->images++;
  }
  *out = next;
  return RN_OK;

fail:
  if (reuse)
    vt_buffer_unref(next.buffer);
  else
    _clear_image(&next);
  return result;
}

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

#include "../../internal.h"
#include "render.h"

#include <errno.h>
#include <stdlib.h>
#include <unistd.h>
#include <wayland-client.h>

#ifdef VT_HAS_OPENGL
#include <EGL/egl.h>
#include <wayland-egl.h>
#endif

#ifdef VT_HAS_VULKAN
#include <runara/vulkan.h>
#include <vulkan/vulkan_wayland.h>
#endif

struct vt_render_shell_t {
  struct vt_state_t              *state;
  struct wl_region               *empty_input;
  struct wl_list                  targets;
  struct rn_state_t              *runara;
  struct vt_render_t             *imports;
  const struct vt_render_frame_t *frame;
  bool                            vulkan, external, prepared;
#ifdef VT_HAS_OPENGL
  EGLDisplay egl;
  EGLConfig  config;
  EGLContext context;
#endif
};

#ifdef VT_HAS_VULKAN
struct slot {
  rn_vk_target_handle_t handle;
  struct wl_buffer     *buffer;
  bool                  busy;
};
#endif

struct vt_render_target_t {
  struct vt_render_shell_t  *renderer;
  struct wl_list             link;
  struct vt_output_t        *output;
  struct wl_surface         *surface;
  struct rn_damage_target_t *damage;
  uint32_t                   width, height;
#ifdef VT_HAS_VULKAN
  struct rn_vk_managed_surface_t *vk;
  struct slot                     slots[3];
  unsigned                        index;
#endif
#ifdef VT_HAS_OPENGL
  struct wl_egl_window *window;
  EGLSurface            egl;
#endif
};

#ifdef VT_HAS_VULKAN
static void               _release_slot(void *data, struct wl_buffer *buffer);
static bool               _import_slots(struct vt_render_shell_t  *r,
                                        struct vt_render_target_t *target);
static bool               _select_slot(struct vt_render_shell_t  *r,
                                       struct vt_render_target_t *target);
static bool               _present_slot(struct vt_render_shell_t  *r,
                                        struct vt_render_target_t *target, uint32_t serial,
                                        bool partial);
static const char *const *_instance_extensions(void *data, uint32_t *count);
static VkResult           _create_surface(void *data, VkInstance instance,
                                          VkSurfaceKHR *surface);
static void _framebuffer_size(void *data, uint32_t *width, uint32_t *height);
static void _prepare_frame(void *data);
static bool _init_vulkan(struct vt_render_shell_t *r);
#endif
#ifdef VT_HAS_OPENGL
static bool _init_egl(struct vt_render_shell_t *r);
static bool _select_egl(struct vt_render_shell_t  *r,
                        struct vt_render_target_t *target);
#endif
static bool _init(struct vt_render_shell_t *r, bool vulkan);
static void _destroy_target(struct vt_render_target_t *target);
static struct vt_render_target_t *_create_target(struct vt_render_shell_t *r,
                                                 struct vt_output_t *output);
static bool                       _select_target(struct vt_render_shell_t  *r,
                                                 struct vt_render_target_t *target);
static bool                       _finish(struct vt_render_shell_t *r);
static bool                       _render_frame(struct vt_render_shell_t       *r,
                                                struct vt_render_target_t      *target,
                                                const struct vt_render_frame_t *frame);

#ifdef VT_HAS_VULKAN
static void _release_slot(void *data, struct wl_buffer *buffer) {
  (void)buffer;
  struct slot *slot = data;
  slot->busy = false;
}

static bool _import_slots(struct vt_render_shell_t  *r,
                          struct vt_render_target_t *target) {
  struct vt_output_buffer_t buffers[3];

  if (!vt_output_share_buffers(target->output, buffers))
    return false;

  static const struct wl_buffer_listener listener = {.release = _release_slot};
  bool                                   ok = true;

  for (unsigned i = 0; i < 3; i++) {
    struct slot               *slot = &target->slots[i];
    struct vt_output_buffer_t *b = &buffers[i];

    /* only the first slot was acquired for us by get_buffers */
    slot->busy = i != 0;
    slot->buffer = b->buffer;
    slot->handle = RN_VK_INVALID_TARGET;
    wl_buffer_add_listener(b->buffer, &listener, slot);

    struct rn_vk_dmabuf_desc_t desc = {
        .width = target->width,
        .height = target->height,
        .format = b->format,
        .modifier = b->modifier,
        .plane_count = b->planes,
        .acquire_fence_fd = -1,
    };

    for (unsigned p = 0; p < b->planes; p++)
      desc.planes[p] =
          (struct rn_vk_dmabuf_plane_t){b->fd, b->offsets[p], b->strides[p]};

    /* even if one import fails, we own all three buffers and fds */
    ok = ok &&
         rn_vk_target_from_dmabuf(r->runara, &desc, &slot->handle) == RN_OK;
    close(b->fd);
  }

  return ok &&
         rn_damage_target_create(r->runara, NULL, &target->damage) == RN_OK;
}

static bool _select_slot(struct vt_render_shell_t  *r,
                         struct vt_render_target_t *target) {
  if (!target->damage && !_import_slots(r, target))
    return false;

  for (unsigned i = 0; i < 3; i++) {
    target->index = (target->index + 1) % 3;
    struct slot *slot = &target->slots[target->index];

    if (!slot->busy)
      return rn_vk_target_set(r->runara, slot->handle) == RN_OK;
  }

  return false;
}

static bool _present_slot(struct vt_render_shell_t  *r,
                          struct vt_render_target_t *target, uint32_t serial,
                          bool partial) {
  struct slot *slot = &target->slots[target->index];
  int          fd;

  if (!vt_render_get_fence(r->imports, &fd))
    return false;

  if (partial && fd >= 0) {
    slot->busy =
        vt_output_present_buffer(target->output, slot->buffer, serial, fd);
  } else {
    if (fd >= 0 && !vt_output_set_render_fence(target->output, fd))
      return false;

    slot->busy = partial ? vt_output_present(target->output, slot->buffer)
                         : vt_output_present_damage(
                               target->output, slot->buffer, serial, NULL, 0);
  }

  return slot->busy;
}

static const char *const *_instance_extensions(void *data, uint32_t *count) {
  (void)data;
  static const char *const names[] = {VK_KHR_SURFACE_EXTENSION_NAME,
                                      VK_KHR_WAYLAND_SURFACE_EXTENSION_NAME};
  *count = 2;
  return names;
}

static VkResult _create_surface(void *data, VkInstance instance,
                                VkSurfaceKHR *surface) {
  struct vt_render_target_t          *target = data;
  const VkWaylandSurfaceCreateInfoKHR info = {
      .sType = VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR,
      .display = wl_proxy_get_display((struct wl_proxy *)target->surface),
      .surface = target->surface,
  };
  return vkCreateWaylandSurfaceKHR(instance, &info, NULL, surface);
}

static void _framebuffer_size(void *data, uint32_t *width, uint32_t *height) {
  struct vt_render_target_t *target = data;
  *width = target->width;
  *height = target->height;
}

static void _prepare_frame(void *data) {
  struct vt_render_shell_t       *r = data;
  const struct vt_render_frame_t *frame = r->frame;
  r->prepared =
      !frame->prepare || frame->prepare(r->imports, true, frame->data);
}

static bool _init_vulkan(struct vt_render_shell_t *r) {
  const struct rn_vk_init_options_t vk = {
      .user = r,
      .mode = r->external ? RN_VK_TARGET_EXTERNAL : RN_VK_TARGET_MANAGED,
      .external_format = VK_FORMAT_B8G8R8A8_UNORM,
      .instance_extensions = r->external ? NULL : _instance_extensions,
      .prepare_frame = _prepare_frame,
      .enable_dmabuf_import = true,
      .enable_render_fence_export = true,
  };
  r->runara = rn_state_init(&(struct rn_init_options_t){
      .render_backend = RN_RENDER_BACKEND_VULKAN,
      .enable_damage = true,
      .vk_options = &vk,
  });

  if (!r->runara)
    return false;

  const struct rn_vk_dmabuf_format_t *formats;
  size_t                              count;

  if (rn_vk_dmabuf_formats(r->runara, &formats, &count) == RN_OK && count)
    r->imports = vt_render_init(
        &(struct vt_renderer_init_options_t){.runara = r->runara});

  if (!r->imports) {
    rn_state_fini(r->runara);
    r->runara = NULL;
    return false;
  }

  r->vulkan = true;
  return true;
}
#endif

#ifdef VT_HAS_OPENGL
static bool _init_egl(struct vt_render_shell_t *r) {
  r->egl = eglGetDisplay((EGLNativeDisplayType)vt_get_display(r->state));

  if (!eglInitialize(r->egl, NULL, NULL) || !eglBindAPI(EGL_OPENGL_API))
    return false;

  const EGLint config[] = {
      EGL_SURFACE_TYPE,
      EGL_WINDOW_BIT,
      EGL_RENDERABLE_TYPE,
      EGL_OPENGL_BIT,
      EGL_STENCIL_SIZE,
      8,
      EGL_RED_SIZE,
      8,
      EGL_GREEN_SIZE,
      8,
      EGL_BLUE_SIZE,
      8,
      EGL_NONE,
  };
  EGLint count;

  if (!eglChooseConfig(r->egl, config, &r->config, 1, &count) || !count)
    return false;

  const EGLint attrs[] = {
      EGL_CONTEXT_MAJOR_VERSION,
      3,
      EGL_CONTEXT_MINOR_VERSION,
      3,
      EGL_CONTEXT_OPENGL_PROFILE_MASK,
      EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT,
      EGL_NONE,
  };
  r->context = eglCreateContext(r->egl, r->config, EGL_NO_CONTEXT, attrs);
  return r->context != EGL_NO_CONTEXT;
}

static bool _select_egl(struct vt_render_shell_t  *r,
                        struct vt_render_target_t *target) {
  if (!target->window) {
    target->window =
        wl_egl_window_create(target->surface, target->width, target->height);

    if (!target->window)
      return false;

    target->egl = eglCreateWindowSurface(
        r->egl, r->config, (EGLNativeWindowType)target->window, NULL);
  }

  if (target->egl == EGL_NO_SURFACE)
    return false;

  if (eglGetCurrentSurface(EGL_DRAW) != target->egl &&
      !eglMakeCurrent(r->egl, target->egl, target->egl, r->context))
    return false;

  if (target->damage)
    return true;

  if (!r->runara) {
    r->runara = rn_state_init(&(struct rn_init_options_t){
        .render_backend = RN_RENDER_BACKEND_OPENGL,
        .enable_damage = true,
        .gl_load_proc = (rn_gl_load_proc)eglGetProcAddress,
    });

    if (!r->runara)
      return false;

    r->imports = vt_render_init(
        &(struct vt_renderer_init_options_t){.runara = r->runara});

    if (!r->imports) {
      rn_state_fini(r->runara);
      r->runara = NULL;
      return false;
    }
  }

  eglSwapInterval(r->egl, 0);
  return rn_gl_egl_damage_target_create(r->runara, r->egl, target->egl,
                                        &target->damage) == RN_OK;
}
#endif

static bool _init(struct vt_render_shell_t *r, bool vulkan) {
#ifdef VT_HAS_VULKAN
  if (vulkan) {
    if (_init_vulkan(r))
      return true;

    if (r->external) {
      r->external = false;
      if (_init_vulkan(r))
        return true;
    }
  }
#else
  (void)vulkan;
#endif

#ifdef VT_HAS_OPENGL
  return _init_egl(r);
#else
  (void)r;
  return false;
#endif
}

static void _destroy_target(struct vt_render_target_t *target) {
  struct vt_render_shell_t *r = target->renderer;

  if (target->damage)
    rn_damage_target_destroy(r->runara, target->damage);
#ifdef VT_HAS_VULKAN
  for (unsigned i = 0; i < 3; i++) {
    struct slot *slot = &target->slots[i];

    if (slot->buffer) {
      if (slot->handle != RN_VK_INVALID_TARGET)
        rn_vk_target_unregister(r->runara, slot->handle);

      wl_buffer_destroy(slot->buffer);
    }
  }

  if (target->vk)
    rn_vk_surface_destroy(r->runara, target->vk);
#endif
#ifdef VT_HAS_OPENGL
  if (target->egl && eglGetCurrentSurface(EGL_DRAW) == target->egl)
    eglMakeCurrent(r->egl, EGL_NO_SURFACE, EGL_NO_SURFACE, r->context);

  if (target->egl)
    eglDestroySurface(r->egl, target->egl);

  if (target->window)
    wl_egl_window_destroy(target->window);
#endif
  target->output->target = NULL;
  target->output->destroy_target = NULL;
  wl_list_remove(&target->link);
  free(target);
}

static struct vt_render_target_t *_create_target(struct vt_render_shell_t *r,
                                                 struct vt_output_t *output) {
  struct wl_surface *surface = vt_output_get_surface(output);

  if (!surface)
    return NULL;

  /* an empty region leaves input with the windows underneath */

  /* TODO: The server should do this internally, it should automatically treat
   * shells as having empty input. */
  if (!r->empty_input)
    r->empty_input = wl_compositor_create_region(output->shell->compositor);

  if (!r->empty_input)
    return NULL;

  struct vt_render_target_t *target = calloc(1, sizeof(*target));

  if (!target)
    return NULL;

  wl_surface_set_input_region(surface, r->empty_input);
  target->renderer = r;
  target->output = output;
  target->surface = surface;
  vt_output_get_size(output, &target->width, &target->height);
  wl_list_insert(&r->targets, &target->link);
  output->target = target;
  output->destroy_target = _destroy_target;
  return target;
}

static bool _select_target(struct vt_render_shell_t  *r,
                           struct vt_render_target_t *target) {

  /* selects the output to render to effectively, because our created targets
   * are targeting the server's output buffers. */
#ifdef VT_HAS_VULKAN
  if (r->external) {
    /* select and lazily import the external output DMA-BUFs to render to, if
     * using external Vulkan render targets. */
    if (!_select_slot(r, target))
      return false;
  } else if (r->vulkan) {
    if (!target->vk) {
      /* lazily create managed runara surface for output target. This is
       * effectively wayland vkKHR surface plubming. */
      const struct rn_vk_surface_impl_t impl = {
          .user = target,
          .create_vk_surface = _create_surface,
          .framebuffer_size = _framebuffer_size,
          /* the server already paces damage on this output's page flips */
          .disable_vsync = true,
          .allow_vsync_fallback = true,
      };

      if (rn_vk_surface_create(r->runara, &impl, &target->vk) != RN_OK ||
          rn_damage_target_create(r->runara, NULL, &target->damage) != RN_OK)
        return false;
    }

    rn_vk_surface_set_current(r->runara, target->vk);
  }
#endif
#ifdef VT_HAS_OPENGL
  /* select and lazily create EGL window surface and runara damage target */
  if (!r->vulkan && !_select_egl(r, target))
    return false;
#endif

  /* set canvas bounds and damage target in runara's high-level state. */
  rn_canvas_set_bounds(
      r->runara, &(struct rn_box_u32_t){0, 0, target->width, target->height});
  return rn_damage_target_set(r->runara, target->damage) == RN_OK;
}

static bool _finish(struct vt_render_shell_t *r) {
  if (r->frame || (r->imports && r->imports->images) ||
      rn_state_frame_active(r->runara)) {
    errno = EBUSY;
    return false;
  }

  struct vt_render_target_t *target, *next;
  wl_list_for_each_safe(target, next, &r->targets, link)
      _destroy_target(target);

  if (!vt_render_fini(r->imports))
    return false;

  r->imports = NULL;

  if (r->runara)
    rn_state_fini(r->runara);

  r->runara = NULL;
  r->vulkan = false;
  r->external = false;
#ifdef VT_HAS_OPENGL
  if (r->egl) {
    eglMakeCurrent(r->egl, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);

    if (r->context)
      eglDestroyContext(r->egl, r->context);

    eglTerminate(r->egl);
    r->egl = EGL_NO_DISPLAY;
    r->context = EGL_NO_CONTEXT;
  }
#endif

  return true;
}

static bool _render_frame(struct vt_render_shell_t       *r,
                          struct vt_render_target_t      *target,
                          const struct vt_render_frame_t *frame) {
  if (!_select_target(r, target)) {
    /* a retry must not reuse a half-imported buffer pool */
    _destroy_target(target);
    return false;
  }

  struct rn_state_t        *rn = r->runara;
  struct vt_output_t       *output = target->output;
  uint32_t                  serial = frame->serial;
  const struct rn_damage_t *damage = frame->damage;
  struct rn_damage_t        batch;

  if (!serial && !damage && output->damage_serial) {
    serial = output->damage_serial;

    if (output->active && !output->redraw) {
      /* both use x, y, width, height in output pixels */
      _Static_assert(sizeof(struct vt_geometry_t) ==
                         sizeof(struct rn_damage_rect_t),
                     "incompatible damage rectangles");
      batch.rects = output->damage.data;
      batch.count = output->damage.size / sizeof(*batch.rects);
      damage = &batch;
    }
  }

  /* without a damage batch we can't know if the server used this slot */
  if (r->external && (!serial || !output->active || output->redraw))
    damage = NULL;

  r->prepared = true;

  /* only Vulkan knows the acquired image's repair region during prepare.
   * TODO: FIX!!!!!*/
  if (!r->vulkan && frame->prepare &&
      !frame->prepare(r->imports, false, frame->data))
    return false;

  if (rn_set_frame_damage(rn, damage) != RN_OK || rn_begin(rn) != RN_OK)
    return false;

  bool ok = r->prepared && frame->draw(rn, frame->data);

  /* the window system swap commits the buffer, so ack before rn_end */
  if (ok && !r->external && serial && !rn_frame_skipped(rn))
    ok = vt_output_ack_damage(output, serial);

  if (rn_end(rn) != RN_OK || !ok || rn_frame_skipped(rn))
    return false;

#ifdef VT_HAS_VULKAN
  if (r->external)
    return _present_slot(r, target, serial, serial && damage);
#endif

  output->active = true;
  output->redraw = false;
  return true;
}

struct vt_render_shell_t *vt_render_shell_init(struct vt_state_t *state) {
  if (!state || state->borrowed) {
    errno = EINVAL;
    return NULL;
  }

  struct vt_render_shell_t *r = calloc(1, sizeof(*r));
  if (!r)
    return NULL;

  r->state = state;
  wl_list_init(&r->targets);
#ifdef VT_HAS_VULKAN
  r->external = true;
#endif

  if (!_init(r, true)) {
    vt_render_shell_fini(r);
    return NULL;
  }

  return r;
}

bool vt_render_frame(struct vt_render_shell_t *r, struct vt_output_t *output,
                     const struct vt_render_frame_t *frame) {
  if (!r || r->frame || !output || output->shell != r->state->session ||
      !output->width || !output->height || !frame || !frame->draw ||
      (frame->serial && output->damage_serial != frame->serial) ||
      (output->target && output->target->renderer != r)) {
    errno = EINVAL;
    return false;
  }

  if (!output->tracking && !frame->damage)
    _vt_output_track_damage(output);

  struct vt_render_target_t *target = output->target;
  if (!target)
    target = _create_target(r, output);

  if (!target) {
    errno = EIO;
    return false;
  }

#ifdef VT_HAS_VULKAN
  if (r->external && target->slots[0].busy && target->slots[1].busy &&
      target->slots[2].busy) {
    /* a manual redraw can come between server damage batches */
    if (output->tracking && !output->damage_serial)
      vt_output_request_frame(output);

    errno = EAGAIN;
    return false;
  }
#endif

  r->frame = frame;
  bool ok = _render_frame(r, target, frame);
  r->frame = NULL;

  if (!ok)
    errno = EIO;

  return ok;
}

bool vt_render_shell_direct(const struct vt_render_shell_t *r) {
  return r && r->external;
}

bool vt_render_shell_fallback(struct vt_render_shell_t *r) {
  if (!r || !r->vulkan)
    return false;

  bool managed = r->external;
  return _finish(r) && _init(r, managed);
}

bool vt_render_shell_fini(struct vt_render_shell_t *r) {
  if (!r)
    return true;

  if (!_finish(r))
    return false;

  if (r->empty_input)
    wl_region_destroy(r->empty_input);

  free(r);
  return true;
}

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

#pragma once

#include <runara/runara.h>
#include <vortex-client/vortex.h>

struct vt_render_t;

#ifdef VT_RENDER_VULKAN
#include <runara/vulkan.h>
typedef struct rn_vk_import_options_t vt_external_renderer_options_t;
#else
#include <runara/opengl.h>
typedef struct rn_gl_import_options_t vt_external_renderer_options_t;
#endif

/* Supply exactly one source for rendering. A Runara state is borrowed directly.
 * For a custom engine, supply EGL handles or define VT_RENDER_VULKAN before
 * including this header and supply Vulkan handles instead. */
struct vt_renderer_init_options_t {
  struct rn_state_t                    *runara;
  const vt_external_renderer_options_t *external;
};

/* Backend-neutral library entry point used by vt_render_init(). */
struct vt_render_t *
vt_render_init_impl(struct rn_state_t                *runara,
                    const struct rn_import_options_t *external);

/* Initialize the renderer of the render module.
 * Returns NULL and sets errno on failure. Keep the borrowed state or
 * native handles alive through vt_render_fini(). For OpenGL keep the
 * supplied EGL context current when using the renderer.
 */
static inline struct vt_render_t *
vt_render_init(const struct vt_renderer_init_options_t *options) {
  if (!options || !options->external)
    return vt_render_init_impl(options ? options->runara : NULL, NULL);

  const struct rn_import_options_t external = {
#ifdef VT_RENDER_VULKAN
      .vulkan = options->external,
#else
      .opengl = options->external,
#endif
  };
  return vt_render_init_impl(options->runara, &external);
}

/* Borrow the Runara state used for imports. With external handles it is
 * an import-only state. Do not call rn_state_fini() on the returned state, as
 * it is not yours. */
struct rn_state_t *vt_render_get_state(const struct vt_render_t *renderer);

/* Tear down an initialized renderer between frames. Release all images first.
 * Returns false with EBUSY if images remain or EINVAL if the original
 * EGL context is not current. Borrowed resources stay with the caller. */
bool vt_render_fini(struct vt_render_t *renderer);

/* A Runara image and the Vortex buffer it samples.
 * Initialize to zero. Draw with image on the supplied Runara state or
 * sample gl_texture directly in a custom GL engine. For Vulkan, call
 * rn_vk_image_get_handles(vt_render_get_state(renderer), &image, &handles).
 * Leave the ownership fields alone.
 * The handle owns its resources. Do not copy it or release image separately.
 */
struct vt_render_image_t {
  struct rn_image_t   image;
  struct vt_render_t *renderer;
  struct vt_buffer_t *buffer;
  uint32_t            gl_texture;
};

/* Import a buffer for sampling.
 *
 * Reuse one handle per surface. Call before each frame that samples the
 * buffer, or from Runara's Vulkan prepare_frame callback. The renderer
 * caches DMA-BUF textures across leases and handles synchronization.
 *
 * For external Vulkan, submit the engine's work on the supplied graphics
 * queue between rn_vk_import_begin() and rn_vk_import_end(). Vulkan needs
 * enable_dmabuf_import for DMA-BUF. On a Runara-owned device, enable
 * enable_render_fence_export to return leases without a queue wait.
 * OpenGL needs EGLImage import support for DMA-BUF.
 *
 * Consecutive ARGB8888 or XRGB8888 SHM frames upload only damaged pixels
 * when size and format match. Skipped frames trigger a full upload.
 * A failed import leaves the previous image intact.
 */
rn_result_t vt_render_import(struct vt_render_t       *renderer,
                             struct vt_buffer_t       *buffer,
                             struct vt_render_image_t *out);

/* Release the image handle and its buffer lease between frames.
 * Cached textures can remain resident until eviction or vt_render_fini().
 * Call before destroying the renderer or closing the Vortex connection.
 * Returns false during a frame or if the original EGL context is not current.
 * Releasing an empty handle is a no-op.
 */
bool vt_render_release(struct vt_render_image_t *image);

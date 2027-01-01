#pragma once

#include <sys/types.h>
#include <vortex-client/render.h>
#include <wayland-util.h>

struct vt_render_t {
  struct rn_state_t     *state;
  enum rn_backend_type_t backend;
  size_t                 images;
  struct wl_list         cache;
  size_t                 idle_count;
  uint64_t               fence_submission;
  int                    fence_fd;
  bool                   owns_state;
};

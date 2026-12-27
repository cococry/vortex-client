#pragma once

#include <vortex-client/render.h>

struct vt_render_t {
  struct rn_state_t     *state;
  enum rn_backend_type_t backend;
  size_t                 images;
  bool                   owns_state;
};

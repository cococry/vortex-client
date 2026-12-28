#pragma once

#include <sys/types.h>
#include <vortex-client/render.h>
#include <wayland-util.h>

enum { MAX_SHM_MAPPINGS = 16 };

struct shm_mapping_t {
  dev_t  device;
  ino_t  inode;
  size_t size;
  void  *pixels;
};

struct vt_render_t {
  struct rn_state_t     *state;
  enum rn_backend_type_t backend;
  size_t                 images;
  struct wl_list         cache;
  size_t                 idle_count;
  uint64_t               fence_submission;
  int                    fence_fd;
  struct shm_mapping_t   mappings[MAX_SHM_MAPPINGS];
  unsigned               next_mapping;
  bool                   owns_state;
};

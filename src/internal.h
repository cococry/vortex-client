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

#include <sys/socket.h>
#include <sys/types.h>
#include <sys/un.h>
#include <vortex-client/vortex.h>

struct vt_session_t;

struct vt_state_t {
  struct wl_display   *display;
  struct vt_session_t *session;
  bool                 borrowed, blocked;
  pid_t                server;
  char                 socket_name[sizeof(((struct sockaddr_un *)0)->sun_path)];
};

__attribute__((visibility("hidden"))) void
vt_session_finish(struct vt_state_t *state);

#include <wayland-util.h>

struct vt_session_t {
  struct vt_shell_v1       *proxy;
  struct vt_window_list_v1 *observer;
  struct wl_registry       *registry;
  struct wl_callback       *discovery;
  bool                      read_only;
  struct vt_keybinds_v1    *keybinds;
  struct vt_listener_t      listener;
  void                     *data;
  struct wl_list            windows, history, bindings, outputs;
  struct wl_compositor     *compositor;
  struct vt_window_t       *focused, *pointer, *focus_target;
  uint32_t                  serial;
  uint64_t                  buffer_namespace;
  bool                      pending, dirty, manual_commit;
  bool                      focus_staged, focus_pending;
  int                       error;
};

struct vt_output_t {
  struct vt_session_t       *shell;
  struct vt_shell_output_v1 *proxy;
  struct wl_surface         *surface;
  struct wl_list             link;
  struct vt_geometry_t       geometry;
  uint32_t                   width, height, damage_serial;
  struct wl_array            damage;
  bool                       tracking, active, redraw;

  /* the optional render module owns this until resize or removal */
  struct vt_render_target_t *target;
  void (*destroy_target)(struct vt_render_target_t *target);
};

__attribute__((visibility("hidden"))) bool
_vt_output_track_damage(struct vt_output_t *output);

struct vt_window_t {
  void                        *data;
  struct vt_session_t         *shell;
  struct vt_shell_window_v1   *proxy;
  struct vt_window_info_v1    *info;
  char                        *identifier, *title, *app_id;
  struct wl_list               link, history, surfaces;
  struct vt_surface_stream_v1 *stream;
  struct vt_geometry_t         geometry;
  enum vt_window_mode_t        mode;
  bool                         minimized, announced;
};

__attribute__((visibility("hidden"))) void
vt_surface_finish(struct vt_window_t *window);

__attribute__((visibility("hidden"))) bool
vt_buffer_follows(const struct vt_buffer_t *buffer,
                  const struct vt_buffer_t *previous);

__attribute__((visibility("hidden"))) uint64_t
vt_buffer_namespace(const struct vt_buffer_t *buffer);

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

#include "internal.h"
#include "vt-keybinds-v1-client-protocol.h"
#include "vt-surface-v1-client-protocol.h"

#include "vt-shell-v1-client-protocol.h"
#include "vt-window-list-v1-client-protocol.h"
#include <errno.h>
#include <linux/input-event-codes.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>

struct vt_binding_t {
  struct wl_list                      link;
  struct vt_keybind_v1               *key;
  struct vt_shell_pointer_binding_v1 *pointer;
  uint32_t                            code, modifiers;
  vt_key_fn_t                         key_fn;
  vt_pointer_fn_t                     pointer_fn;
  void                               *data;
};

static void                _discovered(void *data, struct wl_callback *callback,
                                       uint32_t serial);
static struct vt_window_t *_create_window(struct vt_session_t *shell);
static void                _announce(struct vt_window_t *window);
static void _set_metadata(struct vt_window_t *window, const char *app_id,
                          const char *title);
static void _set_focus(struct vt_session_t *shell, struct vt_window_t *window);
static void _identifier(void *data, struct vt_shell_window_v1 *proxy,
                        const char *identifier);
static void _metadata(void *data, struct vt_shell_window_v1 *proxy,
                      const char *app_id, const char *title);
static void _observed_window(void *data, struct vt_window_list_v1 *list,
                             struct vt_window_info_v1 *info,
                             const char               *identifier);
static void _observed_focus(void *data, struct vt_window_list_v1 *list,
                            struct vt_window_info_v1 *info);
static void _observed_done(void *data, struct vt_window_list_v1 *list);
static void _observed_metadata(void *data, struct vt_window_info_v1 *info,
                               const char *app_id, const char *title);
static void _observed_geometry(void *data, struct vt_window_info_v1 *info,
                               int32_t x, int32_t y, int32_t width,
                               int32_t height);
static void _observed_state(void *data, struct vt_window_info_v1 *info,
                            uint32_t mode, uint32_t minimized);
static void _observed_ready(void *data, struct vt_window_info_v1 *info);
static void _observed_closed(void *data, struct vt_window_info_v1 *info);
static bool _can_control(const struct vt_session_t *shell);
static bool _commit_ready(const struct vt_state_t *state);
static int  _flush(struct vt_state_t *state);
static int  _dispatch_pending(struct vt_state_t *state);
static int  _handle_events(struct vt_state_t *state, bool wait,
                           const sigset_t *mask);
static void _global(void *data, struct wl_registry *registry, uint32_t name,
                    const char *interface, uint32_t version);
static void _global_remove(void *data, struct wl_registry *registry,
                           uint32_t name);
static void _window(void *data, struct vt_shell_v1 *proxy,
                    struct vt_shell_window_v1 *handle);
static void _output(void *data, struct vt_shell_v1 *proxy,
                    struct vt_shell_output_v1 *handle);
struct target_set_t {
  struct vt_output_buffer_t *buffers;
  unsigned                   count;
  bool                       done, failed;
};

static void _target_buffer(void *data, struct vt_shell_buffers_v1 *set,
                           struct wl_buffer *buffer, int fd, uint32_t format,
                           uint32_t hi, uint32_t lo, struct wl_array *layout);
static void _targets_done(void *data, struct vt_shell_buffers_v1 *set);
static void _configure(void *data, struct vt_shell_output_v1 *proxy, int32_t x,
                       int32_t y, int32_t width, int32_t height,
                       uint32_t pixel_width, uint32_t pixel_height);
static void _damage(void *data, struct vt_shell_output_v1 *proxy,
                    uint32_t serial, struct wl_array *rectangles);
static void _frame(void *data, struct vt_shell_output_v1 *proxy, uint32_t time);
static void _remove_output(void *data, struct vt_shell_output_v1 *proxy);
static void _destroy_output(struct vt_output_t *output);
static void _motion(void *data, struct vt_shell_v1 *proxy, wl_fixed_t x,
                    wl_fixed_t y, uint32_t time);
static void _leave(void *data, struct vt_shell_v1 *proxy);
static void _focused(void *data, struct vt_shell_v1 *proxy,
                     struct vt_shell_window_v1 *handle);
static void _pointer_focus(void *data, struct vt_shell_v1 *proxy,
                           struct vt_shell_window_v1 *handle);
static void _done(void *data, struct vt_shell_v1 *proxy, uint32_t serial);
static void _geometry(void *data, struct vt_shell_window_v1 *proxy, int32_t x,
                      int32_t y, int32_t width, int32_t height);
static void _state(void *data, struct vt_shell_window_v1 *proxy, uint32_t mode,
                   uint32_t minimized);
static void _button(void *data, struct vt_shell_window_v1 *proxy,
                    uint32_t serial, uint32_t button, uint32_t pressed);
static void _interaction_requested(void *data, struct vt_shell_window_v1 *proxy,
                                   uint32_t serial, uint32_t edges);
static void _interaction_finished(void *data, struct vt_shell_window_v1 *proxy);
static void _mode_requested(void *data, struct vt_shell_window_v1 *proxy,
                            uint32_t mode, struct wl_output *output);
static void _minimize_requested(void *data, struct vt_shell_window_v1 *proxy);
static void _activate_requested(void *data, struct vt_shell_window_v1 *proxy);
static void _window_destroy(struct vt_window_t *window);
static void _closed(void *data, struct vt_shell_window_v1 *proxy);
static struct vt_binding_t *_binding_create(struct vt_state_t *state,
                                            uint32_t code, uint32_t modifiers,
                                            bool pointer, void *data);
static void _key_pressed(void *data, struct vt_keybind_v1 *proxy);
static void _key_released(void *data, struct vt_keybind_v1 *proxy);
static void _pointer_event(struct vt_binding_t    *binding,
                           enum vt_binding_event_t event, uint32_t serial,
                           uint32_t time, struct vt_shell_window_v1 *window,
                           wl_fixed_t x, wl_fixed_t y, uint32_t modifiers);
static void _pointer_pressed(void                               *data,
                             struct vt_shell_pointer_binding_v1 *proxy,
                             uint32_t serial, uint32_t time,
                             struct vt_shell_window_v1 *window, wl_fixed_t x,
                             wl_fixed_t y, uint32_t modifiers);
static void _pointer_released(void                               *data,
                              struct vt_shell_pointer_binding_v1 *proxy,
                              uint32_t serial, uint32_t time,
                              struct vt_shell_window_v1 *window, wl_fixed_t x,
                              wl_fixed_t y, uint32_t modifiers);
static void _pointer_cancelled(void                               *data,
                               struct vt_shell_pointer_binding_v1 *proxy);

static const struct wl_callback_listener discovery_listener = {
    .done = _discovered,
};

static const struct vt_window_list_v1_listener observer_listener = {
    .window = _observed_window,
    .focused = _observed_focus,
    .done = _observed_done,
};

static const struct vt_window_info_v1_listener info_listener = {
    .metadata = _observed_metadata,
    .geometry = _observed_geometry,
    .state = _observed_state,
    .ready = _observed_ready,
    .closed = _observed_closed,
};

static const struct wl_registry_listener registry_listener = {
    .global = _global,
    .global_remove = _global_remove,
};

static const struct vt_shell_v1_listener shell_listener = {
    .window = _window,
    .focused = _focused,
    .pointer_focus = _pointer_focus,
    .done = _done,
    .output = _output,
    .pointer_motion = _motion,
    .pointer_leave = _leave,
};

static const struct vt_shell_output_v1_listener output_listener = {
    .configure = _configure,
    .damage = _damage,
    .frame = _frame,
    .removed = _remove_output,
};

static const struct vt_shell_window_v1_listener window_listener = {
    .identifier = _identifier,
    .metadata = _metadata,
    .geometry = _geometry,
    .state = _state,
    .button = _button,
    .interaction_requested = _interaction_requested,
    .interaction_finished = _interaction_finished,
    .mode_requested = _mode_requested,
    .minimize_requested = _minimize_requested,
    .activate_requested = _activate_requested,
    .closed = _closed,
};

static const struct vt_keybind_v1_listener key_listener = {
    .pressed = _key_pressed,
    .released = _key_released,
};

static const struct vt_shell_pointer_binding_v1_listener pointer_listener = {
    .pressed = _pointer_pressed,
    .released = _pointer_released,
    .cancelled = _pointer_cancelled,
};

static void _discovered(void *data, struct wl_callback *callback,
                        uint32_t serial) {
  (void)serial;
  struct vt_session_t *shell = data;
  wl_callback_destroy(callback);
  shell->discovery = NULL;
  wl_registry_destroy(shell->registry);
  shell->registry = NULL;
  if (!shell->observer && !shell->error)
    shell->error = ENOTSUP;
}

static struct vt_window_t *_create_window(struct vt_session_t *shell) {
  struct vt_window_t *window = calloc(1, sizeof(*window));
  if (!window) {
    shell->error = ENOMEM;
    return NULL;
  }

  window->shell = shell;
  wl_list_init(&window->history);
  wl_list_init(&window->surfaces);
  wl_list_insert(shell->windows.prev, &window->link);
  return window;
}

static void _announce(struct vt_window_t *window) {
  struct vt_session_t *shell = window->shell;
  window->announced = true;
  if (shell->listener.surface_changed && !vt_window_watch_surfaces(window))
    shell->error = errno;

  if (shell->listener.window_added)
    shell->listener.window_added(window, shell->data);
}

static void _set_metadata(struct vt_window_t *window, const char *app_id,
                          const char *title) {
  struct vt_session_t *shell = window->shell;
  char                *new_id = strdup(app_id);
  char                *new_title = strdup(title);
  if (!new_id || !new_title) {
    free(new_id);
    free(new_title);
    shell->error = ENOMEM;
    return;
  }

  free(window->app_id);
  free(window->title);
  window->app_id = new_id;
  window->title = new_title;
  if (window->announced && shell->listener.metadata_changed)
    shell->listener.metadata_changed(window, shell->data);
}

static void _set_focus(struct vt_session_t *shell, struct vt_window_t *window) {
  shell->focused = window;
  if (window) {
    wl_list_remove(&window->history);
    wl_list_insert(&shell->history, &window->history);
  }

  if (shell->listener.focus_changed)
    shell->listener.focus_changed(window, shell->data);
}

static void _identifier(void *data, struct vt_shell_window_v1 *proxy,
                        const char *identifier) {
  (void)proxy;
  struct vt_window_t *window = data;
  window->identifier = strdup(identifier);
  if (!window->identifier)
    window->shell->error = ENOMEM;
}

static void _metadata(void *data, struct vt_shell_window_v1 *proxy,
                      const char *app_id, const char *title) {
  (void)proxy;
  _set_metadata(data, app_id, title);
}

static void _observed_window(void *data, struct vt_window_list_v1 *list,
                             struct vt_window_info_v1 *info,
                             const char               *identifier) {
  (void)list;
  struct vt_session_t *shell = data;
  struct vt_window_t  *window = _create_window(shell);
  if (!window) {
    vt_window_info_v1_destroy(info);
    return;
  }

  window->info = info;
  window->identifier = strdup(identifier);
  if (!window->identifier)
    shell->error = ENOMEM;

  vt_window_info_v1_add_listener(info, &info_listener, window);
}

static void _observed_focus(void *data, struct vt_window_list_v1 *list,
                            struct vt_window_info_v1 *info) {
  (void)list;
  _set_focus(data, info ? vt_window_info_v1_get_user_data(info) : NULL);
}

static void _observed_done(void *data, struct vt_window_list_v1 *list) {
  (void)list;
  _done(data, NULL, 0);
}

static void _observed_metadata(void *data, struct vt_window_info_v1 *info,
                               const char *app_id, const char *title) {
  (void)info;
  _set_metadata(data, app_id, title);
}

static void _observed_geometry(void *data, struct vt_window_info_v1 *info,
                               int32_t x, int32_t y, int32_t width,
                               int32_t height) {
  (void)info;
  _geometry(data, NULL, x, y, width, height);
}

static void _observed_state(void *data, struct vt_window_info_v1 *info,
                            uint32_t mode, uint32_t minimized) {
  (void)info;
  _state(data, NULL, mode, minimized);
}

static void _observed_ready(void *data, struct vt_window_info_v1 *info) {
  (void)info;
  _announce(data);
}

static void _observed_closed(void *data, struct vt_window_info_v1 *info) {
  (void)info;
  _closed(data, NULL);
}

static bool _can_control(const struct vt_session_t *shell) {
  if (!shell || !shell->proxy) {
    errno = shell && shell->read_only ? EPERM : EINVAL;
    return false;
  }

  return true;
}

static bool _commit_ready(const struct vt_state_t *state) {
  const struct vt_session_t *shell = state->session;
  return shell && shell->dirty && !shell->pending && !shell->manual_commit;
}

static int _flush(struct vt_state_t *state) {
  if (_commit_ready(state) && !vt_commit(state))
    return -1;

  if (wl_display_flush(state->display) >= 0) {
    state->blocked = false;
    return 0;
  }

  if (errno != EAGAIN)
    return -1;

  state->blocked = true;
  return 0;
}

static int _dispatch_pending(struct vt_state_t *state) {
  int result = wl_display_dispatch_pending(state->display);
  if (state->session && state->session->error) {
    errno = state->session->error;
    return -1;
  }

  return result;
}

static int _handle_events(struct vt_state_t *state, bool wait,
                          const sigset_t *mask) {
  if (!state || (wait && state->borrowed)) {
    errno = EINVAL;
    return -1;
  }

  if (state->borrowed)
    return _dispatch_pending(state);

  int count = 0;
  while (wl_display_prepare_read(state->display) < 0) {
    if (errno != EAGAIN)
      return -1;

    int result = _dispatch_pending(state);
    if (result < 0)
      return -1;

    count += result;
  }

  if (_flush(state) < 0) {
    wl_display_cancel_read(state->display);
    return -1;
  }

  struct pollfd fd = {.fd = vt_get_fd(state),
                      .events = vt_get_poll_events(state)};
  /* an EGL or WSI read may have queued callbacks before we got here */
  const struct timespec now = {0};
  int result = ppoll(&fd, 1, wait && !count ? NULL : &now, mask);

  if (result <= 0 || !(fd.revents & (POLLIN | POLLERR | POLLHUP))) {
    wl_display_cancel_read(state->display);
    if (result < 0 && errno != EINTR)
      return -1;

    if (fd.revents & POLLNVAL) {
      errno = EBADF;
      return -1;
    }

    if (fd.revents & POLLOUT && _flush(state) < 0)
      return -1;

    return count;
  }

  if (wl_display_read_events(state->display) < 0)
    return -1;

  result = _dispatch_pending(state);
  if (result < 0 || _flush(state) < 0)
    return -1;

  return count + result;
}

static void _global(void *data, struct wl_registry *registry, uint32_t name,
                    const char *interface, uint32_t version) {
  struct vt_session_t *shell = data;
  if (shell->read_only) {
    if (strcmp(interface, vt_window_list_v1_interface.name) || shell->observer)
      return;

    shell->observer =
        wl_registry_bind(registry, name, &vt_window_list_v1_interface,
                         version < 3 ? version : 3);
    if (!shell->observer) {
      shell->error = ENOMEM;
      return;
    }

    uint32_t events = shell->listener.events;
    if (shell->listener.metadata_changed)
      events |= VT_EVENT_METADATA;

    if (shell->listener.geometry_changed)
      events |= VT_EVENT_GEOMETRY;

    if (shell->listener.state_changed)
      events |= VT_EVENT_STATE;

    if (shell->listener.focus_changed)
      events |= VT_EVENT_FOCUS;

    vt_window_list_v1_add_listener(shell->observer, &observer_listener, shell);
    vt_window_list_v1_subscribe(shell->observer, events);
    return;
  }

  if (!strcmp(interface, vt_shell_v1_interface.name) && !shell->proxy) {
    shell->proxy = wl_registry_bind(registry, name, &vt_shell_v1_interface,
                                    version < 8 ? version : 8);
    if (shell->proxy)
      vt_shell_v1_add_listener(shell->proxy, &shell_listener, shell);
    else
      shell->error = ENOMEM;
  } else if (!strcmp(interface, wl_compositor_interface.name) &&
             !shell->compositor) {
    shell->compositor = wl_registry_bind(
        registry, name, &wl_compositor_interface, version < 4 ? version : 4);
  } else if (!strcmp(interface, vt_keybinds_v1_interface.name) &&
             !shell->keybinds) {
    shell->keybinds =
        wl_registry_bind(registry, name, &vt_keybinds_v1_interface, 1);
    if (!shell->keybinds)
      shell->error = ENOMEM;
  }
}

static void _global_remove(void *data, struct wl_registry *registry,
                           uint32_t name) {
  (void)data;
  (void)registry;
  (void)name;
}

static void _window(void *data, struct vt_shell_v1 *proxy,
                    struct vt_shell_window_v1 *handle) {
  (void)proxy;
  struct vt_session_t *shell = data;
  struct vt_window_t  *window = _create_window(shell);
  if (!window) {
    vt_shell_window_v1_destroy(handle);
    return;
  }

  window->proxy = handle;
  vt_shell_window_v1_add_listener(handle, &window_listener, window);
}

static void _output(void *data, struct vt_shell_v1 *proxy,
                    struct vt_shell_output_v1 *handle) {
  (void)proxy;
  struct vt_session_t *shell = data;
  struct vt_output_t  *output = calloc(1, sizeof(*output));
  if (!output) {
    vt_shell_output_v1_destroy(handle);
    shell->error = ENOMEM;
    return;
  }

  wl_array_init(&output->damage);
  output->shell = shell;
  output->proxy = handle;
  wl_list_insert(shell->outputs.prev, &output->link);
  vt_shell_output_v1_add_listener(handle, &output_listener, output);

  if (shell->listener.output_damage && !_vt_output_track_damage(output))
    shell->error = ENOTSUP;
}

static void _target_buffer(void *data, struct vt_shell_buffers_v1 *set,
                           struct wl_buffer *buffer, int fd, uint32_t format,
                           uint32_t hi, uint32_t lo, struct wl_array *layout) {
  (void)set;
  struct target_set_t *targets = data;
  uint32_t            *planes = layout->data;

  if (targets->count >= 3 || !layout->size ||
      layout->size > 8 * sizeof(uint32_t) ||
      layout->size % (2 * sizeof(uint32_t))) {
    targets->failed = true;
    wl_buffer_destroy(buffer);
    close(fd);
    return;
  }

  wl_proxy_set_queue((struct wl_proxy *)buffer, NULL);
  struct vt_output_buffer_t *target = &targets->buffers[targets->count++];
  *target = (struct vt_output_buffer_t){.buffer = buffer,
                                        .fd = fd,
                                        .format = format,
                                        .modifier = ((uint64_t)hi << 32) | lo,
                                        .planes = layout->size /
                                                  (2 * sizeof(uint32_t))};

  for (uint32_t i = 0; i < target->planes; i++) {
    target->offsets[i] = planes[2 * i];
    target->strides[i] = planes[2 * i + 1];
  }
}

static void _targets_done(void *data, struct vt_shell_buffers_v1 *set) {
  (void)set;
  struct target_set_t *targets = data;
  targets->done = true;
}

static void _configure(void *data, struct vt_shell_output_v1 *proxy, int32_t x,
                       int32_t y, int32_t width, int32_t height,
                       uint32_t pixel_width, uint32_t pixel_height) {
  (void)proxy;
  struct vt_output_t  *output = data;
  struct vt_session_t *shell = output->shell;
  output->damage_serial = 0;
  output->damage.size = 0;
  output->redraw = true;
  output->geometry = (struct vt_geometry_t){x, y, width, height};
  if (output->target && (output->width != pixel_width ||
                         output->height != pixel_height))
    output->destroy_target(output->target);

  output->width = pixel_width;
  output->height = pixel_height;
  if (shell->listener.output_configured)
    shell->listener.output_configured(output, shell->data);
}

static void _damage(void *data, struct vt_shell_output_v1 *proxy,
                    uint32_t serial, struct wl_array *rectangles) {
  (void)proxy;
  struct vt_output_t  *output = data;
  struct vt_session_t *shell = output->shell;
  if (!output->tracking || !serial || !rectangles->size ||
      rectangles->size % sizeof(struct vt_geometry_t)) {
    shell->error = EPROTO;
    return;
  }

  /* a batch sent before we handed the output back can still arrive */
  if (!output->active && !shell->listener.output_damage)
    return;

  output->damage.size = 0;
  void *dest = wl_array_add(&output->damage, rectangles->size);
  if (!dest) {
    shell->error = ENOMEM;
    return;
  }

  memcpy(dest, rectangles->data, rectangles->size);
  output->damage_serial = serial;

  if (shell->listener.output_damage)
    shell->listener.output_damage(
        output, serial, rectangles->data,
        rectangles->size / sizeof(struct vt_geometry_t), shell->data);
}

static void _frame(void *data, struct vt_shell_output_v1 *proxy,
                   uint32_t time) {
  (void)proxy;
  struct vt_output_t  *output = data;
  struct vt_session_t *shell = output->shell;
  if (shell->listener.output_frame)
    shell->listener.output_frame(output, time, shell->data);
}

static void _remove_output(void *data, struct vt_shell_output_v1 *proxy) {
  (void)proxy;
  struct vt_output_t  *output = data;
  struct vt_session_t *shell = output->shell;
  if (shell->listener.output_removed)
    shell->listener.output_removed(output, shell->data);

  _destroy_output(output);
}

static void _destroy_output(struct vt_output_t *output) {
  if (output->target)
    output->destroy_target(output->target);

  wl_list_remove(&output->link);
  wl_array_release(&output->damage);
  vt_shell_output_v1_destroy(output->proxy);
  if (output->surface)
    wl_surface_destroy(output->surface);

  free(output);
}

static void _motion(void *data, struct vt_shell_v1 *proxy, wl_fixed_t x,
                    wl_fixed_t y, uint32_t time) {
  (void)proxy;
  struct vt_session_t *shell = data;
  if (shell->listener.pointer_motion)
    shell->listener.pointer_motion(wl_fixed_to_double(x), wl_fixed_to_double(y),
                                   time, shell->data);
}

static void _leave(void *data, struct vt_shell_v1 *proxy) {
  (void)proxy;
  struct vt_session_t *shell = data;
  if (shell->listener.pointer_leave)
    shell->listener.pointer_leave(shell->data);
}

static void _focused(void *data, struct vt_shell_v1 *proxy,
                     struct vt_shell_window_v1 *handle) {
  (void)proxy;
  struct vt_session_t *shell = data;
  struct vt_window_t  *window =
      handle ? vt_shell_window_v1_get_user_data(handle) : NULL;
  _set_focus(shell, window);
}

static void _pointer_focus(void *data, struct vt_shell_v1 *proxy,
                           struct vt_shell_window_v1 *handle) {
  (void)proxy;
  struct vt_session_t *shell = data;
  shell->pointer = handle ? vt_shell_window_v1_get_user_data(handle) : NULL;
  if (shell->listener.pointer_focus_changed)
    shell->listener.pointer_focus_changed(shell->pointer, shell->data);
}

static void _done(void *data, struct vt_shell_v1 *proxy, uint32_t serial) {
  (void)proxy;
  struct vt_session_t *shell = data;
  if (serial && serial == shell->serial) {
    shell->pending = false;
    shell->focus_pending = false;
  }

  if (shell->listener.done)
    shell->listener.done(serial, shell->data);
}

static void _geometry(void *data, struct vt_shell_window_v1 *proxy, int32_t x,
                      int32_t y, int32_t width, int32_t height) {
  (void)proxy;
  struct vt_window_t  *window = data;
  struct vt_session_t *shell = window->shell;
  window->geometry = (struct vt_geometry_t){x, y, width, height};
  if (window->announced && shell->listener.geometry_changed)
    shell->listener.geometry_changed(window, shell->data);
}

static void _state(void *data, struct vt_shell_window_v1 *proxy, uint32_t mode,
                   uint32_t minimized) {
  (void)proxy;
  struct vt_window_t  *window = data;
  struct vt_session_t *shell = window->shell;
  window->mode = mode;
  window->minimized = minimized != 0;
  /* the first state follows the initial geometry, so the shell gets both */
  if (!window->announced) {
    if (window->proxy)
      _announce(window);

    return;
  }

  if (shell->listener.state_changed)
    shell->listener.state_changed(window, shell->data);
}

static void _button(void *data, struct vt_shell_window_v1 *proxy,
                    uint32_t serial, uint32_t button, uint32_t pressed) {
  (void)proxy;
  struct vt_window_t  *window = data;
  struct vt_session_t *shell = window->shell;
  if (shell->listener.button)
    shell->listener.button(window, serial, button, pressed != 0, shell->data);
}

static void _interaction_requested(void *data, struct vt_shell_window_v1 *proxy,
                                   uint32_t serial, uint32_t edges) {
  (void)proxy;
  struct vt_window_t  *window = data;
  struct vt_session_t *shell = window->shell;
  if (shell->listener.interaction_requested)
    shell->listener.interaction_requested(window, serial, edges, shell->data);
}

static void _interaction_finished(void                      *data,
                                  struct vt_shell_window_v1 *proxy) {
  (void)proxy;
  struct vt_window_t  *window = data;
  struct vt_session_t *shell = window->shell;
  if (shell->listener.interaction_finished)
    shell->listener.interaction_finished(window, shell->data);
}

static void _mode_requested(void *data, struct vt_shell_window_v1 *proxy,
                            uint32_t mode, struct wl_output *output) {
  (void)proxy;
  struct vt_window_t  *window = data;
  struct vt_session_t *shell = window->shell;
  if (shell->listener.mode_requested)
    shell->listener.mode_requested(window, mode, output, shell->data);
}

static void _minimize_requested(void *data, struct vt_shell_window_v1 *proxy) {
  (void)proxy;
  struct vt_window_t  *window = data;
  struct vt_session_t *shell = window->shell;
  if (shell->listener.minimize_requested)
    shell->listener.minimize_requested(window, shell->data);
}

static void _activate_requested(void *data, struct vt_shell_window_v1 *proxy) {
  (void)proxy;
  struct vt_window_t  *window = data;
  struct vt_session_t *shell = window->shell;
  if (shell->listener.activate_requested)
    shell->listener.activate_requested(window, shell->data);
}

static void _window_destroy(struct vt_window_t *window) {
  vt_surface_finish(window);
  wl_list_remove(&window->link);
  wl_list_remove(&window->history);
  if (window->proxy)
    vt_shell_window_v1_destroy(window->proxy);

  if (window->info)
    vt_window_info_v1_destroy(window->info);

  free(window->identifier);
  free(window->app_id);
  free(window->title);
  free(window);
}

static void _closed(void *data, struct vt_shell_window_v1 *proxy) {
  (void)proxy;
  struct vt_window_t  *window = data;
  struct vt_session_t *shell = window->shell;
  wl_list_remove(&window->history);
  wl_list_init(&window->history);
  if (shell->focused == window)
    shell->focused = NULL;

  if (shell->focus_target == window)
    shell->focus_target = NULL;

  if (shell->pointer == window)
    shell->pointer = NULL;

  if (window->announced && shell->listener.window_closed) {
    window->announced = false;
    shell->listener.window_closed(window, shell->data);
  }

  _window_destroy(window);
}

static struct vt_binding_t *_binding_create(struct vt_state_t *state,
                                            uint32_t code, uint32_t modifiers,
                                            bool pointer, void *data) {
  const uint32_t supported =
      VT_MOD_SHIFT | VT_MOD_CTRL | VT_MOD_ALT | VT_MOD_SUPER;
  if (!state) {
    errno = EINVAL;
    return NULL;
  }

  if (!_can_control(state->session))
    return NULL;

  if (!code || (modifiers & ~supported) ||
      (pointer && (code < BTN_MISC || code >= KEY_CNT))) {
    errno = EINVAL;
    return NULL;
  }

  struct vt_session_t *shell = state->session;
  struct vt_binding_t *binding;
  wl_list_for_each(binding, &shell->bindings, link) {
    if ((binding->pointer != NULL) == pointer && binding->code == code &&
        binding->modifiers == modifiers) {
      errno = EEXIST;
      return NULL;
    }
  }

  binding = calloc(1, sizeof(*binding));
  if (!binding)
    return NULL;

  binding->code = code;
  binding->modifiers = modifiers;
  binding->data = data;
  wl_list_insert(&shell->bindings, &binding->link);
  return binding;
}

static void _key_pressed(void *data, struct vt_keybind_v1 *proxy) {
  (void)proxy;
  struct vt_binding_t *binding = data;
  binding->key_fn(VT_BINDING_PRESSED, binding->data);
}

static void _key_released(void *data, struct vt_keybind_v1 *proxy) {
  (void)proxy;
  struct vt_binding_t *binding = data;
  binding->key_fn(VT_BINDING_RELEASED, binding->data);
}

static void _pointer_event(struct vt_binding_t    *binding,
                           enum vt_binding_event_t event, uint32_t serial,
                           uint32_t time, struct vt_shell_window_v1 *window,
                           wl_fixed_t x, wl_fixed_t y, uint32_t modifiers) {
  struct vt_pointer_event_t pointer = {
      .window = window ? vt_shell_window_v1_get_user_data(window) : NULL,
      .serial = serial,
      .time = time,
      .modifiers = modifiers,
      .x = wl_fixed_to_double(x),
      .y = wl_fixed_to_double(y),
  };
  binding->pointer_fn(event, &pointer, binding->data);
}

static void _pointer_pressed(void                               *data,
                             struct vt_shell_pointer_binding_v1 *proxy,
                             uint32_t serial, uint32_t time,
                             struct vt_shell_window_v1 *window, wl_fixed_t x,
                             wl_fixed_t y, uint32_t modifiers) {
  (void)proxy;
  _pointer_event(data, VT_BINDING_PRESSED, serial, time, window, x, y,
                 modifiers);
}

static void _pointer_released(void                               *data,
                              struct vt_shell_pointer_binding_v1 *proxy,
                              uint32_t serial, uint32_t time,
                              struct vt_shell_window_v1 *window, wl_fixed_t x,
                              wl_fixed_t y, uint32_t modifiers) {
  (void)proxy;
  _pointer_event(data, VT_BINDING_RELEASED, serial, time, window, x, y,
                 modifiers);
}

static void _pointer_cancelled(void                               *data,
                               struct vt_shell_pointer_binding_v1 *proxy) {
  (void)proxy;
  struct vt_binding_t *binding = data;
  binding->pointer_fn(VT_BINDING_CANCELLED, NULL, binding->data);
}

bool vt_set_listener(struct vt_state_t          *state,
                     const struct vt_listener_t *listener, void *data) {
  if (!state || !listener || state->session ||
      (listener->events & ~VT_EVENT_ALL)) {
    errno = state && state->session ? EALREADY : EINVAL;
    return false;
  }

  struct vt_session_t *shell = calloc(1, sizeof(*shell));
  if (!shell)
    return false;

  shell->read_only = !state->server;
  shell->listener = *listener;
  shell->data = data;
  wl_list_init(&shell->windows);
  wl_list_init(&shell->history);
  wl_list_init(&shell->bindings);
  wl_list_init(&shell->outputs);
  state->session = shell;

  struct wl_registry *registry = wl_display_get_registry(state->display);
  if (!registry) {
    vt_session_finish(state);
    errno = ENOMEM;
    return false;
  }

  wl_registry_add_listener(registry, &registry_listener, shell);
  if (shell->read_only) {
    shell->registry = registry;
    shell->discovery = wl_display_sync(state->display);
    if (!shell->discovery) {
      vt_session_finish(state);
      errno = ENOMEM;
      return false;
    }

    wl_callback_add_listener(shell->discovery, &discovery_listener, shell);
    if (_flush(state) < 0) {
      int error = errno;
      vt_session_finish(state);
      errno = error;
      return false;
    }

    return true;
  }

  int result = wl_display_roundtrip(state->display);
  int error = errno;
  wl_registry_destroy(registry);
  if (result < 0 || !shell->proxy || shell->error) {
    if (result >= 0)
      error = shell->error ? shell->error : ENOTSUP;

    vt_session_finish(state);
    errno = error;
    return false;
  }

  return true;
}

void vt_session_finish(struct vt_state_t *state) {
  struct vt_session_t *shell = state->session;
  if (!shell)
    return;

  struct vt_binding_t *binding, *next_binding;
  wl_list_for_each_safe(binding, next_binding, &shell->bindings, link) {
    vt_binding_destroy(binding);
  }

  struct vt_window_t *window, *next_window;
  wl_list_for_each_safe(window, next_window, &shell->windows, link) {
    _window_destroy(window);
  }

  struct vt_output_t *output, *next_output;
  wl_list_for_each_safe(output, next_output, &shell->outputs, link) {
    _destroy_output(output);
  }

  if (shell->compositor)
    wl_compositor_destroy(shell->compositor);

  if (shell->discovery)
    wl_callback_destroy(shell->discovery);

  if (shell->registry)
    wl_registry_destroy(shell->registry);

  if (shell->observer)
    vt_window_list_v1_destroy(shell->observer);

  if (shell->keybinds)
    vt_keybinds_v1_destroy(shell->keybinds);

  if (shell->proxy)
    vt_shell_v1_destroy(shell->proxy);

  free(shell);
  state->session = NULL;
}

int vt_get_fd(const struct vt_state_t *state) {
  return state ? wl_display_get_fd(state->display) : -1;
}

short vt_get_poll_events(const struct vt_state_t *state) {
  if (!state)
    return 0;

  return POLLIN | (state->blocked || _commit_ready(state) ? POLLOUT : 0);
}

void vt_set_auto_commit(struct vt_state_t *state, bool enabled) {
  if (state && state->session)
    state->session->manual_commit = !enabled;
}

int vt_handle_events(struct vt_state_t *state, const sigset_t *mask) {
  return _handle_events(state, true, mask);
}

int vt_poll(struct vt_state_t *state) {
  return _handle_events(state, false, NULL);
}

int vt_dispatch(struct vt_state_t *state) {
  if (!state || state->borrowed) {
    errno = EINVAL;
    return -1;
  }

  if (_commit_ready(state) && _flush(state) < 0)
    return -1;

  int result = wl_display_dispatch(state->display);
  if (state->session && state->session->error) {
    errno = state->session->error;
    return -1;
  }

  if (result >= 0 && _commit_ready(state) && _flush(state) < 0)
    return -1;

  return result;
}

uint32_t vt_commit(struct vt_state_t *state) {
  if (!state) {
    errno = EINVAL;
    return 0;
  }

  if (!_can_control(state->session))
    return 0;

  struct vt_session_t *shell = state->session;
  if (shell->pending) {
    errno = EBUSY;
    return 0;
  }

  shell->serial++;
  if (!shell->serial)
    shell->serial++;

  shell->pending = true;
  shell->dirty = false;
  shell->focus_pending = shell->focus_staged;
  shell->focus_staged = false;
  vt_shell_v1_commit(shell->proxy, shell->serial);
  return shell->serial;
}

struct vt_window_t *vt_get_next_window(const struct vt_state_t  *state,
                                       const struct vt_window_t *after) {
  if (!state || !state->session || (after && after->shell != state->session))
    return NULL;

  struct wl_list       *head = &state->session->windows;
  const struct wl_list *link = after ? after->link.next : head->next;
  while (link != head) {
    struct vt_window_t *window = wl_container_of(link, window, link);
    if (window->announced)
      return window;

    link = link->next;
  }

  return NULL;
}

struct vt_window_t *vt_find_window(const struct vt_state_t *state,
                                   const char              *identifier) {
  if (!identifier)
    return NULL;

  struct vt_window_t *window = NULL;
  while ((window = vt_get_next_window(state, window))) {
    if (window->identifier && !strcmp(window->identifier, identifier))
      return window;
  }

  return NULL;
}

const char *vt_window_get_identifier(const struct vt_window_t *window) {
  return window ? window->identifier : NULL;
}

const char *vt_window_get_title(const struct vt_window_t *window) {
  return window ? window->title : NULL;
}

const char *vt_window_get_app_id(const struct vt_window_t *window) {
  return window ? window->app_id : NULL;
}

struct vt_window_t *vt_get_focused_window(const struct vt_state_t *state) {
  return state && state->session ? state->session->focused : NULL;
}

struct vt_window_t *vt_get_focus_target(const struct vt_state_t *state) {
  const struct vt_session_t *shell = state ? state->session : NULL;

  /* an older focus event can arrive while a newer request is waiting */
  if (shell && (shell->focus_staged || shell->focus_pending))
    return shell->focus_target;

  return vt_get_focused_window(state);
}

struct vt_window_t *vt_get_pointer_window(const struct vt_state_t *state) {
  return state && state->session ? state->session->pointer : NULL;
}

struct vt_window_t *vt_get_recent_window(const struct vt_state_t  *state,
                                         const struct vt_window_t *after) {
  if (!state || !state->session || (after && after->shell != state->session))
    return NULL;

  struct wl_list       *head = &state->session->history;
  const struct wl_list *next = after ? after->history.next : head->next;
  if (next == head || (after && wl_list_empty(&after->history)))
    return NULL;

  struct vt_window_t *window;
  return wl_container_of(next, window, history);
}

struct vt_geometry_t vt_window_get_geometry(const struct vt_window_t *window) {
  return window ? window->geometry : (struct vt_geometry_t){0};
}

enum vt_window_mode_t vt_window_get_mode(const struct vt_window_t *window) {
  return window ? window->mode : VT_WINDOW_NORMAL;
}

bool vt_window_is_minimized(const struct vt_window_t *window) {
  return window && window->minimized;
}

bool vt_focus(struct vt_state_t *state, struct vt_window_t *window) {
  if (!state) {
    errno = EINVAL;
    return false;
  }

  if (!_can_control(state->session))
    return false;

  if (window && window->shell != state->session) {
    errno = EINVAL;
    return false;
  }

  vt_shell_v1_focus(state->session->proxy, window ? window->proxy : NULL);
  state->session->focus_target = window;
  state->session->focus_staged = true;
  state->session->dirty = true;
  return true;
}

bool vt_window_raise(struct vt_window_t *window) {
  if (!_can_control(window ? window->shell : NULL))
    return false;

  vt_shell_window_v1_raise(window->proxy);
  window->shell->dirty = true;
  return true;
}

bool vt_window_close(struct vt_window_t *window) {
  if (!_can_control(window ? window->shell : NULL))
    return false;

  vt_shell_window_v1_close(window->proxy);
  window->shell->dirty = true;
  return true;
}

bool vt_window_set_position(struct vt_window_t *window, int32_t x, int32_t y) {
  if (!_can_control(window ? window->shell : NULL))
    return false;

  vt_shell_window_v1_set_position(window->proxy, x, y);
  window->shell->dirty = true;
  return true;
}

bool vt_window_set_size(struct vt_window_t *window, int32_t width,
                        int32_t height) {
  if (!_can_control(window ? window->shell : NULL))
    return false;

  if (width <= 0 || height <= 0) {
    errno = EINVAL;
    return false;
  }

  vt_shell_window_v1_set_size(window->proxy, width, height);
  window->shell->dirty = true;
  return true;
}

bool vt_window_set_mode(struct vt_window_t *window, enum vt_window_mode_t mode,
                        struct wl_output *output) {
  if (!_can_control(window ? window->shell : NULL))
    return false;

  if (mode < VT_WINDOW_NORMAL || mode > VT_WINDOW_FULLSCREEN) {
    errno = EINVAL;
    return false;
  }

  vt_shell_window_v1_set_mode(window->proxy, mode, output);
  window->shell->dirty = true;
  return true;
}

bool vt_window_set_minimized(struct vt_window_t *window, bool minimized) {
  if (!_can_control(window ? window->shell : NULL))
    return false;

  vt_shell_window_v1_set_minimized(window->proxy, minimized);
  window->shell->dirty = true;
  return true;
}

bool vt_window_begin_interaction(struct vt_window_t *window, uint32_t serial,
                                 uint32_t edges) {
  if (!_can_control(window ? window->shell : NULL))
    return false;

  if (edges > 15 || (edges & 3) == 3 || (edges & 12) == 12) {
    errno = EINVAL;
    return false;
  }

  vt_shell_window_v1_begin_interaction(window->proxy, serial, edges);
  window->shell->dirty = true;
  return true;
}

struct vt_binding_t *vt_bind_key(struct vt_state_t *state, uint32_t keysym,
                                 uint32_t modifiers, vt_key_fn_t callback,
                                 void *data) {
  if (!state || !callback) {
    errno = EINVAL;
    return NULL;
  }

  if (!_can_control(state->session))
    return NULL;

  if (!state->session->keybinds) {
    errno = ENOTSUP;
    return NULL;
  }

  struct vt_binding_t *binding = _binding_create(
      state, xkb_keysym_to_lower(keysym), modifiers, false, data);
  if (!binding)
    return NULL;

  binding->key_fn = callback;
  binding->key =
      vt_keybinds_v1_bind(state->session->keybinds, keysym, modifiers);
  if (!binding->key) {
    vt_binding_destroy(binding);
    errno = ENOMEM;
    return NULL;
  }

  vt_keybind_v1_add_listener(binding->key, &key_listener, binding);
  return binding;
}

struct vt_binding_t *vt_bind_pointer(struct vt_state_t *state, uint32_t button,
                                     uint32_t        modifiers,
                                     vt_pointer_fn_t callback, void *data) {
  if (!callback) {
    errno = EINVAL;
    return NULL;
  }

  struct vt_binding_t *binding =
      _binding_create(state, button, modifiers, true, data);
  if (!binding)
    return NULL;

  binding->pointer_fn = callback;
  binding->pointer =
      vt_shell_v1_get_pointer_binding(state->session->proxy, button, modifiers);
  if (!binding->pointer) {
    vt_binding_destroy(binding);
    errno = ENOMEM;
    return NULL;
  }

  vt_shell_pointer_binding_v1_add_listener(binding->pointer, &pointer_listener,
                                           binding);
  state->session->dirty = true;
  return binding;
}

void vt_binding_destroy(struct vt_binding_t *binding) {
  if (!binding)
    return;

  if (binding->key)
    vt_keybind_v1_destroy(binding->key);

  if (binding->pointer)
    vt_shell_pointer_binding_v1_destroy(binding->pointer);

  wl_list_remove(&binding->link);
  free(binding);
}

struct vt_output_t *vt_get_next_output(const struct vt_state_t  *state,
                                       const struct vt_output_t *after) {
  if (!state || !_can_control(state->session)) {
    if (!state)
      errno = EINVAL;

    return NULL;
  }

  struct vt_session_t *shell = state->session;
  if (after && after->shell != shell) {
    errno = EINVAL;
    return NULL;
  }

  const struct wl_list *link = after ? after->link.next : shell->outputs.next;
  struct vt_output_t   *output;
  return link == &shell->outputs ? NULL : wl_container_of(link, output, link);
}

struct vt_geometry_t vt_output_get_geometry(const struct vt_output_t *output) {
  return output ? output->geometry : (struct vt_geometry_t){0};
}

void vt_output_get_size(const struct vt_output_t *output, uint32_t *width,
                        uint32_t *height) {
  if (width)
    *width = output ? output->width : 0;

  if (height)
    *height = output ? output->height : 0;
}

bool _vt_output_track_damage(struct vt_output_t *output) {
  if (output->tracking)
    return true;

  if (vt_shell_v1_get_version(output->shell->proxy) < 4)
    return false;

  vt_shell_output_v1_track_damage(output->proxy);
  output->tracking = true;
  return true;
}

bool vt_output_needs_redraw(const struct vt_output_t *output) {
  return output && output->width && output->height &&
         output->geometry.width > 0 && output->geometry.height > 0 &&
         (!output->active || output->redraw || output->damage_serial);
}

bool vt_output_hand_back(struct vt_output_t *output) {
  return output && output->active &&
         vt_output_present_damage(output, NULL, 0, NULL, 0);
}

struct wl_surface *vt_output_get_surface(struct vt_output_t *output) {
  if (!output || !output->shell->compositor) {
    errno = output ? ENOTSUP : EINVAL;
    return NULL;
  }

  if (!output->surface) {
    output->surface = wl_compositor_create_surface(output->shell->compositor);
    if (output->surface)
      vt_shell_output_v1_set_surface(output->proxy, output->surface);
  }

  return output->surface;
}

bool vt_output_allocate_buffers(struct vt_output_t       *output,
                                struct vt_output_buffer_t buffers[3]) {
  if (!output || !buffers || vt_shell_v1_get_version(output->shell->proxy) < 8)
    return false;

  struct wl_display *display =
      wl_proxy_get_display((struct wl_proxy *)output->proxy);
  struct wl_event_queue *queue = wl_display_create_queue(display);

  if (!queue)
    return false;

  struct vt_shell_output_v1 *wrapper = wl_proxy_create_wrapper(output->proxy);

  if (!wrapper) {
    wl_event_queue_destroy(queue);
    return false;
  }

  wl_proxy_set_queue((struct wl_proxy *)wrapper, queue);
  struct vt_shell_buffers_v1 *set =
      vt_shell_output_v1_get_buffers(wrapper, output->width, output->height);
  wl_proxy_wrapper_destroy(wrapper);
  struct target_set_t targets = {.buffers = buffers};

  if (set) {
    static const struct vt_shell_buffers_v1_listener listener = {
        .buffer = _target_buffer, .done = _targets_done};
    vt_shell_buffers_v1_add_listener(set, &listener, &targets);

    if (wl_display_roundtrip_queue(display, queue) < 0)
      targets.failed = true;

    vt_shell_buffers_v1_destroy(set);
  }

  wl_event_queue_destroy(queue);

  if (targets.done && !targets.failed && targets.count == 3)
    return true;

  for (unsigned i = 0; i < targets.count; i++) {
    wl_buffer_destroy(buffers[i].buffer);
    close(buffers[i].fd);
  }

  return false;
}

bool vt_output_set_render_fence(struct vt_output_t *output, int fd) {
  if (!output || !output->surface || fd < 0 ||
      vt_shell_v1_get_version(output->shell->proxy) < 8)
    return false;

  vt_shell_output_v1_set_render_fence(output->proxy, fd);
  return true;
}

bool vt_output_present_buffer(struct vt_output_t *output,
                              struct wl_buffer *buffer, uint32_t serial,
                              int fd) {
  if (!output || !buffer || !serial || serial != output->damage_serial ||
      fd < 0 || vt_shell_v1_get_version(output->shell->proxy) < 8)
    return false;

  vt_shell_output_v1_present(output->proxy, serial, buffer, fd);
  output->damage_serial = 0;
  output->active = true;
  output->redraw = false;
  return true;
}

bool vt_output_present(struct vt_output_t *output, struct wl_buffer *buffer) {
  uint32_t serial = output && buffer ? output->damage_serial : 0;
  return vt_output_present_damage(
      output, buffer, serial, serial ? output->damage.data : NULL,
      serial ? output->damage.size / sizeof(struct vt_geometry_t) : 0);
}

bool vt_output_damage(struct vt_output_t *output, struct vt_geometry_t rect) {
  if (!output || rect.width <= 0 || rect.height <= 0 || !output->tracking) {
    errno = output && !output->tracking ? ENOTSUP : EINVAL;
    return false;
  }

  vt_shell_output_v1_damage(output->proxy, rect.x, rect.y, rect.width,
                            rect.height);
  return true;
}

bool vt_output_ack_damage(struct vt_output_t *output, uint32_t serial) {
  if (!output || !serial || output->damage_serial != serial) {
    errno = EINVAL;
    return false;
  }

  vt_shell_output_v1_ack_damage(output->proxy, serial);
  output->damage_serial = 0;
  return true;
}

bool vt_output_present_damage(struct vt_output_t *output,
                              struct wl_buffer *buffer, uint32_t serial,
                              const struct vt_geometry_t *rects, size_t count) {
  if (!output || (serial && (!buffer || serial != output->damage_serial)) ||
      (rects && !count)) {
    errno = EINVAL;
    return false;
  }

  struct wl_surface *surface = vt_output_get_surface(output);
  if (!surface)
    return false;

  if (serial && !vt_output_ack_damage(output, serial))
    return false;

  wl_surface_attach(surface, buffer, 0, 0);
  if (!buffer)
    output->damage_serial = 0;
  else if (!rects || wl_surface_get_version(surface) <
                         WL_SURFACE_DAMAGE_BUFFER_SINCE_VERSION)
    wl_surface_damage(surface, 0, 0, INT32_MAX, INT32_MAX);
  else {
    for (size_t i = 0; i < count; i++)
      wl_surface_damage_buffer(surface, rects[i].x, rects[i].y, rects[i].width,
                               rects[i].height);
  }

  wl_surface_commit(surface);
  output->active = buffer != NULL;
  output->redraw = false;
  return true;
}

bool vt_window_set_occlusion(struct vt_window_t *window, uint32_t flags) {
  if (!_can_control(window ? window->shell : NULL))
    return false;

  if (vt_shell_window_v1_get_version(window->proxy) < 4) {
    errno = ENOTSUP;
    return false;
  }

  if (flags & ~(VT_OCCLUSION_NO_COVERAGE | VT_OCCLUSION_UNFILTERED)) {
    errno = EINVAL;
    return false;
  }

  vt_shell_window_v1_set_occlusion(window->proxy, flags);
  window->shell->dirty = true;
  return true;
}

bool vt_window_set_opaque_region(struct vt_window_t         *window,
                                 const struct vt_geometry_t *rects,
                                 size_t                      count) {
  if (!_can_control(window ? window->shell : NULL))
    return false;

  if (vt_shell_window_v1_get_version(window->proxy) < 5 ||
      !window->shell->compositor) {
    errno = ENOTSUP;
    return false;
  }

  if (!rects && count) {
    errno = EINVAL;
    return false;
  }

  for (size_t i = 0; i < count; i++) {
    if (rects[i].width <= 0 || rects[i].height <= 0 ||
        (int64_t)rects[i].x + rects[i].width > INT32_MAX ||
        (int64_t)rects[i].y + rects[i].height > INT32_MAX) {
      errno = EINVAL;
      return false;
    }
  }

  struct wl_region *region = NULL;
  if (rects) {
    region = wl_compositor_create_region(window->shell->compositor);
    if (!region)
      return false;

    for (size_t i = 0; i < count; i++)
      wl_region_add(region, rects[i].x, rects[i].y, rects[i].width,
                    rects[i].height);
  }

  vt_shell_window_v1_set_opaque_region(window->proxy, region);
  window->shell->dirty = true;

  if (region)
    wl_region_destroy(region);

  return true;
}

bool vt_window_set_projection(struct vt_window_t  *window,
                              struct vt_geometry_t bounds) {
  if (!_can_control(window ? window->shell : NULL))
    return false;

  if (vt_shell_window_v1_get_version(window->proxy) < 4) {
    errno = ENOTSUP;
    return false;
  }

  vt_shell_window_v1_set_projection(window->proxy, bounds.x, bounds.y,
                                    bounds.width, bounds.height);
  window->shell->dirty = true;
  return true;
}

bool vt_output_request_frame(struct vt_output_t *output) {
  if (!output) {
    errno = EINVAL;
    return false;
  }

  vt_shell_output_v1_request_frame(output->proxy);
  return true;
}

void vt_window_set_data(struct vt_window_t *window, void *data) {
  if (window)
    window->data = data;
}

void *vt_window_get_data(const struct vt_window_t *window) {
  return window ? window->data : NULL;
}

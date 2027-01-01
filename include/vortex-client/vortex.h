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

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/select.h>
#include <time.h>

struct wl_display;
struct wl_output;
struct wl_surface;
struct wl_buffer;
struct vt_output_t;
struct vt_surface_t;
struct vt_buffer_t;

/* Opaque Vortex client state. */
struct vt_state_t;

/* Configure the server started by vt_state_init(). */
struct vt_init_options_t {
  /* Select the server executable. Defaults to vortex-server on PATH. */
  const char *server_path;

  /* Pass extra arguments to the server. Use a NULL-terminated array without
   * argv[0] or --ready-fd. The strings are borrowed during initialization. */
  const char *const *server_args;
};

/* Start a server and connect to its Wayland socket. Pass NULL for defaults.
 * Returns NULL and sets errno on failure. */
struct vt_state_t *vt_state_init(const struct vt_init_options_t *options);

/* Connect as a read-only client to an existing session.
 * Pass NULL for the default Wayland display, or a socket name or absolute path.
 * No server is launched. Returns NULL and sets errno on failure. */
struct vt_state_t *vt_connect(const char *display_name);

/* Observe windows on a GUI's existing Wayland display.
 * The application owns the display and dispatches its normal event queue.
 * Keep the display alive until vt_state_fini(). */
struct vt_state_t *vt_attach(struct wl_display *display);

/* Return the Wayland display used by the state. Valid until vt_state_fini(). */
struct wl_display *vt_get_display(const struct vt_state_t *state);

/* Return the server socket name for WAYLAND_DISPLAY.
 * Returns NULL when the connection has no known socket name. */
const char *vt_get_socket_name(const struct vt_state_t *state);

/* Release the state and its resources.
 * Only vt_state_init() owns a server. An attached display stays connected. */
void vt_state_fini(struct vt_state_t *state);

/* Identify a mapped window. The handle expires after window_closed returns. */
struct vt_window_t;

/* Identify a registered keyboard or pointer binding. */
struct vt_binding_t;

/* Select the modifiers required for a binding. Combine flags with bitwise OR.
 */
enum vt_modifier_t {
  VT_MOD_SHIFT = 1 << 0,
  VT_MOD_CTRL = 1 << 1,
  VT_MOD_ALT = 1 << 2,
  VT_MOD_SUPER = 1 << 3,
};

/* Describe how a window occupies its output. Minimization is independent. */
enum vt_window_mode_t {
  VT_WINDOW_NORMAL,
  VT_WINDOW_MAXIMIZED,
  VT_WINDOW_FULLSCREEN,
};

/* Select the edges to resize.
 * Combine one horizontal and one vertical edge for a corner. */
enum vt_resize_edge_t {
  VT_RESIZE_TOP = 1 << 0,
  VT_RESIZE_BOTTOM = 1 << 1,
  VT_RESIZE_LEFT = 1 << 2,
  VT_RESIZE_RIGHT = 1 << 3,
};

/* Describe a window in global logical pixels. x and y locate its top-left
 * corner. */
struct vt_geometry_t {
  int32_t x, y, width, height;
};

/* Select fields to track on a read-only connection.
 * Window identity and lifetime are always tracked. */
enum vt_event_t {
  VT_EVENT_METADATA = 1 << 0,
  VT_EVENT_GEOMETRY = 1 << 1,
  VT_EVENT_STATE = 1 << 2,
  VT_EVENT_FOCUS = 1 << 3,
  VT_EVENT_ALL =
      VT_EVENT_METADATA | VT_EVENT_GEOMETRY | VT_EVENT_STATE | VT_EVENT_FOCUS,
};

/* Receive window events during dispatch. All callbacks are optional and receive
 * the data passed to vt_set_listener(). You should never call vt_state_fini()
 * inside of callbacks.
 */
struct vt_listener_t {
  /* Select fields for polling. Read-only clients also subscribe to fields
   * with callbacks. Shells always receive the complete window state. */
  uint32_t events;

  /* Receive a newly mapped window with its initial geometry and state. */
  void (*window_added)(struct vt_window_t *window, void *data);

  /* Receive notice that a window unmapped. Remove it from shell-owned lists. */
  void (*window_closed)(struct vt_window_t *window, void *data);

  /* Receive the new keyboard focus, or NULL when focus is cleared. */
  void (*focus_changed)(struct vt_window_t *window, void *data);

  /* Receive the new pointer focus, or NULL when focus is cleared. */
  void (*pointer_focus_changed)(struct vt_window_t *window, void *data);

  /* Receive a pointer button press or release on a window. */
  void (*button)(struct vt_window_t *window, uint32_t serial, uint32_t button,
                 bool pressed, void *data);

  /* Receive changes to the window title or application ID. */
  void (*metadata_changed)(struct vt_window_t *window, void *data);

  /* Receive a change to the window position or size. */
  void (*geometry_changed)(struct vt_window_t *window, void *data);

  /* Receive a change to the window mode or minimized state. */
  void (*state_changed)(struct vt_window_t *window, void *data);

  /* Handle a request to activate the window. */
  void (*activate_requested)(struct vt_window_t *window, void *data);

  /* Handle a request to change the window mode on the suggested output. */
  void (*mode_requested)(struct vt_window_t *window, enum vt_window_mode_t mode,
                         struct wl_output *output, void *data);

  /* Handle a request to minimize the window. */
  void (*minimize_requested)(struct vt_window_t *window, void *data);

  /* Handle a client request to move or resize the window. */
  void (*interaction_requested)(struct vt_window_t *window, uint32_t serial,
                                uint32_t edges, void *data);

  /* Receive notice that a move or resize has ended. */
  void (*interaction_finished)(struct vt_window_t *window, void *data);

  /* Receive a completed batch. Serial zero marks the initial snapshot. */
  void (*done)(uint32_t serial, void *data);

  /* Receive an output on first discovery and whenever its configuration
   * changes. */
  void (*output_configured)(struct vt_output_t *output, void *data);

  /* Drop references to the output before returning. */
  void (*output_removed)(struct vt_output_t *output, void *data);

  /* Receive a requested animation tick in milliseconds. */
  void (*output_frame)(struct vt_output_t *output, uint32_t time, void *data);

  /* Track the pointer over a custom output in global logical pixels. */
  void (*pointer_motion)(double x, double y, uint32_t time, void *data);

  /* Receive notice that the pointer left custom composition. */
  void (*pointer_leave)(void *data);

  /* Subscribe to all window surfaces and receive changes after initial content.
   * A closed surface is removed from iteration before this callback. */
  void (*surface_changed)(struct vt_window_t  *window,
                          struct vt_surface_t *surface, bool closed,
                          void *data);

  /* Track visible desktop damage on custom outputs. Receives output pixel
   * rectangles after the relevant surface updates. The array is borrowed
   * for this callback. Present the frame to acknowledge the batch. */
  void (*output_damage)(struct vt_output_t *output, uint32_t serial,
                        const struct vt_geometry_t *rects, size_t count,
                        void *data);
};

/* Subscribe to window events.
 * Call once per state. A state started with vt_state_init() claims the shell
 * role.
 *
 * A missing global is reported as ENOTSUP during
 * dispatch. Returns false and sets errno on setup failure. */
bool vt_set_listener(struct vt_state_t          *state,
                     const struct vt_listener_t *listener, void *data);

/* Return the Wayland file descriptor for a host event loop. */
int vt_get_fd(const struct vt_state_t *state);

/* Return poll(2) interest flags for the connection.
 * Watch for POLLIN and, when a write is needed, POLLOUT. */
short vt_get_poll_events(const struct vt_state_t *state);

/* By default the event functions automatically commit staged shell
 * requests together. Changes made while a commit is in flight wait for its done
 * event.
 *
 * You can disable this after vt_set_listener() to submit batches explicitly
 * with vt_commit(). */
void vt_set_auto_commit(struct vt_state_t *state, bool enabled);

/* Flush requests and invoke callbacks on the calling thread, waiting if
 * no events are queued.
 *
 * Pass NULL to *mask to keep the current signal mask or another mask to use
 * during the wait. 
 *
 * Returns the event count, 0 on interruption or write
 * readiness alone, or -1 on failure. Attached displays use the host's event
 * loop. */
int vt_handle_events(struct vt_state_t *state, const sigset_t *mask);

/* Like vt_handle_events(), with an optional relative timeout.
 * Returns zero if the timeout expires before any events arrive. */
int vt_handle_events_timeout(struct vt_state_t *state, const sigset_t *mask,
                             const struct timespec *timeout);

/* Process available events without waiting for input.
 * Call before drawing or when the display fd is ready. Returns the number of
 * dispatched events or -1 on failure. Callbacks are invoked on the calling
 * thread. */
int vt_poll(struct vt_state_t *state);

/* Wait for Wayland events and invoke callbacks on the calling thread.
 * Returns the number of dispatched events, or -1 on failure.
 * For connections created with vt_attach(), the host application
 * is responsible for dispatching Wayland events. */
int vt_dispatch(struct vt_state_t *state);

/* Submit staged window and pointer binding requests. Read-only states return
 * EPERM. Returns a serial acknowledged by done, or zero on failure. If errno is
 * EBUSY, wait for the previous done event before retrying. */
uint32_t vt_commit(struct vt_state_t *state);

/* Enumerate mapped windows. Pass NULL for the first, then the previous
 * result for the next. Returns NULL at the end. */
struct vt_window_t *vt_get_next_window(const struct vt_state_t  *state,
                                       const struct vt_window_t *after);

/* Find a mapped window by its opaque identifier. Returns NULL if absent. */
struct vt_window_t *vt_find_window(const struct vt_state_t *state,
                                   const char              *identifier);

/* Return the identifier shared by shells, observers and the foreign toplevel
 * list. Valid until window_closed returns. */
const char *vt_window_get_identifier(const struct vt_window_t *window);

/* Return the last reported title, or NULL if metadata was not subscribed.
 * The string remains valid until metadata changes or the window closes. */
const char *vt_window_get_title(const struct vt_window_t *window);

/* Return the last reported application ID, with the same lifetime as the title.
 */
const char *vt_window_get_app_id(const struct vt_window_t *window);

/* Return the keyboard-focused window, or NULL if none has focus. */
struct vt_window_t *vt_get_focused_window(const struct vt_state_t *state);

/* Return the latest requested focus until its commit is acknowledged,
 * then the actual keyboard focus. A pending request to clear focus returns
 * NULL. */
struct vt_window_t *vt_get_focus_target(const struct vt_state_t *state);

/* Return the window with pointer focus, or NULL if none has focus. */
struct vt_window_t *vt_get_pointer_window(const struct vt_state_t *state);

/* Return the next window in focus history, newest first.
 * Pass NULL to start, then pass the previous result to continue. Minimized
 * windows are included. Returns NULL at the end of the history. */
struct vt_window_t *vt_get_recent_window(const struct vt_state_t  *state,
                                         const struct vt_window_t *after);

/* Return the next shell output, starting with NULL. Read-only clients get
 * EPERM. */
struct vt_output_t *vt_get_next_output(const struct vt_state_t  *state,
                                       const struct vt_output_t *after);

/* Return the output rectangle in global logical pixels. */
struct vt_geometry_t vt_output_get_geometry(const struct vt_output_t *output);

/* Return the required buffer dimensions in physical pixels. */
void vt_output_get_size(const struct vt_output_t *output, uint32_t *width,
                        uint32_t *height);

/* A configured output needs a first frame, a repaint after configuration
 * changes, or a frame for outstanding damage. */
bool vt_output_needs_redraw(const struct vt_output_t *output);

/* Restore built-in composition on a given output. Returns true if an active
 * output was handed back to builtin composition. */
bool vt_output_hand_back(struct vt_output_t *output);

/* Create or retrieve the output's borrowed Wayland surface.
 * Use this for custom damage, explicit synchronization or a graphics swapchain.
 * A non-null buffer takes over the output on wl_surface.commit. */
struct wl_surface *vt_output_get_surface(struct vt_output_t *output);

struct vt_output_buffer_t {
  struct wl_buffer *buffer;
  int               fd;
  uint64_t          modifier;
  uint32_t          format, planes, offsets[4], strides[4];
};

/* Import the server's three scanout buffers at the current output size.
 * Only buffers[0] is initially writable. Wait for wl_buffer.release before
 * writing any other buffer or reusing one. Redraw the full buffer unless
 * the server supplies a damage batch. Only present on this output.
 * Destroy the wl_buffers and close the descriptors when done.
 * This performs one roundtrip on a private queue. */
bool vt_output_share_buffers(struct vt_output_t       *output,
                             struct vt_output_buffer_t buffers[3]);

/* Pass a borrowed sync file before the next output DMA-BUF commit. */
bool vt_output_set_render_fence(struct vt_output_t *output, int fd);

/* Replace only the image for this damage batch. The fence is borrowed. */
bool vt_output_present_buffer(struct vt_output_t *output,
                              struct wl_buffer *buffer, uint32_t serial,
                              int fd);

/* Present a frame and acknowledge the latest damage batch.
 * Uses the batch's rectangles when tracking damage, otherwise damages the
 * entire output. Pass NULL to restore built-in composition.
 * The caller owns the buffer and handles wl_buffer.release. */
bool vt_output_present(struct vt_output_t *output, struct wl_buffer *buffer);

/* Add a shell-owned region to the next damage batch in output pixels.
 * Requires an active output with damage tracking enabled. */
bool vt_output_damage(struct vt_output_t *output, struct vt_geometry_t rect);

/* Present a frame with explicit output pixel damage and a batch serial.
 * Use the serial from the frame you drew, or zero to leave a batch pending.
 * Pass NULL for rects to damage the whole output. */
bool vt_output_present_damage(struct vt_output_t *output,
                              struct wl_buffer *buffer, uint32_t serial,
                              const struct vt_geometry_t *rects, size_t count);

/* Acknowledge a batch on the next output surface commit.
 * Use this before swapping a graphics surface instead of vt_output_present().
 */
bool vt_output_ack_damage(struct vt_output_t *output, uint32_t serial);

/* Request one output_frame callback. Multiple pending requests coalesce. */
bool vt_output_request_frame(struct vt_output_t *output);

/* Select how a window tree participates in desktop occlusion. */
enum vt_occlusion_t {
  VT_OCCLUSION_NORMAL = 0,
  VT_OCCLUSION_NO_COVERAGE = 1 << 0,
  VT_OCCLUSION_UNFILTERED = 1 << 1,
};

/* Stage visibility overrides for the next shell commit.
 * NO_COVERAGE keeps changes behind the tree visible. UNFILTERED also keeps
 * the tree's own content available and damages its projection or the output. */
bool vt_window_set_occlusion(struct vt_window_t *window, uint32_t flags);

/* Replace the toplevel's opaque coverage on tracked outputs at the next commit.
 * Rectangles are relative to the window's logical top left and can extend
 * outside it. Pass NULL and zero to restore the application's coverage, or
 * a non-NULL pointer and zero for empty coverage. The array is copied. */
bool vt_window_set_opaque_region(struct vt_window_t         *window,
                                 const struct vt_geometry_t *rects,
                                 size_t                      count);

/* Stage projected bounds in global logical pixels for a custom window tree.
 * Pass an empty rectangle to restore ordinary placement and damage. */
bool vt_window_set_projection(struct vt_window_t  *window,
                              struct vt_geometry_t bounds);

/* Associate local data with a window for its lifetime. The caller owns it. */
void vt_window_set_data(struct vt_window_t *window, void *data);

/* Return the window's local data, initially NULL. */
void *vt_window_get_data(const struct vt_window_t *window);

/* Return the last reported position and size of the window. */
struct vt_geometry_t vt_window_get_geometry(const struct vt_window_t *window);

/* Return the last reported window mode. */
enum vt_window_mode_t vt_window_get_mode(const struct vt_window_t *window);

/* Return whether the window is minimized. */
bool vt_window_is_minimized(const struct vt_window_t *window);

/* Stage a keyboard focus change for the next commit. Pass NULL to clear focus.
 * All window control calls require the shell role. Read-only calls fail with
 * EPERM and send no request. */
bool vt_focus(struct vt_state_t *state, struct vt_window_t *window);

/* Stage a raise of the window and its transient family. */
bool vt_window_raise(struct vt_window_t *window);

/* Ask the application to close the window on the next commit. */
bool vt_window_close(struct vt_window_t *window);

/* Stage a new top-left position in global logical pixels. */
bool vt_window_set_position(struct vt_window_t *window, int32_t x, int32_t y);

/* Request a positive width and height in logical pixels on the next commit. */
bool vt_window_set_size(struct vt_window_t *window, int32_t width,
                        int32_t height);

/* Stage a window mode change. Pass NULL for the primary output. */
bool vt_window_set_mode(struct vt_window_t *window, enum vt_window_mode_t mode,
                        struct wl_output *output);

/* Stage a minimize or restore request without changing the window mode. */
bool vt_window_set_minimized(struct vt_window_t *window, bool minimized);

/* Stage an interactive move or resize.
 * Use a press or interaction request serial while the button is held.
 * Pass zero edges to move the window. */
bool vt_window_begin_interaction(struct vt_window_t *window, uint32_t serial,
                                 uint32_t edges);

/* Identify a binding press, release, or cancellation.
 * Only pointer bindings can be cancelled. */
enum vt_binding_event_t {
  VT_BINDING_PRESSED,
  VT_BINDING_RELEASED,
  VT_BINDING_CANCELLED,
};

/* Describe a pointer binding event. */
struct vt_pointer_event_t {
  /* Identify the window under the pointer, or NULL over empty space. */
  struct vt_window_t *window;

  uint32_t serial;
  /* Carries the timestamp in milliseconds*/
  uint32_t time;
  /* Carries the current modifiers */
  uint32_t modifiers;

  /* Locate the pointer in global logical pixels. */
  double x, y;
};

/* Handle a keybinding press or release. */
typedef void (*vt_key_fn_t)(enum vt_binding_event_t event, void *data);

/* Handle a pointer binding event. Pointer data is valid only during the
 * callback. */
typedef void (*vt_pointer_fn_t)(enum vt_binding_event_t          event,
                                const struct vt_pointer_event_t *pointer,
                                void                            *data);

/* Register a global keybinding using an XKB keysym and an exact modifier mask.
 * Keyboard and pointer bindings require the shell role.
 * Takes effect immediately. Returns NULL and sets errno on failure. */
struct vt_binding_t *vt_bind_key(struct vt_state_t *state, uint32_t keysym,
                                 uint32_t modifiers, vt_key_fn_t callback,
                                 void *data);

/* Register a pointer binding using a Linux input button code and modifier mask.
 * Takes effect on the next commit. A cancelled event has no pointer data.
 * Returns NULL and sets errno on failure. */
struct vt_binding_t *vt_bind_pointer(struct vt_state_t *state, uint32_t button,
                                     uint32_t        modifiers,
                                     vt_pointer_fn_t callback, void *data);

/* Unregister a binding.
 * Safe inside its callback. vt_state_fini() frees remaining bindings. */
void vt_binding_destroy(struct vt_binding_t *binding);

/* Describe a mapped surface within a window. */
enum vt_surface_role_t {
  VT_SURFACE_TOPLEVEL,
  VT_SURFACE_SUBSURFACE,
  VT_SURFACE_POPUP,
};

/* Describe one borrowed buffer. All file descriptors belong to the lease.
 * SHM has one plane. offsets[0] is the start in the pool and size is the
 * payload through the last pixel. Pools may be truncated by their producer.
 * Use vt_buffer_get_shm_data for safe reads.
 *
 * DMA-BUF uses DRM fourcc formats, a modifier and up to four planes.
 * Wait for acquire_fence when it is >= 0. */
struct vt_buffer_info_t {
  bool     dmabuf;
  uint32_t width, height, format, size, planes;
  uint64_t modifier;
  /* Cache DMA-BUF imports by this session-local ID. Zero for SHM. */
  uint64_t             storage_id;
  int                  fds[4], acquire_fence;
  uint32_t             offsets[4], strides[4];
  struct vt_geometry_t damage;
};

/* Describe the source rectangle in transformed buffer pixels. */
struct vt_surface_mapping_t {
  double   x, y, width, height;
  uint32_t transform, alpha;
};

/* Subscribe to a window's surfaces for polling. Both connection types can
 * subscribe. A surface_changed listener subscribes automatically. */
bool vt_window_watch_surfaces(struct vt_window_t *window);

/* Iterate a window's mapped surfaces, starting with NULL. */
struct vt_surface_t *vt_get_next_surface(const struct vt_window_t  *window,
                                         const struct vt_surface_t *after);

/* Return the parent surface, or NULL for the root. */
struct vt_surface_t *vt_surface_get_parent(const struct vt_surface_t *surface);

/* Return the role of the surface. */
enum vt_surface_role_t vt_surface_get_role(const struct vt_surface_t *surface);

/* Return the surface rectangle in logical pixels relative to the window. */
struct vt_geometry_t
vt_surface_get_geometry(const struct vt_surface_t *surface);

/* Return the stacking order within this window, lowest first. */
uint32_t vt_surface_get_order(const struct vt_surface_t *surface);

/* Return the current mapping from buffer pixels to the surface. */
struct vt_surface_mapping_t
vt_surface_get_mapping(const struct vt_surface_t *surface);

/* Return whether the mapped content is fully opaque at unit alpha. */
bool vt_surface_is_opaque(const struct vt_surface_t *surface);

/* Return the latest borrowed buffer, or NULL before delivery or after dropping
 * it. Retain it before dispatching more events if a GPU read is still pending.
 */
struct vt_buffer_t *vt_surface_get_buffer(const struct vt_surface_t *surface);

/* Drop the surface's buffer reference. Retained references remain valid. */
bool vt_surface_drop_buffer(struct vt_surface_t *surface);

/* Request the latest buffer asynchronously, even for unchanged content.
 * The surface listener receives it unless the view closes first. */
bool vt_surface_request_buffer(struct vt_surface_t *surface);

/* Retain a buffer until the caller finishes sampling it. */
struct vt_buffer_t *vt_buffer_ref(struct vt_buffer_t *buffer);

/* Return the read-only description of a retained or borrowed buffer. */
const struct vt_buffer_info_t *
vt_buffer_get_info(const struct vt_buffer_t *buffer);

/* Read-only SHM pixels at the buffer offset, valid while holding the lease.
 * Returns NULL on mapping failure or for a DMA-BUF buffer. A truncated mapping
 * that faults is replaced with zeros. */
const void *vt_buffer_get_shm_data(struct vt_buffer_t *buffer);

/* Add a sync file for a GPU read. The caller retains ownership of the FD. */
bool vt_buffer_add_release_fence(struct vt_buffer_t *buffer, int fence);

/* Drop one retained reference. Release outstanding references before state
 * teardown. */
void vt_buffer_unref(struct vt_buffer_t *buffer);

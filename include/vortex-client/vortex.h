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

struct wl_display;

/* Opaque Vortex client state. */
struct vt_state_t;

struct vt_init_options_t {
  /* Optional path or executable name. Defaults to vortex-server on PATH. */
  const char *server_path;

  /* Optional NULL-terminated server arguments, excluding argv[0] and
   * --ready-fd. The strings are only borrowed during initialization. */
  const char *const *server_args;
};

/* Start a server and connect to its Wayland socket. Pass NULL for defaults.
 * Returns NULL and sets errno on failure. */
struct vt_state_t *vt_state_init(const struct vt_init_options_t *options);

/* Borrow the Wayland connection until vt_state_fini(). */
struct wl_display *vt_get_display(const struct vt_state_t *state);
/* Borrow the Wayland socket name until vt_state_fini(). */
const char        *vt_get_socket_name(const struct vt_state_t *state);

/* Disconnect and stop the server started by vt_state_init(). */
void vt_state_fini(struct vt_state_t *state);

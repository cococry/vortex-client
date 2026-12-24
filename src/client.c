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

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client-core.h>

static int                _spawn_server(struct vt_state_t              *state,
                                        const struct vt_init_options_t *options);
static bool               _read_socket_name(struct vt_state_t *state, int fd);
static struct wl_display *_connect_display(const char *name);
static void               _stop_server(pid_t server);

static int _spawn_server(struct vt_state_t              *state,
                         const struct vt_init_options_t *options) {
  const char *path =
      options && options->server_path ? options->server_path : "vortex-server";
  const char *const *args = options ? options->server_args : NULL;
  size_t             count = 0;
  while (args && args[count])
    count++;

  char **argv = calloc(count + 4, sizeof(*argv));
  if (!argv)
    return -1;

  argv[0] = (char *)path;
  argv[1] = "--ready-fd";
  argv[2] = "3";
  for (size_t i = 0; i < count; i++)
    argv[i + 3] = (char *)args[i];

  int pipe_fds[2];
  if (pipe2(pipe_fds, O_CLOEXEC) < 0) {
    free(argv);
    return -1;
  }

  /* the read end can already be fd 3, so close it before the dup */
  posix_spawn_file_actions_t actions;
  int                        error = posix_spawn_file_actions_init(&actions);
  if (!error) {
    error = posix_spawn_file_actions_addclose(&actions, pipe_fds[0]);
    if (!error)
      error = posix_spawn_file_actions_adddup2(&actions, pipe_fds[1], 3);

    if (!error)
      error = posix_spawnp(&state->server, path, &actions, NULL, argv, environ);

    posix_spawn_file_actions_destroy(&actions);
  }

  free(argv);
  close(pipe_fds[1]);
  if (error) {
    close(pipe_fds[0]);
    errno = error;
    return -1;
  }

  return pipe_fds[0];
}

static bool _read_socket_name(struct vt_state_t *state, int fd) {
  struct pollfd ready = {.fd = fd, .events = POLLIN};
  size_t        used = 0;
  while (used < sizeof(state->socket_name)) {
    int result = poll(&ready, 1, 10000);
    if (result < 0 && errno == EINTR)
      continue;

    if (result <= 0) {
      if (!result)
        errno = ETIMEDOUT;

      return false;
    }

    ssize_t n =
        read(fd, state->socket_name + used, sizeof(state->socket_name) - used);
    if (n < 0 && errno == EINTR)
      continue;

    if (n <= 0) {
      if (!n)
        errno = ECONNREFUSED;

      return false;
    }

    used += (size_t)n;
    if (state->socket_name[used - 1] == '\n') {
      state->socket_name[used - 1] = '\0';
      if (used > 1 && !memchr(state->socket_name, '\0', used - 1) &&
          !strchr(state->socket_name, '/') && !strchr(state->socket_name, '\n'))
        return true;

      break;
    }
  }

  errno = EPROTO;
  return false;
}

static struct wl_display *_connect_display(const char *name) {
  const char *runtime = getenv("XDG_RUNTIME_DIR");
  if (!runtime || !*runtime) {
    errno = ENOENT;
    return NULL;
  }

  struct sockaddr_un addr = {.sun_family = AF_UNIX};
  int                len =
      snprintf(addr.sun_path, sizeof(addr.sun_path), "%s/%s", runtime, name);
  if (len < 0 || (size_t)len >= sizeof(addr.sun_path)) {
    errno = ENAMETOOLONG;
    return NULL;
  }

  /* wl_display_connect() would pick up an inherited WAYLAND_SOCKET first */
  int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (fd < 0)
    return NULL;

  if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
    int error = errno;
    close(fd);
    errno = error;
    return NULL;
  }

  return wl_display_connect_to_fd(fd);
}

static void _stop_server(pid_t server) {
  if (server <= 0)
    return;

  pid_t result;
  do {
    result = waitpid(server, NULL, WNOHANG);
  } while (result < 0 && errno == EINTR);

  if (result != 0)
    return;

  kill(server, SIGTERM);
  /* give the compositor time to release its session and remove the socket */
  for (int i = 0; i < 200; i++) {
    result = waitpid(server, NULL, WNOHANG);
    if (result > 0 || (result < 0 && errno != EINTR))
      return;

    nanosleep(&(struct timespec){.tv_nsec = 10000000}, NULL);
  }

  kill(server, SIGKILL);
  while (waitpid(server, NULL, 0) < 0 && errno == EINTR) {
  }
}

struct vt_state_t *vt_state_init(const struct vt_init_options_t *options) {
  struct vt_state_t *state = calloc(1, sizeof(*state));
  if (!state)
    return NULL;

  int fd = _spawn_server(state, options);
  if (fd >= 0) {
    bool ready = _read_socket_name(state, fd);
    int  error = errno;
    close(fd);
    if (ready)
      state->display = _connect_display(state->socket_name);
    else
      errno = error;
  }

  if (!state->display) {
    int error = errno;
    vt_state_fini(state);
    errno = error;
    return NULL;
  }

  return state;
}

struct vt_state_t *vt_connect(const char *display_name) {
  struct vt_state_t *state = calloc(1, sizeof(*state));
  if (!state)
    return NULL;

  state->display = wl_display_connect(display_name);
  if (!state->display) {
    int error = errno;
    free(state);
    errno = error;
    return NULL;
  }

  const char *name = display_name;
  if (!name && !getenv("WAYLAND_SOCKET")) {
    name = getenv("WAYLAND_DISPLAY");
    if (!name)
      name = "wayland-0";
  }

  if (name && strlen(name) < sizeof(state->socket_name))
    strcpy(state->socket_name, name);

  return state;
}

struct vt_state_t *vt_attach(struct wl_display *display) {
  if (!display) {
    errno = EINVAL;
    return NULL;
  }

  struct vt_state_t *state = calloc(1, sizeof(*state));
  if (!state)
    return NULL;

  state->display = display;
  state->borrowed = true;
  return state;
}

struct wl_display *vt_get_display(const struct vt_state_t *state) {
  return state ? state->display : NULL;
}

const char *vt_get_socket_name(const struct vt_state_t *state) {
  return state && state->socket_name[0] ? state->socket_name : NULL;
}

void vt_state_fini(struct vt_state_t *state) {
  if (!state)
    return;

  vt_session_finish(state);
  if (state->display && !state->borrowed)
    wl_display_disconnect(state->display);

  _stop_server(state->server);
  free(state);
}

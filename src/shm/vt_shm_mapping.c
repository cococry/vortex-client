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
#include "vt_shm_mapping.h"

#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

struct mapping_t {
  _Atomic(struct mapping_t *) next;
  dev_t                       device;
  ino_t                       inode;
  size_t                      size;
  void                       *data;
  unsigned                    refs;
  atomic_bool                 faulted;
};

static _Atomic(struct mapping_t *) mappings;
static atomic_uint                 readers;
static struct sigaction            previous;
static pthread_mutex_t             lock = PTHREAD_MUTEX_INITIALIZER;

static void _sigbus(int sig, siginfo_t *info, void *context);

static void _sigbus(int sig, siginfo_t *info, void *context) {
  int saved = errno;

  /* a driver thread may be doing the upload. the handler must be able to
   * walk the list even if it interrupted a thread holding the mutex. */
  if (info->si_code == BUS_ADRERR || info->si_code == BUS_OBJERR) {
    atomic_fetch_add(&readers, 1);

    for (struct mapping_t *m = mappings; m; m = m->next) {
      if ((uintptr_t)info->si_addr - (uintptr_t)m->data >= m->size)
        continue;

      /* let the faulting instruction retry against zeros. jumping out of
       * a driver in the middle of an upload would leave its state broken. */
      if (m->faulted ||
          mmap(m->data, m->size, PROT_READ,
               MAP_PRIVATE | MAP_FIXED | MAP_ANONYMOUS, -1, 0) != MAP_FAILED) {
        m->faulted = true;
        atomic_fetch_sub(&readers, 1);
        errno = saved;
        return;
      }

      break;
    }

    atomic_fetch_sub(&readers, 1);
  }

  errno = saved;
  if (previous.sa_handler == SIG_DFL) {
    sigaction(sig, &previous, NULL);
    raise(sig);
  } else if (previous.sa_handler != SIG_IGN) {
    if (previous.sa_flags & SA_SIGINFO)
      previous.sa_sigaction(sig, info, context);
    else
      previous.sa_handler(sig);
  }
}

const void *vt_shm_map(int fd, size_t size) {
  struct stat st;

  if (!size || fstat(fd, &st) < 0 || !S_ISREG(st.st_mode))
    return NULL;

  pthread_mutex_lock(&lock);

  /* multiple buffers, including ones on different views, can share a pool.
   * leave older mappings in place on growth until their leases are gone. */
  for (struct mapping_t *m = mappings; m; m = m->next) {
    if (m->device == st.st_dev && m->inode == st.st_ino && m->size >= size &&
        !m->faulted) {
      m->refs++;
      pthread_mutex_unlock(&lock);
      return m->data;
    }
  }

  struct mapping_t *m = calloc(1, sizeof(*m));

  if (!m)
    goto fail;

  m->data = mmap(NULL, size, PROT_READ, MAP_SHARED, fd, 0);

  if (m->data == MAP_FAILED)
    goto fail;

  if (!mappings) {
    struct sigaction action = {.sa_sigaction = _sigbus, .sa_flags = SA_SIGINFO};
    sigemptyset(&action.sa_mask);

    if (sigaction(SIGBUS, &action, &previous) < 0) {
      munmap(m->data, size);
      goto fail;
    }
  }

  m->size = size;
  m->device = st.st_dev;
  m->inode = st.st_ino;
  m->refs = 1;
  atomic_init(&m->faulted, false);
  atomic_init(&m->next, mappings);
  mappings = m;
  pthread_mutex_unlock(&lock);
  return m->data;

fail:
  pthread_mutex_unlock(&lock);
  free(m);
  return NULL;
}

void vt_shm_unmap(const void *data) {
  if (!data)
    return;

  pthread_mutex_lock(&lock);

  _Atomic(struct mapping_t *) *link = &mappings;

  while (*link && (*link)->data != data)
    link = &(*link)->next;

  struct mapping_t *m = *link;

  if (!m || --m->refs) {
    pthread_mutex_unlock(&lock);
    return;
  }

  *link = m->next;

  /* a fault on another pool may still be walking past this entry */
  while (atomic_load(&readers))
    sched_yield();

  if (!mappings) {
    struct sigaction current;

    if (sigaction(SIGBUS, NULL, &current) == 0 &&
        current.sa_sigaction == _sigbus)
      sigaction(SIGBUS, &previous, NULL);
  }

  pthread_mutex_unlock(&lock);
  munmap(m->data, m->size);
  free(m);
}

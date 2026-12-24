project(
  'vortex-client',
  'c',
  version: '0.1.0',
  meson_version: '>=1.1',
  default_options: [
    'default_library=shared',
    'c_std=c11',
    'warning_level=3',
    'werror=false',
  ],
)

vortex_client_inc = include_directories('include')
dep_wayland_client = dependency('wayland-client')

vortex_client_lib = library(
  'vortex-client',
  sources: ['src/client.c'],
  include_directories: vortex_client_inc,
  dependencies: dep_wayland_client,
  install: true,
)

vortex_client_dep = declare_dependency(
  link_with: vortex_client_lib,
  include_directories: vortex_client_inc,
  dependencies: dep_wayland_client,
)

install_headers(
  'include/vortex-client/vortex.h',
  subdir: 'vortex-client',
)

import('pkgconfig').generate(
  name: 'vortex-client',
  filebase: 'vortex-client',
  description: 'Vortex compositor client library',
  version: meson.project_version(),
  libraries: vortex_client_lib,
  requires_private: ['wayland-client'],
  subdirs: ['.', 'vortex-client'],
)

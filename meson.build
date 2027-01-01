project(
  'vortex-client',
  'c',
  version: '1.1.0',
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
dep_xkbcommon = dependency('xkbcommon')

vortex_protocols = subproject('vortex-protocols', version: '>=1.1.0').get_variable('vortex_protocols')

wayland_scanner = find_program('wayland-scanner')
protocol_sources = []
foreach protocol : ['vt-shell-v2', 'vt-keybinds-v2', 'vt-window-list-v2', 'vt-surface-v2']
  foreach mode : ['client-header', 'private-code']
    suffix = mode == 'client-header' ? '-client-protocol.h' : '-protocol.c'
    protocol_sources += custom_target(
      protocol + '-' + mode,
      input: vortex_protocols[protocol],
      output: protocol + suffix,
      command: [wayland_scanner, mode, '@INPUT@', '@OUTPUT@'],
    )
  endforeach
endforeach

shm_mapping_dep = declare_dependency(
  sources: files('src/shm/vt_shm_mapping.c'),
  dependencies: dependency('threads'),
  include_directories: include_directories('src/shm'),
)

client_deps = [dep_wayland_client, dep_xkbcommon]
client_public_deps = []
client_modules = []
client_headers = files('include/vortex-client/vortex.h')
client_requires = []

foreach module : get_option('modules')
  subdir('src/modules/' + module)
endforeach

vortex_client_lib = library(
  'vortex-client',
  sources: ['src/client.c', 'src/shell.c', 'src/surface.c'] + protocol_sources,
  include_directories: vortex_client_inc,
  dependencies: client_deps + [shm_mapping_dep],
  link_whole: client_modules,
  install: true,
)

vortex_client_dep = declare_dependency(
  link_with: vortex_client_lib,
  include_directories: vortex_client_inc,
  dependencies: [dep_wayland_client, dep_xkbcommon] + client_public_deps,
)

install_headers(
  client_headers,
  subdir: 'vortex-client',
)

import('pkgconfig').generate(
  name: 'vortex-client',
  filebase: 'vortex-client',
  description: 'Vortex compositor client library',
  version: meson.project_version(),
  libraries: vortex_client_lib,
  requires: client_requires,
  requires_private: ['wayland-client', 'xkbcommon'],
  subdirs: ['.', 'vortex-client'],
)

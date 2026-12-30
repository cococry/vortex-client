runara_sp = subproject('runara', version: '>=5.11.1', default_options: ['backends=all'])
runara_dep = runara_sp.get_variable('runara_dep')
render_deps = [runara_dep]
render_sources = files('render.c', 'shell.c')
render_args = []
if runara_sp.get_variable('build_opengl')
  render_deps += [dependency('egl'), dependency('wayland-egl')]
  render_args += '-DVT_HAS_OPENGL'
endif
if runara_sp.get_variable('build_vulkan')
  render_deps += dependency('vulkan')
  render_args += '-DVT_HAS_VULKAN'
endif

client_modules += static_library(
  'vortex-client-module-render',
  render_sources,
  include_directories: vortex_client_inc,
  dependencies: client_deps + render_deps,
  c_args: render_args,
  pic: true,
)
client_deps += render_deps
client_public_deps += runara_dep
client_requires += 'runara'
client_headers += files('../../../include/vortex-client/render.h')

module_lib = shared_library('cgtp_module', 'module.c',
  include_directories: inc,
  dependencies: [ltdl_dep],
  install: true,
  install_dir: install_libdir,
  install_rpath: origin_rpath)

module_dep = declare_dependency(link_with: module_lib, include_directories: inc)

app_mod = shared_library('cgtp_app', 'app.c',
  name_prefix: '',
  include_directories: inc,
  dependencies: [module_dep],
  install: true,
  install_dir: install_libdir,
  install_rpath: origin_rpath)

cgtp_exe = executable('cgtp', 'main.c',
  include_directories: inc,
  dependencies: [module_dep],
  install: true,
  install_rpath: '$ORIGIN/..' / install_libdir)

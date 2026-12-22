project('prettyprint', 'c',
  version: '0.0.0',
  license: 'MIT',
  default_options: ['c_std=c99', 'warning_level=0', 'default_library=shared'])

pp_lib = shared_library('prettyprint',
  'src/prettyprint.c',
  install: true,
  install_dir: get_option('libdir') / 'cgtp')

prettyprint_dep = declare_dependency(
  link_with: pp_lib,
  include_directories: include_directories('src'))

meson.override_dependency('prettyprint', prettyprint_dep)

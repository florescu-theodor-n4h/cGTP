# SPDX-License-Identifier: AGPL-3.0-or-later
# Meson overlay for BittyHTTP (MIT), built as a shared library. It is a
# sockets program by nature, so it is the one place besides the platform
# layer that uses POSIX.
project('bittyhttp', 'c', version: '1.5', license: 'MIT',
  default_options: ['warning_level=0'])

bittyhttp_lib = shared_library('bittyhttp', 'src/WebServer.c', 'src/SocketsCon.c', 'src/Clock.c',
  c_args: ['-D_DEFAULT_SOURCE'],
  install: true,
  install_dir: get_option('libdir') / 'cgtp',
  install_rpath: '$ORIGIN')

bittyhttp_dep = declare_dependency(link_with: bittyhttp_lib,
  include_directories: include_directories('src', is_system: true))

meson.override_dependency('bittyhttp', bittyhttp_dep)

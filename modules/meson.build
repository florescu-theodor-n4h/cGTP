# Optional modules, each loaded at runtime only when configured.

# Hardware access through a user supplied helper, under strict limits.
gpio_mod = shared_module('cgtp_tools_gpio', 'gpio/gpio.c', 'gpio/pins.c', 'gpio/uart.c',
  'gpio/bus.c', 'gpio/media.c', 'gpio/avr.c',
  name_prefix: '',
  include_directories: inc,
  dependencies: [module_dep, message_dep, process_dep, sandbox_dep],
  install: true,
  install_dir: install_libdir,
  install_rpath: origin_rpath)

# Registered background processes, their consoles and pipes between them.
console_mod = shared_module('cgtp_tools_console', 'console/console.c',
  name_prefix: '',
  include_directories: inc,
  dependencies: [module_dep, message_dep, process_dep, sandbox_dep],
  install: true,
  install_dir: install_libdir,
  install_rpath: origin_rpath)

# Files the user shares, edited together through git.
git_mod = shared_module('cgtp_tools_git', 'git/git.c',
  name_prefix: '',
  include_directories: inc,
  dependencies: [module_dep, message_dep, process_dep, sandbox_dep],
  install: true,
  install_dir: install_libdir,
  install_rpath: origin_rpath)

# Development tools of /ide mode: project files and containerised builds.
ide_mod = shared_module('cgtp_tools_ide', 'ide/ide.c',
  name_prefix: '',
  include_directories: inc,
  dependencies: [module_dep, message_dep, process_dep, sandbox_dep, expand_dep, depgraph_dep],
  install: true,
  install_dir: install_libdir,
  install_rpath: origin_rpath)

# File list, search and symbol index of the project.
index_mod = shared_module('cgtp_tools_index', 'index/index.c',
  name_prefix: '',
  include_directories: inc,
  dependencies: [module_dep, message_dep, process_dep, sandbox_dep, expand_dep, match_dep],
  install: true,
  install_dir: install_libdir,
  install_rpath: origin_rpath)

# Learning algorithms in plain ISO C, and the tool module around them.
mlcore_lib = shared_library('cgtp_mlcore', 'ml/learn.c',
  include_directories: inc,
  dependencies: [module_dep, message_dep, cc.find_library('m', required: false)],
  install: true,
  install_dir: install_libdir,
  install_rpath: origin_rpath)

mlcore_dep = declare_dependency(link_with: mlcore_lib,
  include_directories: [inc, include_directories('ml')])

shared_module('cgtp_tools_ml', 'ml/ml.c',
  name_prefix: '',
  include_directories: inc,
  dependencies: [module_dep, message_dep, process_dep, sandbox_dep, mlcore_dep],
  install: true,
  install_dir: install_libdir,
  install_rpath: origin_rpath)

# Picture decoding for graphical front ends; each format library is optional.
png_dep = dependency('libpng', required: false, static: false)
jpeg_dep = dependency('libjpeg', required: false, static: false)
webp_dep = dependency('libwebp', required: false, static: false)
pictures_args = []
foreach pair : [[png_dep, 'PNG'], [jpeg_dep, 'JPEG'], [webp_dep, 'WEBP']]
  if pair[0].found()
    pictures_args += '-DCGTP_HAVE_' + pair[1]
  endif
endforeach

pictures_mod = shared_module('cgtp_pictures', 'pictures/pictures.c',
  name_prefix: '',
  c_args: pictures_args,
  include_directories: inc,
  dependencies: [module_dep, png_dep, jpeg_dep, webp_dep],
  install: true,
  install_dir: install_libdir,
  install_rpath: origin_rpath)

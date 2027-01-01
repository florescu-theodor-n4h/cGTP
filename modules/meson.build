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

# TempleOS DolDoc documents, on a prebuilt libdoldoc and its header.
fs = import('fs')
doldoc_dir = get_option('doldoc_dir')
if doldoc_dir == ''
  doldoc_dir = meson.project_source_root()
endif
doldoc_found = fs.is_file(doldoc_dir / 'doldoc.h') and fs.is_file(doldoc_dir / 'libdoldoc.so.1.0.0')
if get_option('doldoc').enabled() and not doldoc_found
  error('doldoc.h and libdoldoc.so.1.0.0 not found in ' + doldoc_dir)
endif
doldoc_found = doldoc_found and not get_option('doldoc').disabled()

if doldoc_found
  # Copied under the soname, so the module finds it next to itself.
  doldoc_so = configure_file(input: doldoc_dir / 'libdoldoc.so.1.0.0',
    output: 'libdoldoc.so.1', copy: true, install: true, install_dir: install_libdir)
  configure_file(input: doldoc_dir / 'doldoc.h', output: 'doldoc.h', copy: true)

  doldoc_mod = shared_module('cgtp_tools_doldoc', 'doldoc/dd.c',
    name_prefix: '',
    include_directories: [inc, include_directories('.')],
    dependencies: [module_dep, message_dep, sandbox_dep, expand_dep],
    link_args: [meson.current_build_dir() / 'libdoldoc.so.1'],
    build_rpath: meson.current_build_dir(),
    install: true,
    install_dir: install_libdir,
    install_rpath: origin_rpath)
endif

subdir('coreutils')
subdir('remote')
subdir('gdb')
subdir('lsp')
subdir('fetch')

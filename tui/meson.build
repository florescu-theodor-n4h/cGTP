tui_mod = shared_library('cgtp_tui',
  'tui.c', 'input.c', 'render.c', 'highlight.c', 'text.c',
  name_prefix: '',
  include_directories: inc,
  dependencies: [module_dep, ncurses_dep, prettyprint_dep],
  install: true,
  install_dir: install_libdir,
  install_rpath: origin_rpath)

tui_dep = declare_dependency(link_with: tui_mod, include_directories: inc)

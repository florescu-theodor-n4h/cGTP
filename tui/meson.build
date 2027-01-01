tui_mod = shared_library('cgtp_tui',
  'tui.c', 'input.c', 'render.c', 'highlight.c', 'text.c', 'blocks.c', 'clipboard.c',
  'viewer.c', 'editor.c', 'snippet.c', 'palette.c', 'help.c',
  name_prefix: '',
  include_directories: inc,
  dependencies: [module_dep, message_dep, process_dep, i18n_dep, match_dep, ncurses_dep,
    prettyprint_dep],
  install: true,
  install_dir: install_libdir,
  install_rpath: origin_rpath)

tui_dep = declare_dependency(link_with: tui_mod, include_directories: inc)

# Optional Athena front end, loaded instead of cgtp_tui with frontend=x11.
xaw_dep = dependency('xaw7', required: get_option('x11'), static: false)
xt_dep = dependency('xt', required: get_option('x11'), static: false)
x11_dep = dependency('x11', required: get_option('x11'), static: false)
if xaw_dep.found() and xt_dep.found() and x11_dep.found()
  shared_library('cgtp_tui_x11', 'x11.c', 'x11_pictures.c', 'editor.c', 'input.c', 'text.c',
    name_prefix: '',
    include_directories: inc,
    dependencies: [module_dep, message_dep, i18n_dep, match_dep, xaw_dep, xt_dep, x11_dep],
    install: true,
    install_dir: install_libdir,
    install_rpath: origin_rpath)
endif

# Optional web front end (frontend=web), loopback only.
bittyhttp_dep = dependency('bittyhttp', fallback: ['bittyhttp', 'bittyhttp_dep'],
  required: get_option('web'), static: false)
if bittyhttp_dep.found()
  web_mod = shared_module('cgtp_tui_web', 'web.c',
    name_prefix: '',
    include_directories: inc,
    dependencies: [module_dep, message_dep, bittyhttp_dep],
    install: true,
    install_dir: install_libdir,
    install_rpath: origin_rpath)
endif

# Optional X11 selection owner for the terminal UI (clipboard=x11 or auto).
clip_x11_mod = disabler()
if x11_dep.found()
  clip_x11_mod = shared_module('cgtp_clip_x11', 'clip_x11.c',
    name_prefix: '',
    include_directories: inc,
    dependencies: [module_dep, x11_dep],
    install: true,
    install_dir: install_libdir,
    install_rpath: origin_rpath)
endif

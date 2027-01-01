anthropic_mod = shared_module('cgtp_provider_anthropic', 'anthropic.c', 'turn.c',
  name_prefix: '',
  include_directories: inc,
  dependencies: [module_dep, message_dep, stream_dep, http_dep, debug_dep],
  install: true,
  install_dir: install_libdir,
  install_rpath: origin_rpath)

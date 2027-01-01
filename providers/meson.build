http_lib = shared_library('cgtp_http', 'http.c',
  include_directories: inc,
  dependencies: [module_dep, message_dep, curl_dep],
  install: true,
  install_dir: install_libdir,
  install_rpath: module_rpath)

http_dep = declare_dependency(link_with: http_lib, include_directories: inc)

subdir('anthropic')
subdir('openai')

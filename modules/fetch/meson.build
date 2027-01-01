# web_fetch tool for the model, on libcurl.
fetch_mod = shared_module('cgtp_tools_fetch', 'fetch.c',
  name_prefix: '',
  include_directories: inc,
  dependencies: [module_dep, message_dep, curl_dep],
  install: true,
  install_dir: install_libdir,
  install_rpath: module_rpath)

if get_option('tests').enabled()
  test_fetch = executable('test_fetch', 'test_fetch.c',
    include_directories: inc,
    dependencies: [module_dep, message_dep])

  test_fetch_python = find_program('python3', required: false)
  if test_fetch_python.found()
    test('fetch', find_program('sh'),
      args: [files('test_fetch.sh'), test_fetch, files('test_server.py')],
      env: {'CGTP_MODULE_PATH': meson.current_build_dir()},
      depends: [fetch_mod], timeout: 60)
  endif
endif

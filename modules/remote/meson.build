# Remote access to registered hosts and target board services.
remote_mod = shared_module('cgtp_tools_remote', 'remote.c',
  name_prefix: '',
  include_directories: inc,
  dependencies: [module_dep, message_dep, process_dep, sandbox_dep],
  install: true,
  install_dir: install_libdir,
  install_rpath: origin_rpath)

if get_option('tests').enabled()
  test_remote = executable('test_remote', 'test_remote.c',
    include_directories: inc,
    dependencies: [module_dep, message_dep])

  test('remote', find_program('sh'),
    args: [files('test_remote.sh'), test_remote],
    env: {'CGTP_MODULE_PATH': meson.current_build_dir()},
    depends: [remote_mod], timeout: 60)
endif

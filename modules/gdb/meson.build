# Debugging through GDB's machine interface, with a closed tool set.
gdb_mod = shared_module('cgtp_tools_gdb', 'gdb.c',
  name_prefix: '',
  include_directories: inc,
  dependencies: [module_dep, message_dep, process_dep, sandbox_dep],
  install: true,
  install_dir: install_libdir,
  install_rpath: origin_rpath)

if get_option('tests').enabled()
  test_gdb = executable('test_gdb', 'test_gdb.c',
    include_directories: inc,
    dependencies: [module_dep, message_dep])

  # The program under test: symbols wanted, no optimisation.
  gdb_fixture = executable('gdb_fixture', 'fixture.c',
    override_options: ['optimization=0', 'debug=true'])

  test('gdb', find_program('sh'),
    args: [files('test_gdb.sh'), test_gdb, gdb_fixture],
    env: {'CGTP_MODULE_PATH': meson.current_build_dir()},
    depends: [gdb_mod], timeout: 120)
endif

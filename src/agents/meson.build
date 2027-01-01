agents_lib = shared_library('cgtp_agents', 'agents.c',
  include_directories: inc,
  dependencies: [module_dep, message_dep],
  install: true,
  install_dir: install_libdir,
  install_rpath: origin_rpath)

agents_dep = declare_dependency(link_with: agents_lib,
  include_directories: [inc, include_directories('.')])

if get_option('tests').enabled()
  # The session library is declared after this directory, so the test of its
  # subtask tool builds the source in.
  test_agents = executable('test_agents', '../../tests/test_agents.c', '../session.c',
    include_directories: inc,
    dependencies: [agents_dep, module_dep, message_dep])

  test('agents', test_agents, timeout: 60)
endif

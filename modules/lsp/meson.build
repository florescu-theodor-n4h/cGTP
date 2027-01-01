# clangd client of /ide mode.
lsp_mod = shared_module('cgtp_tools_lsp', 'lsp.c',
  name_prefix: '',
  include_directories: inc,
  dependencies: [module_dep, message_dep, process_dep, sandbox_dep, expand_dep],
  install: true,
  install_dir: install_libdir,
  install_rpath: origin_rpath)

if get_option('tests').enabled()
  test_lsp = executable('test_lsp', 'test_lsp.c',
    include_directories: inc,
    dependencies: [module_dep, message_dep])

  test('lsp', find_program('sh'),
    args: [files('test_lsp.sh'), test_lsp],
    env: {'CGTP_MODULE_PATH': meson.current_build_dir()},
    depends: [lsp_mod], timeout: 120)
endif

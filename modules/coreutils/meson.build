# File and text tools of /ide mode, in the manner of coreutils and moreutils.
pcre2_dep = dependency('libpcre2-8', version: '>=10.38', static: false)

coreutils_mod = shared_module('cgtp_tools_coreutils', 'coreutils.c', 'files.c', 'text.c',
  'write.c',
  name_prefix: '',
  include_directories: inc,
  dependencies: [module_dep, message_dep, process_dep, sandbox_dep, expand_dep, pcre2_dep],
  install: true,
  install_dir: install_libdir,
  install_rpath: origin_rpath)

if get_option('tests').enabled()
  test_coreutils = executable('test_coreutils',
    meson.project_source_root() / 'tests' / 'test_coreutils.c',
    include_directories: inc,
    dependencies: [module_dep, message_dep])

  test('coreutils', find_program('sh'),
    args: [meson.project_source_root() / 'tests' / 'test_coreutils.sh', test_coreutils],
    env: {'CGTP_MODULE_PATH': meson.current_build_dir()},
    depends: [coreutils_mod], timeout: 60)

  test_index = executable('test_index',
    meson.project_source_root() / 'tests' / 'test_index.c',
    include_directories: inc,
    dependencies: [module_dep, message_dep])

  test('index', find_program('sh'),
    args: [meson.project_source_root() / 'tests' / 'test_index.sh', test_index],
    env: {'CGTP_MODULE_PATH': fs.parent(index_mod.full_path())},
    depends: [index_mod], timeout: 60)
endif

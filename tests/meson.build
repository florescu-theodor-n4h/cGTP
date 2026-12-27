fs = import('fs')

test_render = executable('test_render', 'test_render.c',
  include_directories: inc,
  dependencies: [module_dep, tui_dep])

test('render', test_render)

test_core = executable('test_core', 'test_core.c',
  include_directories: inc,
  dependencies: [module_dep, message_dep, stream_dep, api_dep, config_dep, conversation_dep])

provider_dir = fs.parent(anthropic_mod.full_path())

test_storage = executable('test_storage', 'test_storage.c',
  include_directories: inc,
  dependencies: [module_dep, message_dep, conversation_dep, storage_dep, sqlite_dep])

test('storage', test_storage, workdir: meson.current_build_dir())

test_process = executable('test_process', 'test_process.c',
  include_directories: inc,
  dependencies: [module_dep, message_dep, process_dep])

test('process', test_process)

sh = find_program('sh', required: false)
readelf = find_program('readelf', required: false)
if sh.found() and readelf.found()
  test('dynamic-linking', sh,
    args: [files('../tools/check-dynamic.sh'), meson.project_build_root()],
    depends: [cgtp_exe, app_mod, tui_mod, anthropic_mod])
endif

test('core', test_core,
  env: {
    'CGTP_MODULE_PATH': provider_dir,
    'CGTP_EXAMPLE_CONFIG': meson.project_source_root() / 'data' / 'cgtp.conf.example',
  },
  depends: [anthropic_mod])

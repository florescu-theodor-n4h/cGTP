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

test('core', test_core,
  env: {'CGTP_MODULE_PATH': provider_dir},
  depends: [anthropic_mod])

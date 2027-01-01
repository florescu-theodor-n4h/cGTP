fs = import('fs')

test_render = executable('test_render', 'test_render.c',
  include_directories: inc,
  dependencies: [module_dep, tui_dep])

test('render', test_render)

test_core = executable('test_core', 'test_core.c',
  include_directories: inc,
  dependencies: [module_dep, message_dep, stream_dep, api_dep, config_dep, conversation_dep,
    i18n_dep, match_dep, usage_dep, expand_dep, debug_dep])

provider_dir = fs.parent(anthropic_mod.full_path())

test_network = executable('test_network', 'test_network.c',
  include_directories: inc,
  dependencies: [module_dep])

test('network', find_program('sh'),
  args: [files('test_network.sh'), test_network, files('flaky_server.py')],
  env: {'CGTP_MODULE_PATH': provider_dir},
  depends: [anthropic_mod], timeout: 60)

test_storage = executable('test_storage', 'test_storage.c',
  include_directories: inc,
  dependencies: [module_dep, message_dep, conversation_dep, storage_dep, sqlite_dep])

test('storage', test_storage, workdir: meson.current_build_dir())

test_export = executable('test_export', 'test_export.c',
  include_directories: inc,
  dependencies: [module_dep, message_dep, conversation_dep, export_dep])

test('export', test_export, workdir: meson.current_build_dir())

test_process = executable('test_process', 'test_process.c',
  include_directories: inc,
  dependencies: [module_dep, message_dep, process_dep])

test('process', test_process)

test_modules = executable('test_modules', 'test_modules.c',
  c_args: pictures_args,
  include_directories: inc,
  dependencies: [module_dep, message_dep, mlcore_dep, png_dep])

test('modules', find_program('sh'),
  args: [files('test_modules.sh'), test_modules, files('fake_gpio.sh')],
  env: {'CGTP_MODULE_PATH': fs.parent(pictures_mod.full_path())},
  depends: [pictures_mod, gpio_mod, console_mod, git_mod])

test_depgraph = executable('test_depgraph', 'test_depgraph.c',
  include_directories: inc,
  override_options: ['c_std=c11'],
  dependencies: [depgraph_dep])

test('depgraph', test_depgraph)

test_ide = executable('test_ide', 'test_ide.c',
  include_directories: inc,
  dependencies: [module_dep, message_dep])

test('ide', find_program('sh'),
  args: [files('test_ide.sh'), test_ide],
  env: {'CGTP_MODULE_PATH': fs.parent(ide_mod.full_path())},
  depends: [ide_mod, index_mod], timeout: 60)

test_tools = executable('test_tools', 'test_tools.c',
  include_directories: inc,
  dependencies: [module_dep, message_dep, api_dep, sandbox_dep, tools_dep, session_dep])

test('tools', test_tools, args: [files('fake_mcp.py'), files('fake_npx.sh')])

test_sandbox = executable('test_sandbox', 'test_sandbox.c',
  include_directories: inc,
  dependencies: [module_dep, sandbox_dep])

sh = find_program('sh', required: false)
readelf = find_program('readelf', required: false)

xvfb_run = find_program('xvfb-run', required: false)
xclip = find_program('xclip', required: false)
if xvfb_run.found() and xclip.found()
  test_clip_x11 = executable('test_clip_x11', 'test_clip_x11.c',
    include_directories: inc,
    dependencies: [module_dep, message_dep, process_dep],
    build_by_default: false)
  test('clip-x11', xvfb_run, args: ['-a', test_clip_x11],
    env: {'CGTP_MODULE_PATH': fs.parent(clip_x11_mod.full_path())},
    depends: [test_clip_x11, clip_x11_mod], timeout: 60)
endif
if sh.found()
  test('sandbox', sh, args: [files('test_sandbox.sh'), test_sandbox], timeout: 90)
endif
python3 = find_program('python3', required: false)
if python3.found() and bittyhttp_dep.found()
  test('web', python3,
    args: [files('test_web.py'), cgtp_exe, files('../tools/mock-anthropic.py')],
    depends: [cgtp_exe, app_mod, web_mod, anthropic_mod], timeout: 60)
  test('fleet', python3,
    args: [files('test_fleet.py'), cgtp_exe],
    env: {'PYTHONDONTWRITEBYTECODE': '1'},
    depends: [cgtp_exe, app_mod, web_mod, anthropic_mod, ide_mod, index_mod], timeout: 60)
  test('sessions', python3,
    args: [files('test_sessions.py'), cgtp_exe],
    env: {'PYTHONDONTWRITEBYTECODE': '1'},
    depends: [cgtp_exe, app_mod, web_mod, anthropic_mod, openai_mod], timeout: 90)
  test('tui', python3,
    args: [files('test_tui.py'), cgtp_exe],
    env: {'PYTHONDONTWRITEBYTECODE': '1'},
    depends: [cgtp_exe, app_mod, tui_mod, anthropic_mod], timeout: 90)
  test('toolloop', python3,
    args: [files('test_toolloop.py'), cgtp_exe],
    env: {'PYTHONDONTWRITEBYTECODE': '1'},
    depends: [cgtp_exe, app_mod, web_mod, anthropic_mod], timeout: 60)
  test('debug', python3,
    args: [files('test_debug.py'), cgtp_exe],
    env: {'PYTHONDONTWRITEBYTECODE': '1'},
    depends: [cgtp_exe, app_mod, web_mod, anthropic_mod], timeout: 60)
endif

if doldoc_found
  test_doldoc = executable('test_doldoc', 'test_doldoc.c',
    include_directories: inc,
    dependencies: [module_dep, message_dep])
  test('doldoc', find_program('sh'), args: [files('test_doldoc.sh'), test_doldoc],
    env: {'CGTP_MODULE_PATH': fs.parent(doldoc_mod.full_path())},
    depends: [doldoc_mod])
endif

if sh.found() and readelf.found()
  test('dynamic-linking', sh,
    args: [files('../tools/check-dynamic.sh'), meson.project_build_root()],
    depends: [cgtp_exe, app_mod, tui_mod, anthropic_mod, openai_mod])
endif

test('core', test_core,
  workdir: meson.current_build_dir(),
  env: {
    'CGTP_MODULE_PATH': provider_dir,
    'CGTP_EXAMPLE_CONFIG': meson.project_source_root() / 'data' / 'cgtp.conf.example',
    'CGTP_LOCALE_DIR': meson.project_source_root() / 'data' / 'locale',
  },
  depends: [anthropic_mod])

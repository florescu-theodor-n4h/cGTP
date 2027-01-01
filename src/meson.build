module_lib = shared_library('cgtp_module', 'module.c',
  include_directories: inc,
  dependencies: [ltdl_dep],
  install: true,
  install_dir: install_libdir,
  install_rpath: origin_rpath)

module_dep = declare_dependency(link_with: module_lib, include_directories: inc)

message_lib = shared_library('cgtp_message', 'message.c', 'json.c',
  include_directories: inc,
  dependencies: [module_dep],
  install: true,
  install_dir: install_libdir,
  install_rpath: origin_rpath)

message_dep = declare_dependency(link_with: message_lib, include_directories: inc)

stream_lib = shared_library('cgtp_stream', 'stream.c',
  include_directories: inc,
  dependencies: [message_dep],
  install: true,
  install_dir: install_libdir,
  install_rpath: origin_rpath)

stream_dep = declare_dependency(link_with: stream_lib, include_directories: inc)

match_lib = shared_library('cgtp_match', 'match.c',
  include_directories: inc,
  dependencies: [module_dep],
  install: true,
  install_dir: install_libdir,
  install_rpath: origin_rpath)

match_dep = declare_dependency(link_with: match_lib, include_directories: inc)

usage_lib = shared_library('cgtp_usage', 'usage.c',
  include_directories: inc,
  dependencies: [module_dep],
  install: true,
  install_dir: install_libdir,
  install_rpath: origin_rpath)

usage_dep = declare_dependency(link_with: usage_lib, include_directories: inc)

debug_lib = shared_library('cgtp_debug', 'debug.c',
  include_directories: inc,
  dependencies: [message_dep],
  install: true,
  install_dir: install_libdir,
  install_rpath: origin_rpath)

debug_dep = declare_dependency(link_with: debug_lib, include_directories: inc)

subdir('agents')

# Dependency graphs are written to C11; the project baseline stays C99.
depgraph_lib = shared_library('cgtp_depgraph', 'depgraph.c',
  include_directories: inc,
  override_options: ['c_std=c11'],
  install: true,
  install_dir: install_libdir,
  install_rpath: origin_rpath)

depgraph_dep = declare_dependency(link_with: depgraph_lib, include_directories: inc)

# The platform layer: the only libraries built against POSIX.
posix_args = ['-D_XOPEN_SOURCE=700']

process_lib = shared_library('cgtp_process', 'process.c',
  c_args: posix_args,
  include_directories: inc,
  dependencies: [message_dep],
  install: true,
  install_dir: install_libdir,
  install_rpath: origin_rpath)

process_dep = declare_dependency(link_with: process_lib, include_directories: inc)

sandbox_lib = shared_library('cgtp_sandbox', 'sandbox.c',
  c_args: posix_args,
  include_directories: inc,
  dependencies: [message_dep, process_dep],
  install: true,
  install_dir: install_libdir,
  install_rpath: origin_rpath)

sandbox_dep = declare_dependency(link_with: sandbox_lib, include_directories: inc)

expand_lib = shared_library('cgtp_expand', 'expand.c', 'project.c', 'diff.c',
  include_directories: inc,
  dependencies: [module_dep, message_dep, sandbox_dep],
  install: true,
  install_dir: install_libdir,
  install_rpath: origin_rpath)

expand_dep = declare_dependency(link_with: expand_lib, include_directories: inc)

api_lib = shared_library('cgtp_api', 'api.c',
  include_directories: inc,
  dependencies: [module_dep, message_dep, stream_dep, usage_dep],
  install: true,
  install_dir: install_libdir,
  install_rpath: origin_rpath)

api_dep = declare_dependency(link_with: api_lib, include_directories: inc)

config_lib = shared_library('cgtp_config', 'config.c',
  include_directories: inc,
  dependencies: [module_dep],
  install: true,
  install_dir: install_libdir,
  install_rpath: origin_rpath)

config_dep = declare_dependency(link_with: config_lib, include_directories: inc)

tools_lib = shared_library('cgtp_tools', 'tools.c', 'mcp.c',
  include_directories: inc,
  dependencies: [module_dep, message_dep, process_dep, sandbox_dep],
  install: true,
  install_dir: install_libdir,
  install_rpath: origin_rpath)

tools_dep = declare_dependency(link_with: tools_lib, include_directories: inc)

conversation_lib = shared_library('cgtp_conversation', 'conversation.c',
  include_directories: inc,
  dependencies: [message_dep],
  install: true,
  install_dir: install_libdir,
  install_rpath: origin_rpath)

conversation_dep = declare_dependency(link_with: conversation_lib, include_directories: inc)

storage_lib = shared_library('cgtp_storage', 'storage.c',
  include_directories: inc,
  dependencies: [conversation_dep, message_dep, sqlite_dep],
  install: true,
  install_dir: install_libdir,
  install_rpath: origin_rpath)

storage_dep = declare_dependency(link_with: storage_lib, include_directories: inc)

export_lib = shared_library('cgtp_export', 'export.c',
  include_directories: inc,
  dependencies: [module_dep, conversation_dep, message_dep],
  install: true,
  install_dir: install_libdir,
  install_rpath: origin_rpath)

export_dep = declare_dependency(link_with: export_lib, include_directories: inc)

session_lib = shared_library('cgtp_session', 'session.c',
  include_directories: inc,
  dependencies: [module_dep, message_dep],
  install: true,
  install_dir: install_libdir,
  install_rpath: origin_rpath)

session_dep = declare_dependency(link_with: session_lib, include_directories: inc)

i18n_lib = shared_library('cgtp_i18n', 'i18n.c',
  include_directories: inc,
  dependencies: [module_dep],
  install: true,
  install_dir: install_libdir,
  install_rpath: origin_rpath)

i18n_dep = declare_dependency(link_with: i18n_lib, include_directories: inc)

app_mod = shared_library('cgtp_app', 'app.c', 'features.c', 'fleet.c', 'debugcmd.c',
  'providers.c', 'prompt.c', 'grant.c', 'helpers.c',
  name_prefix: '',
  include_directories: inc,
  dependencies: [module_dep, message_dep, api_dep, config_dep, conversation_dep, storage_dep,
    tools_dep, export_dep, session_dep, i18n_dep, match_dep, usage_dep, expand_dep, sandbox_dep,
    debug_dep, agents_dep, process_dep],
  install: true,
  install_dir: install_libdir,
  install_rpath: origin_rpath)

cgtp_exe = executable('cgtp', 'main.c',
  include_directories: inc,
  dependencies: [module_dep],
  install: true,
  install_rpath: exe_rpath)

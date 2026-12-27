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

process_lib = shared_library('cgtp_process', 'process.c',
  c_args: ['-D_POSIX_C_SOURCE=200809L'],
  include_directories: inc,
  dependencies: [message_dep],
  install: true,
  install_dir: install_libdir,
  install_rpath: origin_rpath)

process_dep = declare_dependency(link_with: process_lib, include_directories: inc)

api_lib = shared_library('cgtp_api', 'api.c',
  include_directories: inc,
  dependencies: [module_dep, message_dep, stream_dep],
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

app_mod = shared_library('cgtp_app', 'app.c',
  name_prefix: '',
  include_directories: inc,
  dependencies: [module_dep, message_dep, api_dep, config_dep, conversation_dep, storage_dep],
  install: true,
  install_dir: install_libdir,
  install_rpath: origin_rpath)

cgtp_exe = executable('cgtp', 'main.c',
  include_directories: inc,
  dependencies: [module_dep],
  install: true,
  install_rpath: exe_rpath)

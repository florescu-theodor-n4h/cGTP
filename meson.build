project('cgtp', 'c',
  version: '0.1.0',
  license: 'AGPL-3.0-or-later',
  meson_version: '>=1.3.0',
  default_options: [
    'c_std=c99',
    'warning_level=3',
    'default_library=shared',
    'prefer_static=false',
    'buildtype=debugoptimized',
  ])

# Policy: everything is dynamically linked. Static targets are refused.
if get_option('default_library') != 'shared'
  error('cgtp only supports default_library=shared (static linking is forbidden)')
endif
if get_option('prefer_static')
  error('cgtp does not support prefer_static')
endif

cc = meson.get_compiler('c')

# C99 baseline. C11 <threads.h> is enabled as a feature macro instead of
# raising the language standard.
feature_args = ['-D_ISOC11_SOURCE', '-fvisibility=hidden']
add_project_arguments(feature_args, language: 'c')

threads_check = '''
#include <threads.h>
#include <time.h>
static int fn(void *arg) { (void)arg; return 0; }
int main(void) {
  thrd_t t; mtx_t m; cnd_t c; struct timespec ts;
  if (thrd_create(&t, fn, 0) != thrd_success) return 1;
  thrd_join(t, 0);
  mtx_init(&m, mtx_plain); cnd_init(&c);
  timespec_get(&ts, TIME_UTC);
  mtx_destroy(&m); cnd_destroy(&c);
  return 0;
}
'''
if not cc.links(threads_check, args: feature_args, name: 'C11 threads (<threads.h>)')
  error('The C compiler/C library does not provide C11 <threads.h>; refusing to fall back to pthreads.')
endif

ltdl_dep = cc.find_library('ltdl', static: false, required: true)
if not cc.has_header('ltdl.h')
  error('ltdl.h not found (install libltdl-dev)')
endif
ncurses_dep = dependency('ncursesw', static: false)
sqlite_dep = dependency('sqlite3', static: false)

curl_prefix = get_option('curl_prefix')
if curl_prefix != ''
  curl_libdir = curl_prefix / 'lib'
  curl_dep = declare_dependency(
    include_directories: include_directories(curl_prefix / 'include', is_system: true),
    dependencies: cc.find_library('curl', dirs: [curl_libdir], static: false, required: true))
else
  curl_libdir = ''
  curl_dep = dependency('libcurl', static: false)
endif

prettyprint_dep = dependency('prettyprint',
  fallback: ['prettyprint', 'prettyprint_dep'],
  static: false)

libdir_rel = get_option('libdir') / 'cgtp'

conf = configuration_data()
conf.set_quoted('CGTP_VERSION', meson.project_version())
conf.set_quoted('CGTP_MODULE_DIR', get_option('prefix') / libdir_rel)
conf.set_quoted('CGTP_LIBDIR_REL', libdir_rel)
conf.set_quoted('CGTP_BINDIR_REL', get_option('bindir'))
conf.set_quoted('CGTP_DATA_DIR', get_option('prefix') / get_option('datadir') / 'cgtp')
build_config = configure_file(output: 'build_config.h', configuration: conf)

inc = include_directories('.', 'src', 'tui', 'providers')

# Modules and libraries live in <libdir>/cgtp once installed.
install_libdir = get_option('libdir') / 'cgtp'
origin_rpath = '$ORIGIN'

# The executable finds the private libraries relative to itself, so the
# install stays relocatable for any prefix/bindir/libdir combination.
fs = import('fs')
install_prefix = get_option('prefix')
exe_rpath = '$ORIGIN' / fs.relative_to(
  install_prefix / install_libdir,
  install_prefix / get_option('bindir'))
module_rpath = origin_rpath + (curl_libdir != '' ? ':' + curl_libdir : '')

subdir('src')
subdir('tui')
subdir('providers')
subdir('modules')
subdir('data')

if get_option('tests').enabled()
  subdir('tests')
endif

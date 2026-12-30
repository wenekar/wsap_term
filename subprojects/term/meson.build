project('wsap_vtcore', 'c',
  version: '0.1.0',
  license: 'MIT',
  license_files: 'LICENSE',
  meson_version: '>=1.1.0',
  default_options: [
    'c_std=c11',
    'buildtype=release',
    'optimization=3',
    'b_lto=true',
    'warning_level=3',
    'b_ndebug=if-release',
  ],
)

cc = meson.get_compiler('c')
if cc.get_id() == 'msvc'
  add_project_arguments('/experimental:c11atomics', '/utf-8', '-D_CRT_SECURE_NO_WARNINGS', language: 'c')
endif
m_dep = cc.find_library('m', required: false)
thread_dep = dependency('threads')
if get_option('arch_flag') != ''
  add_project_arguments(get_option('arch_flag'), language: 'c')
endif

wsap_vtcore_inc = include_directories('include')
wsap_vtcore_private_inc = include_directories('src', 'include/wsap_vtcore')

if get_option('fuzzing')
  if not get_option('tests')
    error('fuzzing requires tests=true')
  endif
  wsap_vtcore_fuzz_c_args = ['-fsanitize=fuzzer-no-link,address,undefined',
                            '-fno-omit-frame-pointer', '-UNDEBUG']
  wsap_vtcore_fuzz_link_args = ['-fsanitize=fuzzer,address,undefined']
  if cc.get_id() != 'clang' or not cc.has_multi_arguments(wsap_vtcore_fuzz_c_args)
    error('fuzzing requires Clang with libFuzzer, ASan, and UBSan')
  endif
  if not cc.links('''
    #include <stddef.h>
    int LLVMFuzzerTestOneInput(const unsigned char *data, size_t size)
    { (void)data; (void)size; return 0; }
    ''', args: wsap_vtcore_fuzz_link_args, name: 'libFuzzer with ASan and UBSan')
    error('fuzzing requires a working libFuzzer, ASan, and UBSan runtime')
  endif
endif

subdir('src')

wsap_vtcore_dep = declare_dependency(
  include_directories: wsap_vtcore_inc,
  link_with: wsap_vtcore_lib.get_static_lib(),
  dependencies: [m_dep, thread_dep],
)
meson.override_dependency('wsap_vtcore', wsap_vtcore_dep)

wsap_vtcore_internal_dep = declare_dependency(
  include_directories: [wsap_vtcore_inc, wsap_vtcore_private_inc],
  link_with: wsap_vtcore_lib.get_static_lib(),
  dependencies: [m_dep, thread_dep],
)

wsap_vtcore_test_dep = declare_dependency(
  include_directories: include_directories('tests/helpers'),
  dependencies: wsap_vtcore_dep,
)
meson.override_dependency('wsap_vtcore-test', wsap_vtcore_test_dep)

# A parent project links the static library and installs neither its headers nor
# its pkg-config file.
if not meson.is_subproject()
  install_headers(
    'include/wsap_vtcore/wsap_vtcore.h',
    'include/wsap_vtcore/wsap_vtcore_input.h',
    'include/wsap_vtcore/wsap_vtcore_types.h',
    subdir: 'wsap_vtcore',
  )

  install_headers(
    'include/wsap_vtcore/unicode/grapheme.h',
    'include/wsap_vtcore/unicode/unicode.h',
    'include/wsap_vtcore/unicode/unicode_data.inc',
    'include/wsap_vtcore/unicode/utf8.h',
    'include/wsap_vtcore/unicode/width.h',
    subdir: 'wsap_vtcore/unicode',
  )

  pkg = import('pkgconfig')
  pkg.generate(
    wsap_vtcore_lib.get_shared_lib(),
    name: 'wsap_vtcore',
    description: 'Headless terminal emulator core library',
    version: meson.project_version(),
    subdirs: ['.'],
  )
endif

if get_option('tests')
  # meson test --setup NAME needs the setup in each project with tests. The
  # parent project defines the same setups.
  sanitizer_common = 'halt_on_error=1:abort_on_error=1:print_summary=1'
  asan_options = sanitizer_common + ':detect_stack_use_after_return=1' + \
    ':strict_string_checks=1:check_initialization_order=1' + \
    ':strict_init_order=1:detect_invalid_pointer_pairs=2'
  if host_machine.system() == 'linux'
    asan_options += ':detect_leaks=1'
  endif
  add_test_setup('asan', env: {
    'ASAN_OPTIONS': asan_options,
    'UBSAN_OPTIONS': sanitizer_common + ':print_stacktrace=1',
    'LSAN_OPTIONS': 'report_objects=1',
    'LD_PRELOAD': '',
    'DYLD_INSERT_LIBRARIES': '',
  })
  add_test_setup('tsan', env: {
    'TSAN_OPTIONS': sanitizer_common + ':history_size=7:second_deadlock_stack=1',
    'LD_PRELOAD': '',
    'DYLD_INSERT_LIBRARIES': '',
  })
  add_test_setup('msan', env: {
    'MSAN_OPTIONS': sanitizer_common + ':print_stats=1',
    'LD_PRELOAD': '',
    'DYLD_INSERT_LIBRARIES': '',
  })

  subdir('tests')
  subdir('benchmarks')
  # Export kitty test status for parent project summary.
  term_kitty_tests = wsap_vtcore_kitty_tests
else
  term_kitty_tests = false
endif


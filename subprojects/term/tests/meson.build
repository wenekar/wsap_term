fs = import('fs')
python = find_program('python3', native: true, version: '>=3.10')
posix_tests = host_machine.system() != 'windows'

test_c_args = ['-UNDEBUG']
test_helpers_inc = include_directories('helpers')

if posix_tests
  bash = find_program('bash', native: true)
  nm = find_program('nm', native: true)
  if cc.get_id() == 'clang'
    llvm_nm = run_command(cc.cmd_array() + ['-print-prog-name=llvm-nm'],
                          check: false).stdout().strip()
    if fs.is_absolute(llvm_nm) and fs.is_file(llvm_nm)
      nm = find_program(llvm_nm)
    else
      nm = find_program('llvm-nm-18', 'llvm-nm', 'nm', native: true)
    endif
  endif
endif
no_preload_env = {'LD_PRELOAD': '', 'DYLD_INSERT_LIBRARIES': ''}
cc_env = {'CC': ' '.join(cc.cmd_array())}
test_env = environment(no_preload_env + cc_env + {
  'WSAP_VTCORE_TEST_BATCH': '1',
})

if posix_tests
  test_env.set('NM', nm.full_path())
endif

# term-package-test builds and runs native consumers of the installed package.
# A cross compiler cannot build or run them, so that test gets no CC.
package_test_env = environment(no_preload_env + (meson.is_cross_build() ? {} : cc_env))

test_args = {
  'write-fuzz-test': [get_option('write_fuzz_seeds').to_string()],
  'diff-fuzz-test': ['500', '500'],
}
test_timeouts = {'model-test': 600}
test_priorities = {
  'model-test': 10,
  'diff-fuzz-test': 10,
  'write-fuzz-test': 5,
  'term-test': 5,
}

# Name, sources, extra suites, and whether the test also runs on the amalgamation.
# Amalgamation targets cover every public API surface while capping the
# multi-thousand-seed model-test amalgamation run and omitting non-library or
# resize-property stress duplicates.
wsap_vtcore_tests = [
  ['unicode-test', files('unicode/unicode_test.c'), [], false],
  ['term-input-test', files('input_test.c'), [], true],
  ['term-test', files('term_test.c'), ['isa'], true],
  ['write-fuzz-test', files('write_fuzz_test.c'), ['isa'], false],
  ['diff-fuzz-test', files('diff_fuzz_test.c'), [], false],
  ['feed-lock-test', files('feed_lock_test.c'), [], true],
  ['spec-test', files('spec_test.c'), [], true],
  ['model-test', files('model_test.c', 'model.c'), ['isa'], true],
  ['model-row-test', files('model_row_test.c', 'model.c'), [], false],
  ['gstore-test', files('gstore_test.c'), [], false],
  ['hist-test', files('hist_test.c'), [], false],
  ['history-text-test', files('history_text_test.c'), [], true],
  ['row-walk-test', files('row_walk_test.c'), [], false],
  ['snapshot-scroll-arena-test', files('snapshot_scroll_arena_test.c'), [], false],
  ['view-test', files('view_test.c'), [], true],
  ['resize-property-test', files('resize_property_test.c'), [], false],
  ['dcs-test', files('dcs_test.c'), [], true],
  ['sync-test', files('sync_test.c'), [], true],
  ['graphics-test', files('graphics_test.c'), [], true],
  ['osc-test', files('osc_test.c'), [], true],
  ['api-args-test', files('api_args_test.c'), [], true],
  ['public-helpers-test', files('public_helpers_test.c'), [], true],
  ['snapshot-lifetime-test', files('snapshot_lifetime_test.c'), [], true],
  ['color-test', files('color_test.c'), [], false],
]
if not posix_tests
  # These fixtures require pthreads, sysconf, gethostname, or fork.
  native_tests = []
  foreach entry : wsap_vtcore_tests
    if entry[0] not in ['term-test', 'write-fuzz-test', 'diff-fuzz-test', 'feed-lock-test',
                        'model-test', 'history-text-test', 'osc-test']
      native_tests += [entry]
    endif
  endforeach
  wsap_vtcore_tests = native_tests
endif
amalgamation_test_args = {'model-test': ['200']}

wsap_vtcore_test_exes = {}
foreach entry : wsap_vtcore_tests
  exe = executable(entry[0], entry[1],
    c_args: test_c_args,
    include_directories: test_helpers_inc,
    dependencies: wsap_vtcore_internal_dep,
  )
  wsap_vtcore_test_exes += {entry[0]: exe}
  test(entry[0], exe,
    args: test_args.get(entry[0], []),
    env: test_env,
    suite: ['unit'] + entry[2],
    priority: test_priorities.get(entry[0], 0),
    timeout: test_timeouts.get(entry[0], 180),
  )
endforeach

if host_machine.cpu_family() == 'x86_64' and cc.get_argument_syntax() == 'gcc' and \
    cc.get_define('__AVX2__', args: get_option('arch_flag') != '' ? [get_option('arch_flag')] : []) == ''
  foreach level : ['base', 'avx2']
    level_env = test_env
    level_env.set('WSAP_VTCORE_ISA', level)
    foreach name : ['term-test', 'spec-test', 'model-test', 'view-test', 'term-input-test',
                    'hist-test', 'history-text-test', 'snapshot-lifetime-test',
                    'public-helpers-test', 'write-fuzz-test']
      test(name + '-' + level, wsap_vtcore_test_exes[name], env: level_env,
        args: test_args.get(name, []),
        suite: ['unit', 'isa'],
        priority: test_priorities.get(name, 0),
        timeout: test_timeouts.get(name, 180))
    endforeach
  endforeach
endif

wsap_vtcore_amalgamation = custom_target(
  'term-amalgamation',
  output: ['wsap_vtcore.c', 'wsap_vtcore.h'],
  depfile: 'term-amalgamation.d',
  command: [python, files('../tools/amalgamate.py'),
            meson.project_source_root(), '@OUTDIR@', '@DEPFILE@'],
)
wsap_vtcore_amalgamation_lib = static_library(
  'term-amalgamation',
  wsap_vtcore_amalgamation[0],
  dependencies: [m_dep, thread_dep],
  override_options: ['c_std=c11', 'warning_level=3', 'werror=' + (cc.get_id() != 'msvc').to_string()],
  build_by_default: false,
)
foreach entry : wsap_vtcore_tests
  if entry[3]
    test(entry[0] + '-amalgamation',
      executable(entry[0] + '-amalgamation', entry[1],
        c_args: test_c_args,
        include_directories: [wsap_vtcore_inc, test_helpers_inc],
        link_with: wsap_vtcore_amalgamation_lib,
        dependencies: [m_dep, thread_dep],
        build_by_default: false),
      args: amalgamation_test_args.get(entry[0], []),
      env: test_env, suite: ['unit', 'amalgamation'],
      timeout: test_timeouts.get(entry[0], 180))
  endif
endforeach

if posix_tests
  test('term-symbols-test', bash,
    args: [files('symbols_test.sh'), wsap_vtcore_lib.get_static_lib(),
           meson.project_source_root() / 'include' / 'wsap_vtcore',
           wsap_vtcore_lib.get_shared_lib()],
    env: test_env,
    suite: 'unit',
  )
  test('term-header-test', bash,
    args: [files('header_test.sh'), meson.project_source_root()] + cc.cmd_array(),
    env: test_env,
    suite: 'unit',
  )
  # These tests replace the allocator with ld --wrap, which Apple's linker lacks.
  # Name, source, wrapped functions, and timeout.
  foreach entry : [
    ['snapshot-failure-test', 'snapshot_failure_test.c', ['realloc', 'malloc'], 30],
    ['alloc-failure-test', 'alloc_failure_test.c', ['malloc', 'calloc', 'realloc', 'free'], 300],
    ['string-alloc-test', 'string_alloc_test.c', ['malloc', 'calloc', 'realloc', 'free'], 30],
    ['term-resize-failure-test', 'resize_failure_test.c', ['realloc', 'calloc'], 30],
    ['rows-exact-failure-test', 'rows_exact_failure_test.c', ['calloc', 'malloc'], 30],
  ]
    wrap_args = []
    foreach function : entry[2]
      wrap_args += '-Wl,--wrap=' + function
    endforeach
    if cc.has_multi_link_arguments(wrap_args)
      test(entry[0],
        executable(entry[0], entry[1],
          c_args: test_c_args,
          include_directories: test_helpers_inc,
          link_args: wrap_args,
          dependencies: wsap_vtcore_internal_dep),
        env: test_env,
        suite: 'unit',
        timeout: entry[3],
      )
    endif
  endforeach
endif

version_test = executable('version-test', 'version_test.c',
  c_args: test_c_args + ['-DWSAP_VTCORE_TEST_PROJECT_VERSION="@0@"'.format(meson.project_version())],
  dependencies: [wsap_vtcore_internal_dep],
)
test('version-test', version_test,
  env: test_env,
  suite: 'unit',
)
if posix_tests
  test('term-cross-test', bash,
    args: [files('cross_test.sh'), meson.project_source_root()],
    suite: 'portability',
    timeout: 600,
  )
  test('term-package-test', bash,
    args: [files('package_test.sh'), meson.project_source_root()],
    env: package_test_env,
    suite: 'packaging',
    priority: 20,
    timeout: 300,
  )
endif

if get_option('fuzzing')
  subdir('fuzz')
endif

kitty_tests = get_option('kitty').require(
  host_machine.system() == 'linux' and get_option('b_sanitize') == 'none',
  error_message: 'The Kitty tests need an unsanitized Linux build',
)
wsap_vtcore_kitty_tests = kitty_tests.allowed()
if wsap_vtcore_kitty_tests
  kitty_bridge = shared_library('kitty_bridge', 'extern/kitty/screen_bridge.c',
    dependencies: wsap_vtcore_internal_dep,
  )
  kitty_env = environment()
  kitty_env.set('WSAP_KITTY_LIB', kitty_bridge.full_path())
  test('kitty-test', python,
    args: files('extern/kitty/parser.py'),
    depends: kitty_bridge,
    env: kitty_env,
    suite: ['unit', 'kitty'],
    is_parallel: false,
  )
endif

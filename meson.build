project(
    'wsap_term',
    'c',
    version: '0.2.1',
    license: 'MIT',
    license_files: 'LICENSE',
    meson_version: '>=1.12.0',
    default_options: [
        'c_std=c23',
        'buildtype=release',
        'b_lto=true',
        'b_ndebug=false',
        'warning_level=2',
    ],
)

cc = meson.get_compiler('c')
python = find_program('python3', native: true, version: '>=3.10')
system = host_machine.system()
if system not in ['linux', 'darwin']
    error('Supported operating systems are Linux and macOS')
endif
project_languages = ['c']
if system == 'darwin'
    add_languages('objc', native: false)
    project_languages += ['objc']
    objc = meson.get_compiler('objc')
    # Targets with Objective-C code link through the Objective-C compiler.
    # LTO then uses the LLVM of that compiler. Apple clang and upstream
    # clang write bitcode that the other LLVM cannot always read. Meson
    # picks `cc` for C and `clang` for Objective-C, so a Homebrew clang in
    # PATH gives a mixed toolchain.
    if cc.get_id() != objc.get_id() or cc.version() != objc.version()
        error('The C compiler (@0@ @1@) and the Objective-C compiler (@2@ @3@) differ. Set both to one toolchain, for example CC=cc OBJC=cc or CC=clang OBJC=clang.'.format(
            cc.get_id(), cc.version(), objc.get_id(), objc.version()))
    endif
    add_project_arguments('-fblocks', language: 'objc')
endif
window_system = get_option('window_system')
if window_system == 'auto'
    window_system = system == 'linux' ? 'wayland' : 'cocoa'
endif
if window_system != 'cocoa' and system != 'linux'
    error('The @0@ window system requires Linux'.format(window_system))
endif
if window_system == 'cocoa' and system != 'darwin'
    error('Cocoa requires macOS; Linux builds use Wayland or X11')
endif
if get_option('integration_tests') and (
    window_system != 'wayland' or not get_option('tests') or not get_option('fastpty'))
    error('Integration tests require tests=true, fastpty=true, and Wayland')
endif
if get_option('kitty_tests') and not get_option('tests')
    error('Kitty tests require tests=true')
endif
isa = get_option('isa')
# A local build keeps the native target for speed. A cross or package build
# passes an explicit ISA.
if isa == 'auto'
    isa = meson.is_cross_build() ? '' : 'native'
endif
if meson.is_cross_build() and isa == 'native'
    error('Cross builds must set -Disa= or an explicit target ISA')
endif
if isa != ''
    arch_arg = '-march=' + isa
    if not cc.has_argument(arch_arg)
        if isa == 'native' and cc.has_argument('-mcpu=native')
            arch_arg = '-mcpu=native'
        else
            error('Compiler does not support ' + arch_arg)
        endif
    endif
    add_project_arguments(arch_arg, language: project_languages)
    if cc.has_link_argument(arch_arg)
        add_project_link_arguments(arch_arg, language: project_languages)
    endif
endif

dev_paths = get_option('dev_paths')

dev_args = [
    '-DWSAP_DATADIR="' + (get_option('prefix') / get_option('datadir')) + '"',
    '-DWSAP_BINDIR="' + (get_option('prefix') / get_option('bindir')) + '"',
]
if dev_paths
    dev_args += [
        '-DWSAP_DEV_THEMES_DIR="' + (meson.project_source_root() / 'assets' / 'themes') + '"',
        '-DWSAP_DEV_FONTS_DIR="' + (meson.project_source_root() / 'assets' / 'fonts') + '"',
        '-DWSAP_DEV_SHELL_DIR="' + (meson.project_source_root() / 'assets' / 'shell') + '"',
    ]
endif
add_project_arguments(dev_args, language: project_languages)

dev_terminfo_dir = meson.project_build_root() / 'terminfo'
dev_terminfo_targets = []
tic = find_program('tic', native: true, required: false)
if dev_paths and tic.found()
    dev_terminfo_targets += custom_target(
        'dev-terminfo',
        input: files('assets/terminfo/wsap_term.terminfo'),
        output: 'dev-terminfo.stamp',
        command: [find_program('sh', native: true), files('assets/terminfo/install-terminfo.sh')],
        env: {
            'WSAP_TERMINFO_SRC': meson.project_source_root() / 'assets' / 'terminfo' / 'wsap_term.terminfo',
            'WSAP_TERMINFO_DEST': dev_terminfo_dir,
            'WSAP_TERMINFO_STALE': '',
        },
        capture: true,
        build_by_default: true,
    )
    add_project_arguments(
        '-DWSAP_DEV_TERMINFO_DIR="' + dev_terminfo_dir + '"',
        language: project_languages,
    )
endif

add_project_arguments(
    cc.get_supported_arguments(
        '-Werror=implicit-function-declaration',
        '-Werror=incompatible-pointer-types',
        '-Werror=return-type',
        '-ffunction-sections',
        '-fdata-sections',
    ),
    language: project_languages,
)
add_project_link_arguments(
    cc.get_supported_link_arguments('-Wl,--gc-sections'),
    language: project_languages,
)

# A release binary must not hold absolute source paths in __FILE__. The prefix
# map is a global argument so that it also applies to the subprojects.
if get_option('buildtype') == 'release'
    add_global_arguments(
        cc.get_supported_arguments('-fmacro-prefix-map=' + meson.project_source_root() + '=.'),
        language: project_languages,
    )
endif

if get_option('b_lto')
    add_project_arguments(
        cc.get_supported_arguments('-fno-ipa-cp-clone'),
        language: project_languages,
    )
endif

if get_option('hardening') and get_option('b_sanitize') == 'none'
    hardening_args = cc.get_supported_arguments(
        '-fstack-protector-strong',
    )
    if system == 'linux'
        hardening_args += cc.get_supported_arguments(
            '-fstack-clash-protection',
            '-fcf-protection=full',
        )
    endif
    if get_option('optimization') not in ['0', 'g']
        hardening_args += cc.get_supported_arguments(
            '-U_FORTIFY_SOURCE',
            '-D_FORTIFY_SOURCE=3',
        )
    endif
    add_project_arguments(hardening_args, language: project_languages)
    add_project_link_arguments(
        cc.get_supported_link_arguments('-Wl,-z,relro', '-Wl,-z,now'),
        language: project_languages,
    )
endif

font_backend = get_option('font_backend')
if font_backend == 'auto'
    if system == 'darwin'
        font_backend = 'coretext'
    else
        font_backend = 'freetype'
    endif
endif

if font_backend == 'coretext' and system != 'darwin'
    error('CoreText font backend is only supported on macOS')
endif
if font_backend == 'freetype' and system == 'darwin'
    add_project_arguments('-DWSAP_USE_FREETYPE', language: project_languages)
endif

inc = include_directories('src')
dl_dep = cc.find_library('dl', required: system == 'linux')
m_dep = cc.find_library('m')
thread_dep = dependency('threads')
png_dep = dependency('libpng', version: '>=1.6')
zlib_dep = dependency('zlib', version: '>=1.2.9')
platform_deps = []
if system == 'darwin'
    platform_deps += [dependency('appleframeworks', modules: ['AppKit', 'CoreFoundation', 'Foundation', 'QuartzCore', 'Metal', 'UserNotifications', 'CoreText', 'CoreGraphics'])]
endif

# Shared toolkit (`wenekar/wui_tk`) providing base, platform, input, scene,
# font, render, UI, theme, and the YASL window host.
# wui_tk declares the same enabled_renderers option with yield: true, so the
# toolkit inherits this project's value and follows reconfiguration.
wui_tk_options = [
    'tests=false',
    'host_sdl3=disabled',
    'host_yasl=enabled',
    'font_backend=' + font_backend,
    'json=enabled',
    'accessibility=enabled',
    # Linux loads AccessKit at run time by default, but no package ships it.
    'accessibility_static=true',
    'cell_grid=enabled',
    'yasl:default_library=static',
    'yasl:install=false',
    'yasl:tests=false',
]
if window_system == 'x11'
    wui_tk_options += ['yasl:wayland=disabled', 'yasl:x11=enabled']
endif
wui_tk_sub = subproject('wui_tk', version: '>=0.1.0', default_options: wui_tk_options)
if wui_tk_sub.get_variable('enabled_renderers', ['']) != get_option('enabled_renderers')
    error('wui_tk enabled_renderers does not match enabled_renderers=' + ','.join(get_option('enabled_renderers')) + '. Refresh the downloaded wui_tk subproject, or remove an explicit conflicting -Dwui_tk:enabled_renderers override.')
endif
wui_tk_base_dep = dependency('wui_tk-base')
wui_tk_scene_dep = dependency('wui_tk-scene')
wui_tk_font_dep = dependency('wui_tk-font')
wui_tk_render_dep = dependency('wui_tk-render')
wui_tk_ui_dep = dependency('wui_tk-ui')
wui_tk_host_yasl_dep = dependency('wui_tk-host-yasl')
yasl_dep = dependency('yasl')
term_sub = subproject(
    'term',
    default_options: [
        'default_library=static',
        'arch_flag=' + (isa != '' ? arch_arg : ''),
        'b_ndebug=' + get_option('b_ndebug'),
        'tests=' + get_option('tests').to_string(),
        'kitty=' + (get_option('kitty_tests') ? 'enabled' : 'auto'),
        'write_fuzz_seeds=' + get_option('write_fuzz_seeds').to_string(),
    ],
)
term_dep = dependency('wsap_vtcore')
term_test_dep = dependency('wsap_vtcore-test')

# wui_tk decides whether to build its Vulkan renderer. yasl builds its Vulkan
# surface code only when the loader package exists, so a build with Vulkan
# requires that package here instead of failing at link time.
has_cpu_render = wui_tk_sub.get_variable('has_cpu_render')
has_metal = wui_tk_sub.get_variable('has_metal')
has_vulkan = wui_tk_sub.get_variable('has_vulkan')
if has_vulkan
    vulkan_dep = dependency('vulkan', version: '>=1.3.0')
endif

# The dependencies of a target that links the whole app.
app_deps = [
    wui_tk_base_dep, wui_tk_scene_dep, wui_tk_font_dep,
    wui_tk_render_dep, wui_tk_ui_dep, wui_tk_host_yasl_dep,
    yasl_dep, term_dep,
]

sanitizer_common = 'halt_on_error=1:abort_on_error=1:print_summary=1'
ubsan_strict = sanitizer_common + ':print_stacktrace=1'
asan_strict = sanitizer_common + ':detect_stack_use_after_return=1:strict_string_checks=1:check_initialization_order=1:strict_init_order=1:detect_invalid_pointer_pairs=2'
lsan_strict = 'report_objects=1'
if system == 'linux'
    asan_strict += ':detect_leaks=1'
    lsan_strict += ':suppressions=' + meson.current_source_dir() / 'tests' / 'lsan.supp'
elif system == 'darwin'
    asan_strict += ':suppressions=' + meson.current_source_dir() / 'tests' / 'asan.supp'
endif
tsan_strict = sanitizer_common + ':history_size=7:second_deadlock_stack=1'
if system == 'linux'
    tsan_strict += ':suppressions=' + meson.current_source_dir() / 'tests' / 'tsan.supp'
endif
msan_strict = sanitizer_common + ':print_stats=1'

no_preload_env = {'LD_PRELOAD': '', 'DYLD_INSERT_LIBRARIES': ''}
asan_env = no_preload_env + {
    'ASAN_OPTIONS': asan_strict,
    'UBSAN_OPTIONS': ubsan_strict,
    'LSAN_OPTIONS': lsan_strict,
}
tsan_env = no_preload_env + {'TSAN_OPTIONS': tsan_strict}
msan_env = no_preload_env + {'MSAN_OPTIONS': msan_strict}

default_env = {}
b_sanitize = get_option('b_sanitize')
if b_sanitize.contains('address')
    default_env = asan_env
elif b_sanitize.contains('thread')
    default_env = tsan_env
elif b_sanitize.contains('memory')
    default_env = msan_env
elif b_sanitize.contains('undefined')
    default_env = {'UBSAN_OPTIONS': ubsan_strict}
endif

add_test_setup('default', is_default: true, env: default_env)
add_test_setup('asan', env: asan_env)
# render-incremental-test takes about four minutes with this sanitizer on macOS,
# and its time limit is three.
add_test_setup('tsan', env: tsan_env, timeout_multiplier: 3)
add_test_setup('msan', env: msan_env, exclude_suites: ['extlib'])

exe_install_dir = get_option('bindir')
if system == 'darwin'
    fs = import('fs')
    app_dir = get_option('macos_app_dir')
    if app_dir == ''
        home = fs.expanduser('~')
        prefix = get_option('prefix')
        per_user = prefix == home or prefix.startswith(home + '/')
        app_dir = per_user ? home / 'Applications' : '/Applications'
    endif
    app_contents = app_dir / 'wsap_term.app' / 'Contents'
    exe_install_dir = app_contents / 'MacOS'
endif

subdir('src')
subdir('bin')
if get_option('benchmarks')
    subdir('benchmarks')
endif
if get_option('tests')
    subdir('tests')
endif
if system == 'linux' and get_option('install_desktop')
    install_data(
        'assets/icons/wsap-term.svg',
        install_dir: get_option('datadir') / 'icons' / 'hicolor' / 'scalable' / 'apps',
    )
    install_data(
        'assets/wsap_term.desktop',
        install_dir: get_option('datadir') / 'applications',
    )
endif
if system == 'darwin'
    configure_file(
        input: 'assets/macos/Info.plist.in',
        output: 'Info.plist',
        configuration: {'VERSION': meson.project_version()},
        install: true,
        install_dir: app_contents,
    )
    install_data(
        'assets/icons/wsap-term.icns',
        rename: 'AppIcon.icns',
        install_dir: app_contents / 'Resources',
    )
    cli_launcher = configure_file(
        input: 'assets/macos/wsap_term.in',
        output: 'wsap_term-cli.sh',
        configuration: {'APP_EXECUTABLE': exe_install_dir / 'wsap_term'},
    )
    install_data(
        cli_launcher,
        rename: 'wsap_term',
        install_dir: get_option('bindir'),
        install_mode: 'rwxr-xr-x',
    )
endif
install_data(
    'assets/terminfo/wsap_term.terminfo',
    install_dir: get_option('datadir') / 'wsap_term' / 'terminfo',
)
# The app reads fonts and themes from its bundle on macOS and from datadir on
# Linux.
app_data_dir = system == 'darwin' ? app_contents / 'Resources' : get_option('datadir') / 'wsap_term'
foreach data : ['fonts', 'themes']
    install_subdir(
        'assets' / data,
        install_dir: app_data_dir / data,
        strip_directory: true,
    )
endforeach
if get_option('install_shell')
    install_data(
        'assets/shell/wsap-ssh',
        'assets/terminfo/install-terminfo.sh',
        install_dir: get_option('bindir'),
        install_mode: 'rwxr-xr-x',
    )
    install_data(
        'assets/shell/wsap-ssh.fish',
        'assets/shell/wsap-ssh.sh',
        install_dir: get_option('datadir') / 'wsap_term' / 'shell',
    )
    if system == 'darwin'
        install_data(
            'assets/shell/wsap-ssh',
            install_dir: app_contents / 'Resources' / 'shell',
            install_mode: 'rwxr-xr-x',
        )
        install_data(
            'assets/shell/wsap-ssh.fish',
            'assets/shell/wsap-ssh.sh',
            install_dir: app_contents / 'Resources' / 'shell',
        )
    endif
endif
# The binary links wui_tk, yasl, accesskit, and the embedded font data,
# so their license texts go with the license of the terminal.
license_dir = get_option('datadir') / 'licenses' / 'wsap_term'
install_data('LICENSE', install_dir: license_dir)
install_subdir('LICENSES', install_dir: license_dir, strip_directory: true)
meson.add_install_script(
    python,
    files('tools/install/main.py'),
    '--datadir',
    get_option('datadir'),
    '--bindir',
    get_option('bindir'),
    system == 'darwin' ? ['--macos-app-dir', app_dir] : [],
)
pkg_format = get_option('package_format')
if pkg_format == 'auto'
    pkg_format = system == 'darwin' ? 'app' : 'tar'
endif

meson.add_dist_script(
    python,
    files('tools/deploy/main.py'),
    '--format',
    pkg_format,
    '--version',
    meson.project_version(),
    '--license',
    meson.project_license()[0],
)
summary(
    {
        'Platform': system,
        'Window system': window_system,
        'Toolkit': 'subproject (wui_tk)',
        'CPU render': has_cpu_render,
        'Metal': has_metal,
        'Vulkan': has_vulkan,
        'ISA': isa,
        'Hardening': get_option('hardening'),
        'Tests': get_option('tests'),
        'Benchmarks': get_option('benchmarks'),
        'Integration tests': get_option('integration_tests'),
        'Kitty tests': term_sub.get_variable('term_kitty_tests'),
        'Dev paths': dev_paths,
        'Package format': pkg_format,
    },
    section: 'wsap_term',
)

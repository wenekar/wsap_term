# look-test reads the shipped themes. It must not depend on dev_paths, which
# package builds turn off.
test_c_args = [
    '-UNDEBUG',
    '-DWSAP_TEST_THEMES_DIR="' + (meson.project_source_root() / 'assets' / 'themes') + '"',
]

# These cases cover the terminal, the app, and the terminal grid renderer.
# They also hold tests that exercise the term core or the app alongside
# wui_tk: font and glyph interning over term cells, Unicode parity, and the
# shipped themes.
#
# Name, source, libraries, dependencies, and optional tags:
#   isa         Joins the isa suite, which tools/test-matrix.py runs for each
#               CPU target.
#   extlib      Joins the extlib suite, which the msan setup skips. Such a test
#               calls uninstrumented system libraries, such as Fontconfig, where
#               MSan reports false positives.
#   standalone  Links its own binary instead of joining a link group.
test_cases = [
    ['selection-test', files('terminal/selection_test.c'), [terminal_lib], app_deps],
    ['terminal-input-test', files('terminal/input_test.c'), [app_lib], app_deps, ['extlib']],
    ['terminal-lifecycle-test', files('terminal/lifecycle_test.c'), [app_lib], app_deps, ['extlib']],
    ['terminal-graphics-test', files('terminal/graphics_test.c'), [app_lib], app_deps + [zlib_dep], ['extlib']],
    ['terminal-graphics-race-test', files('terminal/graphics_race_test.c'), [app_lib], app_deps + [thread_dep], ['extlib']],
    ['terminal-graphics-fuzz-test', files('terminal/graphics_fuzz_test.c'), [app_lib], app_deps + [zlib_dep], ['extlib']],
    ['terminal-scrolling-test', files('terminal/scrolling_test.c'), [app_lib], app_deps, ['extlib']],
    ['pty-shell-test', files('pty/shell_test.c'), [pty_lib], [thread_dep, dl_dep]],
    ['paste-test', files('session/write_queue_test.c'), [session_lib], app_deps],
    ['session-cwd-test', files('session/cwd_test.c'), [session_lib], app_deps],
    ['session-exit-order-test', files('session/exit_order_test.c'), [session_lib], app_deps],
    ['session-drain-flood-test', files('session/drain_flood_test.c'), [session_lib], app_deps],
    ['session-flood-close-test', files('session/flood_close_test.c'), [session_lib], app_deps],
    ['session-notify-test', files('session/notify_test.c'), [session_lib], app_deps],
    ['session-sync-output-test', files('session/sync_output_test.c'), [session_lib], app_deps],
    ['session-event-flood-test', files('session/event_flood_test.c'), [session_lib], app_deps],
    ['session-reply-flood-test', files('session/reply_flood_test.c'), [session_lib], app_deps],
    ['session-clipboard-test', files('session/clipboard_test.c'), [session_lib], app_deps],
    ['session-host-events-test', files('session/host_events_test.c'), [session_lib], app_deps],
    ['app-reload-test', files('app/reload_test.c'), [app_lib], app_deps, ['extlib']],
    ['app-menubar-test', files('app/menubar_test.c'), [app_lib], app_deps, ['extlib']],
    ['app-input-reload-test', files('app/input_reload_test.c'), [app_lib], app_deps, ['extlib']],
    ['latency-probe-test', files('app/latency_probe_test.c'), [latency_probe_lib], [thread_dep], ['standalone']],
    ['drop-test', files('terminal/drop_test.c'), [app_lib], app_deps],
    ['terminal-drop-content-test', files('terminal/drop_content_test.c'), [app_lib], app_deps, ['extlib']],
    ['terminal-accessibility-test', files('terminal/accessibility_test.c'), [app_lib], app_deps, ['extlib']],
    ['terminal-accessibility-index-test', files('terminal/accessibility_index_test.c'), [app_lib], app_deps, ['extlib']],
    ['terminal-accessibility-cache-test', files('terminal/accessibility_cache_test.c'), [app_lib], app_deps, ['extlib']],
    ['terminal-accessibility-text-test', files('terminal/accessibility_text_test.c'), [app_lib], app_deps, ['extlib']],
    ['terminal-kind-test', files('app/tabs/kind_test.c'), [app_lib], app_deps, ['extlib']],
    ['terminal-bell-close-test', files('app/tabs/exit_close_test.c'), [app_lib], app_deps, ['extlib']],
    ['app-tabs-rows-test', files('app/tabs/rows_test.c'), [app_lib], app_deps, ['extlib']],
    ['app-tabs-cwd-test', files('app/tabs/cwd_test.c'), [app_lib], app_deps, ['extlib']],
    ['app-tabs-transfer-test', files('app/tabs/transfer_test.c'), [app_lib], app_deps, ['extlib']],
    ['app-tabs-content-model-test', files('app/tabs/content_model_test.c'), [app_lib], app_deps, ['extlib']],
    ['app-tabs-service-test', files('app/tabs/service_test.c'), [app_lib], app_deps, ['extlib']],
    ['app-tabs-preview-test', files('app/tabs/preview_test.c'), [app_lib], app_deps, ['extlib']],
    ['pty-fast-test', files('pty/pty_test.c'), [pty_lib], [thread_dep, dl_dep], ['isa', 'standalone']],
    ['pty-destroy-test', files('pty/pty_destroy_test.c'), [pty_lib], [thread_dep, dl_dep]],
    ['pty-ring-wake-test', files('pty/ring_wake_test.c'), [pty_lib], [thread_dep, dl_dep]],
    ['settings-test', files('app/config_test.c'), [app_lib], app_deps],
    ['thumbnail-test', files('app/thumbnail_test.c'), [app_lib], app_deps, ['extlib']],
    ['settings-window-test', files('app/config/window_test.c'), [app_lib], app_deps, ['extlib']],
    ['settings-drop-test', files('app/config/drop_test.c'), [app_lib], app_deps, ['extlib']],
    ['window-ui-hosts-test', files('app/tabs/ui_hosts_test.c'), [app_lib], app_deps, ['extlib']],
    ['window-ui-tree-test', files('app/tabs/ui_tree_test.c'), [app_lib], app_deps, ['extlib']],
    ['drop-paste-probe-test', files('app/tabs/drop_paste_probe_test.c'), [app_lib], app_deps, ['extlib']],
    ['render-test', files('render/render_test.c'), [render_term_lib], app_deps, ['isa', 'extlib', 'standalone']],
    ['render-plan-test', files('render/plan_test.c'), [render_term_lib], app_deps, ['isa', 'extlib', 'standalone']],
    ['render-decor-test', files('render/decor_test.c'), [render_term_lib], app_deps, ['isa', 'extlib', 'standalone']],
    ['render-cache-test', files('render/cache_test.c'), [render_term_lib], app_deps, ['isa', 'extlib', 'standalone']],
    ['render-raster-test', files('render/raster_test.c'), [render_term_lib], app_deps, ['isa', 'extlib', 'standalone']],
    ['render-damage-test', files('render/damage_test.c'), [render_term_lib], app_deps, ['isa', 'extlib', 'standalone']],
    ['render-incremental-test', files('render/incremental_test.c'), [render_term_lib], app_deps, ['isa', 'extlib', 'standalone']],
    ['render-cpu-canvas-test', files('render/cpu_canvas_test.c'), [render_term_lib], app_deps, ['extlib']],
    ['resize-alloc-test', files('render/resize_alloc_test.c'), [render_term_lib], app_deps, ['extlib', 'standalone']],
    ['window-compose-test', files('render/compose_test.c'), [render_term_lib], app_deps, ['extlib', 'standalone']],
    font_backend == 'coretext'
        ? ['font-coretext-test', files('render/coretext_test.c'), [render_term_lib], app_deps, ['isa', 'extlib', 'standalone']]
        : ['font-test', files('render/font_test.c'), [render_term_lib], app_deps, ['isa', 'extlib', 'standalone']],
    ['unicode-parity-test', files('terminal/unicode_parity_test.c'), [terminal_lib], app_deps],
    ['window-debug-server-test', files('app/debug_server_test.c'), [app_lib], app_deps, ['extlib']],
    ['ui-tabbar-test', files('app/tabs/tabbar_test.c'), [app_lib], app_deps],
    ['ui-tab-preview-test', files('app/tabs/tab_preview_test.c'), [app_lib], app_deps, ['extlib']],
    ['look-test', files('app/look_test.c'), [app_lib], app_deps],
]

if system == 'darwin'
    test(
        'macos-signing-test',
        python,
        args: files('tools/macos_signing_test.py'),
        suite: ['unit'],
        timeout: 120,
    )
endif

test_common_deps = [
    wui_tk_host_yasl_dep, wui_tk_ui_dep, wui_tk_font_dep, wui_tk_scene_dep,
    wui_tk_render_dep, wui_tk_base_dep,
    yasl_dep, term_dep, term_test_dep,
]
test_env = environment()
test_env.set('LD_PRELOAD', '')
test_env.set('DYLD_INSERT_LIBRARIES', '')
test_env.set('WSAP_NO_PRELOAD', '1')
bash = find_program('bash', native: true)

# The deploy tool ships in this tree, so its check runs here.
test(
    'deploy-fonts-test',
    python,
    args: files('tools/deploy_test.py'),
    suite: ['unit'],
)

test(
    'install-themes-test',
    python,
    args: files('tools/install_test.py'),
    suite: ['unit'],
)

if system == 'linux'
    tput = find_program('tput', native: true, required: false)
    if dev_terminfo_targets.length() > 0 and tput.found()
        test(
            'terminfo-test',
            bash,
            args: [files('pty/terminfo_test.sh'), tput.full_path()],
            env: {'TERMINFO': dev_terminfo_dir},
            depends: dev_terminfo_targets,
            suite: ['unit'],
        )
    endif

    if tic.found()
        infocmp = find_program('infocmp', native: true, required: false)
        if infocmp.found()
            terminfo_keys_helper = executable(
                'terminfo-keys-helper',
                'pty/terminfo_keys_helper.c',
                c_args: test_c_args,
                dependencies: [term_dep],
            )
            test(
                'terminfo-keys-test',
                python,
                args: [
                    files('pty/terminfo_keys_test.py'),
                    tic.full_path(),
                    infocmp.full_path(),
                    files('../assets/terminfo/wsap_term.terminfo'),
                    terminfo_keys_helper,
                ],
                suite: ['unit'],
            )

            core_reply = executable(
                'core-reply',
                'pty/core_reply.c',
                c_args: test_c_args,
                dependencies: [term_dep],
            )
            test(
                'terminfo-core-test',
                python,
                args: [
                    files('pty/terminfo_core_test.py'),
                    tic.full_path(),
                    infocmp.full_path(),
                    files('../assets/terminfo/wsap_term.terminfo'),
                    core_reply,
                    'xterm-wsap-256color',
                    'wsap_term-256color',
                ],
                suite: ['unit'],
            )

            sh = find_program('sh', native: true, required: false)
            if sh.found() and tput.found()
                test(
                    'wsap-ssh-test',
                    sh,
                    args: [
                        files('tools/wsap_ssh_test.sh'),
                        files('../assets/shell/wsap-ssh'),
                    ],
                    env: {'TMPDIR': meson.current_build_dir()},
                    suite: ['unit'],
                )
            endif
        endif
    endif
endif

# The Objective-C tests are standalone: a link group renames main through
# c_args, which an Objective-C source does not receive. The window cadence test
# drives a real Cocoa window and its Metal layer.
if system == 'darwin'
    test_cases += [
        ['window-pacing-test', files('app/window_pacing_test.m'), [app_lib], app_deps, ['standalone']],
        ['render-gpu-slot-test', files('render/gpu_slot_test.m'), [render_term_lib], app_deps, ['standalone']],
        ['metal-render-test', files('render/metal_render_test.m'), [render_term_lib], app_deps, ['standalone']],
        ['app-menubar-cocoa-test', files('app/menubar_cocoa_test.m'), [app_lib], app_deps, ['standalone']],
    ]
endif
if has_vulkan
    vulkan_test_deps = app_deps + [vulkan_dep.partial_dependency(compile_args: true, includes: true)]
    test_cases += [
        ['vulkan-render-test', files('render/vulkan_render_test.c'), [render_term_lib], vulkan_test_deps, ['extlib', 'standalone']],
    ]
endif
test_groups = {}
test_executables = {}
foreach entry : test_cases
    if not get_option('test_link_groups') or 'standalone' in entry.get(4, [])
        test_executables += {entry[0]: executable(
            entry[0],
            entry[1],
            link_with: entry[2],
            c_args: test_c_args,
            include_directories: inc,
            dependencies: entry[3] + test_common_deps,
        )}
    else
        libraries = entry[2]
        group = entry[2][0].name()
        symbol = 'test_' + entry[0].underscorify()
        obj = static_library(
            entry[0] + '-entry',
            entry[1],
            c_args: test_c_args + ['-Dmain=' + symbol],
            include_directories: inc,
            dependencies: entry[3] + test_common_deps,
            pic: false,
            build_by_default: false,
        )
        data = test_groups.get(group, {
            'objects': [], 'libraries': [], 'deps': [],
            'declarations': '', 'entries': '', 'names': [],
        })
        data += {
            'objects': data['objects'] + obj.extract_all_objects(recursive: false),
            'libraries': data['libraries'] + libraries,
            'deps': data['deps'] + entry[3],
            'declarations': data['declarations'] + 'int ' + symbol + '(void);\n',
            'entries': data['entries'] + '    {"' + entry[0] + '", ' + symbol + '},\n',
            'names': data['names'] + [entry[0]],
        }
        test_groups += {group: data}
    endif
endforeach

foreach group, data : test_groups
    config = configuration_data()
    config.set('DECLARATIONS', data['declarations'])
    config.set('ENTRIES', data['entries'])
    runner_source = configure_file(
        input: 'helpers/runner.c.in',
        output: group + '-runner.c',
        configuration: config,
    )
    runner = executable(
        group + '-tests',
        runner_source,
        objects: data['objects'],
        link_with: data['libraries'],
        dependencies: data['deps'] + test_common_deps,
    )
    foreach name : data['names']
        test_executables += {name: custom_target(
            name,
            input: runner,
            output: name,
            command: [python, files('helpers/link_test.py'), '@INPUT@', '@OUTPUT@'],
            build_by_default: true,
        )}
    endforeach
endforeach

foreach entry : test_cases
    exe = test_executables[entry[0]]
    suites = ['unit']
    foreach tag : entry.get(4, [])
        if tag != 'standalone'
            suites += tag
        endif
    endforeach
    test(
        entry[0],
        exe,
        env: test_env,
        suite: suites,
        timeout: 180,
        depends: entry[0] == 'pty-fast-test' ? dev_terminfo_targets : [],
    )
    if entry[0] == 'render-test'
        benchmark('render-bench', exe, args: ['--bench'], timeout: 300)
    endif
endforeach

# These tests take the preload library as an argument.
if window_system == 'wayland' and get_option('fastpty')
    fastpty_helper = executable(
        'fastpty-exec-test',
        'pty/fastpty_exec_test.c',
        c_args: test_c_args,
        override_options: ['b_sanitize=none'],
    )

    fastpty_env = environment()
    fastpty_env.set('LD_PRELOAD', '')
    fastpty_env.set('DYLD_INSERT_LIBRARIES', '')
    fastpty_env.set('WSAP_NO_PRELOAD', '0')
    # The preload waits this long for a sync ack. The default of 200 ms is
    # too short on a loaded machine, and the transport check then fails.
    fastpty_env.set('WSAP_SYNC_TIMEOUT_MS', '5000')
    test(
        'fastpty-test',
        python,
        args: [files('pty/fastpty_test.py'), preload, fastpty_helper],
        env: fastpty_env,
        suite: ['unit', 'extlib'],
        timeout: 180,
    )
    pty_route_test = executable(
        'pty-route-test',
        'pty/pty_route_test.c',
        c_args: test_c_args,
        link_with: pty_lib,
        dependencies: [thread_dep, dl_dep, yasl_dep, wui_tk_base_dep],
        include_directories: inc,
    )
    test(
        'pty-route-test',
        pty_route_test,
        args: [preload, fastpty_helper],
        env: fastpty_env,
        suite: ['unit', 'extlib'],
        timeout: 60,
    )
endif

if get_option('integration_tests')
    foreach compositor : ['weston', 'sway']
        test(
            compositor == 'weston' ? 'headless-debug-test' : 'headless-debug-sway-test',
            python,
            args: [
                files('app/integration/headless_debug_test.py'),
                files('../scripts/wsap-headless-debug'),
                program,
                compositor,
            ],
            depends: [program],
            env: test_env,
            workdir: meson.project_build_root(),
            suite: 'integration',
            timeout: 90,
        )
    endforeach
    wayland_scanner = find_program('wayland-scanner', native: true)
    protocol_src = {}
    foreach protocol : ['virtual-keyboard-unstable-v1', 'wlr-virtual-pointer-unstable-v1']
        xml = files('helpers' / protocol + '.xml')
        protocol_src += {protocol: [
            custom_target(
                protocol + '-client-header',
                output: protocol + '-client-protocol.h',
                input: xml,
                command: [wayland_scanner, 'client-header', '@INPUT@', '@OUTPUT@'],
            ),
            custom_target(
                protocol + '-code',
                output: protocol + '-protocol.c',
                input: xml,
                command: [wayland_scanner, 'private-code', '@INPUT@', '@OUTPUT@'],
            ),
        ]}
    endforeach
    vptr = executable(
        'virtual-pointer',
        'helpers/virtual_pointer.c',
        protocol_src['wlr-virtual-pointer-unstable-v1'],
        dependencies: dependency('wayland-client'),
    )
    vkbd = executable(
        'virtual-keyboard',
        'helpers/virtual_keyboard.c',
        protocol_src['virtual-keyboard-unstable-v1'],
        dependencies: [dependency('wayland-client'), dependency('xkbcommon')],
    )

    vptr_env = {'VPOINTER': vptr.full_path()}
    vkbd_env = {'VKEYBOARD': vkbd.full_path()}
    use_preload_env = {'WSAP_NO_PRELOAD': '0'}
    display_wake_test = files('app/integration/display_wake_test.py')

    # Name, interpreter, arguments, extra dependencies, extra environment, and
    # timeout.
    integration_cases = [
        ['tab-drag-test', bash, files('app/integration/tab_drag_test.sh'), [preload, vptr],
            {
                'VPTR': vptr.full_path(),
                'WSAP_HEADLESS_RUNTIME_BASE': meson.project_build_root(),
            } + use_preload_env, 120],
        ['key-repeat-test', python, [display_wake_test, 'repeat'], [vkbd], vkbd_env, 60],
        ['clipboard-paste-test', python, [display_wake_test, 'paste'], [vkbd], vkbd_env, 60],
        ['frame-pacing-test', python, files('app/integration/frame_pacing_test.py'), [], {}, 60],
        ['popup-dismiss-test', python, files('app/integration/popup_dismiss_test.py'), [vptr], vptr_env, 60],
        ['popup-submenu-preview-test', python, files('app/integration/popup_submenu_preview_test.py'), [vptr], vptr_env, 60],
        ['popup-scale-test', python, files('app/integration/popup_scale_test.py'), [vptr], vptr_env, 60],
        ['popup-key-test', python, files('app/integration/popup_key_test.py'), [vptr], vptr_env, 120],
        ['popup-nested-close-test', python, files('app/integration/popup_nested_close_test.py'), [vptr], vptr_env, 120],
        ['tab-rows-test', python, files('app/integration/tab_rows_test.py'), [], {}, 60],
        ['exit-test', python, files('app/integration/exit_test.py'), [], {}, 60],
        ['debug-half-close-test', python, files('app/integration/debug_half_close_test.py'), [], {}, 60],
        ['display-lost-test', python, files('app/integration/display_lost_test.py'), [], {}, 60],
        ['redraw-cost-test', python,
            [files('app/integration/redraw_cost_test.py')] + (has_vulkan ? ['vulkan'] : []), [], {}, 60],
    ]
    if has_vulkan
        integration_cases += [
            ['x11-vulkan-test', python, files('app/integration/x11_vulkan_test.py'), [], {}, 60],
        ]
    endif
    integration_cases += [
        ['accessibility-atspi-test', python, files('app/integration/accessibility_test.py'), [], {}, 120],
        ['pty-order-test', python, files('pty/pty_order_test.py'), [preload], use_preload_env, 180],
    ]
    foreach entry : integration_cases
        test(
            entry[0],
            entry[1],
            args: entry[2],
            depends: [program] + entry[3],
            env: {'BIN': program.full_path()} + entry[4],
            suite: 'integration',
            is_parallel: false,
            timeout: entry[5],
        )
    endforeach
endif

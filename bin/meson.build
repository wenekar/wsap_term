program_link_args = []
if system == 'linux' and not get_option('debug')
    # The static AccessKit library brings about 19 MB of Rust debug data.
    program_link_args += '-Wl,--strip-debug'
endif
program = executable(
    'wsap_term',
    main_src,
    link_with: wsap_libs,
    include_directories: inc,
    dependencies: app_deps,
    link_args: program_link_args,
    install: true,
    install_dir: exe_install_dir,
)

preload = []
if get_option('fastpty')
    preload = shared_library(
        'fastpty',
        fastpty_src,
        include_directories: inc,
        dependencies: dl_dep,
        override_options: ['b_sanitize=none'],
        install: true,
        install_dir: exe_install_dir,
    )
endif
alias_target('install-targets', program, preload)

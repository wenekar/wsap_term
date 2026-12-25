subdir('pty')
subdir('session')
subdir('terminal')
subdir('runtime')
subdir('app')

# The six libraries of the terminal tree, and the latency probe that the input
# latency benchmark links on its own. They link against the shared `wui_tk`
# toolkit libraries, `yasl`, and `wsap_vtcore`.

pty_lib = static_library(
    'wsap-pty',
    pty_src,
    include_directories: inc,
    dependencies: [wui_tk_base_dep, yasl_dep, thread_dep, dl_dep] + platform_deps,
    install: false,
)

latency_probe_lib = static_library(
    'wsap-latency-probe',
    files('session/latency_probe.c'),
    include_directories: inc,
    dependencies: [wui_tk_base_dep, thread_dep],
    install: false,
)

session_lib = static_library(
    'wsap-session',
    session_src,
    link_with: [pty_lib, latency_probe_lib],
    include_directories: inc,
    c_args: ['-DWSAP_VERSION="' + meson.project_version() + '"'],
    dependencies: [wui_tk_base_dep, yasl_dep, term_dep],
    install: false,
)

# The terminal grid renderer: it turns a terminal frame into cells and draws
# them through wui_tk's renderer.
render_term_lib = static_library(
    'wsap-render-term',
    render_term_src,
    include_directories: inc,
    c_args: ['-ffp-contract=off'],
    dependencies: [wui_tk_render_dep, wui_tk_font_dep, wui_tk_scene_dep,
                   wui_tk_base_dep, term_dep],
    install: false,
)

terminal_lib = static_library(
    'wsap-terminal',
    terminal_src,
    link_with: [session_lib, render_term_lib],
    include_directories: inc,
    dependencies: [wui_tk_host_yasl_dep, wui_tk_ui_dep, wui_tk_font_dep,
                   wui_tk_scene_dep, wui_tk_base_dep, yasl_dep, term_dep, png_dep, zlib_dep],
    install: false,
)

# The app runtime: frame composition helpers, scene capture, thumbnails, and
# the GPU idle release. Its work outlives one window, and the app owns it.
runtime_lib = static_library(
    'wsap-runtime',
    runtime_src,
    link_with: [render_term_lib],
    include_directories: inc,
    dependencies: [wui_tk_render_dep, wui_tk_font_dep, wui_tk_scene_dep,
                   wui_tk_base_dep, wui_tk_host_yasl_dep, yasl_dep, term_dep],
    install: false,
)

app_lib = static_library(
    'wsap-app',
    app_src,
    link_with: [runtime_lib, terminal_lib, session_lib, pty_lib, render_term_lib, latency_probe_lib],
    include_directories: [inc, app_inc],
    dependencies: [wui_tk_host_yasl_dep, wui_tk_render_dep,
                   wui_tk_ui_dep, wui_tk_font_dep, wui_tk_scene_dep,
                   wui_tk_base_dep, yasl_dep, term_dep],
    install: false,
)

wsap_libs = [pty_lib, latency_probe_lib, session_lib, render_term_lib, terminal_lib, runtime_lib, app_lib]

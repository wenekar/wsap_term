"""Share headless Wayland session setup across development tools and tests."""

import os
import subprocess
import time

SESSION_VARS = (
    'DISPLAY', 'XAUTHORITY', 'WAYLAND_DISPLAY', 'WAYLAND_SOCKET', 'SWAYSOCK',
    'SESSION_MANAGER', 'ICEAUTHORITY', 'DBUS_SESSION_BUS_ADDRESS',
)
WAYLAND_SOCKET_PATTERN = 'wayland-*'


def headless_env(runtime, env=None):
    """Return an environment without the caller's display or session endpoints."""
    source = os.environ if env is None else env
    result = {key: value for key, value in source.items() if key not in SESSION_VARS}
    return dict(result, XDG_RUNTIME_DIR=str(runtime), XDG_SESSION_TYPE='wayland')


def wlroots_env(env, renderer='pixman', *, render_node=None):
    """Return a copy of env configured for headless wlroots without input devices."""
    result = dict(env, WLR_BACKENDS='headless', WLR_LIBINPUT_NO_DEVICES='1', WLR_RENDERER=renderer)
    if render_node is not None:
        result['WLR_RENDER_DRM_DEVICE'] = str(render_node)
    return result


def sway_command(config=os.devnull):
    """Return the Sway argument vector for the specified configuration file."""
    return ['sway', '--unsupported-gpu', '-c', str(config)]


def wait_for_socket(child, runtime, pattern=WAYLAND_SOCKET_PATTERN, *, timeout=5):
    """Return a socket in runtime or raise RuntimeError if the child does not provide one."""
    if not pattern or '/' in pattern or pattern in ('.', '..'):
        raise ValueError('socket pattern must be a single file name or glob')
    deadline = time.monotonic() + timeout
    while child.poll() is None:
        for path in sorted(runtime.glob(pattern)):
            if not path.is_symlink() and path.is_socket():
                return path
        if time.monotonic() >= deadline:
            break
        time.sleep(0.02)
    status = '' if child.returncode is None else f' (exit status {child.returncode})'
    raise RuntimeError(f'{child.args[0]} did not create {pattern}{status}')


def stop_process(child):
    """Terminate and reap a child, escalating if it does not exit."""
    if child.poll() is None:
        child.terminate()
        try:
            child.wait(timeout=3)
        except subprocess.TimeoutExpired:
            child.kill()
            child.wait()

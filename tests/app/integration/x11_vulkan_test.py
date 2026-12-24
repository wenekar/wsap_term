"""Test the Vulkan path of wsap_term on X11 / Xwayland."""

import json
from pathlib import Path
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'helpers'))
from headless_sway import HeadlessSway, debug_ask, require, stop_process, wait_for, window_state

SIZES = [(800, 600), (1024, 768), (640, 480), (1280, 720), (500, 350)]


def sway_config(work):
    display_file = work / 'x11_display'
    return (
        'xwayland enable\n'
        'output HEADLESS-1 mode 1920x1080\n'
        'default_border none\n'
        'floating_maximum_size -1 x -1\n'
        'floating_minimum_size 50 x 50\n'
        'for_window [app_id=".*"] floating enable\n'
        'for_window [instance=".*"] floating enable\n'
        f'exec echo "$DISPLAY" > {display_file}\n'
    )


def find_xwayland_window(node):
    if node.get('shell') == 'xwayland' and node.get('rect'):
        return node
    for child in node.get('nodes', []) + node.get('floating_nodes', []):
        found = find_xwayland_window(child)
        if found:
            return found
    return None


def main():
    require('sway', 'swaymsg', 'grim')
    with HeadlessSway(config=sway_config, renderer='gles2') as sway:
        display_file = sway.work / 'x11_display'
        if not wait_for(lambda: display_file.exists() and display_file.read_text().strip(), 10):
            raise RuntimeError('Sway Xwayland did not start')
        x11_display = display_file.read_text().strip()

        app_env = dict(sway.env, DISPLAY=x11_display, XDG_SESSION_TYPE='x11',
                       VK_INSTANCE_LAYERS='VK_LAYER_KHRONOS_validation')
        app_env.pop('WAYLAND_DISPLAY', None)
        term_config = ['width = 800', 'height = 600', 'background = #1a1b26', 'command = /bin/cat']

        with (sway.work / 'term.log').open('w+') as term_log:
            term_proc, dbg_sock = sway.open_debug(
                term_config, env=app_env, stdout=term_log, stderr=term_log)

            tree = json.loads(sway.swaymsg('-t', 'get_tree', text=True))
            if not find_xwayland_window(tree):
                raise RuntimeError('Window not found in Sway tree as xwayland shell')

            for idx, (w, h) in enumerate(SIZES):
                sway.swaymsg(f'resize set width {w} px height {h} px', stdout=subprocess.DEVNULL)
                wait_for(lambda: (window_state(dbg_sock) or {}).get('size') == [w, h], 3)
                debug_ask(dbg_sock, 'frame')

                reply = debug_ask(dbg_sock, 'windows')
                if not reply or not reply.get('ok'):
                    raise RuntimeError(f'Debug socket query failed after resize to {w}x{h}')
                reported = reply['result'][0]['size']
                if reported != [w, h]:
                    raise AssertionError(f'Expected size {[w, h]}, got {reported}')

                lint = debug_ask(dbg_sock, 'lint')
                if not lint or lint['result'].get('count', 0) != 0:
                    raise AssertionError(f'Lint reported issues: {lint}')

                ss_file = sway.work / f'ss_{idx}_{w}x{h}.png'
                subprocess.run(['grim', str(ss_file)], env=sway.env, check=True)
                if not ss_file.exists() or ss_file.stat().st_size == 0:
                    raise RuntimeError(f'Screenshot failed for size {w}x{h}')

            stop_process(term_proc)
            term_log.flush()
            term_log.seek(0)
            err_text = term_log.read()
            if 'Validation Error' in err_text:
                raise AssertionError(f'Vulkan validation error detected:\n{err_text}')

        print('PASS: Vulkan path on X11 resized cleanly with no validation errors')


if __name__ == '__main__':
    main()

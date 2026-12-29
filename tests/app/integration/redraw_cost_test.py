"""Checks that a small update repaints a small area and that a hidden window sleeps."""
import re
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'helpers'))
from headless_sway import HeadlessSway, require, wait_for

SPINNER = r"command = sh -c 'while :; do printf \\rx; sleep .05; printf \\ry; sleep .05; done'"
LOG = "command = sh -c 'while :; do echo line; sleep .01; done'"
# The height in pixels that covers one row of text at each font size in use.
ROW_LIMIT = 64
# A hidden window can still wake for a timer, but not for the output.
HIDDEN_WAKES = 5


def main_thread_wakes(process):
    status = Path(f'/proc/{process.pid}/task/{process.pid}/status').read_text()
    return int(re.search(r'^voluntary_ctxt_switches:\s*(\d+)', status, re.M)[1])


def wakes_during(process, seconds):
    before = main_thread_wakes(process)
    time.sleep(seconds)
    return main_thread_wakes(process) - before


def check_damage(sway):
    path = sway.work / 'wayland.log'
    sway.env['WAYLAND_DEBUG'] = 'client'
    with path.open('w') as log:
        terminal = sway.terminal(['renderer = cpu', 'cursor-blink = false', SPINNER], stderr=log)

        def heights():
            return [int(m[1]) for m in re.finditer(
                r'damage_buffer\(\d+, \d+, \d+, (\d+)\)', path.read_text())]

        # The first frames cover the whole window, so the check reads the last ones.
        if not wait_for(lambda: len(heights()) >= 30, 10):
            raise AssertionError(f'FAIL: the spinner caused only {len(heights())} frames')
        tall = [h for h in heights()[-10:] if h > ROW_LIMIT]
        if tall:
            raise AssertionError(f'FAIL: a change of one cell damaged {max(tall)} rows of pixels')
        terminal.terminate()
        terminal.wait(5)
    del sway.env['WAYLAND_DEBUG']


def check_hidden(sway, renderer):
    terminal = sway.terminal([f'renderer = {renderer}', 'cursor-blink = false', LOG])
    if not wait_for(lambda: wakes_during(terminal, .2) > 2 * HIDDEN_WAKES, 10):
        raise AssertionError(f'FAIL: {renderer}: the visible window does not draw the output')
    sway.swaymsg('workspace', '2')
    if not wait_for(lambda: wakes_during(terminal, .5) <= HIDDEN_WAKES, 10):
        raise AssertionError(f'FAIL: {renderer}: the output wakes the hidden window')
    sway.swaymsg('workspace', '1')
    if not wait_for(lambda: wakes_during(terminal, .2) > 2 * HIDDEN_WAKES, 10):
        raise AssertionError(f'FAIL: {renderer}: the window did not resume')
    terminal.terminate()
    terminal.wait(5)


def main():
    require('sway')
    with HeadlessSway() as sway:
        check_damage(sway)
        check_hidden(sway, 'cpu')
    if 'vulkan' in sys.argv[1:]:
        with HeadlessSway(renderer='gles2') as sway:
            check_hidden(sway, 'vulkan')
    print('PASS: small updates repaint little, and hidden windows sleep')


if __name__ == '__main__':
    main()

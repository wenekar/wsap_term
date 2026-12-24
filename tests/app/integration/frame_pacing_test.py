import os
from pathlib import Path
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'helpers'))
from headless_sway import HeadlessSway, debug_ask, require, stop_process, window_state

REFRESH_HZ = 60
BLINK_HALF_S = 0.5
TABS = 10
TAB_EVERY_S = 0.1
TAIL_S = 0.25


def frames(path):
    state = window_state(path)
    if state is None:
        raise RuntimeError('the terminal did not return window state')
    return state['frame']


def wait_quiet_frames(path, quiet_s=0.1, timeout=2.0):
    """Wait until the window frame count stops changing for quiet_s seconds."""
    last = frames(path)
    quiet_since = time.monotonic()
    deadline = quiet_since + timeout
    while time.monotonic() < deadline:
        time.sleep(0.02)
        now = time.monotonic()
        current = frames(path)
        if current != last:
            last = current
            quiet_since = now
        elif now - quiet_since >= quiet_s:
            return last
    return last


def cpu_ticks(pid):
    fields = Path(f'/proc/{pid}/stat').read_text().rsplit(')', 1)[1].split()
    return int(fields[11]) + int(fields[12])


def main():
    require('sway')
    with HeadlessSway() as sway:
        terminal, debug = sway.open_debug(
            ['command = /bin/cat', 'width = 800', 'height = 600', 'cursor-blink = false'])
        debug_ask(debug, 'frame')
        wait_quiet_frames(debug)

        before = frames(debug)
        start = time.monotonic()
        for i in range(TABS):
            reply = debug_ask(debug, 'shortcut new_tab')
            assert reply and reply.get('ok'), reply
            time.sleep(max(0.0, start + (i + 1) * TAB_EVERY_S - time.monotonic()))
        time.sleep(TAIL_S)
        animated = time.monotonic() - start
        during = frames(debug) - before
        limit = int(REFRESH_HZ * animated) + TABS + 5
        if during > limit:
            raise AssertionError(f'FAIL: {during} frames in {animated:.2f} s of animation '
                                 f'(limit {limit}); a frame must wait for the one '
                                 'before it to be shown')

        settled = wait_quiet_frames(debug)
        ticks = cpu_ticks(terminal.pid)
        time.sleep(0.5)
        idle = frames(debug) - settled
        busy = cpu_ticks(terminal.pid) - ticks
        if idle > 2:
            raise AssertionError(f'FAIL: {idle} frames in 0.5 s after the animation '
                                 'ended; an idle window must not draw')
        if busy > 5:
            raise AssertionError(f'FAIL: {busy} CPU ticks in 0.5 s while idle '
                                 f'(clock {os.sysconf("SC_CLK_TCK")} Hz); the loop '
                                 'must sleep')
        stop_process(terminal)

        _, blink_debug = sway.open_debug(
            ['command = /bin/cat', 'width = 800', 'height = 600', 'cursor-blink = true'],
            name='blink')
        debug_ask(blink_debug, 'frame')
        debug_ask(blink_debug, 'frame')
        start = frames(blink_debug)
        time.sleep(4 * BLINK_HALF_S)
        blinks = frames(blink_debug) - start
        if not 3 <= blinks <= 6:
            raise AssertionError(f'FAIL: {blinks} frames in {4 * BLINK_HALF_S:.1f} s of '
                                 'a blinking cursor; it must draw once per blink')
        print(f'PASS: {during} frames in {animated:.2f} s of animation (limit {limit}), '
              f'{idle} frames and {busy} CPU ticks while idle, {blinks} blink frames '
              f'in {4 * BLINK_HALF_S:.1f} s')


if __name__ == '__main__':
    main()

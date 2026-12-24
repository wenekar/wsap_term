"""Drive tab hover, detach, cross-window drop, and reorder in headless Sway."""

import json
import os
from pathlib import Path
import subprocess
import sys
import time

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / 'tests/helpers'))
from headless_sway import Device, debug_ask, stop_process, wait_for, wait_for_debug


def swaymsg(*args, capture=False):
    cmd = ['swaymsg', *args]
    if capture:
        return subprocess.run(cmd, check=True, stdout=subprocess.PIPE, text=True, timeout=10).stdout
    subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL, timeout=10)
    return ''


def windows_at():
    """Return Sway container IDs and positions for app windows, ordered by ID."""
    found = []

    def walk(node):
        for child in node.get('nodes', []) + node.get('floating_nodes', []):
            if child.get('app_id'):
                rect = child['rect']
                found.append((child['id'], rect['x'], rect['y']))
            walk(child)

    walk(json.loads(swaymsg('-t', 'get_tree', '-r', capture=True)))
    return sorted(found)


def main():
    tmp = Path(os.environ['XDG_RUNTIME_DIR'])
    binary = os.environ.get('BIN', str(ROOT / 'build/bin/wsap_term'))
    vptr = os.environ.get('VPTR', str(ROOT / 'build/tests/virtual-pointer'))
    debug = tmp / 'dbg.sock'
    processes = []

    def ask(line):
        reply = debug_ask(debug, line, timeout=5)
        if not reply or not reply.get('ok'):
            raise RuntimeError(f'inspector command {line!r} failed: {reply!r}')
        return reply['result']

    def tabs():
        return [window['tabs'] for window in ask('windows')]

    def titles(win):
        return ask('windows')[win]['tab_titles']

    def expect_tabs(want, label):
        wait_for(lambda: tabs() == want, 5)
        got = tabs()
        if got != want:
            raise AssertionError(f'{label}: windows have tabs {got}, expected {want}')
        print(f'ok: {label} ({got})')

    def check_lint(win, message):
        result = ask(f'-w {win} lint')
        if result['count'] != 0:
            raise AssertionError(f'{message}: {result["findings"]}')

    def tab_at(win, index):
        # Poll frames until the tab bar finishes opening or resizing and stops moving.
        last = None
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline:
            ask(f'-w {win} frame')
            rects = [part['rect'] for part in ask(f'-w {win} widget tabbar')['parts']
                     if part['name'] == 'tab']
            if len(rects) > index and rects[index][2] > 0 and rects[index][3] > 0:
                if rects == last:
                    _, x, y = windows_at()[win]
                    r = rects[index]
                    return x + r[0] + r[2] // 2, y + r[1] + r[3] // 2
                last = rects
            else:
                last = None
            time.sleep(0.02)
        raise AssertionError(f'window {win} did not expose a stable tab {index}: {last!r}')

    def drag(pointer, start, *points, preview_win=None):
        px, py = start
        pointer.send(f'{px} {py}', 'press')
        for x, y in points:
            for step in range(1, 13):
                pointer.send(f'{px + (x - px) * step // 12} {py + (y - py) * step // 12}')
                time.sleep(0.01)
            px, py = x, y
        if preview_win is not None:
            def has_preview():
                parts = ask(f'-w {preview_win} widget tabbar')['parts']
                return any(part['name'] == 'drop-preview' for part in parts)
            if not wait_for(has_preview, 2):
                raise AssertionError('the incoming tab has no drop preview')
            check_lint(preview_win, 'the destination tab bar has alignment findings')
            shot = os.environ.get('TAB_DRAG_SCREENSHOT', str(tmp / 'drop-preview.png'))
            ask(f'-w {preview_win} screenshot {shot}')
        pointer.send('release')

    with (tmp / 'vp.log').open('w+') as vp_log, (tmp / 'pi.log').open('w+') as pi_log:
        try:
            pointer = Device([vptr, '1600', '1000'], dict(os.environ), vp_log, processes)
            terminal = subprocess.Popen(
                [binary, '--config', 'NONE', '--command', '/bin/sh',
                 '--width', '700', '--height', '400', '--debug-socket', str(debug)],
                stdout=pi_log, stderr=pi_log)
            processes.append(terminal)
            wait_for_debug(debug, 5)
            debug_ask(debug, 'frame')
            debug_ask(debug, 'frame')

            ask('shortcut new_tab')
            ask('shortcut new_tab')
            expect_tabs([3], 'three tabs in one window')

            x, y = tab_at(0, 0)
            pointer.send(f'{x} {y}')

            def preview_grown():
                parts = ask('-w 0 widget tab-preview')['parts']
                images = [part['rect'] for part in parts if part['name'] == 'image']
                return len(images) == 1 and images[0][2] > 300

            if not wait_for(preview_grown, 3):
                raise AssertionError('the hover preview did not grow')
            check_lint(0, 'the hover preview has alignment findings')
            ask(f'-w 0 screenshot {os.environ.get("TAB_HOVER_SCREENSHOT", str(tmp / "hover-preview.png"))}')

            x, y = tab_at(0, 2)
            drag(pointer, (x, y), (x, 900))
            expect_tabs([2, 1], 'a tab dropped on the desktop opens its own window')

            if not wait_for(lambda: len(windows_at()) == 2, 3):
                raise AssertionError('Sway did not show both windows after detach')
            cons = [entry[0] for entry in windows_at()]
            swaymsg('-q', f'[con_id={cons[0]}] move position 0 0')
            swaymsg('-q', f'[con_id={cons[1]}] move position 850 0')
            wait_for(lambda: {cid: (wx, wy) for cid, wx, wy in windows_at()}
                     == {cons[0]: (0, 0), cons[1]: (850, 0)}, 3)

            x, y = tab_at(0, 1)
            drag(pointer, (x, y), (1200, y), preview_win=1)
            expect_tabs([1, 2], 'a tab dragged sideways joins the next window')
            check_lint(1, 'the dropped tab has alignment findings')
            ask(f'-w 1 screenshot {os.environ.get("TAB_DROP_RESULT_SCREENSHOT", str(tmp / "drop-result.png"))}')

            ask(r'''-w 1 text "printf '\\033]0;moved\\007'"''')
            ask('-w 1 key enter')
            wait_for(lambda: 'moved' in titles(1), 5)
            before = titles(1)
            if len(before) != 2 or 'moved' not in before:
                raise AssertionError(f'the active tab did not take its title: {before!r}')
            from_idx = before.index('moved')
            to_idx = 1 - from_idx
            x, y = tab_at(1, from_idx)
            tx, ty = tab_at(1, to_idx)
            drag(pointer, (x, y), (x, 300), (tx, ty))
            expect_tabs([1, 2], 'a tab dropped on its own bar stays in its window')
            wait_for(lambda: titles(1) != before, 5)
            after = titles(1)
            if after == before:
                raise AssertionError(f"a drop on the tab's own bar did not reorder: {after!r}")
            print(f'ok: a drop on its own bar reorders ({before} -> {after})')

            if terminal.poll() is not None:
                raise AssertionError('the terminal died')
            print('PASS: tabs detach, move between windows, and reorder by drag and drop')
        except BaseException as exc:
            print(f'FAIL: {exc}', file=sys.stderr)
            print('--- windows ---', file=sys.stderr)
            print(json.dumps(debug_ask(debug, 'windows'), indent=2), file=sys.stderr)
            print('--- pi log ---', file=sys.stderr)
            pi_log.flush()
            pi_log.seek(0)
            sys.stderr.write(pi_log.read())
            raise
        finally:
            for process in reversed(processes):
                stop_process(process)


if __name__ == '__main__':
    main()

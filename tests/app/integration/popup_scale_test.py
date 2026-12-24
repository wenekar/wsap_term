"""Check that an open popup menu follows a change of the output scale. Runs a
private headless Sway with a virtual pointer. The test opens the context
menu at scale 1, then sets the output scale to 1.5. The canvas of the popup
must then have the size of a popup that opens directly at scale 1.5, and it
must hold the whole menu. A second part opens the menu at scales 1.5 and 2. The
canvas must then have the size of the menu, and the menu must open at the
pointer."""
import io
import json
import math
from pathlib import Path
import subprocess
import sys

from PIL import Image, ImageChops

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'helpers'))
from headless_sway import HeadlessSway, debug_ask, require, wait_for, window_state
from theme_menu import OUTPUT, TERM_CONFIG, open_menu, start_terminal

CLICK = (202, 227)
SCALE = '1.5'
# Check 1.5 first to reuse the output scale already active from the direct-open comparison.
SCALES = ('1.5', '1', '2')
# The canvas can be one pixel larger than the menu, from rounding.
SLACK = 2
# The shadow extends before the pointer. The menu starts at the pointer.
MARGIN = 45
SHADOW_MAX = 45


def ask(path, line):
    reply = debug_ask(path, line, timeout=5)
    return reply['result'] if reply and reply.get('ok') else None


def popups(debug):
    state = window_state(debug, timeout=5)
    return state['menu_popups'] if state else None


def popup_menu_size(debug):
    tree = ask(debug, '-p 0 tree --depth 1')
    return tuple(tree['bounds'][2:]) if tree else None


def close_menu(debug):
    ask(debug, 'key escape')
    if not wait_for(lambda: popups(debug) == 0, 5):
        raise RuntimeError('the menu did not close')


def output_info(sway):
    return json.loads(sway.swaymsg('-t', 'get_outputs', '-r'))[0]


def popup_canvas(debug, path):
    """Return the size of the popup canvas and of its menu, including the shadow."""
    ask(debug, 'frame')
    shot = ask(debug, f'-p 0 screenshot {path}')
    tree = ask(debug, '-p 0 tree --depth 1')
    if not shot or not tree:
        raise RuntimeError('the popup did not return a screenshot or tree')
    for command in ('lint', '-p 0 lint'):
        lint = ask(debug, command)
        if not lint or lint['count']:
            raise AssertionError(f'FAIL: alignment lint found issues: {lint}')
    path.unlink()
    return tuple(shot['size']), tuple(tree['bounds'][2:])


def capture(sway):
    """Capture the whole output in physical pixels."""
    png = subprocess.run(['grim', '-t', 'png', '-'], env=sway.env, check=True,
                         stdout=subprocess.PIPE, timeout=10).stdout
    return Image.open(io.BytesIO(png)).convert('RGB')


def check_scale(sway, pointer, debug, output, scale, shot, prev_menu):
    """Open the menu at scale and verify its canvas size and screen position."""
    target = float(scale)
    info = output_info(sway)
    scale_changed = not math.isclose(float(info.get('scale', 0)), target)
    if scale_changed:
        prev_frame = window_state(debug, timeout=5)['frame']
        sway.swaymsg('output', output, 'scale', scale)
        def configured():
            state = window_state(debug, timeout=5)
            return (math.isclose(float(output_info(sway).get('scale', 0)), target)
                    and state is not None and state['frame'] > prev_frame)
        if not wait_for(configured, 5):
            raise RuntimeError(f'scale {scale} did not reach the terminal')
        # Wait for Sway to composite the frame rendered at the new scale before before-capture.
        ask(debug, 'frame')
        ask(debug, 'frame')
        info = output_info(sway)
    mode = info['current_mode']
    before = capture(sway)
    open_menu(pointer, debug, click=CLICK)
    if scale_changed and prev_menu is not None:
        wait_for(lambda: popup_menu_size(debug) not in (None, prev_menu), 2)
    canvas, menu = popup_canvas(debug, shot)
    box = None
    after = None

    def menu_visible():
        nonlocal after, box
        after = capture(sway)
        # The pointer extent maps onto the output. The menu starts at the pointer.
        want_x = round(CLICK[0] / int(OUTPUT[0]) * after.width)
        want_y = round(CLICK[1] / int(OUTPUT[1]) * after.height)
        # The terminal can redraw on the click. Look only near and after the pointer.
        area = (want_x - MARGIN, want_y - MARGIN, after.width, after.height)
        diff = ImageChops.difference(before.crop(area), after.crop(area)).getbbox()
        if not diff:
            return False
        box = (diff[0] + area[0], diff[1] + area[1], diff[2] + area[0], diff[3] + area[1])
        return True

    if not wait_for(menu_visible, 2):
        raise RuntimeError('the menu did not change any pixel near the pointer')
    want = (round(CLICK[0] / int(OUTPUT[0]) * after.width),
            round(CLICK[1] / int(OUTPUT[1]) * after.height))
    print(f'scale {scale}: canvas {canvas}, menu {menu}, changed pixels {box}, '
          f'pointer {want}, output {after.size}, mode {mode["width"]}x{mode["height"]}')
    if canvas[0] > menu[0] + SLACK or canvas[1] > menu[1] + SLACK:
        raise AssertionError(f'FAIL: at scale {scale} the popup canvas {canvas} is '
                             f'larger than the menu {menu}')
    if canvas[0] < menu[0] or canvas[1] < menu[1]:
        raise AssertionError(f'FAIL: at scale {scale} the popup canvas {canvas} cuts '
                             f'off the menu {menu}')
    if not (-SHADOW_MAX <= box[0] - want[0] <= SLACK and -SHADOW_MAX <= box[1] - want[1] <= SLACK):
        raise AssertionError(f'FAIL: at scale {scale} the menu starts at {box[:2]}, '
                             f'and the pointer is at {want}')
    close_menu(debug)
    return menu


def main():
    require('sway', 'swaymsg', 'grim')
    with HeadlessSway() as sway:
        # Disable cursor blink so frame advances reflect scale changes rather than blink redraws.
        config = [*TERM_CONFIG, 'cursor-blink = false']
        terminal, debug, pointer = start_terminal(sway, config=config)
        output = output_info(sway)['name']
        shot = sway.work / 'popup.png'

        open_menu(pointer, debug, click=CLICK)
        initial_menu = popup_menu_size(debug)
        sway.swaymsg('output', output, 'scale', SCALE)
        def rescaled():
            if terminal.poll() is not None or popups(debug) != 1:
                return True
            return (math.isclose(float(output_info(sway).get('scale', 0)), float(SCALE))
                    and popup_menu_size(debug) not in (None, initial_menu))
        wait_for(rescaled, 5)
        if terminal.poll() is not None:
            raise AssertionError('FAIL: the terminal exited on the scale change')
        if popups(debug) != 1:
            raise RuntimeError('the popup closed on the scale change')
        changed, content = popup_canvas(debug, shot)

        close_menu(debug)
        open_menu(pointer, debug, click=CLICK)
        direct, _ = popup_canvas(debug, shot)

        print(f'canvas after the scale change {changed}, opened at the scale {direct}, '
              f'menu {content}')
        if changed != direct:
            raise AssertionError(f'FAIL: the popup canvas is {changed} after the scale '
                                 f'change, and {direct} when opened at that scale')
        if changed[0] < content[0] or changed[1] < content[1]:
            raise AssertionError(f'FAIL: the popup canvas {changed} cuts off the menu {content}')
        print('PASS: the popup canvas follows the output scale')

        close_menu(debug)
        prev_menu = content
        for scale in SCALES:
            prev_menu = check_scale(sway, pointer, debug, output, scale, shot, prev_menu)
        print('PASS: the popup opens at the pointer, with the size of the menu')


if __name__ == '__main__':
    main()

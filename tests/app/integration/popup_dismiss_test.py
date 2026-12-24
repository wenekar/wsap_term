from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'helpers'))
from headless_sway import HeadlessSway, debug_ask, require, wait_for
from theme_menu import TERM_CONFIG, open_menu


def menu_open(path):
    reply = debug_ask(path, 'tree -p 0 --depth 1')
    return bool(reply and reply.get('ok'))


def main():
    require('sway')
    with HeadlessSway() as sway:
        pointer = sway.device('pointer', '1000', '1000')
        # Map the first terminal before launching the second so Sway places it on the left half
        # (click 200, 500) and the second terminal on the right half (click 800, 500).
        terminal, debug = sway.open_debug(TERM_CONFIG, name='debug')
        debug_ask(debug, 'frame')
        debug_ask(debug, 'frame')
        _, other_debug = sway.open_debug(TERM_CONFIG, name='other')
        for sock in (debug, other_debug):
            debug_ask(sock, 'frame')
            debug_ask(sock, 'frame')

        open_menu(pointer, debug, click=(200, 500))

        pointer.send('800 500', 'press', 'release')
        wait_for(lambda: terminal.poll() is not None or not menu_open(debug), 3)
        debug_ask(debug, 'frame')
        if terminal.poll() is not None:
            raise AssertionError('FAIL: the terminal exited when the compositor '
                                 'dismissed its menu')
        if debug_ask(debug, 'windows') is None:
            raise AssertionError('FAIL: the terminal stopped answering after the '
                                 'compositor dismissed its menu')
        if not wait_for(lambda: not menu_open(debug), 3):
            raise AssertionError('FAIL: the dismissed menu is still open')
        print('PASS: the dismissed menu closed and its window stayed')


if __name__ == '__main__':
    main()

"""Check that a native menu popup takes keyboard rows and closes cleanly.

A key that activates a popup row can close the menu from inside the popup's
own dispatch. The dispatch still reads the popup surface after its busy
section, so the popup storage must stay alive until the window reaps it. The
terminal must stay alive, and the menu must close, for each case:

  - a mnemonic opens the Themes submenu, then Escape closes a level while a
    theme preview restyles the window;
  - a mnemonic activates a row that opens another window.
"""
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'helpers'))
from headless_sway import HeadlessSway, debug_ask, require, wait_for, window_state
from theme_menu import open_menu, start_terminal


def popups(path):
    return (window_state(path) or {}).get('menu_popups')


def expect_closed(terminal, debug, name):
    if not wait_for(lambda: popups(debug) == 0, 5):
        raise AssertionError(f'FAIL: the menu stayed open after {name}')
    if terminal.poll() is not None:
        raise AssertionError(f'FAIL: the terminal died with status '
                             f'{terminal.poll()} after {name}')
    now = window_state(debug)
    if now is None:
        raise AssertionError(f'FAIL: the terminal stopped answering after {name}')
    if now['menu_open'] or now['menu_levels']:
        raise AssertionError(f'FAIL: the menu stayed open after {name}: {now}')


def press(debug, chord):
    reply = debug_ask(debug, f'key {chord}')
    if not reply or not reply.get('ok'):
        raise RuntimeError(f'the terminal rejected the key {chord}')


def main():
    require('sway')
    with HeadlessSway() as sway:
        terminal, debug, pointer = start_terminal(sway)

        # A mnemonic opens the Themes submenu. A row then previews a theme,
        # which restyles the window, and Escape closes the level.
        open_menu(pointer, debug)
        press(debug, 't')
        if not wait_for(lambda: popups(debug) == 2, 5):
            raise RuntimeError('the t mnemonic did not open the submenu popup')
        debug_ask(debug, 'frame -p 1')
        press(debug, 'down')
        debug_ask(debug, 'frame -p 1')
        press(debug, 'escape')
        if not wait_for(lambda: popups(debug) <= 1, 5):
            raise AssertionError('FAIL: Escape kept the submenu popup')
        press(debug, 'escape')
        expect_closed(terminal, debug, 'the theme preview and Escape')
        print('ok: keyboard rows and Escape close a previewed submenu')

        # A mnemonic activates a row that opens another window.
        open_menu(pointer, debug)
        press(debug, 's')
        if not wait_for(lambda: popups(debug) == 0, 5):
            raise AssertionError('FAIL: a mnemonic left the menu open')
        debug_ask(debug, 'frame')
        if terminal.poll() is not None:
            raise AssertionError(f'FAIL: the terminal died with status '
                                 f'{terminal.poll()} after a mnemonic row')
        print('ok: a mnemonic row closes the menu and the terminal stays')

    print('PASS: keyboard rows close the menu and the terminal stays')


if __name__ == '__main__':
    main()

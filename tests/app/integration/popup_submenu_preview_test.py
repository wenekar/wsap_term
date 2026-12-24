"""Check that a theme preview does not crash the terminal. Runs a private
headless Sway with a virtual pointer. The test opens the context menu and
its Themes submenu, highlights a theme, and moves the pointer back to the
first level. The preview ends then. The terminal must stay alive, and the
submenu popup must close."""
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'helpers'))
from headless_sway import HeadlessSway, debug_ask, require, wait_for, window_state
from theme_menu import open_submenu, preview_theme, row_center, start_terminal


def main():
    require('sway')
    with HeadlessSway() as sway:
        terminal, debug, pointer = start_terminal(sway)
        open_submenu(pointer, debug)
        select_all = row_center(debug, 'Select All')
        preview_theme(debug)

        pointer.send(f'{select_all[0]} {select_all[1]}')
        wait_for(lambda: terminal.poll() is not None
                 or (window_state(debug) or {}).get('menu_popups') == 1, 2)
        debug_ask(debug, 'frame')
        if terminal.poll() is not None:
            raise AssertionError(f'FAIL: the terminal died with status {terminal.poll()} '
                                 'when the theme preview ended')
        now = window_state(debug)
        if now is None:
            raise AssertionError('FAIL: the terminal stopped answering after the preview')
        if (now['menu_levels'], now['menu_popups']) != (1, 1):
            raise AssertionError('FAIL: the submenu did not close: '
                                 f'{now["menu_levels"]} levels, {now["menu_popups"]} popups')
        print('PASS: the preview ended, the submenu closed, and the terminal stayed')


if __name__ == '__main__':
    main()

"""Check that a menu closes cleanly when the pointer presses a popup's shadow
during a theme preview. The preview restyles the menu, and the restyle lays
out the menu again. That layout can close popups while the pressed popup
still dispatches the press. The test presses the shadow of each level in
turn. Each press runs in its own private headless Sway. The terminal must
stay alive, and the menu must close."""
from pathlib import Path
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'helpers'))
from headless_sway import HeadlessSway, require
from theme_menu import ask, open_submenu, preview_theme, start_terminal, state

# A point in the shadow margin of a popup. The menu lists start further in.
SHADOW = (3, 3)
# Popup levels of the debug socket, 0-based. Level 0 is the context menu.
# Level 1 is the Themes submenu.
LEVELS = {'context menu': 0, 'Themes submenu': 1}

def submenu_background(path):
    reply = ask(path, 'widget -p 1 /0/0')
    if not reply or not reply.get('ok'):
        return None
    return reply['result']['style']['background']

def press_shadow(name, level):
    with HeadlessSway() as sway:
        terminal, debug, pointer = start_terminal(sway)
        open_submenu(pointer, debug)

        before = submenu_background(debug)
        preview_theme(debug)
        if before is None or submenu_background(debug) == before:
            raise RuntimeError('the theme preview did not restyle the submenu')

        ask(debug, f'click {SHADOW[0]} {SHADOW[1]} left -p {level}')
        time.sleep(0.5)
        if terminal.poll() is not None:
            raise AssertionError(f'FAIL: the terminal died with status {terminal.poll()} '
                                 f'when the {name} shadow was pressed during the preview')
        now = state(debug)
        if now is None:
            raise AssertionError(f'FAIL: the terminal stopped answering after the {name} '
                                 'shadow was pressed during the preview')
        if (now['menu_open'], now['menu_levels'], now['menu_popups']) != (False, 0, 0):
            raise AssertionError('FAIL: the menu did not close after the '
                                 f'{name} shadow was pressed: {now["menu_levels"]} levels, '
                                 f'{now["menu_popups"]} popups')

def main():
    require('sway')
    for name, level in LEVELS.items():
        press_shadow(name, level)
    print('PASS: the menu closed and the terminal stayed for each popup shadow')

if __name__ == '__main__':
    main()

"""Open and preview context menus of a terminal in headless Sway with a pointer."""

from headless_sway import debug_ask, wait_for, window_state

# The pointer extent equals the output size of headless Sway.
OUTPUT = ('1280', '720')
# Output pixels of the right click that opens the menu.
CLICK = (202, 327)
TERM_CONFIG = ['command = /bin/cat', 'width = 800', 'height = 600']


def row_center(path, label, *, click=CLICK):
    """Return the output pixel at the center of a context menu label."""
    menu = debug_ask(path, 'widget -p 0 /0/0')['result']
    rects = [text['rect'] for text in menu['text'] if text['text'] == label]
    if len(rects) != 1:
        raise RuntimeError(f'the context menu has {len(rects)} rows named {label}')
    # The menu list opens with its corner at the click, inside a wider popup.
    x, y, width, height = rects[0]
    return (click[0] + x - menu['bounds'][0] + width // 2,
            click[1] + y - menu['bounds'][1] + height // 2)


def start_terminal(sway, *, output=OUTPUT, config=TERM_CONFIG, name='debug', pointer=None):
    """Start a terminal, wait until Sway maps its window, and return process, socket, and pointer."""
    if pointer is None:
        pointer = sway.device('pointer', *output)
    terminal, debug = sway.open_debug(config, name=name)
    # Two frame replies ensure Sway has received and mapped the first committed buffer.
    debug_ask(debug, 'frame')
    debug_ask(debug, 'frame')
    return terminal, debug, pointer


def open_menu(pointer, debug, *, click=CLICK):
    """Right-click at click and wait until the context menu popup draws its first frame."""
    pointer.send(f'{click[0]} {click[1]}', 'rpress', 'rrelease')
    if not wait_for(lambda: (window_state(debug) or {}).get('menu_popups') == 1, 5):
        raise RuntimeError('a right click did not open a menu popup')
    debug_ask(debug, 'frame -p 0')


def open_submenu(pointer, debug, *, click=CLICK):
    """Open the context menu, and then the Themes submenu with a hover."""
    open_menu(pointer, debug, click=click)
    x, y = row_center(debug, 'Themes', click=click)
    # The popup might not have pointer focus yet. Move again until the hover delay opens the submenu.
    for step in range(10):
        pointer.send(f'{x + step % 2} {y}')
        if wait_for(lambda: (window_state(debug) or {}).get('menu_popups') == 2, 1):
            debug_ask(debug, 'frame -p 1')
            return
    raise RuntimeError('hovering Themes did not open a submenu popup')


def submenu_background(path):
    """Return the resolved background style of the open submenu list, or None."""
    reply = debug_ask(path, 'widget -p 1 /0/0')
    if not reply or not reply.get('ok'):
        return None
    return reply['result']['style']['background']


def preview_theme(debug):
    """Highlight a theme in the open submenu and wait for the preview restyle."""
    before = submenu_background(debug)
    for _ in range(2):
        debug_ask(debug, 'key down')
        debug_ask(debug, 'frame -p 1')
    if before is not None:
        wait_for(lambda: submenu_background(debug) != before, 1)

"""Open the Themes submenu of a terminal in headless Sway with a pointer."""
import json
import socket
import time

from headless_sway import wait_for

# The pointer extent equals the output size of headless Sway.
OUTPUT = ('1280', '720')
# Output pixels of the right click that opens the menu.
CLICK = (202, 327)


def ask(path, line):
    """Return the inspector reply to line, or None if the terminal does not answer."""
    try:
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as s:
            s.settimeout(3)
            s.connect(str(path))
            s.sendall(line.encode() + b'\n')
            reply = s.makefile('rb').readline()
    except OSError:
        return None
    return json.loads(reply) if reply else None


def state(path):
    """Return the state of the first window, or None if the terminal does not answer."""
    reply = ask(path, 'windows')
    return reply['result'][0] if reply and reply.get('ok') else None


def row_center(path, label):
    """Return the output pixel at the center of a context menu label."""
    menu = ask(path, 'widget -p 0 /0/0')['result']
    rects = [text['rect'] for text in menu['text'] if text['text'] == label]
    if len(rects) != 1:
        raise RuntimeError(f'the context menu has {len(rects)} rows named {label}')
    # The menu list opens with its corner at the click, inside a wider popup.
    x, y, width, height = rects[0]
    return (CLICK[0] + x - menu['bounds'][0] + width // 2,
            CLICK[1] + y - menu['bounds'][1] + height // 2)


def start_terminal(sway):
    """Start a terminal and return its process, inspector socket, and pointer."""
    pointer = sway.device('pointer', *OUTPUT)
    debug = sway.work / 'debug.sock'
    config = ['command = /bin/cat', 'width = 800', 'height = 600']
    terminal = sway.terminal(config, '--debug-socket', str(debug))
    if not wait_for(lambda: state(debug) is not None, 10):
        raise RuntimeError('the terminal never answered on its debug socket')
    time.sleep(0.5)
    return terminal, debug, pointer


def open_submenu(pointer, debug):
    """Open the context menu, and then the Themes submenu with a hover."""
    pointer.send(f'{CLICK[0]} {CLICK[1]}', 'rpress', 'rrelease')
    if not wait_for(lambda: (state(debug) or {}).get('menu_popups') == 1, 5):
        raise RuntimeError('a right click opened no menu popup')
    x, y = row_center(debug, 'Themes')
    # The popup may not have the pointer focus yet. Move again until the
    # hover delay opens the submenu.
    for step in range(10):
        pointer.send(f'{x + step % 2} {y}')
        if wait_for(lambda: (state(debug) or {}).get('menu_popups') == 2, 1):
            return
    raise RuntimeError('hovering Themes opened no submenu popup')


def preview_theme(debug):
    """Highlight a theme in the open submenu, which previews it."""
    for _ in range(2):
        ask(debug, 'key down')
        time.sleep(0.2)

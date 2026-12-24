import json
from pathlib import Path
import socket
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'helpers'))
from headless_sway import HeadlessSway, require

PNG_SIGNATURE = b'\x89PNG\r\n\x1a\n'


def half_closed(path, line):
    """Send one command, close the write side, and read until the server closes."""
    with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as s:
        s.settimeout(5)
        s.connect(str(path))
        s.sendall(line.encode() + b'\n')
        s.shutdown(socket.SHUT_WR)
        return s.makefile('rb').read()


def main():
    require('sway')
    with HeadlessSway() as sway:
        _, debug = sway.open_debug(
            ['command = /bin/cat', 'width = 800', 'height = 600', 'cursor-blink = false'])

        shot = sway.work / 'half-closed.png'
        raw = half_closed(debug, f'screenshot {shot}')
        if raw.count(b'\n') != 1 or not raw.endswith(b'\n'):
            raise AssertionError(f'FAIL: the half-closed screenshot must get one reply '
                                 f'line, got {raw[:120]!r}')
        reply = json.loads(raw)
        if not reply.get('ok') or reply['result']['path'] != str(shot):
            raise AssertionError(f'FAIL: the half-closed screenshot reply is {reply}')
        if not shot.read_bytes().startswith(PNG_SIGNATURE):
            raise AssertionError('FAIL: the half-closed screenshot is not a PNG file')
        print('PASS: a client that ends its writes still gets the screenshot reply')


if __name__ == '__main__':
    main()

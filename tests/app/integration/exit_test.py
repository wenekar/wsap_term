from pathlib import Path
import signal
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'helpers'))
from headless_sway import HeadlessSway, debug_ask, require


def check(terminal, how):
    try:
        out, _ = terminal.communicate(timeout=5)
    except subprocess.TimeoutExpired:
        raise AssertionError(f'FAIL: the terminal still runs 5 s after {how}')
    if terminal.returncode != 0:
        raise AssertionError(f'FAIL: the terminal exited with {terminal.returncode} '
                             f'after {how}')
    if out:
        raise AssertionError(f'FAIL: the terminal wrote {out[:120]!r} to stdout after '
                             f'{how}; with stats off it must write nothing')


def main():
    require('sway')
    with HeadlessSway() as sway:
        config = ['command = /bin/cat', 'width = 800', 'height = 600']
        for case, how in (('close', 'its last tab closed'), ('term', 'SIGTERM')):
            terminal, debug = sway.open_debug(config, name=case, stdout=subprocess.PIPE)
            if case == 'close':
                debug_ask(debug, 'shortcut close_tab')
            else:
                terminal.send_signal(signal.SIGTERM)
            check(terminal, how)
        print('PASS: the terminal exits with status 0 and a clean stdout')


if __name__ == '__main__':
    main()

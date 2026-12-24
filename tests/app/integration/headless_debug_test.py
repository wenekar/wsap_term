"""Verify tab creation and screenshot capture through the headless inspector."""

import json
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

COMMANDS = 'frame\nwindows\nshortcut new_tab\nframe\nwindows\nscreenshot tabs.png\n'
PNG_SIGNATURE = b'\x89PNG\r\n\x1a\n'


def main(runner, binary, compositor):
    """Run the smoke test in the build directory, or skip when the compositor is unavailable."""
    if not shutil.which(compositor):
        print(f'SKIP: {compositor} is not installed')
        return 77

    with tempfile.TemporaryDirectory(prefix='hd-', dir=Path.cwd()) as work:
        out = Path(work) / 'probe'
        result = subprocess.run(
            [sys.executable, runner, '--out-dir', str(out), '--bin', binary,
             '--compositor', compositor, '--', '--renderer', 'cpu', '--command', '/bin/cat'],
            input=COMMANDS, text=True, stdout=subprocess.PIPE,
        )
        try:
            result.check_returncode()
            replies = [json.loads(line) for line in result.stdout.splitlines()]
            before, after = replies[1], replies[4]
            if len(before) != 1 or len(after) != 1 or (before[0]['tabs'], after[0]['tabs']) != (1, 2):
                raise AssertionError(f'expected one window with one tab, then two tabs: {before!r}, {after!r}')
            with (out / 'tabs.png').open('rb') as screenshot:
                if screenshot.read(len(PNG_SIGNATURE)) != PNG_SIGNATURE:
                    raise AssertionError('invalid PNG signature')
        except Exception:
            for name in (f'{compositor}.log', 'app.err', 'debug.log'):
                log = out / name
                if log.is_file():
                    print(f'--- {name} ---\n{log.read_text(errors="replace")}', file=sys.stderr)
            raise
    print(f'Opened a second tab and captured a PNG on headless {compositor}')
    return 0


if __name__ == '__main__':
    sys.exit(main(*sys.argv[1:]))

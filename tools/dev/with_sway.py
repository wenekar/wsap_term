#!/usr/bin/env python3
"""Run a command in a private headless Sway session."""

import argparse
from contextlib import ExitStack
from pathlib import Path
import shutil
import signal
import subprocess
import sys
import tempfile

from headless_wayland import headless_env, stop_process, sway_command, wait_for_socket, wlroots_env

REPO = Path(__file__).resolve().parents[2]


def main(argv):
    """Launch Sway, run the command with its sockets, and return the command's status."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--config', type=Path, help='Sway configuration file (default: empty)')
    parser.add_argument('--runtime-base', type=Path, default=REPO / 'build',
                        help='parent of the private runtime directory (default: build/ in this checkout)')
    parser.add_argument('command', nargs=argparse.REMAINDER)
    args = parser.parse_args(argv)
    command = args.command[1:] if args.command[:1] == ['--'] else args.command
    if not command:
        parser.error('pass a command after --')
    if not shutil.which('sway'):
        print('SKIP: sway is not installed', file=sys.stderr)
        return 77

    base = args.runtime_base.resolve()
    base.mkdir(parents=True, exist_ok=True)
    with ExitStack() as stack:
        runtime = Path(stack.enter_context(tempfile.TemporaryDirectory(prefix='sw-', dir=base)))
        env = headless_env(runtime)
        log = stack.enter_context((runtime / 'sway.log').open('w+'))
        sway = subprocess.Popen(sway_command(args.config.resolve()) if args.config else sway_command(),
                                env=wlroots_env(env), stdin=subprocess.DEVNULL,
                                stdout=log, stderr=subprocess.STDOUT)
        stack.callback(stop_process, sway)
        try:
            display = wait_for_socket(sway, runtime)
            ipc = wait_for_socket(sway, runtime, 'sway-ipc.*.sock')
            env.update(WAYLAND_DISPLAY=display.name, SWAYSOCK=str(ipc), TMPDIR=str(runtime))
            child = subprocess.Popen(command, env=env)
            stack.callback(stop_process, child)
            status = child.wait()
        except (OSError, RuntimeError):
            log.seek(0)
            sys.stderr.write(log.read())
            raise
        if status:
            log.seek(0)
            sys.stderr.write(log.read())
        return 128 - status if status < 0 else status


def terminate(signum, _frame):
    """Unwind the private session on SIGTERM."""
    raise SystemExit(128 + signum)


if __name__ == '__main__':
    signal.signal(signal.SIGTERM, terminate)
    try:
        sys.exit(main(sys.argv[1:]))
    except (OSError, RuntimeError) as exc:
        sys.exit(f'with_sway.py: {exc}')
    except KeyboardInterrupt:
        sys.exit(130)

import json
import os
from pathlib import Path
import select
import shutil
import socket
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'tools/dev'))
from headless_wayland import headless_env, stop_process, sway_command, wait_for_socket, wlroots_env


def wait_for(predicate, timeout):
    """Poll predicate until it returns a truthy value or timeout seconds elapse."""
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if predicate():
            return True
        time.sleep(0.02)
    return predicate()


def require(*tools):
    """Exit with Meson skip status 77 when any required executable is missing."""
    missing = [tool for tool in tools if not shutil.which(tool)]
    if missing:
        print('SKIP: needs ' + ', '.join(missing))
        raise SystemExit(77)


def debug_ask(path, line, *, timeout=3):
    """Send one inspector command over path and return the decoded reply or None."""
    try:
        with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as s:
            s.settimeout(timeout)
            s.connect(str(path))
            s.sendall(line.encode() + b'\n')
            reply = s.makefile('rb').readline()
    except OSError:
        return None
    if not reply:
        return None
    try:
        return json.loads(reply)
    except ValueError:
        return None


def window_state(path, *, timeout=3):
    """Return the first window summary from the inspector socket, or None."""
    reply = debug_ask(path, 'windows', timeout=timeout)
    if reply and reply.get('ok') and reply.get('result'):
        return reply['result'][0]
    return None


def wait_for_debug(path, timeout=10):
    """Wait until the inspector socket reports at least one window."""
    if not wait_for(lambda: window_state(path) is not None, timeout):
        raise RuntimeError('the terminal never answered on its debug socket')


class Device:

    def __init__(self, args, env, log, processes):
        self.process = subprocess.Popen(args, env=env, stdin=subprocess.PIPE,
                                        stdout=subprocess.PIPE, stderr=log, text=True)
        processes.append(self.process)
        self.expect_ok()

    def expect_ok(self, timeout=5):
        ready, _, _ = select.select([self.process.stdout], [], [], timeout)
        line = self.process.stdout.readline() if ready else ''
        if line.strip() != 'ok':
            raise RuntimeError(f'{self.process.args[0]} failed: {line!r}')

    def send(self, *commands):
        for command in commands:
            self.process.stdin.write(command + '\n')
            self.process.stdin.flush()
            self.expect_ok()


class HeadlessSway:

    def __init__(self, *, config=None, renderer='pixman'):
        self.config = config
        self.renderer = renderer
        self.sway = None
        self._ipc = None

    def __enter__(self):
        self.directory, self.log, self.processes = None, None, []
        try:
            return self._start()
        except BaseException:
            self.__exit__(*sys.exc_info())
            raise

    def _start(self):
        self.directory = tempfile.TemporaryDirectory(prefix='wsap-sway-')
        self.work = Path(self.directory.name)
        self.env = headless_env(self.work)
        self.env['WSAP_CONFIG'] = 'NONE'
        self.env.pop('LD_PRELOAD', None)
        self.log = (self.work / 'test.log').open('w+')
        if callable(self.config):
            conf = self.work / 'sway.conf'
            conf.write_text(self.config(self.work))
            cmd = sway_command(conf)
        elif self.config is not None:
            cmd = sway_command(self.config)
        else:
            cmd = sway_command()
        self.sway = self.spawn(cmd, env=wlroots_env(self.env, self.renderer))
        self.env['WAYLAND_DISPLAY'] = wait_for_socket(self.sway, self.work).name
        return self

    def __exit__(self, kind, value, trace):
        for process in reversed(self.processes):
            stop_process(process)
        if self.log:
            if kind is not None:
                self.log.flush()
                self.log.seek(0)
                sys.stderr.write(self.log.read())
            self.log.close()
        if self.directory:
            self.directory.cleanup()
        return False

    @property
    def ipc(self):
        if self._ipc is None:
            self._ipc = wait_for_socket(self.sway, self.work, 'sway-ipc.*.sock')
        return self._ipc

    def swaymsg(self, *args, check=True, stdout=subprocess.PIPE, timeout=10, **kwargs):
        """Run swaymsg against this Sway instance's IPC socket and return stdout."""
        return subprocess.run(['swaymsg', '-s', str(self.ipc), *args], env=self.env,
                              check=check, stdout=stdout, timeout=timeout, **kwargs).stdout

    def spawn(self, args, **kwargs):
        kwargs.setdefault('env', self.env)
        kwargs.setdefault('stdout', self.log)
        kwargs.setdefault('stderr', self.log)
        process = subprocess.Popen(args, **kwargs)
        self.processes.append(process)
        return process

    def device(self, name, *args):
        path = os.environ.get(f'V{name.upper()}', str(ROOT / f'build/tests/virtual-{name}'))
        return Device([path, *args], self.env, self.log, self.processes)

    def terminal(self, config, *args, **kwargs):
        # Unique config names avoid overwriting a file a previously launched process has not read yet.
        path = self.work / f'term-{len(self.processes)}.conf'
        path.write_text(''.join(f'{line}\n' for line in config))
        binary = os.environ.get('BIN', str(ROOT / 'build/bin/wsap_term'))
        return self.spawn([binary, '--config', str(path), *args], **kwargs)

    def open_debug(self, config, *args, name='debug', timeout=10, **kwargs):
        """Start a terminal with an inspector socket and wait until it reports a window."""
        debug = self.work / f'{name}.sock'
        terminal = self.terminal(config, '--debug-socket', str(debug), *args, **kwargs)
        wait_for_debug(debug, timeout)
        return terminal, debug

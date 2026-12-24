import os
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / 'helpers'))
from headless_sway import ROOT, headless_env, require, stop_process, wait_for, wait_for_debug


def main():
    require('weston', 'Xwayland')
    processes = []
    with tempfile.TemporaryDirectory(prefix='wsap-x11-') as directory:
        work = Path(directory)
        log = (work / 'test.log').open('w+')
        env = dict(headless_env(work), WAYLAND_DISPLAY='wsap-test', WSAP_CONFIG='NONE')
        env.pop('LD_PRELOAD', None)
        try:
            weston = subprocess.Popen(['weston', '--backend=headless', '--socket=wsap-test',
                                       '--idle-time=0', '--no-config'],
                                      env=env, stdout=log, stderr=log)
            processes.append(weston)
            if not wait_for(lambda: (work / 'wsap-test').is_socket(), 10):
                raise RuntimeError('headless Weston failed')
            display = work / 'display'
            with display.open('w') as fd:
                xwayland = subprocess.Popen(['Xwayland', '-displayfd', str(fd.fileno()),
                                             '-shm', '-noreset', '-nolisten', 'tcp'],
                                            env=env, pass_fds=(fd.fileno(),),
                                            stdout=log, stderr=log)
            processes.append(xwayland)
            if not wait_for(lambda: display.read_text().strip(), 10):
                raise RuntimeError('Xwayland failed')

            x11 = dict(env, DISPLAY=':' + display.read_text().strip(),
                       XDG_SESSION_TYPE='x11')
            x11.pop('WAYLAND_DISPLAY')
            config = work / 'term.conf'
            config.write_text('command = /bin/cat\nwidth = 800\nheight = 600\n')
            debug = work / 'debug.sock'
            binary = os.environ.get('BIN', str(ROOT / 'build/bin/wsap_term'))
            terminal = subprocess.Popen([binary, '--config', str(config),
                                         '--debug-socket', str(debug)],
                                        env=x11, stdout=log, stderr=log)
            processes.append(terminal)
            wait_for_debug(debug)

            xwayland.kill()
            xwayland.wait()
            if not wait_for(lambda: terminal.poll() is not None, 5):
                raise AssertionError('FAIL: the terminal still runs 5 s after its X '
                                     'server died')
            print(f'PASS: the terminal exited with status {terminal.returncode} after '
                  'its X server died')
        except BaseException:
            log.flush()
            log.seek(0)
            sys.stderr.write(log.read())
            raise
        finally:
            for process in reversed(processes):
                stop_process(process)
            log.close()


if __name__ == '__main__':
    main()


import errno
import os
from pathlib import Path
import pty
import re
import shlex
import shutil
import subprocess
import sys
import tempfile

def drain(fd):
    os.set_blocking(fd, False)
    data = bytearray()
    while True:
        try:
            part = os.read(fd, 4096)
        except OSError as exc:
            if exc.errno in (errno.EAGAIN, errno.EIO):
                break
            raise
        if not part:
            break
        data.extend(part)
    return bytes(data)

tty_out = b"OUT:tty\nERR:tty\n"
isatty_out = b"ISATTY:1\n"
library, helper = map(os.path.abspath, sys.argv[1:])
fish = shutil.which("fish")
with tempfile.TemporaryDirectory(prefix="fastpty-test-") as directory:
    root = Path(directory)
    links = {}
    for name in ("sudo", "doas", "agy", "bwrap", "codex", "ordinary"):
        links[name] = root / name
        links[name].symlink_to(helper)
    real_sudo_dir = root / "realbin"
    real_sudo_dir.mkdir()
    real_sudo = real_sudo_dir / "sudo"
    shutil.copy(helper, real_sudo)

    # (scenario, target, mode, out_kind, err_kind, expected)
    cases = [
        *((name, links[name], "exec", "fast", "fast", (tty_out, b"", b"", b""))
          for name in ("sudo", "doas", "agy", "bwrap", "codex")),
        ("stdout-file", links["sudo"], "exec", "file", "fast",
         (b"ERR:tty\n", b"", b"", b"OUT:file\n")),
        ("stderr-file", links["sudo"], "exec", "fast", "file",
         (b"OUT:tty\n", b"", b"", b"ERR:file\n")),
        ("pipeline", links["sudo"], "exec", "pipe", "fast",
         (b"ERR:tty\n", b"", b"OUT:pipe\n", b"")),
        ("ordinary", links["ordinary"], "exec", "fast", "fast",
         (b"", b"OUT:pipe\nERR:pipe\n", b"", b"")),
        ("failed", root / "missing" / "sudo", "fail", "fast", "fast",
         (b"", b"OUT:restored\nERR:restored\n", b"", b"")),
        *((mode, links["sudo"], mode, "fast", "fast", (tty_out, b"", b"", b""))
          for mode in ("spawn", "spawnp", "vp", "v", "l", "le", "lp")),
        ("fexec", real_sudo, "fexec", "fast", "fast", (tty_out, b"", b"", b"")),
        *((mode, links["ordinary"], mode, "fast", "fast", (b"", isatty_out, b"", b""))
          for mode in ("vp-isatty", "v-isatty", "l-isatty", "le-isatty",
                       "lp-isatty", "fexec-isatty", "spawn-isatty", "spawnp-isatty")),
        ("v-isatty-stderr", links["ordinary"], "v-isatty-stderr", "file", "fast",
         (b"", isatty_out, b"", b"")),
        ("vp-env", links["ordinary"], "vp-env", "fast", "fast",
         (b"", f"PRELOAD:{library}\n".encode(), b"", b"")),
        ("termios", None, "probe-termios", "fast", "fast", None),
        ("other-termios", None, "probe-other-termios", "fast", "fast",
         (b"", b"OTHER:ok\n", b"", b"")),
        ("dup", None, "probe-dup", "fast", "fast", (b"", b"DUP:ok\n", b"", b"")),
        ("reuse", None, "probe-reuse", "fast", "fast", (b"", b"REUSE:ok\n", b"", b"")),
        ("ttyname", None, "probe-ttyname", "fast", "fast", None),
        ("tc", None, "probe-tc", "fast", "fast",
         (b"", b"PGRP:ok\nDRAIN:0\nFLOW:0\nFLUSH:0\n", b"", b"")),
    ]
    if fish:
        cases.append(("fish", None, None, "fast", "fast",
                      (tty_out, b"OUT:pipe\nERR:pipe\n", b"", b"")))

    for scenario, target, mode, out_kind, err_kind, expected in cases:
        master, slave = pty.openpty()
        fast_read, fast_write = os.pipe()
        user_read, user_write = os.pipe()
        try:
            with tempfile.TemporaryFile() as redirected:
                streams = {"fast": fast_write, "pipe": user_write, "file": redirected}
                env = dict(os.environ, LD_PRELOAD=library,
                           WSAP_PIPE_ID="%d:%d" % (os.fstat(fast_write).st_dev,
                                                   os.fstat(fast_write).st_ino),
                           WSAP_PTY_PATH=os.ttyname(slave))
                if scenario in ("spawnp", "spawnp-isatty", "lp", "lp-isatty"):
                    env["PATH"] = f"{directory}:{env.get('PATH', '')}"
                    target = Path(target).name
                if scenario == "fish":
                    env["fish_use_posix_spawn"] = "0"
                    command = [fish, "--no-config", "-c",
                               f"{shlex.quote(str(links['sudo']))} probe; {shlex.quote(helper)} probe"]
                elif target is None:
                    command = [helper, mode]
                else:
                    command = [helper, mode, str(target)]
                subprocess.run(command, env=env, stdin=slave,
                               stdout=streams[out_kind], stderr=streams[err_kind],
                               check=True, timeout=5)
                terminal = drain(master).replace(b"\r\n", b"\n")
                fast = drain(fast_read)
                pipeline = drain(user_read)
                redirected.seek(0)
                file_output = redirected.read()
                if scenario == "termios":
                    match = re.fullmatch(rb"OFLAG:(\d+):(\d+):(\d+)\n", fast)
                    assert match, fast
                    expected = (b"", match.group(0), b"", b"")
                elif scenario == "ttyname":
                    expected = (b"", f"TTYNAME:{os.ttyname(slave)}\n".encode(), b"", b"")
                actual = terminal, fast, pipeline, file_output
                assert actual == expected, (scenario, actual, expected)
        finally:
            for fd in (master, slave, fast_read, fast_write, user_read, user_write):
                os.close(fd)
print("PASS: privilege-command PTY fallback, redirection, pipeline, exec routing/propagation, failed-exec, termios pass-through, ttyname, and tc* tests")

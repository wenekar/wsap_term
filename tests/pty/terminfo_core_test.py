#!/usr/bin/env python3
"""Checks compiled terminfo entries against wsap_vtcore replies and constraints.

usage:
  terminfo_core_test.py TIC INFOCMP TERMINFO_SRC CORE_REPLY ENTRY [ENTRY ...]
"""

from __future__ import annotations

import curses
import os
import re
import struct
import subprocess
import sys
import tempfile

# Programs query these names directly: Neovim (Ms, Tc, setrgbf, setrgbb),
# fish (indn), tmux (Hls, Se, Setulc, Smulx, Ss, Su, Sync), and Vim (colors, kf*).
REQUIRED = {
    "Hls",
    "Ms",
    "Se",
    "Setulc",
    "Smulx",
    "Ss",
    "Su",
    "Sync",
    "Tc",
    "colors",
    "indn",
    "setrgbb",
    "setrgbf",
} | {f"kf{i}" for i in range(49, 64)}

# XTGETTCAP names that are absent from the indexed terminfo entry on purpose.
# Setting RGB in an indexed entry changes the argument format of setaf and setab.
REPORTS_ONLY = {"TN", "name", "Co", "RGB"}

EXPECTED_HLS = b"\x1b]8;%?%p1%l%tid=%p1%s%;;%p2%s\x1b\\"
EXPECTED_SWD = b"\x1b]7;"


def decrqm(mode: int) -> bytes:
    return b"\x1b[?%d$p" % mode


def decrqss(setting: bytes) -> bytes:
    return b"\x1bP$q" + setting + b"\x1b\\"


SGR, SHAPE, MARGINS = decrqss(b"m"), decrqss(b" q"), decrqss(b"s")
RED, BACKGROUND = b"\x1b]4;1;?\x1b\\", b"\x1b]11;?\x1b\\"
SET_RED, SET_BACKGROUND = b"\x1b]4;1;#010203\x07", b"\x1b]11;#040506\x07"

# Each tuple holds: prefix bytes, capability calls, query bytes, and either the
# exact expected reply (when starting with a reply prefix) or bytes that produce
# the same state in a fresh terminal core.
EFFECTS = [
    (b"", [("cup", 4, 9)], b"\x1b[6n", b"\x1b[5;10R"),
    (b"", [("Sync", 1)], decrqm(2026), b"\x1b[?2026;1$y"),
    (b"", [("Sync", 1), ("Sync", 2)], decrqm(2026), b"\x1b[?2026;2$y"),
    (b"", [("Setulc", 0x010203)], SGR, b"\x1bP1$r0;58:2:1:2:3m\x1b\\"),
    (b"", [("Setulc1", 200)], SGR, b"\x1bP1$r0;58:5:200m\x1b\\"),
    (b"", [("Smulx", 3)], SGR, b"\x1bP1$r0;4:3m\x1b\\"),
    (b"", [("Smol",)], SGR, b"\x1bP1$r0;53m\x1b\\"),
    (b"", [("Smol",), ("Rmol",)], SGR, b""),
    (
        b"",
        [("Ss", 4), ("civis",), ("cnorm",)],
        SHAPE + decrqm(25),
        b"\x1bP1$r4 q\x1b\\\x1b[?25;1$y",
    ),
    (b"", [("civis",), ("cnorm",)], SHAPE, b"\x1bP1$r1 q\x1b\\"),
    (b"", [("smglr", 4, 9)], MARGINS, b"\x1bP1$r5;10s\x1b\\"),
    (b"", [("smglp", 4)], MARGINS, b"\x1bP1$r5;80s\x1b\\"),
    (b"", [("smgrp", 9)], MARGINS, b"\x1bP1$r1;10s\x1b\\"),
    (
        b"",
        [("smglr", 4, 9), ("mgc",)],
        MARGINS + decrqm(69),
        b"\x1bP1$r1;80s\x1b\\\x1b[?69;2$y",
    ),
    (b"", [("initc", 1, 1000, 0, 0)], RED, b"\x1b]4;1;rgb:ffff/0000/0000\x1b\\"),
    (SET_RED + SET_BACKGROUND, [("oc",)], RED + BACKGROUND, SET_BACKGROUND),
    (SET_RED + SET_BACKGROUND, [("rs1",)], RED + BACKGROUND, b""),
]


def capability_names(infocmp: str, entry: str, env: dict[str, str] | None = None) -> set[str]:
    """Returns declared capability names for entry, or an empty set if absent."""
    dump = subprocess.run(
        [infocmp, "-x", "-1", entry],
        capture_output=True,
        text=True,
        env=env,
    )
    if dump.returncode != 0:
        return set()
    return set(re.findall(r"^\t([^=#,@]+)", dump.stdout, re.M))


def entry_value(name: str) -> bytes | None:
    """Returns the expected XTGETTCAP value for a capability, or None if absent."""
    if curses.tigetflag(name) > 0:
        return b""
    num = curses.tigetnum(name)
    if num >= 0:
        return b"%d" % num
    return curses.tigetstr(name)


def check_entry(infocmp: str, program: str, entry: str) -> int:
    """Validates one compiled terminfo entry in an isolated process."""
    dump = subprocess.run([infocmp, "-x", "-1", entry], capture_output=True, text=True)
    if dump.returncode != 0:
        print(f"FAIL {entry}: entry missing from compiled terminfo database", file=sys.stderr)
        return 1

    devnull = os.open(os.devnull, os.O_WRONLY)
    try:
        curses.setupterm(entry, devnull)
    finally:
        os.close(devnull)

    failures: list[str] = []

    worker = subprocess.Popen(
        [program, "--batch"],
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
    )
    assert worker.stdin is not None and worker.stdout is not None

    def read_exact(n: int) -> bytes:
        chunks = bytearray()
        while len(chunks) < n:
            part = worker.stdout.read(n - len(chunks))
            if not part:
                raise EOFError("core-reply batch worker exited early")
            chunks.extend(part)
        return bytes(chunks)

    def core(data: bytes) -> bytes:
        worker.stdin.write(struct.pack("<I", len(data)))
        worker.stdin.write(data)
        worker.stdin.flush()
        (reply_len,) = struct.unpack("<I", read_exact(4))
        return read_exact(reply_len) if reply_len else b""

    def compare(what: str, got: bytes, want: bytes | None) -> None:
        if got != want:
            failures.append(f"{entry}: {what}: core returned {got!r}, expected {want!r}")

    try:
        # Older tcell releases (micro 2.0, lf 28) fail when TERM is an alias rather
        # than the primary name of the terminfo entry.
        header = next(
            (line for line in dump.stdout.splitlines() if line and not line.startswith("#")),
            "",
        )
        primary = header.split("|")[0]
        if primary != entry:
            failures.append(f"{entry}: primary name is {primary!r}, expected {entry!r}")

        declared = set(re.findall(r"^\t([^=#,@]+)", dump.stdout, re.M))

        # ncurses 6.0 and earlier (including macOS system ncurses) only read 16-bit
        # numeric capabilities.
        for name in sorted(declared):
            val = curses.tigetnum(name)
            if val > 32767:
                failures.append(f"{entry}: {name}={val} exceeds 16-bit limit (32767)")

        # Vim interprets Cs as its undercurl start sequence, breaking curly underlines.
        for forbidden in ("Cs", "Cr"):
            if forbidden in declared or curses.tigetstr(forbidden) is not None:
                failures.append(f"{entry}: {forbidden} must be absent")

        # wsap_vtcore does not implement an attached printer.
        if (
            curses.tigetstr("mc5")
            or curses.tigetstr("mc0")
            or curses.tigetstr("mc4")
            or curses.tigetflag("mc5i") > 0
        ):
            failures.append(f"{entry}: printer capabilities (mc0/mc4/mc5/mc5i) must be absent")

        if curses.tigetflag("ccc") <= 0:
            failures.append(f"{entry}: missing boolean capability ccc")

        hls = curses.tigetstr("Hls")
        if hls != EXPECTED_HLS:
            failures.append(f"{entry}: Hls is {hls!r}, expected {EXPECTED_HLS!r}")

        swd = curses.tigetstr("Swd")
        if swd != EXPECTED_SWD:
            failures.append(f"{entry}: Swd is {swd!r}, expected {EXPECTED_SWD!r}")

        system_env = {"PATH": os.environ.get("PATH", "/usr/bin:/bin")}
        system_caps = capability_names(infocmp, "xterm-256color", system_env)
        for name in sorted(declared | REQUIRED | system_caps):
            key = name.encode().hex().encode()
            reply = core(b"\x1bP+q" + key + b"\x1b\\")
            want = entry_value(name) if name in declared else None
            if reply == b"\x1bP0+r" + key + b"\x1b\\":
                if name in REQUIRED or (name in declared and re.match(r"k(?!m$)", name)):
                    failures.append(
                        f"{entry}: XTGETTCAP {name}: core does not report capability (entry={want!r})"
                    )
            elif name not in REPORTS_ONLY:
                if want is None:
                    failures.append(
                        f"{entry}: XTGETTCAP {name}: core reported {reply!r}, but entry omits {name}"
                    )
                else:
                    value = b"" if not want else b"=" + want.hex().encode()
                    compare(f"XTGETTCAP {name}", reply, b"\x1bP1+r" + key + value + b"\x1b\\")

        for before, calls, query, want in EFFECTS:
            what = ", ".join(f"{c[0]}{c[1:] if len(c) > 1 else ''}" for c in calls)
            strings = [curses.tigetstr(c[0]) for c in calls]
            if any(s is None for s in strings):
                missing = [c[0] for c, s in zip(calls, strings) if s is None]
                failures.append(f"{entry}: {what}: entry omits {', '.join(missing)}")
                continue
            sent = b"".join(curses.tparm(s, *c[1:]) for s, c in zip(strings, calls))
            got = core(before + sent + query)
            expected = (
                want
                if want.startswith((b"\x1bP", b"\x1b[", b"\x1b]4;1;rgb"))
                else core(want + query)
            )
            compare(what, got, expected)
    finally:
        worker.stdin.close()
        worker.stdout.close()
        rc = worker.wait()
        if rc != 0:
            failures.append(f"{entry}: core-reply batch worker exited with {rc}")

    if failures:
        print("\n".join(failures), file=sys.stderr)
        return 1
    return 0


def main(argv: list[str]) -> int:
    if len(argv) == 5 and argv[1] == "--check-entry":
        return check_entry(argv[2], argv[3], argv[4])

    if len(argv) < 6:
        print(
            f"usage: {argv[0]} TIC INFOCMP TERMINFO_SRC CORE_REPLY ENTRY [ENTRY ...]",
            file=sys.stderr,
        )
        return 2

    tic, infocmp, terminfo_src, core_reply = argv[1:5]
    entries = argv[5:]

    # Keep the compiled terminfo out of /tmp and isolated from ~/.terminfo.
    scratch_base = os.environ.get("TMPDIR") or os.path.dirname(os.path.abspath(core_reply))
    failed = 0
    with tempfile.TemporaryDirectory(prefix="wsap-ti-core-", dir=scratch_base) as ti_dir:
        subprocess.run([tic, "-x", "-o", ti_dir, terminfo_src], check=True)
        # Python's curses.setupterm ignores subsequent calls in the same process,
        # so each entry runs in a fresh isolated child process.
        child_env = {
            "TERMINFO": ti_dir,
            "TERMINFO_DIRS": ti_dir,
            "HOME": ti_dir,
            "PATH": os.environ.get("PATH", "/usr/bin:/bin"),
        }
        for entry in entries:
            res = subprocess.run(
                [sys.executable, os.path.abspath(__file__), "--check-entry", infocmp, core_reply, entry],
                env=child_env,
            )
            if res.returncode != 0:
                failed += 1

    if failed:
        return 1
    print(f"PASS: terminfo core checks passed for {', '.join(entries)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))

#!/usr/bin/env python3
"""Compares every key capability in wsap_term.terminfo with wsap_vtcore after smkx."""

import os
import re
import subprocess
import sys
import tempfile

SHIFT, ALT, CTRL = 1, 2, 4
# Capabilities starting with "k" that represent mouse or focus reports, not keys.
NON_KEY_CAPS = {"kmous", "kxIN", "kxOUT"}


def unescape_cap(value: str) -> bytes:
    """Decodes terminfo string escapes into raw bytes."""
    value = value.replace("\\E", "\x1b").replace("\\s", " ").replace("\\,", ",")
    value = re.sub(r"\\([0-7]{3})", lambda m: chr(int(m.group(1), 8)), value)
    value = re.sub(
        r"\^(.)",
        lambda m: chr(127 if m.group(1) == "?" else ord(m.group(1)) & 31),
        value,
    )
    return value.encode("latin1")


def format_bytes(data: bytes) -> str:
    if not data:
        return "(none)"
    return "".join(
        "\\x1b" if b == 0x1B else chr(b) if 0x20 <= b < 0x7F else f"\\x{b:02x}"
        for b in data
    )


def build_key_model() -> dict[str, tuple[str, int]]:
    want = {
        "kcuu1": ("UP", 0),
        "kcud1": ("DOWN", 0),
        "kcub1": ("LEFT", 0),
        "kcuf1": ("RIGHT", 0),
        "khome": ("HOME", 0),
        "kend": ("END", 0),
        "kich1": ("INSERT", 0),
        "kdch1": ("DELETE", 0),
        "kpp": ("PAGE_UP", 0),
        "knp": ("PAGE_DOWN", 0),
        "kbs": ("BACKSPACE", 0),
        "kcbt": ("TAB", SHIFT),
        "kent": ("KP_ENTER", 0),
        "kind": ("DOWN", SHIFT),
        "kri": ("UP", SHIFT),
        "kUP": ("UP", SHIFT),
        "kDN": ("DOWN", SHIFT),
        "kLFT": ("LEFT", SHIFT),
        "kRIT": ("RIGHT", SHIFT),
        "kHOM": ("HOME", SHIFT),
        "kEND": ("END", SHIFT),
        "kIC": ("INSERT", SHIFT),
        "kDC": ("DELETE", SHIFT),
        "kPRV": ("PAGE_UP", SHIFT),
        "kNXT": ("PAGE_DOWN", SHIFT),
    }
    for cap_prefix, key_name in (
        ("UP", "UP"),
        ("DN", "DOWN"),
        ("LFT", "LEFT"),
        ("RIT", "RIGHT"),
        ("HOM", "HOME"),
        ("END", "END"),
        ("IC", "INSERT"),
        ("DC", "DELETE"),
        ("PRV", "PAGE_UP"),
        ("NXT", "PAGE_DOWN"),
    ):
        for param in range(3, 9):
            want[f"k{cap_prefix}{param}"] = (key_name, param - 1)
    mod_blocks = [0, SHIFT, CTRL, CTRL | SHIFT, ALT, ALT | SHIFT]
    for i in range(1, 64):
        f_num = (i - 1) % 12 + 1
        block = (i - 1) // 12
        want[f"kf{i}"] = (f"F{f_num}", mod_blocks[block])
    return want


def main() -> int:
    if len(sys.argv) != 5:
        print(
            f"usage: {sys.argv[0]} TIC INFOCMP TERMINFO_SRC HELPER",
            file=sys.stderr,
        )
        return 2

    tic, infocmp, terminfo_src, helper = sys.argv[1:]
    entries = ("xterm-wsap-256color", "wsap_term-256color")
    model = build_key_model()
    failed = 0
    total_checks = 0

    # Keep the compiled entry out of /tmp and isolated from ~/.terminfo.
    scratch_base = os.environ.get("TMPDIR") or os.path.dirname(os.path.abspath(helper))
    with tempfile.TemporaryDirectory(prefix="wsap-ti-", dir=scratch_base) as ti_dir:
        subprocess.run([tic, "-x", "-o", ti_dir, terminfo_src], check=True)
        env = {
            "TERMINFO": ti_dir,
            "TERMINFO_DIRS": ti_dir,
            "HOME": ti_dir,
            "PATH": os.environ.get("PATH", "/usr/bin:/bin"),
        }
        for entry in entries:
            proc = subprocess.run(
                [infocmp, "-1", "-x", entry],
                env=env,
                capture_output=True,
                text=True,
            )
            if proc.returncode != 0:
                print(f"FAIL: {entry}: entry missing from compiled terminfo database", file=sys.stderr)
                failed += 1
                continue

            caps = dict(m.groups() for m in re.finditer(r"^\t(\w+)=(.*),$", proc.stdout, re.M))
            if "smkx" not in caps:
                print(f"FAIL: {entry}: terminfo entry omits smkx", file=sys.stderr)
                failed += 1
                continue

            unknown = []
            checks = []
            for cap, raw in sorted(caps.items()):
                if not cap.startswith("k") or cap in NON_KEY_CAPS:
                    continue
                if cap not in model:
                    unknown.append((cap, raw))
                    continue
                key_name, mods = model[cap]
                checks.append((cap, key_name, mods, unescape_cap(raw)))

            smkx_hex = unescape_cap(caps["smkx"]).hex()
            commands = [f"FEED {smkx_hex}"] + [
                f"KEY {key_name} {mods}" for _, key_name, mods, _ in checks
            ]
            res = subprocess.run(
                [helper],
                input="\n".join(commands) + "\n",
                capture_output=True,
                text=True,
                check=True,
            )
            lines = res.stdout.splitlines()
            if len(lines) != len(checks):
                print(
                    f"FAIL: {entry}: helper returned {len(lines)} lines for {len(checks)} keys",
                    file=sys.stderr,
                )
                failed += 1
                continue

            for cap, raw in unknown:
                print(f"FAIL: {entry}: unmapped key capability {cap}={raw}", file=sys.stderr)
                failed += 1
            for (cap, key_name, mods, want), got_hex in zip(checks, lines):
                got = bytes.fromhex(got_hex)
                if got != want:
                    print(
                        f"FAIL: {entry}: {cap} ({key_name} mods={mods}): terminfo={format_bytes(want)} encoder={format_bytes(got)}",
                        file=sys.stderr,
                    )
                    failed += 1
            total_checks += len(checks)

    if failed:
        return 1
    print(f"PASS: {total_checks} terminfo key capabilities match wsap_vtcore across {', '.join(entries)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

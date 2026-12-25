"""Checks Linux package staging and terminfo stale-entry cleanup."""

from __future__ import annotations

import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools" / "deploy"))

from common import stage_linux_payload


def _scratch_base() -> str:
    return os.environ.get("TMPDIR") or os.getcwd()


def test_stage_linux_payload(failures: list[str]) -> None:
    with tempfile.TemporaryDirectory(prefix="wsap-deploy-", dir=_scratch_base()) as tmp:
        repo = Path(tmp) / "repo"
        build = Path(tmp) / "build"
        binary = build / "bin" / "wsap_term"
        binary.parent.mkdir(parents=True)
        binary.write_text("#!/bin/sh\n")
        binary.chmod(0o755)
        fonts = repo / "assets" / "fonts"
        fonts.mkdir(parents=True)
        (repo / "LICENSE").write_text("license\n")
        (fonts / "FiraCodeNerdFontMono-Regular.ttf").write_bytes(b"font")
        (fonts / "LICENSE").write_text("OFL\n")
        themes = repo / "assets" / "themes"
        themes.mkdir()
        (themes / "sample.css").write_text("")
        (themes / "sample.theme").write_text("{}\n")
        terminfo = repo / "assets" / "terminfo"
        terminfo.mkdir()
        (terminfo / "wsap_term.terminfo").write_text("source\n")
        # The stub stands in for tic, which a package build machine might omit.
        (terminfo / "install-terminfo.sh").write_text(
            'mkdir -p "$WSAP_TERMINFO_DEST" && : > "$WSAP_TERMINFO_DEST/compiled"\n'
        )
        shell = repo / "assets" / "shell"
        (shell / "zsh").mkdir(parents=True)
        (shell / "wsap-ssh").write_text("#!/bin/sh\n")
        (shell / "wsap-ssh.sh").write_text("function ssh { command wsap-ssh \"$@\"; }\n")
        (shell / "wsap-ssh.fish").write_text("function ssh; command wsap-ssh $argv; end\n")
        (shell / "bashrc").write_text(". \"${BASH_SOURCE%/*}/wsap-ssh.sh\"\n")
        (shell / "zsh" / ".zshenv").write_text("# zsh autoload\n")
        third_party = repo / "LICENSES"
        third_party.mkdir(parents=True)
        (third_party / "NOTICE.md").write_text("notices\n")
        (third_party / "accesskit-c-MIT.txt").write_text("MIT\n")

        stage = Path(tmp) / "stage"
        old = os.environ.get("MESON_BUILD_ROOT")
        os.environ["MESON_BUILD_ROOT"] = str(build)
        try:
            stage_linux_payload(repo, stage)
        finally:
            if old is None:
                del os.environ["MESON_BUILD_ROOT"]
            else:
                os.environ["MESON_BUILD_ROOT"] = old

        expected_files = (
            "share/wsap_term/fonts/FiraCodeNerdFontMono-Regular.ttf",
            "share/wsap_term/fonts/LICENSE",
            "share/wsap_term/themes/sample.css",
            "share/wsap_term/themes/sample.theme",
            "bin/install-terminfo.sh",
            "share/terminfo/compiled",
            "share/wsap_term/terminfo/compiled",
            "share/wsap_term/terminfo/wsap_term.terminfo",
            "share/wsap_term/shell/wsap-ssh.sh",
            "share/wsap_term/shell/wsap-ssh.fish",
            "share/wsap_term/shell/bashrc",
            "share/wsap_term/shell/zsh/.zshenv",
            "share/licenses/wsap_term/LICENSE",
            "share/licenses/wsap_term/NOTICE.md",
            "share/licenses/wsap_term/accesskit-c-MIT.txt",
        )
        for rel in expected_files:
            if not (stage / rel).is_file():
                failures.append(f"stage_linux_payload: staged payload omits {rel}")


def test_install_terminfo_stale_cleanup(failures: list[str]) -> None:
    installer = ROOT / "assets" / "terminfo" / "install-terminfo.sh"
    src = ROOT / "assets" / "terminfo" / "wsap_term.terminfo"

    script_text = installer.read_text()
    if "/etc/terminfo" not in script_text:
        failures.append("install-terminfo.sh: default stale directory list omits /etc/terminfo")

    with tempfile.TemporaryDirectory(prefix="wsap-install-ti-", dir=_scratch_base()) as tmp:
        base = Path(tmp)
        dest = base / "dest"
        stale_letter = base / "stale_letter"
        stale_hashed = base / "stale_hashed"

        stale_copies = [
            stale_letter / "w" / "wsap_term-256color",
            stale_letter / "x" / "xterm-wsap",
            stale_letter / "x" / "xterm-wsap-256color",
            stale_hashed / "77" / "wsap_term-256color",
            stale_hashed / "78" / "xterm-wsap",
            stale_hashed / "78" / "xterm-wsap-256color",
        ]
        unrelated_copies = [
            stale_letter / "x" / "xterm-256color",
            stale_hashed / "78" / "xterm-256color",
        ]
        for path in stale_copies + unrelated_copies:
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text("stale\n")

        env = dict(os.environ)
        env["WSAP_TERMINFO_SRC"] = str(src)
        env["WSAP_TERMINFO_DEST"] = str(dest)
        env["WSAP_TERMINFO_STALE"] = f"{stale_letter} {stale_hashed}"
        if shutil.which("tic") is None:
            stub_bin = base / "bin"
            stub_bin.mkdir()
            stub_tic = stub_bin / "tic"
            stub_tic.write_text("#!/bin/sh\nexit 0\n")
            stub_tic.chmod(0o755)
            env["PATH"] = f"{stub_bin}:{env.get('PATH', '/usr/bin:/bin')}"

        res = subprocess.run(
            ["sh", str(installer)],
            env=env,
            capture_output=True,
            text=True,
        )
        if res.returncode != 0:
            failures.append(
                f"install-terminfo.sh: exited with {res.returncode}: {res.stderr.strip()}"
            )
            return

        for path in stale_copies:
            if path.exists():
                failures.append(
                    f"install-terminfo.sh: stale entry remained at {path.relative_to(base)}"
                )
        for path in unrelated_copies:
            if not path.exists():
                failures.append(
                    f"install-terminfo.sh: removed unrelated entry {path.relative_to(base)}"
                )

        # Reinstalling into an existing destination must not trigger tic warnings
        # (ncurses 5.7 fails to overwrite older aliases; ncurses 6.x warns on
        # same-second writes) and must preserve unrelated entries in dest.
        dest_unrelated = dest / "x" / "xterm-256color"
        dest_unrelated.parent.mkdir(parents=True, exist_ok=True)
        dest_unrelated.write_text("keep\n")
        for existing in dest.glob("*/*"):
            if existing != dest_unrelated:
                os.utime(existing, (1577836800, 1577836800))
        res2 = subprocess.run(
            ["sh", str(installer)],
            env=env,
            capture_output=True,
            text=True,
        )
        if res2.returncode != 0:
            failures.append(
                f"install-terminfo.sh (reinstall): exited with {res2.returncode}: {res2.stderr.strip()}"
            )
        elif res2.stderr.strip():
            failures.append(
                f"install-terminfo.sh (reinstall): unexpected stderr: {res2.stderr.strip()}"
            )
        if not dest_unrelated.exists():
            failures.append("install-terminfo.sh (reinstall): removed unrelated entry in dest")


def main() -> int:
    failures: list[str] = []
    test_stage_linux_payload(failures)
    test_install_terminfo_stale_cleanup(failures)
    if failures:
        print("\n".join(failures), file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

"""The Linux package payload holds the fonts, themes, terminfo files, and license texts."""

from __future__ import annotations

import os
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools" / "deploy"))

from common import stage_linux_payload


def main() -> None:
    with tempfile.TemporaryDirectory() as tmp:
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
        # The stub stands in for tic, which a build machine can lack.
        (terminfo / "install-terminfo.sh").write_text(
            'mkdir -p "$WSAP_TERMINFO_DEST" && : > "$WSAP_TERMINFO_DEST/compiled"\n')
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

        staged = stage / "share" / "wsap_term" / "fonts"
        assert (staged / "FiraCodeNerdFontMono-Regular.ttf").is_file(), \
            "the payload has no bundled font"
        assert (staged / "LICENSE").is_file(), "the payload has no font licence"
        for name in ("sample.css", "sample.theme"):
            assert (stage / "share" / "wsap_term" / "themes" / name).is_file(), \
                f"the payload has no {name}"
        for name in ("bin/install-terminfo.sh", "share/terminfo/compiled",
                     "share/wsap_term/terminfo/wsap_term.terminfo"):
            assert (stage / name).is_file(), f"the payload has no {name}"
        licenses = stage / "share" / "licenses" / "wsap_term"
        for name in ("LICENSE", "NOTICE.md", "accesskit-c-MIT.txt"):
            assert (licenses / name).is_file(), f"the payload has no {name}"


if __name__ == "__main__":
    main()

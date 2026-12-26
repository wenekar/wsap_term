"""The installer moves old theme copies away and keeps the themes of the user."""

from __future__ import annotations

import os
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools" / "install"))

import main as installer


def main() -> None:
    with tempfile.TemporaryDirectory(
        prefix="wsap-install-themes-",
        dir=os.environ.get("TMPDIR") or os.getcwd(),
    ) as tmp:
        home = Path(tmp)
        # A set uid makes the context use `home` and ignore XDG_CONFIG_HOME.
        ctx = installer.InstallContext(root=home, destdir="", prefix=home,
                                       install_root=home, uid=-1, gid=-1, home=home)
        themes = ctx.themes_dir()
        backup = themes.with_name("themes.old")
        assert installer.retire_seeded_themes(ctx) == 0
        assert not themes.parent.exists(), "the installer created the config directory"

        # The current themes were also copied, so they stand in for an old copy.
        shipped = (ROOT / "assets" / "themes" / "breeze-dark.css").read_bytes()
        themes.mkdir(parents=True)
        (themes / "breeze-dark.css").write_bytes(shipped)
        (themes / "breeze-dark-term.conf").write_text("palette\n")
        (themes / "gtk3-dark.css").write_bytes(shipped + b"/* edited */\n")
        (themes / "gtk3-dark-term.conf").write_text("palette\n")
        assert installer.retire_seeded_themes(ctx) == 0
        kept = sorted(f.name for f in themes.iterdir())
        assert kept == ["gtk3-dark-term.conf", "gtk3-dark.css"], kept
        moved = sorted(f.name for f in backup.iterdir())
        assert moved == ["breeze-dark-term.conf", "breeze-dark.css"], moved

        # A second backup must not replace the first.
        (themes / "breeze-dark.css").write_bytes(shipped)
        assert installer.retire_seeded_themes(ctx) == 0
        assert (themes.with_name("themes.old.2") / "breeze-dark.css").is_file()
        assert (backup / "breeze-dark-term.conf").is_file()

        # A directory that the installer cannot write must not stop the install.
        (themes / "breeze-dark.css").write_bytes(shipped)
        for locked in (themes, themes.parent):
            locked.chmod(0o555)
            try:
                assert installer.retire_seeded_themes(ctx) == 0
            finally:
                locked.chmod(0o755)
            if os.geteuid() != 0:
                assert (themes / "breeze-dark.css").is_file()
                assert not themes.with_name("themes.old.3").exists()


if __name__ == "__main__":
    main()

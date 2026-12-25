#!/usr/bin/env python3

import argparse
import contextlib
import hashlib
import os
import shutil
import subprocess
import sys
from dataclasses import dataclass, field
from pathlib import Path

from macos_signing import sign_bundle

try:
    import pwd
except ImportError:
    pwd = None

@dataclass(frozen=True)
class InstallContext:

    root: Path
    destdir: str
    prefix: Path
    install_root: Path
    uid: int | None = None
    gid: int | None = None
    home: Path = field(default_factory=Path.home)

    @classmethod
    def detect(cls) -> "InstallContext":
        meson_root = os.environ.get("MESON_SOURCE_ROOT")
        root = (
            Path(meson_root).resolve()
            if meson_root
            else Path(__file__).resolve().parents[2]
        )
        destdir = os.environ.get("DESTDIR", "")
        prefix = Path(os.environ.get("MESON_INSTALL_PREFIX", "/usr/local"))
        meson_install_root = os.environ.get("MESON_INSTALL_DESTDIR_PREFIX")
        if meson_install_root:
            install_root = Path(meson_install_root)
        elif destdir:
            install_root = Path(destdir + str(prefix))
        else:
            install_root = prefix

        uid, gid, home = None, None, Path.home()
        sudo_user = os.environ.get("SUDO_USER")
        if sudo_user and pwd:
            with contextlib.suppress(KeyError):
                ent = pwd.getpwnam(sudo_user)
                uid, gid, home = ent.pw_uid, ent.pw_gid, Path(ent.pw_dir)

        return cls(
            root=root,
            destdir=destdir,
            prefix=prefix,
            install_root=install_root,
            uid=uid,
            gid=gid,
            home=home,
        )

    def install_path(self, path: Path) -> Path:
        try:
            relative = path.relative_to(self.prefix)
        except ValueError:
            if self.destdir:
                return Path(self.destdir + str(path))
            return path
        return self.install_root / relative

    def chown_tree(self, path: Path) -> None:
        if (
            self.uid is None
            or self.gid is None
            or not hasattr(os, "chown")
            or not path.exists()
        ):
            return
        targets = [path, *path.rglob("*")] if path.is_dir() else [path]
        for item in targets:
            with contextlib.suppress(OSError):
                os.chown(item, self.uid, self.gid)

    def themes_dir(self) -> Path:
        if self.uid is not None:
            return self.home / ".config" / "wsap_term" / "themes"
        xdg = os.environ.get("XDG_CONFIG_HOME")
        if xdg:
            return Path(xdg) / "wsap_term" / "themes"
        return self.home / ".config" / "wsap_term" / "themes"

def _compile_terminfo(ctx: InstallContext, source: Path, dest: Path) -> bool:
    script = ctx.root / "assets" / "terminfo" / "install-terminfo.sh"
    env = dict(
        os.environ,
        WSAP_TERMINFO_SRC=str(source),
        WSAP_TERMINFO_DEST=str(dest),
        WSAP_TERMINFO_STALE="",
    )
    try:
        subprocess.check_call(["sh", str(script)], env=env)
    except (subprocess.CalledProcessError, OSError) as e:
        sys.stderr.write(f"Failed to compile terminfo into {dest}: {e}\n")
        return False
    return True

def install_terminfo(
    ctx: InstallContext,
    source: Path | None = None,
    *,
    datadir: Path = Path("share"),
    bindir: Path = Path("bin"),
) -> int:
    source = source or ctx.root / "assets" / "terminfo" / "wsap_term.terminfo"
    if not source.is_file():
        sys.stderr.write(f"Terminfo file not found: {source}\n")
        return 1

    if not shutil.which("tic"):
        sys.stderr.write("tic not found; skipping terminfo installation\n")
        return 0

    data_root = datadir if datadir.is_absolute() else ctx.prefix / datadir
    # wsap_term exports the private directory as TERMINFO. sudo and other
    # programs that drop the environment search the shared directory.
    for directory in (data_root / "wsap_term" / "terminfo", data_root / "terminfo"):
        if not _compile_terminfo(ctx, source, ctx.install_path(directory)):
            return 0

    if ctx.destdir or _is_root():
        return 0
    # The macOS system volume is read-only, so /usr/share/terminfo is Linux only.
    installer = ctx.prefix / bindir / "install-terminfo.sh"
    if sys.platform == "darwin" or not installer.is_file():
        return 0
    sys.stdout.write(
        "To also use wsap_term terminfo as root, run:\n"
        f"    sudo {installer}\n"
    )
    return 0

def _is_root() -> bool:
    return hasattr(os, "geteuid") and os.geteuid() == 0

# The start of the SHA-256 of each .css theme that an installer copied into the
# config directory. The installer no longer copies themes, so the list is final.
SEEDED_THEMES = frozenset("""
    00466275bc6b 0a4d802ee8a0 17eae1fa8960 1a8ba0d239ec 1b349a7a3431 1c4d096c6b0a
    1f40647a5925 2474e3708449 3473b92015b2 379a7736f794 39a0a71d8de2 3a6f908aa452
    3a9c6cd18eec 492431e1f154 555efee0bfd4 569a2605e7c8 5700843deed5 638a4e3c3b60
    645e56a0f858 6b9261ef8b8d 85d3d6aa1c2e 961cd65e590e 9acb39a0e19b 9ea1b9f0fdea
    9ee4ff7ec47d a0737266a10f a202417efb14 a6e84954d3f7 ad150d119973 bae05d6d44cb
    bc471ebb9c24 c16bc15877da c56539f2d276 c78431d7ce11 c7e4ed46103d c7eb640e6dba
    d3aede79b78c da024971c86d da99d07aadff e3f097ce72c9 ed531a384216 fa6fed4b4bdb
    fa97a6d21aa2 fc860093ad77
""".split())

def _is_seeded(theme: Path) -> bool:
    return hashlib.sha256(theme.read_bytes()).hexdigest()[:12] in SEEDED_THEMES

def retire_seeded_themes(ctx: InstallContext) -> int:
    """Moves the theme copies of older installers out of the config directory.

    The app reads that directory first, so an old copy hides the shipped theme.
    A theme that the user wrote or edited stays in place.
    """
    if ctx.destdir:
        return 0
    # The backup goes next to the real directory, because a rename cannot leave
    # its file system.
    themes = ctx.themes_dir().resolve()
    backup, moved = themes.with_name(f"{themes.name}.old"), 0
    # An old copy affects only the look, so a failure must not stop the install.
    try:
        seeded = [f for f in sorted(themes.glob("*.css")) if f.is_file() and _is_seeded(f)]
        if not seeded:
            return 0
        n = 1
        while backup.exists():
            n += 1
            backup = themes.with_name(f"{themes.name}.old.{n}")
        backup.mkdir()
        for css in seeded:
            css.rename(backup / css.name)
            moved += 1
            # The palette file of an old theme, which the app no longer reads.
            palette = css.with_name(f"{css.stem}-term.conf")
            if palette.is_file():
                palette.rename(backup / palette.name)
    except OSError as error:
        sys.stderr.write(f"Cannot move the old themes out of {themes}: {error}\n")
    if moved:
        ctx.chown_tree(backup)
        sys.stdout.write(f"Moved {moved} old theme copies from {themes} to {backup}\n")
    else:
        with contextlib.suppress(OSError):
            backup.rmdir()
    return 0

def sign_macos_bundle(ctx: InstallContext, app_dir: Path) -> int:
    bundle = app_dir / "wsap_term.app"
    if not bundle.is_absolute():
        bundle = ctx.prefix / bundle
    bundle = ctx.install_path(bundle)
    try:
        sign_bundle(bundle, local=not ctx.destdir)
    except (OSError, RuntimeError, subprocess.CalledProcessError) as error:
        sys.stderr.write(f"Cannot sign the installed app: {error}\n")
        return 1
    sys.stdout.write(f"Signed app bundle at {bundle}\n")
    return 0

def main() -> int:
    parser = argparse.ArgumentParser(description="Post-installation driver")
    parser.add_argument(
        "subcommand",
        nargs="?",
        default="all",
        choices=["all", "terminfo", "themes"],
    )
    parser.add_argument("--datadir", type=Path, default=Path("share"))
    parser.add_argument("--bindir", type=Path, default=Path("bin"))
    parser.add_argument("--macos-app-dir", type=Path)
    args = parser.parse_args()

    ctx = InstallContext.detect()
    if args.subcommand == "all":
        status = install_terminfo(ctx, datadir=args.datadir, bindir=args.bindir)
        status |= retire_seeded_themes(ctx)
        if args.macos_app_dir is not None:
            status |= sign_macos_bundle(ctx, args.macos_app_dir)
        return status
    if args.subcommand == "terminfo":
        return install_terminfo(ctx, datadir=args.datadir, bindir=args.bindir)
    if args.subcommand == "themes":
        return retire_seeded_themes(ctx)
    return 0

if __name__ == "__main__":
    sys.exit(main())

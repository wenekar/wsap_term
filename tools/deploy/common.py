
import contextlib
import os
import platform
import shutil
import subprocess
from dataclasses import dataclass
from pathlib import Path

# Without these tar options, a package records the user who built it as the owner
# of its files.
ROOT_OWNER = ("--owner=0", "--group=0", "--numeric-owner")


@dataclass(frozen=True)
class PackageMetadata:

    version: str
    license: str
    name: str = "wsap_term"
    pkg_name_deb: str = "wsap-term"
    release: str = "1"
    summary: str = "Lightning-fast, lightweight terminal emulator"
    description: str = (
        "Blistering quick, minimal-latency terminal emulator featuring "
        "SIMD-accelerated text rendering, fast PTY transport, and near zero latency."
    )
    url: str = "https://github.com/wenekar/wsap_term"
    maintainer: str = "wenekar"

    @property
    def arch(self) -> str:
        m = platform.machine().lower()
        if m in ("x86_64", "amd64"):
            return "x86_64"
        if m in ("aarch64", "arm64"):
            return "aarch64"
        return m

    @property
    def deb_arch(self) -> str:
        if self.arch == "x86_64":
            return "amd64"
        if self.arch == "aarch64":
            return "arm64"
        return self.arch

def get_repo_root() -> Path:
    return Path(__file__).resolve().parents[2]

def find_built_file(name: str) -> Path:
    """Returns a file of the build directory that runs the dist script."""
    build_root = os.environ.get("MESON_BUILD_ROOT")
    if not build_root:
        raise RuntimeError("MESON_BUILD_ROOT is not set. Run this tool through 'meson dist'.")
    path = Path(build_root) / name
    if not path.is_file():
        raise FileNotFoundError(
            f"{path} not found. Run 'meson compile -C {build_root} install-targets' first."
        )
    return path

def compile_terminfo(repo_root: Path, dest: Path) -> None:
    env = dict(
        os.environ,
        WSAP_TERMINFO_SRC=str(repo_root / "assets" / "terminfo" / "wsap_term.terminfo"),
        WSAP_TERMINFO_DEST=str(dest),
        WSAP_TERMINFO_STALE="",
    )
    subprocess.run(
        ["sh", str(repo_root / "assets" / "terminfo" / "install-terminfo.sh")],
        env=env,
        check=True,
        stdout=subprocess.DEVNULL,
    )

# The license texts of the third-party code and data in the binary.
THIRD_PARTY_LICENSES = Path("LICENSES")


def copy_licenses(repo_root: Path, dest: Path) -> None:
    """Copies the license of wsap_term and the third-party license texts to dest."""
    dest.mkdir(parents=True, exist_ok=True)
    shutil.copy2(repo_root / "LICENSE", dest / "LICENSE")
    source = repo_root / THIRD_PARTY_LICENSES
    if not source.is_dir():
        raise FileNotFoundError(f"Third-party licenses not found at {source}.")
    for f in sorted(source.iterdir()):
        if f.is_file():
            shutil.copy2(f, dest / f.name)


def stage_linux_payload(repo_root: Path, staging_usr: Path) -> None:
    bin_dir = staging_usr / "bin"
    share_dir = staging_usr / "share"
    bin_dir.mkdir(parents=True, exist_ok=True)
    share_dir.mkdir(parents=True, exist_ok=True)

    copy_licenses(repo_root, share_dir / "licenses" / "wsap_term")

    shutil.copy2(find_built_file("bin/wsap_term"), bin_dir / "wsap_term")

    # A build with -Dfastpty=false has no preload library.
    with contextlib.suppress(FileNotFoundError):
        shutil.copy2(find_built_file("bin/libfastpty.so"), bin_dir / "libfastpty.so")

    wsap_ssh = repo_root / "assets" / "shell" / "wsap-ssh"
    if wsap_ssh.is_file():
        dest_ssh = bin_dir / "wsap-ssh"
        shutil.copy2(wsap_ssh, dest_ssh)
        dest_ssh.chmod(0o755)

    # install-terminfo.sh compiles the terminfo source at run time.
    terminfo = repo_root / "assets" / "terminfo"
    installer = bin_dir / "install-terminfo.sh"
    shutil.copy2(terminfo / "install-terminfo.sh", installer)
    installer.chmod(0o755)
    terminfo_dest = share_dir / "wsap_term" / "terminfo"
    terminfo_dest.mkdir(parents=True, exist_ok=True)
    shutil.copy2(terminfo / "wsap_term.terminfo", terminfo_dest / "wsap_term.terminfo")

    apps_dir = share_dir / "applications"
    apps_dir.mkdir(parents=True, exist_ok=True)
    desktop_src = repo_root / "assets" / "wsap_term.desktop"
    if desktop_src.is_file():
        shutil.copy2(desktop_src, apps_dir / "wsap_term.desktop")

    icons_dir = share_dir / "icons" / "hicolor" / "scalable" / "apps"
    icons_dir.mkdir(parents=True, exist_ok=True)
    icon_src = repo_root / "assets" / "icons" / "wsap-term.svg"
    if icon_src.is_file():
        shutil.copy2(icon_src, icons_dir / "wsap-term.svg")

    themes_src = repo_root / "assets" / "themes"
    if themes_src.is_dir():
        themes_dest = share_dir / "wsap_term" / "themes"
        themes_dest.mkdir(parents=True, exist_ok=True)
        for f in themes_src.iterdir():
            if f.is_file() and f.name.endswith((".css", ".theme")):
                shutil.copy2(f, themes_dest / f.name)

    fonts_src = repo_root / "assets" / "fonts"
    if fonts_src.is_dir():
        fonts_dest = share_dir / "wsap_term" / "fonts"
        fonts_dest.mkdir(parents=True, exist_ok=True)
        for f in fonts_src.iterdir():
            if f.is_file():
                shutil.copy2(f, fonts_dest / f.name)

    shell_src = repo_root / "assets" / "shell"
    if shell_src.is_dir():
        shell_dest = share_dir / "wsap_term" / "shell"
        shell_dest.mkdir(parents=True, exist_ok=True)
        for rel in ("wsap-ssh.sh", "wsap-ssh.fish"):
            src_file = shell_src / rel
            if src_file.is_file():
                dest_file = shell_dest / rel
                dest_file.parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(src_file, dest_file)

    # wsap_term exports the private directory as TERMINFO. sudo and other
    # programs that drop the environment search the shared directory.
    compile_terminfo(repo_root, terminfo_dest)
    compile_terminfo(repo_root, share_dir / "terminfo")

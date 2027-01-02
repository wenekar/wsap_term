
import contextlib
import plistlib
import re
import shutil
import stat
import subprocess
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "install"))

from macos_signing import find_tool, sign_bundle
from common import PackageMetadata, compile_terminfo, copy_licenses, find_built_file

def _otool(option: str, path: Path) -> str:
    return subprocess.check_output([find_tool("otool"), option, str(path)], text=True)


def _install_name_tool(path: Path, *args: str) -> None:
    subprocess.check_call(
        [find_tool("install_name_tool"), *args, str(path)], stderr=subprocess.DEVNULL
    )


def _bundled_name(entry: str) -> str:
    return f"@rpath/{Path(entry).name}"


def _linked_libraries(path: Path) -> list[str]:
    """Returns the install names of the libraries outside the system that `path` loads."""
    # A universal file has one list for each architecture. Only the library
    # lines start with a tab.
    entries = dict.fromkeys(line.split(" (compatibility")[0].strip()
                            for line in _otool("-L", path).splitlines()
                            if line.startswith("\t"))
    return [e for e in entries if not e.startswith(("/System/", "/usr/lib/"))]


def _rpaths(path: Path) -> list[str]:
    return re.findall(r"cmd LC_RPATH\n.*\n\s+path (.+) \(offset", _otool("-l", path))


def _find_library(entry: str, path: Path, origin: Path) -> Path:
    """Finds the library `entry` that `path`, a copy of a file in `origin`, loads."""
    if not entry.startswith("@"):
        candidates = [Path(entry)]
    else:
        anchor, name = entry.split("/", 1)
        directories = [origin]
        if anchor == "@rpath":
            directories = [Path(r.replace("@loader_path", str(origin))) for r in _rpaths(path)]
            directories.append(origin)
        candidates = [directory / name for directory in directories]
    for candidate in candidates:
        if candidate.is_file():
            return candidate
    searched = ", ".join(map(str, candidates))
    raise RuntimeError(f"{path.name} needs {entry}, which is not at {searched}")


def _bundle_frameworks(binary: Path, origin: Path, frameworks_dir: Path) -> None:
    """Copies every library that `binary` needs, and makes the bundle load only those.

    `binary` is the copy in the bundle, and `origin` is the directory it came from.
    """
    frameworks_dir.mkdir(parents=True, exist_ok=True)
    copied: dict[str, Path] = {}
    # A file can name a library relative to itself, so keep the directory that
    # each copy came from.
    queue = [(binary, origin)]
    while queue:
        path, origin = queue.pop(0)
        for entry in _linked_libraries(path):
            name = Path(entry).name
            if name in copied:
                continue
            source = _find_library(entry, path, origin)
            dest = frameworks_dir / name
            shutil.copy2(source, dest)
            dest.chmod(dest.stat().st_mode | stat.S_IWUSR)
            copied[name] = dest
            queue.append((dest, source.parent))

    for path in [binary, *copied.values()]:
        args = [] if path == binary else ["-id", _bundled_name(path.name)]
        for entry in _linked_libraries(path):
            args += ["-change", entry, _bundled_name(entry)]
        # A leftover search path would load a library from the build machine
        # and hide a missing copy.
        for rpath in dict.fromkeys(_rpaths(path)):
            args += ["-delete_rpath", rpath]
        if path == binary:
            args += ["-add_rpath", "@executable_path/../Frameworks"]
        _install_name_tool(path, *args)


def _minimum_macos(declared: str, contents: Path) -> str:
    """Returns the newest version among `declared` and the needs of the bundled files."""
    versions = [declared]
    for path in [*(contents / "MacOS").iterdir(), *(contents / "Frameworks").iterdir()]:
        # LC_BUILD_VERSION names it minos, and the older LC_VERSION_MIN_MACOSX version.
        versions += re.findall(
            r"cmd (?:LC_BUILD_VERSION|LC_VERSION_MIN_MACOSX)\n(?:.*\n){1,2}?\s+(?:minos|version) ([\d.]+)",
            _otool("-l", path))
    return max(versions, key=lambda v: [int(part) for part in v.split(".")])


def _write_info_plist(source: Path, contents: Path) -> str:
    """Writes Info.plist with the macOS version that the bundle requires, and returns it."""
    info = plistlib.loads(source.read_bytes())
    # The libraries can come from Homebrew, which builds them for the macOS
    # version of the build machine.
    minimum = _minimum_macos(info["LSMinimumSystemVersion"], contents)
    info["LSMinimumSystemVersion"] = minimum
    (contents / "Info.plist").write_bytes(plistlib.dumps(info, sort_keys=False))
    return minimum


def build_package(
    repo_root: Path, dist_dir: Path, meta: PackageMetadata
) -> tuple[Path, str]:
    dist_dir.mkdir(parents=True, exist_ok=True)
    app_dir = dist_dir / "wsap_term.app"
    if app_dir.exists():
        shutil.rmtree(app_dir)

    contents = app_dir / "Contents"
    macos_dir = contents / "MacOS"
    resources_dir = contents / "Resources"
    macos_dir.mkdir(parents=True, exist_ok=True)
    resources_dir.mkdir(parents=True, exist_ok=True)
    copy_licenses(repo_root, resources_dir / "licenses")

    dest_bin = macos_dir / "wsap_term"
    built_bin = find_built_file("bin/wsap_term")
    shutil.copy2(built_bin, dest_bin)
    dest_bin.chmod(dest_bin.stat().st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)

    # A build with -Dfastpty=false has no preload library.
    with contextlib.suppress(FileNotFoundError):
        shutil.copy2(find_built_file("bin/libfastpty.dylib"), macos_dir / "libfastpty.dylib")

    icon = repo_root / "assets" / "icons" / "wsap-term.icns"
    if icon.is_file():
        shutil.copy2(icon, resources_dir / "AppIcon.icns")

    themes = repo_root / "assets" / "themes"
    if themes.is_dir():
        shutil.copytree(themes, resources_dir / "themes", dirs_exist_ok=True)

    fonts = repo_root / "assets" / "fonts"
    if fonts.is_dir():
        shutil.copytree(fonts, resources_dir / "fonts", dirs_exist_ok=True)

    shell = repo_root / "assets" / "shell"
    if shell.is_dir():
        shutil.copytree(shell, resources_dir / "shell", dirs_exist_ok=True)
        wsap_ssh = resources_dir / "shell" / "wsap-ssh"
        if wsap_ssh.is_file():
            wsap_ssh.chmod(wsap_ssh.stat().st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)

    compile_terminfo(repo_root, resources_dir / "terminfo")

    _bundle_frameworks(dest_bin, built_bin.parent, contents / "Frameworks")
    minimum = _write_info_plist(find_built_file("Info.plist"), contents)
    sign_bundle(app_dir)

    hdiutil = shutil.which("hdiutil")
    if hdiutil:
        dmg_path = dist_dir / f"wsap_term-{meta.version}-macos.dmg"
        if dmg_path.exists():
            dmg_path.unlink()
        subprocess.check_call(
            [
                hdiutil,
                "create",
                "-volname",
                "wsap_term",
                "-srcfolder",
                str(app_dir),
                "-ov",
                "-format",
                "UDZO",
                str(dmg_path),
            ],
            stdout=subprocess.DEVNULL,
        )
        return (
            dmg_path,
            f"Open {dmg_path.name} and drag wsap_term.app into /Applications "
            f"(needs macOS {minimum} or later)",
        )

    return app_dir, f"Drag {app_dir.name} into /Applications (needs macOS {minimum} or later)"

#!/usr/bin/env python3
"""Build a portable runtime, optional GPU check, or offline source bundle."""
import hashlib
import os
from pathlib import Path
import re
import sys
import time
from zipfile import ZIP_DEFLATED, ZIP_STORED, ZipFile, ZipInfo

ROOT = Path(__file__).resolve().parent.parent
BUILD = ROOT / "build"
DATE = time.gmtime(int(os.environ.get("SOURCE_DATE_EPOCH", "1700000000")))[:6]
MPV_SHA = re.search(r"^mpv_sha=([a-f0-9]{64})$", (ROOT / "scripts/build-windows-deps.sh").read_text(),
                    re.MULTILINE).group(1)


def files(directory):
    for path in sorted(directory.rglob("*")):
        if path.is_file() and not path.is_symlink() and path.name != ".DS_Store":
            yield path


def add(archive, dest, path, *, compressed=False):
    item = ZipInfo(dest, DATE)
    item.create_system = 3
    item.external_attr = (0o100755 if path.suffix in (".sh", ".cmd", ".exe") else 0o100644) << 16
    data = path.read_bytes()
    if path.suffix == ".exe":
        for root in {str(ROOT), ROOT.as_posix()}:
            if any(root.encode(codec) in data for codec in ("utf-8", "utf-16-le")):
                raise SystemExit(f"{path.name} contains a local build path. Rebuild the dependencies.")
    archive.writestr(item, data, compress_type=ZIP_STORED if compressed else ZIP_DEFLATED,
                     compresslevel=None if compressed else 9)


def cached(sha):
    candidates = [BUILD / "win-deps-work/dl" / sha, BUILD / "deps-work/dl" / sha]
    if sha == MPV_SHA:
        candidates.append(BUILD / "vendor/mpv.tar.gz")
    for path in candidates:
        if path.is_file() and hashlib.sha256(path.read_bytes()).hexdigest() == sha:
            return path
    raise SystemExit(f"Missing verified source {sha}. Build the Windows dependencies first.")


def source(archive):
    base = "twitch.mpv-source/"
    for name in (".gitignore", ".gitattributes", "Makefile", "build-windows.cmd", "README.md", "THIRD_PARTY.md"):
        add(archive, base + name, ROOT / name)
    for folder in ("assets", "src", "windows", "tests", "scripts", "vendor"):
        for path in files(ROOT / folder):
            add(archive, base + path.relative_to(ROOT).as_posix(), path)
    for manifest, directory in (("deps", "deps-work"), ("windows-deps", "win-deps-work")):
        for line in (ROOT / "vendor" / manifest / "sources.txt").read_text().splitlines():
            if line and not line.startswith("#"):
                sha, _ = line.split()
                add(archive, f"{base}build/{directory}/dl/{sha}", cached(sha), compressed=True)
    add(archive, base + "build/vendor/mpv.tar.gz", cached(MPV_SHA), compressed=True)


def windows(archive, check):
    base = "twitch.mpv-gpu-check/" if check else "twitch.mpv/"
    if check:
        add(archive, base + "Check hardware decoding.cmd", ROOT / "tests/windows/check-gpu.cmd")
        add(archive, base + "app-tests.exe", BUILD / "win/app-tests.exe")
        add(archive, base + "tests/fixtures/bars.mp4", ROOT / "tests/fixtures/bars.mp4")
        add(archive, base + "tests/fixtures/low.mp4", ROOT / "tests/fixtures/low.mp4")
    else:
        add(archive, base + "twitch.mpv.exe", BUILD / "win/twitch.mpv.exe")
        add(archive, base + "README.md", ROOT / "README.md")
    add(archive, base + "THIRD_PARTY.md", ROOT / "THIRD_PARTY.md")
    licenses = BUILD / "win-deps/share/licenses"
    if not (licenses / "mpv/LICENSE.LGPL").exists():
        raise SystemExit("Build the pinned dependencies first.")
    for path in files(licenses):
        add(archive, base + "licenses/" + path.relative_to(licenses).as_posix(), path)
    add(archive, base + "licenses/cjson/LICENSE", ROOT / "vendor/cjson/LICENSE")


def main():
    key = sys.argv[1] if len(sys.argv) > 1 else "player"
    suffix = {"player": "windows-x64", "check": "gpu-check-x64", "source": "source"}[key]
    path = BUILD / f"twitch.mpv-{suffix}.zip"
    stage = path.with_suffix(".tmp")
    try:
        with ZipFile(stage, "w") as archive:
            if key == "source":
                source(archive)
            else:
                windows(archive, key == "check")
        with ZipFile(stage) as archive:
            bad = archive.testzip()
            if bad or len(archive.namelist()) != len(set(archive.namelist())):
                raise RuntimeError(f"Bad or duplicate archive member {bad}")
        stage.replace(path)
    finally:
        stage.unlink(missing_ok=True)
    print(f"{path.name}  {path.stat().st_size:,} bytes  sha256 {hashlib.sha256(path.read_bytes()).hexdigest()}")


if __name__ == "__main__":
    main()

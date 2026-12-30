#!/usr/bin/env python3
"""Use the build flags and the installed MinGW headers for clangd on either host."""
import json
import os
from pathlib import Path
import shlex
import subprocess
import sys

root = Path.cwd()
entries = []


def register(paths, flags):
    for path in sorted(paths):
        extra = ["-Wno-unused-parameter"] if path.name == "vo_twitch.c" else []
        entries.append({"file": str(path.resolve()), "directory": str(root),
                        "arguments": ["clang", *flags, *extra, "-c", str(path)]})


def output(*args):
    return subprocess.check_output(args, text=True).strip()


kernel = Path(output(sys.argv[1], "-print-file-name=libkernel32.a")).resolve()
headers = kernel.parent.parent / "include"
if not (headers / "windows.h").is_file():
    raise SystemExit(f"Could not locate MinGW headers via {kernel}")

win = ["--target=x86_64-w64-windows-gnu", "-nostdlibinc", "-isystem", str(headers)]
for arg in sys.argv[2:]:
    if arg.startswith("@"):
        win.extend(shlex.split(Path(arg[1:]).read_text()))
    elif arg not in ("-MP", "-MMD"):
        win.append(arg)
register([*Path("windows").glob("*.c"), *Path("tests/windows").glob("*.c"),
          Path("src/player.c"), Path("vendor/cjson/cJSON.c")], win)

mac = Path("build/mac/compile.rsp")
if sys.platform == "darwin" and mac.exists():
    flags = ["-isysroot", output("xcrun", "--show-sdk-path"), *shlex.split(mac.read_text())]
    flags.append("-mmacosx-version-min=" + os.environ.get("MACOSX_DEPLOYMENT_TARGET", "14.0"))
    register([*Path("src").glob("*.m"), *Path("tests").glob("*.m"), Path("scripts/make-icon.m")], flags)

Path("build/compile_commands.json").write_text(json.dumps(entries, indent=2) + "\n")
print(f"Wrote {len(entries)} entries to build/compile_commands.json")

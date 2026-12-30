#!/bin/sh
# A native, single-architecture app bundle using a pinned mpv core.
set -eu
cd "$(dirname "$0")/.."
export MACOSX_DEPLOYMENT_TARGET="${MACOSX_DEPLOYMENT_TARGET:-14.0}"
export PKG_CONFIG_LIBDIR="$PWD/build/deps/lib/pkgconfig"
unset PKG_CONFIG_PATH CPATH C_INCLUDE_PATH CPLUS_INCLUDE_PATH LIBRARY_PATH \
    CFLAGS CXXFLAGS CPPFLAGS LDFLAGS PYTHONPATH
./scripts/build-deps.sh
./scripts/build-mpv.sh
bundle=build/twitch.mpv.app
app="$bundle/Contents"
rm -rf "$bundle"
mkdir -p "$app/Resources" "$app/MacOS" build/mac
cp src/Info.plist "$app/"
if [ ! -f build/twitch.icns ] || [ scripts/make-icon.m -nt build/twitch.icns ] || [ src/TWUI.m -nt build/twitch.icns ]; then
    clang -O2 -fobjc-arc -fblocks -framework Cocoa -framework QuartzCore -Isrc \
        scripts/make-icon.m src/TWUI.m -o build/mac/make-icon
    build/mac/make-icon --mac-only
    iconutil -c icns -o build/twitch.icns build/twitch.iconset
fi
cp build/twitch.icns "$app/Resources/"
cp -R build/deps/share/licenses "$app/Resources/"
mkdir -p "$app/Resources/licenses/mpv"
cp build/vendor/mpv/Copyright build/vendor/mpv/LICENSE.LGPL "$app/Resources/licenses/mpv/"
cp THIRD_PARTY.md "$app/Resources/"
libs="libavformat libavfilter libavcodec libswscale libswresample libavutil libass libplacebo libwebpdemux libwebp"
includes=$(pkg-config --cflags $libs)
libraries=$(pkg-config --static --libs $libs)
# Darwin's linker finds static members regardless of library order.
libraries=$(printf '%s\n' "$libraries -liconv -lz -lc++" |
    awk '{for (i=1; i<=NF; i++) if ($i !~ /^-l/ || !seen[$i]++) printf "%s ",$i}')
cat >build/mac/compile.rsp <<FLAGS
-std=gnu17 -O2 -Wall -Wextra -Wno-unused-parameter -fobjc-arc -fblocks
-isystem build/vendor/mpv -isystem build/mpv-static -Ibuild/vendor/mpv/include -Isrc
$includes
FLAGS
cat >build/mac/link.rsp <<FLAGS
build/mpv-static/libmpv.a $libraries
-framework CoreAudio -framework AudioToolbox -framework AudioUnit
-framework AVFoundation -framework Cocoa -framework QuartzCore -framework CoreVideo -framework CoreMedia
-framework ImageIO -framework CoreText -Wl,-dead_strip
FLAGS
exe="$app/MacOS/twitch.mpv"
clang @build/mac/compile.rsp src/player.c src/*.m @build/mac/link.rsp -o "$exe"
strip -x "$exe"
if otool -L "$exe" | tail -n +2 | grep -vE '^[[:space:]]*/(System/Library|usr/lib)/'; then
    echo "error: unexpected dynamic dependency" >&2
    exit 1
fi
codesign --force --sign - "$bundle"
codesign --verify --strict "$bundle"
echo "Built $bundle"

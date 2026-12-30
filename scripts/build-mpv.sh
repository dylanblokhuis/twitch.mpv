#!/bin/sh
# Build the pinned mpv core. Its output driver is linked in by our application.
set -eu
cd "$(dirname "$0")/.."
commit=b0841e8c4d156b8403dc1876c4cbd9011eb583f3 # v0.42.0
sha=a4a79fa6ca728762ac407734b0f93dbcbba250c3bb3bf97b77a342042be802e4
src=build/vendor/mpv
out=build/mpv-static
export MACOSX_DEPLOYMENT_TARGET="${MACOSX_DEPLOYMENT_TARGET:-14.0}"
export PKG_CONFIG_LIBDIR="$PWD/build/deps/lib/pkgconfig"
unset PKG_CONFIG_PATH CPATH C_INCLUDE_PATH CPLUS_INCLUDE_PATH LIBRARY_PATH \
    CFLAGS CXXFLAGS CPPFLAGS LDFLAGS PYTHONPATH
stamp="$(cat scripts/build-mpv.sh vendor/mpv-video-output.patch build/deps/.stamp | shasum -a 256 | cut -d' ' -f1)"
if [ -f "$out/libmpv.a" ] && [ -f "$src/video/out/vo.h" ] && [ "$(cat "$out/.stamp" 2>/dev/null)" = "$stamp" ]; then
    echo "$out is up to date"
    exit 0
fi
archive=build/vendor/mpv.tar.gz
mkdir -p build/vendor
if ! echo "$sha  $archive" | shasum -a 256 -c - >/dev/null 2>&1; then
    curl -fsSL --retry 3 "https://codeload.github.com/mpv-player/mpv/tar.gz/$commit" -o "$archive.tmp"
    echo "$sha  $archive.tmp" | shasum -a 256 -c -
    mv "$archive.tmp" "$archive"
fi
rm -rf "$src" "$out"
mkdir -p "$src"
tar -xzf "$archive" --strip-components=1 -C "$src"
patch -s -d "$src" -p1 < vendor/mpv-video-output.patch
meson setup "$out" "$src" --native-file=vendor/deps/meson.ini --buildtype=release --default-library=static \
    --wrap-mode=nofallback -Dcplayer=false -Dlibmpv=true -Dgpl=false -Dbuild-date=false \
    -Dauto_features=disabled -Dgl=disabled -Dlua=disabled -Dcoreaudio=enabled \
    -Diconv=enabled -Dzlib=enabled -Dmacos-12-features=enabled
ninja -C "$out" -j "${JOBS:-6}" libmpv.a
echo "$stamp" > "$out/.stamp"

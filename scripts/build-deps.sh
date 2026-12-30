#!/bin/sh
# Build lean static copies of the libraries mpv and the app need into build/deps.
# Use it to make a portable app that does not depend on Homebrew.
#   PKG_CONFIG_LIBDIR=build/deps/lib/pkgconfig pkg-config --libs libavformat ...
# Needs Xcode, meson, ninja, cmake and pkg-config. JOBS=n sets parallelism.
set -eu
cd "$(dirname "$0")/.."
root=$PWD
prefix=$root/build/deps
work=$root/build/deps-work
sources=$root/vendor/deps/sources.txt
jobs=${JOBS:-6}

export MACOSX_DEPLOYMENT_TARGET="${MACOSX_DEPLOYMENT_TARGET:-14.0}"
arch=$(uname -m)
stamp="$(cat "$root/scripts/build-deps.sh" "$sources" "$root/vendor/deps/meson.ini" | shasum -a 256 | cut -d' ' -f1) $arch $MACOSX_DEPLOYMENT_TARGET"
if [ "$(cat "$prefix/.stamp" 2>/dev/null)" = "$stamp" ]; then
    echo "build/deps is up to date"
    exit 0
fi

# See only our own packages and Apple's SDK, never Homebrew's.
export PKG_CONFIG_LIBDIR="$prefix/lib/pkgconfig"
unset PKG_CONFIG_PATH CPATH C_INCLUDE_PATH CPLUS_INCLUDE_PATH LIBRARY_PATH \
    CFLAGS CXXFLAGS CPPFLAGS LDFLAGS PYTHONPATH

rm -rf "$prefix" "$work/src" "$work/obj"
mkdir -p "$prefix/share/licenses" "$work/dl" "$work/src" "$work/obj"

grep -v '^#' "$sources" | while read -r sha url; do
    file=$work/dl/$sha
    if ! echo "$sha  $file" | shasum -a 256 -c - >/dev/null 2>&1; then
        echo "fetch $url"
        curl -fsSL --retry 3 --proto '=https' --proto-redir '=https' "$url" -o "$file.tmp"
        echo "$sha  $file.tmp" | shasum -a 256 -c - >/dev/null
        mv "$file.tmp" "$file"
    fi
    tar -xf "$file" -C "$work/src"
done
cd "$work/src"

license() { # name file...
    dir=$prefix/share/licenses/$1; shift
    mkdir -p "$dir"
    cp "$@" "$dir/"
}

meson_build() { # name source-dir option...
    name=$1 src=$2; shift 2
    echo "== $name"
    meson setup "$work/obj/$name" "$src" --prefix="$prefix" --libdir=lib \
        --native-file="$root/vendor/deps/meson.ini" \
        -Doptimization=s -Ddebug=false -Db_ndebug=true --default-library=static \
        --wrap-mode=nofallback --auto-features=disabled "$@"
    meson compile -C "$work/obj/$name" -j "$jobs"
    meson install -C "$work/obj/$name" --no-rebuild --quiet
}

# --- Text: libass renders mpv's OSD; Core Text finds the fonts.
meson_build freetype freetype-2.15.0 -Dzlib=system -Dharfbuzz=disabled
license freetype freetype-2.15.0/LICENSE.TXT freetype-2.15.0/docs/FTL.TXT

meson_build fribidi fribidi-1.0.18 -Ddocs=false -Dbin=false -Dtests=false
license fribidi fribidi-1.0.18/COPYING

meson_build harfbuzz harfbuzz-15.2.0 -Dfreetype=enabled -Draster=disabled \
    -Dvector=disabled -Dgpu=disabled -Dsubset=disabled -Dtests=disabled \
    -Dutilities=disabled
license harfbuzz harfbuzz-15.2.0/COPYING

meson_build libass libass-0.17.5 -Dcoretext=enabled -Dasm=enabled
license libass libass-0.17.5/COPYING

# --- libplacebo: only its colour/tone-mapping core. Release archives omit the
# submodules, so supply the headers it compiles (its "no Vulkan" stubs still need
# Vulkan's) and the Python its generator runs.
placebo=libplacebo-v7.387.0
submodule() { # name source-dir
    rmdir "$placebo/3rdparty/$1"
    ln -s "../../$2" "$placebo/3rdparty/$1"
}
submodule fast_float fast_float-9.0.2
submodule Vulkan-Headers Vulkan-Headers-vulkan-sdk-1.4.370.0
submodule jinja jinja2-3.1.6
submodule markupsafe markupsafe-3.0.4
meson_build libplacebo "$placebo" -Ddemos=false
license libplacebo "$placebo/LICENSE"
license fast_float fast_float-9.0.2/LICENSE-MIT
license vulkan-headers Vulkan-Headers-*/LICENSE.md Vulkan-Headers-*/LICENSES/*

# --- libwebp, for chat emotes.
echo "== libwebp"
cmake -S libwebp-1.6.0 -B "$work/obj/libwebp" -G Ninja -Wno-dev \
    -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$prefix" \
    -DCMAKE_INSTALL_LIBDIR=lib -DBUILD_SHARED_LIBS=OFF \
    -DCMAKE_IGNORE_PREFIX_PATH='/opt/homebrew;/usr/local' \
    -DWEBP_BUILD_ANIM_UTILS=OFF -DWEBP_BUILD_CWEBP=OFF -DWEBP_BUILD_DWEBP=OFF \
    -DWEBP_BUILD_GIF2WEBP=OFF -DWEBP_BUILD_IMG2WEBP=OFF -DWEBP_BUILD_VWEBP=OFF \
    -DWEBP_BUILD_WEBPINFO=OFF -DWEBP_BUILD_WEBPMUX=OFF -DWEBP_BUILD_EXTRAS=OFF \
    -DWEBP_BUILD_LIBWEBPMUX=ON
cmake --build "$work/obj/libwebp" -j "$jobs"
cmake --install "$work/obj/libwebp" >/dev/null
license libwebp libwebp-1.6.0/COPYING libwebp-1.6.0/PATENTS

# --- FFmpeg (LGPL 2.1+): HLS over system TLS, TS/MP4, H.264/HEVC/AAC.
echo "== ffmpeg"
mkdir "$work/obj/ffmpeg"
cd "$work/obj/ffmpeg"
"$work/src/ffmpeg-9.1/configure" --prefix="$prefix" --cc=clang \
    --enable-static --disable-shared --enable-pic --disable-debug \
    --disable-programs --disable-doc --disable-autodetect --disable-everything \
    --disable-avdevice --disable-iamf --disable-checkasm \
    --enable-network --enable-securetransport --enable-zlib \
    --enable-videotoolbox --enable-audiotoolbox \
    --enable-protocol=file,data,crypto,tcp,tls,http,https \
    --enable-demuxer=hls,mpegts,mov,aac \
    --enable-decoder=h264,hevc,aac,aac_latm \
    --enable-parser=h264,hevc,aac,aac_latm \
    --enable-hwaccel=h264_videotoolbox,hevc_videotoolbox \
    --enable-bsf=extract_extradata,h264_mp4toannexb,hevc_mp4toannexb,aac_adtstoasc \
    --enable-filter=aresample,aformat,anull,atempo,scale,format,null
make -j "$jobs"
make install >/dev/null
license ffmpeg "$work/src/ffmpeg-9.1/LICENSE.md" "$work/src/ffmpeg-9.1/COPYING.LGPLv2.1"

# Nothing outside build/deps and the SDK may have leaked into the link flags.
if grep -nE '/opt/homebrew|/usr/local|\.dylib|\.tbd|/Applications' "$PKG_CONFIG_LIBDIR"/*.pc; then
    echo "error: unexpected external library in the .pc files above" >&2
    exit 1
fi

rm -rf "$prefix/bin" "$prefix/share/man" "$prefix/share/ffmpeg" "$prefix/share/WebP" \
    "$prefix/share/aclocal" "$prefix/lib/cmake" "$work/src" "$work/obj"
echo "$stamp" > "$prefix/.stamp"
echo "built build/deps for $arch, macOS $MACOSX_DEPLOYMENT_TARGET+"

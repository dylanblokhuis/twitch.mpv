#!/bin/sh
# Build static Win64 copies of every library the Windows app links, then mpv's core.
#   build/win-deps/            headers, lib/*.a, lib/pkgconfig, share/licenses
#   build/win-mpv/libmpv.a     mpv (sources and internal headers: build/win-vendor/mpv)
#   build/win-mpv/*.rsp        compiler and linker flags for the app, see the end
# Cross-compiles with x86_64-w64-mingw32-gcc, or builds natively in an MSYS2
# MinGW64/UCRT64 shell. Needs that compiler, a build-machine C compiler, make,
# meson, ninja, cmake, python3 and pkg-config. JOBS=n sets parallelism.
# FORCE=1 rebuilds everything; MPV_ONLY=1 rebuilds mpv against the libraries present.
set -eu
cd "$(dirname "$0")/.."

case $(uname -s) in
MINGW*|MSYS*|UCRT*|CLANG*) native=1 root=$(cygpath -m "$PWD") exe=.exe host= hostcc=gcc ;;
*) native= root=$PWD exe= host=x86_64-w64-mingw32- hostcc=cc ;;
esac
prefix=$root/build/win-deps
work=$root/build/win-deps-work
mpvsrc=$root/build/win-vendor/mpv
mpvout=$root/build/win-mpv
jobs=${JOBS:-4}
sources="vendor/deps/sources.txt vendor/windows-deps/sources.txt"
mpv_commit=b0841e8c4d156b8403dc1876c4cbd9011eb583f3 # v0.42.0
mpv_sha=a4a79fa6ca728762ac407734b0f93dbcbba250c3bb3bf97b77a342042be802e4
cc=${host}gcc

unset PKG_CONFIG_PATH CPATH C_INCLUDE_PATH CPLUS_INCLUDE_PATH LIBRARY_PATH \
    CC CXX AR CFLAGS CXXFLAGS CPPFLAGS LDFLAGS PYTHONPATH
# See only our own packages, never Homebrew's or MSYS2's.
export PKG_CONFIG_LIBDIR="$prefix/lib/pkgconfig"
export SOURCE_DATE_EPOCH=1700000000

sha256() { if command -v sha256sum >/dev/null; then sha256sum "$@"; else shasum -a 256 "$@"; fi; }
hash_is() { [ -f "$2" ] && [ "$(sha256 < "$2" | cut -d' ' -f1)" = "$1" ]; }

# Unpack a pinned archive into $work/src/name. Reuses the macOS build's downloads.
unpack() { # name sha url [reusable-copy]
    file=$work/dl/$2
    found=
    for copy in "$file" "$root/build/deps-work/dl/$2" "${4:-$file}"; do
        if hash_is "$2" "$copy"; then found=$copy; break; fi
    done
    if [ -z "$found" ]; then
        echo "fetch $3"
        curl -fsSL --retry 3 --proto '=https' --proto-redir '=https' "$3" -o "$file.tmp"
        hash_is "$2" "$file.tmp" || { echo "error: bad hash for $3" >&2; exit 1; }
        mv "$file.tmp" "$file"
        found=$file
    fi
    mkdir -p "$work/src/$1"
    # GNU tar interprets a leading Windows drive letter as a remote host.
    # All archive candidates live under the project root.
    tar -xf "${found#"$root"/}" --strip-components=1 -C "$work/src/$1"
}
source_for() { # name url-pattern: take the pin from the source lists
    # shellcheck disable=SC2046,SC2086
    set -- "$1" $(cat $sources | grep -v '^#' | grep -- "$2")
    [ $# = 3 ] || { echo "error: no unique source for $1" >&2; exit 1; }
    unpack "$1" "$2" "$3"
}
license() { # name file...
    dir=$prefix/share/licenses/$1; shift
    mkdir -p "$dir"
    cp "$@" "$dir/"
}

mkdir -p "$work/dl" "$work/src" "$work/obj"
toolchain="$("$cc" --version | head -1) $("$cc" -dumpmachine)"

# Meson machine file. A bogus cmake stops Meson falling back to CMake's search.
# -ffunction-sections lets the app's linker drop unused code. Not -fdata-sections:
# on Windows GCC then stores zero-filled tables in the file (1 MB for FFmpeg's).
# Keep both the machine file and __FILE__ in dependency assertions independent
# of the build directory. MinGW expands some of the latter as UTF-16 strings.
machine=build/win-deps-work/meson.ini
cat > "$machine" <<INI
[binaries]
c = '$cc'
cpp = '${host}g++'
ar = '${host}gcc-ar'
strip = '${host}strip'
windres = '${host}windres'
dlltool = '${host}dlltool'
nasm = '$work/tools/nasm$exe'
pkg-config = 'pkg-config'
cmake = '/nonexistent/cmake'
[built-in options]
c_args = ['-ffunction-sections', '-ffile-prefix-map=$root=.']
cpp_args = ['-ffunction-sections', '-ffile-prefix-map=$root=.']
[properties]
pkg_config_libdir = '$prefix/lib/pkgconfig'
INI
if [ -z "$native" ]; then
    cat >> "$machine" <<INI
[host_machine]
system = 'windows'
cpu_family = 'x86_64'
cpu = 'x86_64'
endian = 'little'
INI
    machine_arg=--cross-file=$machine
else
    machine_arg=--native-file=$machine
fi

meson_build() { # name option...
    name=$1; shift
    echo "== $name"
    meson setup "$work/obj/$name" "$work/src/$name" --prefix="$prefix" --libdir=lib \
        "$machine_arg" -Doptimization=s -Ddebug=false -Db_ndebug=true \
        --default-library=static --wrap-mode=nofallback --auto-features=disabled "$@"
    meson compile -C "$work/obj/$name" -j "$jobs"
    meson install -C "$work/obj/$name" --no-rebuild --quiet
}

build_deps() {
    rm -rf "${prefix:?}" "${work:?}/src" "${work:?}/obj" "${work:?}/tools"
    mkdir -p "$prefix/share/licenses" "$work/src" "$work/obj/nasm" "$work/tools"

    source_for nasm /nasm-
    source_for freetype /freetype-
    source_for fribidi /fribidi-
    source_for harfbuzz /harfbuzz-
    source_for libass /libass-
    source_for libplacebo /libplacebo-
    source_for libplacebo/3rdparty/fast_float /fast_float/
    source_for libplacebo/3rdparty/Vulkan-Headers /Vulkan-Headers/
    source_for libplacebo/3rdparty/jinja /jinja2-
    source_for libplacebo/3rdparty/markupsafe /markupsafe-
    source_for libwebp /libwebp-
    source_for ffmpeg /ffmpeg-

    # --- NASM, a build tool only. Without it H.264/HEVC decoding is plain C.
    echo "== nasm"
    (cd "$work/obj/nasm" && ../../src/nasm/configure CC="$hostcc" >/dev/null &&
        make -j "$jobs" "nasm$exe" >/dev/null)
    cp "$work/obj/nasm/nasm$exe" "$work/tools/"
    "$work/tools/nasm$exe" -v

    # --- Text: libass renders mpv's OSD; DirectWrite/GDI finds the fonts.
    meson_build freetype -Dzlib=none -Dharfbuzz=disabled
    license freetype "$work"/src/freetype/LICENSE.TXT "$work"/src/freetype/docs/FTL.TXT
    meson_build fribidi -Ddocs=false -Dbin=false -Dtests=false
    license fribidi "$work"/src/fribidi/COPYING
    meson_build harfbuzz -Dfreetype=enabled -Draster=disabled -Dvector=disabled \
        -Dgpu=disabled -Dsubset=disabled -Dtests=disabled -Dutilities=disabled
    license harfbuzz "$work"/src/harfbuzz/COPYING
    meson_build libass -Ddirectwrite=enabled -Dasm=enabled
    license libass "$work"/src/libass/COPYING

    # --- libplacebo: only its colour/tone-mapping core, no GPU API or shader
    # compiler. Its "no Vulkan" stubs still need the Vulkan headers.
    meson_build libplacebo -Ddemos=false
    p=$work/src/libplacebo
    license libplacebo "$p/LICENSE"
    license fast_float "$p/3rdparty/fast_float/LICENSE-MIT"
    license vulkan-headers "$p"/3rdparty/Vulkan-Headers/LICENSE.md \
        "$p"/3rdparty/Vulkan-Headers/LICENSES/*

    # --- libwebp, for chat emotes.
    echo "== libwebp"
    system=; [ "$native" ] || system=-DCMAKE_SYSTEM_NAME=Windows
    # shellcheck disable=SC2086
    cmake -S "$work/src/libwebp" -B "$work/obj/libwebp" -G Ninja -Wno-dev \
        $system -DCMAKE_SYSTEM_PROCESSOR=x86_64 -DCMAKE_C_COMPILER="$cc" \
        -DCMAKE_RC_COMPILER="${host}windres" \
        -DCMAKE_C_FLAGS="-ffunction-sections" \
        -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$prefix" \
        -DCMAKE_INSTALL_LIBDIR=lib -DBUILD_SHARED_LIBS=OFF \
        -DCMAKE_IGNORE_PREFIX_PATH='/opt/homebrew;/usr/local' \
        -DWEBP_BUILD_ANIM_UTILS=OFF -DWEBP_BUILD_CWEBP=OFF -DWEBP_BUILD_DWEBP=OFF \
        -DWEBP_BUILD_GIF2WEBP=OFF -DWEBP_BUILD_IMG2WEBP=OFF -DWEBP_BUILD_VWEBP=OFF \
        -DWEBP_BUILD_WEBPINFO=OFF -DWEBP_BUILD_WEBPMUX=OFF -DWEBP_BUILD_EXTRAS=OFF \
        -DWEBP_BUILD_LIBWEBPMUX=OFF
    cmake --build "$work/obj/libwebp" -j "$jobs"
    cmake --install "$work/obj/libwebp" >/dev/null
    license libwebp "$work"/src/libwebp/COPYING "$work"/src/libwebp/PATENTS

    # --- FFmpeg (LGPL 2.1+): HLS over Schannel, TS/MP4, H.264/HEVC/AAC, D3D11VA.
    # FFmpeg embeds its configure line in the binary, so pass no absolute paths.
    # zlib is left out: FFmpeg never requests compressed HTTP responses.
    echo "== ffmpeg"
    mkdir "$work/obj/ffmpeg"
    cross=; [ "$native" ] || cross="--enable-cross-compile --cross-prefix=$host"
    (cd "$work/obj/ffmpeg"
    # shellcheck disable=SC2086
    ../../src/ffmpeg/configure --prefix=../../../win-deps \
        $cross --arch=x86_64 --target-os=mingw64 --host-cc="$hostcc" --pkg-config=pkg-config \
        --x86asmexe="../../tools/nasm$exe" --extra-cflags="-ffunction-sections" \
        --enable-static --disable-shared --disable-debug \
        --disable-programs --disable-doc --disable-autodetect --disable-everything \
        --disable-avdevice --disable-iamf --disable-checkasm \
        --enable-w32threads --disable-pthreads \
        --enable-network --enable-schannel --enable-d3d11va \
        --enable-protocol=file,data,crypto,tcp,tls,http,https \
        --enable-demuxer=hls,mpegts,mov,aac \
        --enable-decoder=h264,hevc,aac,aac_latm \
        --enable-parser=h264,hevc,aac,aac_latm \
        --enable-hwaccel=h264_d3d11va,h264_d3d11va2,hevc_d3d11va,hevc_d3d11va2 \
        --enable-bsf=extract_extradata,h264_mp4toannexb,hevc_mp4toannexb,aac_adtstoasc \
        --enable-filter=aresample,aformat,anull,atempo,scale,format,null
    for want in X86ASM W32THREADS SCHANNEL D3D11VA H264_D3D11VA2_HWACCEL \
        HEVC_D3D11VA2_HWACCEL TLS_PROTOCOL HTTPS_PROTOCOL; do
        grep -qhE "^#define (CONFIG|HAVE)_$want 1" config.h config_components.h ||
            { echo "error: FFmpeg was configured without $want" >&2; exit 1; }
    done
    make -j "$jobs"
    make install >/dev/null)
    license ffmpeg "$work"/src/ffmpeg/LICENSE.md "$work"/src/ffmpeg/COPYING.LGPLv2.1

    # The C runtime glue and winpthreads are linked in statically too.
    license mingw-w64 vendor/windows-deps/COPYING.mingw-w64

    # Make the .pc files relocatable, and check nothing foreign leaked in.
    for pc in "$prefix"/lib/pkgconfig/*.pc; do
        sed -e 's|^prefix=.*|prefix=${pcfiledir}/../..|' \
            -e "s|$prefix|\${prefix}|g; s|\.\./\.\./\.\./win-deps|\${prefix}|g" \
            "$pc" > "$pc.tmp"
        mv "$pc.tmp" "$pc"
    done
    if grep -nE '/opt/homebrew|/usr/local|\.dll|win-deps|(^|[ =:;]|-[IL])[A-Za-z]:/|/ucrt64|/mingw64' "$prefix"/lib/pkgconfig/*.pc; then
        echo "error: unexpected path in the .pc files above" >&2
        exit 1
    fi
    rm -rf "${prefix:?}/bin" "${prefix:?}/share/man" "${prefix:?}/share/ffmpeg" \
        "${prefix:?}/share/WebP" "${prefix:?}/share/aclocal" "${prefix:?}/lib/cmake"
}

build_mpv() {
    echo "== mpv"
    rm -rf "${mpvsrc:?}" "${mpvout:?}" "${work:?}/src/mpv"
    mkdir -p "$(dirname "$mpvsrc")"
    unpack mpv "$mpv_sha" "https://codeload.github.com/mpv-player/mpv/tar.gz/$mpv_commit" \
        "$root/build/vendor/mpv.tar.gz"
    mv "$work/src/mpv" "$mpvsrc"
    patch -s -d "$mpvsrc" -p1 < vendor/mpv-video-output.patch
    patch -s -d "$mpvsrc" -p1 < vendor/windows-deps/mpv-d3d11va.patch
    patch -s -d "$mpvsrc" -p1 < vendor/windows-deps/mpv-wasapi.patch
    meson setup "$mpvout" "$mpvsrc" "$machine_arg" --buildtype=release -Doptimization=2 \
        --default-library=static --wrap-mode=nofallback -Dprefer_static=true \
        -Dauto_features=disabled -Dcplayer=false -Dlibmpv=true -Dgpl=false \
        -Dbuild-date=false -Dgl=disabled -Dlua=disabled \
        -Dwin32-threads=enabled -Dwasapi=enabled -Dd3d-hwaccel=enabled
    ninja -C "$mpvout" -j "$jobs" libmpv.a
    license mpv "$mpvsrc/LICENSE.LGPL" "$mpvsrc/Copyright"
}

# Meson lists system libraries by absolute path; turn them back into -lname. The
# last line of libraries is for the app's own D3D11 output.
# Flags for the app, relative to the project root. Use from there as
#   gcc @build/win-mpv/compile.rsp -c windows/vo_twitch.c -o vo.o
#   g++ app.o vo.o @build/win-mpv/link.rsp -mwindows -o app.exe
write_flags() {
    # A direct .pc path works with both Unix and Windows path separators.
    raw=$(pkg-config --static --libs "$mpvout/meson-private/mpv.pc" libwebpdemux libwebp)
    libs=$(printf '%s\n' "$raw" | tr ' ' '\n' |
        sed -n -e 's|^[^-].*/lib\(.*\)\.a$|-l\1|' -e '/^-l/p' | awk '!seen[$0]++' | tr '\n' ' ')
    case " $libs " in
        *" -lmpv "*) ;;
        *) echo "error: mpv not in generated link flags" >&2; exit 1 ;;
    esac
    cat > "$mpvout/compile.rsp" <<RSP
-std=gnu11 -O2 -ffunction-sections
-D_WIN32_WINNT=0x0A00 -DWINVER=0x0A00 -DUNICODE -D_UNICODE -DCOBJMACROS -DNOMINMAX
-DWIN32_LEAN_AND_MEAN -D_USE_MATH_DEFINES -DPL_STATIC
-Ibuild/win-mpv -Ibuild/win-vendor/mpv -Ibuild/win-vendor/mpv/include -Ibuild/win-deps/include
RSP
    cat > "$mpvout/link.rsp" <<RSP
-static -s -Wl,--no-insert-timestamp -Wl,--gc-sections -Wl,--dynamicbase -Wl,--nxcompat -Wl,--high-entropy-va
-Lbuild/win-mpv -Lbuild/win-deps/lib
-Wl,--start-group
$libs
-ld3d11 -ldxgi -ldxguid
-Wl,--end-group
RSP
}

# shellcheck disable=SC2086
stamp="$(cat scripts/build-windows-deps.sh $sources vendor/mpv-video-output.patch vendor/windows-deps/mpv-d3d11va.patch vendor/windows-deps/mpv-wasapi.patch | sha256 | cut -d' ' -f1) $toolchain"
if [ -z "${FORCE:-}" ] && [ -z "${MPV_ONLY:-}" ] && [ -f "$mpvout/libmpv.a" ] &&
    [ -s "$mpvout/compile.rsp" ] && [ -s "$mpvout/link.rsp" ] &&
    [ -f "$mpvsrc/video/out/vo.h" ] && [ -f "$prefix/lib/libavcodec.a" ] &&
    [ -f "$prefix/lib/libwebp.a" ] && [ "$(cat "$mpvout/.stamp" 2>/dev/null)" = "$stamp" ]; then
    echo "build/win-deps and build/win-mpv are up to date"
    exit 0
fi
rm -f "$mpvout/.stamp"
[ "${MPV_ONLY:-}" ] || build_deps
build_mpv
write_flags
rm -rf "${work:?}/src" "${work:?}/obj"
[ "${MPV_ONLY:-}" ] || echo "$stamp" > "$mpvout/.stamp"
echo "built build/win-deps and build/win-mpv with $toolchain"

#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
export MACOSX_DEPLOYMENT_TARGET="${MACOSX_DEPLOYMENT_TARGET:-14.0}"
export PKG_CONFIG_LIBDIR="$PWD/build/deps/lib/pkgconfig"
unset PKG_CONFIG_PATH CPATH C_INCLUDE_PATH CPLUS_INCLUDE_PATH LIBRARY_PATH \
    CFLAGS CXXFLAGS CPPFLAGS LDFLAGS PYTHONPATH
[ -f build/mac/link.rsp ] || ./scripts/build-macos.sh
if [ -z "${1:-}" ]; then
    clang @build/mac/compile.rsp src/TWStream.m tests/StreamTests.m \
        -framework Foundation -o build/mac/stream-tests
    clang @build/mac/compile.rsp src/TWChat.m tests/ChatTests.m \
        -framework Foundation -framework Network -o build/mac/chat-tests
    clang @build/mac/compile.rsp src/TWEmotes.m tests/EmoteTests.m \
        $(pkg-config --static --libs libwebpmux libwebpdemux libwebp) \
        -framework AppKit -framework ImageIO -o build/mac/emote-tests
    for target in stream chat emote; do
        echo "== $target"
        "build/mac/$target-tests"
    done
fi
echo '== app'
clang @build/mac/compile.rsp src/player.c src/vo_twitch.m src/TW*.m tests/AppTests.m \
    @build/mac/link.rsp -o build/mac/app-tests
if [ -n "${1:-}" ]; then build/mac/app-tests "$1"
else build/mac/app-tests
fi

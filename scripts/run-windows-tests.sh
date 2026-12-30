#!/bin/sh
# Run from the repository root. Tests also run natively from an MSYS2 terminal.
set -eu
cd "$(dirname "$0")/.."
runner=
case $(uname -s) in
MINGW*|MSYS*|UCRT*|CLANG*) ;;
*)
    runner=${WINE:-wine64}
    if ! command -v "$runner" >/dev/null; then runner=wine; fi
    if ! command -v "$runner" >/dev/null; then
        echo 'A Windows host or a Wine installation is required to run the Windows tests.' >&2
        exit 1
    fi
    export WINEPREFIX="${TW_TEST_PREFIX:-$PWD/build/test-wine}"
    export WINEDLLOVERRIDES='mscoree,mshtml=;d3d11,dxgi=b'
    export WINEDEBUG="${WINEDEBUG:--all}"
    if [ ! -f "$WINEPREFIX/.tw-ready" ]; then
        "$runner" wineboot --init
        "$runner" winecfg -v win10
        "$runner" regsvr32 /s mmdevapi.dll
        touch "$WINEPREFIX/.tw-ready"
    fi
    ;;
esac
limit=
if command -v timeout >/dev/null; then limit="timeout 240"
elif command -v gtimeout >/dev/null; then limit="gtimeout 240"
fi
run_check() {
    program=$1; shift
    echo "== $program"
    # Some Wine versions can return zero without launching the requested exe.
    log=build/win/"$program"-tests.log
    if ! $limit ${runner:+"$runner"} "build/win/$program-tests.exe" "$@" >"$log" 2>&1; then
        cat "$log" >&2
        exit 1
    fi
    cat "$log"
    grep -Eq 'checks, 0 fail(ures|ed)' "$log" || { echo "Missing result from $program" >&2; exit 1; }
}
if [ "${1:-}" = --live ]; then
    [ -n "${2:-}" ] || { echo 'Pass a live Twitch login with CHANNEL=channel_name.' >&2; exit 2; }
    run_check launch --live "$2"
    run_check app --show --live "$2"
else
    run_check launch
    run_check stream
    run_check emote
    run_check chat
    run_check app
fi

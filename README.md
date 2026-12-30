# twitch.mpv

A compact desktop player for public Twitch live channels. The primary build is a native **Windows x64** application written in C17. A secondary macOS build uses AppKit and the same playback core.

## Watch on Windows

1. Extract `twitch.mpv-windows-x64.zip` and run `twitch.mpv.exe` on Windows 10 or 11 x64. This is an unsigned local build.
2. Paste a channel link such as `https://www.twitch.tv/channelname` or type the channel name. Press **Enter** or choose **Watch**.
3. Press **Q** or click the current resolution to pick a rendition. Twitch decides which renditions exist. Audio only is available when offered by the stream.
4. Press **I** to see resolution, audio output, decoder and frame counters. **D3D11VA** with an increasing **GPU decoded** counter means the player is presenting hardware-decoded frames. The renderer can also show **Direct3D 11** while decoding in software.

The executable runs on its own. It needs no separate mpv installation, Python, Streamlink, browser engine or external player process. It also accepts a channel on the command line.

```powershell
.\twitch.mpv.exe --mute "https://www.twitch.tv/channelname"
```

### Controls

| Action | Windows | macOS |
| --- | --- | --- |
| Open another channel | Ctrl+L or Ctrl+O | ⌘L |
| Pause or resume | Space or K | Space |
| Jump back to live | L | L |
| Get a fresh playlist | Ctrl+R | ⌘R |
| Select quality | Q | Q |
| Mute | M | M |
| Volume | Up, Down, mouse wheel over video, or slider | Slider |
| Show or hide chat | C | C |
| Playback information | I or Ctrl+I | I or ⌘I |
| Full screen | F, F11, Alt+Enter or double-click video | F, ⌃⌘F or double-click video |
| Dismiss the current panel or exit full screen | Esc | Esc |
| Back to live chat | End or **Jump to latest** | End or **Jump to latest** |

Chat is anonymous and read-only. Scroll up to hold a message in place, hover an emote or badge to see its name, or right-click to copy a message or emote name. The player remembers up to 350 messages plus 350 pending arrivals while you read history. Twitch chat badges, the channel’s own subscriber and cheer icons, Twitch emotes and the current room’s global and channel 7TV emotes display inline, including animations and zero-width overlays. The player downloads images as it needs them. Long or unusually large animations can fall back to a still frame to keep memory bounded. Chat stays live while the video is paused.

Switching quality returns to the live edge. It keeps the same mpv core and chat connection. On Windows, minimizing the window or opening the channel field suspends video presentation and chat drawing while playback continues. The app retries temporary playback interruptions, with a manual **Retry** if they persist. If opening a different channel fails, press **Esc** to return to the current session.

### Limits

- Live channels only. Clips, VODs, posting to chat and account login are outside the current player. Access restrictions still apply. Twitch may serve ads or temporarily substitute a different resolution.
- The player uses the anonymous web playback endpoints and a short-lived HLS playlist. These endpoints can change or refuse access. A channel can be live in your signed-in browser and unavailable to the anonymous player.
- The media build is tailored to H.264, HEVC and AAC. On Windows the player requests HEVC only when the default adapter reports support. There is no AV1, HDR tone mapping or general-purpose local library interface. The player does not load external mpv scripts or user configurations.
- Chat uses Twitch IRC over TLS. 7TV sets load when joining a room and retry after temporary errors. Mid-stream edits to a set may need a room change. A 7TV outage does not prevent video playback.
- The Windows executable was cross-compiled on an Apple silicon Mac. Tests under Wine exercised real streams, software decoding, Direct3D presentation and WASAPI, plus simulated device loss and fallback. Native Windows compilation and physical D3D11VA still need verification on a Windows machine. Wine is a development test environment.

### Optional Windows GPU check

There is a separate `twitch.mpv-gpu-check-x64.zip` for testing a Windows PC without depending on Twitch. Extract it and run **Check hardware decoding.cmd**. It plays a silent H.264 test card at 720p, switches to 480p and then returns to 720p. Each step requires D3D11VA, correct colors and motion in the rendered picture and over 30 directly presented frames. Only the diagnostic reads back a strip of pixels for that check. If it fails, the regular player can still use software decoding. When checking live playback, use **I** in the regular player.

## Build from source

The pinned source bundle `twitch.mpv-source.zip` includes mpv and all downloaded media dependency archives under `build` so it can be rebuilt offline with the toolchain installed. A checkout without those files downloads them over HTTPS and verifies SHA-256 digests on the first build. Use a short build directory without spaces, such as `C:\src\twitch.mpv`. Leave the archives in place for offline rebuilds.

### Windows with MSYS2 UCRT64

Install [MSYS2](https://www.msys2.org/), open its UCRT64 terminal and update with `pacman -Syu`. Reopen the terminal and finish the update if prompted. Install the build tools.

```sh
pacman -S --needed make patch diffutils tar xz bzip2 gzip curl \
  mingw-w64-ucrt-x86_64-{gcc,meson,ninja,cmake,pkgconf,python}
```

From the project directory, run `build-windows.cmd`, `build-windows.cmd test` or `build-windows.cmd package`. The script looks for `C:\msys64` by default. Set `MSYS2_ROOT` for another location. Equivalently, in UCRT64 use the following commands.

```sh
make windows
make test-windows
make live-windows CHANNEL=channelname
make package-windows package-gpu-check package-source
```

The player is `build/win/twitch.mpv.exe`. Set `JOBS=2` to reduce build parallelism. Use `FORCE=1 make windows` to rebuild all media libraries after a toolchain change. Use `MPV_ONLY=1 make windows` to iterate on mpv patches against existing dependencies.

For editors using clangd, run `make compile-commands` to generate `build/compile_commands.json` with the Windows target, MinGW headers and private mpv includes. It also picks up the Objective-C sources after a macOS build.

### Windows cross-build

On macOS install Xcode command line tools, then `brew install mingw-w64 meson ninja cmake pkgconf`. Run `make windows` or `make windows-tests`. A Unix host needs an x86_64-w64-mingw32 GCC/G++ toolchain, binutils, a host C compiler, Meson, Ninja, CMake, pkg-config, make, patch, curl, tar and Python 3.

The Windows tests use a Windows desktop or Wine with graphics and audio support. On Unix they use a dedicated prefix under `build/test-wine`. Set `WINE` to the executable path and `TW_TEST_PREFIX` to change that location. The live test opens a player window with audio muted. Choose a channel currently broadcasting.

```sh
make test-windows
make live-windows CHANNEL=channelname
```

The offline suite checks link parsing, playlist selection, IRC reconnects and moderation, decoding and caching emotes, the actual release executable, H.264/AAC playback, audio only, switching, bounded chat history, failed lookups, retries, graphics faults and shutdown. It uses a local WebSocket server and the small silent clips in `tests/fixtures`. The live test exercises the actual Twitch and 7TV services. To require hardware frames on Windows, run `build\win\app-tests.exe --show --live channelname --require-gpu` from the project root.

### macOS 14 and later

Install Xcode command line tools and `brew install meson ninja cmake pkgconf`. The build targets the architecture of the local Mac. The supplied build is Apple silicon, signed ad hoc and not notarized.

```sh
make macos
open build/twitch.mpv.app
make test-macos
TW_REQUIRE_GPU=1 make live-macos CHANNEL=channelname
make package-macos
```

## Design

- **Playback** — `src/player.c` uses mpv’s nonblocking events and commands. The build registers a private `vo=twitch` output driver inside the pinned mpv source. The UI owns its video surface and remains independent of the decoder thread. mpv handles timing, audio/video sync, buffering, decoding and frame dropping.
- **Windows video** — `windows/vo_twitch.c` shares FFmpeg’s D3D11VA device with the video processor in `windows/display.c`. The decoder’s texture slices go directly to a DXGI swap chain. There is no CPU readback on this path. Software fallback uploads BGRA frames. A separate GDI child handles machines where Direct3D presentation fails.
- **Windows UI and networking** — Win32, GDI, WinHTTP, Schannel and WASAPI. Twitch stream lookup, chat and image work run off the UI thread. The UI updates on events. Only visible animated emotes schedule repaints, with a 30 Hz cap per animation timer.
- **macOS** — VideoToolbox decoder surfaces are passed to an AVSampleBufferVideoRenderer. The interface uses AppKit and Core Text. The chat client and resolver use URLSession.
- **Resource bounds** — mpv requests six seconds of cache with 16 MiB forward and 2 MiB back demuxer limits. The Windows decoded emote cache targets 32 MiB at 100% display scaling and 96 MiB at higher scaling. macOS targets 64 MiB in memory. Those limits exclude decoder pools, OS graphics resources and work in flight.

See [THIRD_PARTY.md](THIRD_PARTY.md) for source provenance, local patches and relinking instructions.

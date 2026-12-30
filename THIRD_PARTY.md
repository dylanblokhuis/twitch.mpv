# Bundled components

The player contains a custom build of [mpv](https://github.com/mpv-player/mpv) and uses [FFmpeg](https://ffmpeg.org/) for media. The Windows ZIP includes a `licenses` folder. The macOS application has a corresponding folder in `Contents/Resources`. Keep those notices with the binaries.

| Component | Source and changes |
| --- | --- |
| mpv 0.42.0 | [b0841e8c](https://github.com/mpv-player/mpv/tree/b0841e8c4d156b8403dc1876c4cbd9011eb583f3), configured with `-Dgpl=false`. See the mpv copyright notice and LGPL text. The local patches register the embedded output, compile the Apple audio utilities, include the D3D11VA helpers and release WASAPI on its owning thread. |
| FFmpeg 9.1 | [Upstream archive](https://ffmpeg.org/releases/ffmpeg-9.1.tar.xz), built with a selected set of demuxers, decoders, hardware backends, filters and protocols. See the FFmpeg license notice and LGPL text. |
| libass, FreeType, FriBidi and HarfBuzz | Text libraries used by the mpv core. This software uses the FreeType Project, copyright The FreeType Project authors. |
| libplacebo, fast_float and Vulkan-Headers | Color utilities and build inputs for mpv. The build disables the libplacebo Vulkan renderer. |
| libwebp | [WebP decoder and demuxer](https://chromium.googlesource.com/webm/libwebp/), used to display static and animated emotes. |
| cJSON 1.7.19 | Windows only. [Upstream](https://github.com/DaveGamble/cJSON/tree/v1.7.19), MIT. The local source makes the parser's error state thread-local. |
| MinGW-w64 | Windows runtime support. See `licenses/mingw-w64`. |

## Building and relinking

The companion archive `twitch.mpv-source.zip` contains the application source, source archives for the pinned libraries, the mpv patches, the local fixture and all build recipes. It also includes the build-time NASM, Jinja and MarkupSafe inputs. No application source changes are necessary to relink with rebuilt libraries. The compiler, build tools and platform SDK come from the build machine.

For a fresh build follow the README. To change mpv, add a patch under `vendor` in the source tree and apply it in the appropriate build script alongside `mpv-video-output.patch`. To replace a library source, update its URL and digest in `vendor/deps/sources.txt` or `vendor/windows-deps/sources.txt`. Rebuild with `FORCE=1 make windows` or remove the generated macOS dependency and mpv stamps and run `make macos`. The cached sources under `build` allow an offline rebuild of the original versions.

The patch files and the two build scripts record how the mpv sources were modified for this application. The original source SHA-256 digests are recorded in the scripts and manifests. The Windows and macOS binaries are statically linked to the media libraries.

Twitch, 7TV and their content belong to their respective owners. This is an independent player. It includes no Twitch streams, channel artwork or emote catalogs. Those are requested from the services while the app is in use.

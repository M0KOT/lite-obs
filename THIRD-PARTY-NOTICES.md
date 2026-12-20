# Licensing

LiteOBS's original code is licensed under GNU GPL version 3 or, at your
option, any later version. The full GPLv3 text is in `LICENSE`.

Bundled third-party components retain their own licenses and notices:

| Component | Location | License notice |
| --- | --- | --- |
| x264 | `x264/` | `x264/COPYING` (GPL version 2 or later) |
| FFmpeg 5.1.6 static libraries | `deps/ffmpeg-static/` | `build.sh` configures FFmpeg with `--enable-gpl --enable-libx264`; treat this build as GPL. Matching FFmpeg source is downloaded by the build script rather than stored in `deps/ffmpeg-static/`. |
| SDL2 | `deps/sdl2/` | `deps/sdl2/COPYING.txt` |
| Dear ImGui | `deps/imgui/` | `deps/imgui/LICENSE.txt` |
| nlohmann/json | `deps/json/` | MIT notice in `deps/json/json.hpp` |
| libcurl | `deps/build_scripts/src/curl/` | `deps/build_scripts/src/curl/COPYING` |
| OpenSSL | `deps/build_scripts/src/openssl/` | `deps/build_scripts/src/openssl/LICENSE.txt` |
| Vulkan Loader | `deps/build_scripts/src/Vulkan-Loader/` | `deps/build_scripts/src/Vulkan-Loader/LICENSE.txt` |

This project-level license does not replace or change the licenses of those
components. The matching FFmpeg source and build configuration are not included
with the bundled static libraries; obtain them before distributing binaries
that include those libraries.

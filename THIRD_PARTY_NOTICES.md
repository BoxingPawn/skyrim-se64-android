# Third-Party Notices & Legal Disclaimer

## Copyrighted Game Assets & Binaries (Not Included)

This repository contains **zero** copyrighted files from *The Elder Scrolls V: Skyrim Special Edition*, Bethesda Softworks, ZeniMax Media, or GOG.
No game executables, DLLs, shaders, meshes, textures, BSAs, ESMs, saves, or statically recompiled game binaries are distributed here.

To build and run the Android application, you must supply your own legally owned **GOG Skyrim Special Edition (version `1.6.1179.0`)** installation locally during the build step. **Do not redistribute compiled APKs** built from your game executable, as they contain statically translated code derived from your local copy of `SkyrimSE.exe`.

---

## Open-Source Components & Attribution

### 1. Berkeley SoftFloat Release 3e
- **Location:** `engine/third_party/softfloat/`
- **License:** BSD-3-Clause (`engine/third_party/softfloat/COPYING.txt`)
- **Copyright:** © 2011–2018 The Regents of the University of California (John R. Hauser)

### 2. SDL2 (Simple DirectMedia Layer 2.30.x)
- **Usage:** Android Activity/Window/Audio/Input layer (`engine/android/app/src/main/java/org/libsdl/app/`, linked as `libSDL2.so` during Docker build)
- **License:** zlib License (<https://www.libsdl.org/license.php>)

### 3. DXVK-Native & Android WSI Base
- **Usage:** Direct3D 11 / DXGI over Vulkan translation layer (`libse64_d3d11.so`, `libse64_dxgi.so`), fetched at Docker image build time from upstream `ttom795/Skyrim_Android` (`0819237`) and patched with `patches/dxvk-android-se64.patch`.
- **DirectInput Scancode Mapping:** The SDL-scancode-to-DIK keymap table in `engine/input/` originates from `ttom795/Skyrim_Android` (`runtime/dinput.c`, commit `0819237`).
- **License:** DXVK is licensed under the zlib/libpng License.

### 4. FFmpeg 6.1.2 (Static Decoder Subset)
- **Usage:** Static ARM64 subset built at Docker build time (`--disable-everything`, enabling only `bink`, `binkvideo`, `binkaudio_dct`, `binkaudio_rdft`, `wmav2`, `wmapro` decoders and `bink` demuxer for Bink video and xWMA audio playback).
- **License:** LGPL-2.1-or-later (<https://ffmpeg.org/legal.html>). Source archive is downloaded directly from `https://ffmpeg.org/releases/ffmpeg-6.1.2.tar.xz` with SHA-256 verification.

### 5. Rust Co-op Server & Client Sidecar Crates
- **Location:** `coop-server/`
- **Dependencies:** `quinn`, `rustls`, `rcgen`, `tokio`, `prost`, `serde`, `clap`, `tracing`, `anyhow`, `thiserror`, `sha2`, `rand` (see `coop-server/Cargo.lock`).
- **Licenses:** Dual-licensed MIT / Apache-2.0 (see individual crate licenses).

### 6. Build-Time Tooling (Not Bundled in Repository)
- **Android NDK r27c (`27.2.12479018`)** & **Android SDK Platform 34 / Build-Tools 34.0.0** — Apache-2.0 / Android SDK License
- **Capstone** (BSD-3-Clause), **Unicorn Engine** (GPL-2.0, build-time prefix oracle only; never linked into any runtime binary), **pefile** (MIT)
- **glslang** (BSD-3-Clause / Apache-2.0)

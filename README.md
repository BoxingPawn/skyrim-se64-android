<p align="center">
  <img src="docs/icon.png" alt="Skyrim SE64 Android App Icon" width="160" />
</p>

# Skyrim SE Native ARM64 Android Port (SE64)

[Deutsch (README.de.md)](README.de.md)

**SE64** is an open-source **native ARM64 recompiler (Expert AOT + Lazy On-Device JIT), Android runtime, and dedicated Co-op server** for *The Elder Scrolls V: Skyrim Special Edition* (GOG `1.6.1179.0`).

It translates your legally owned Windows `SkyrimSE.exe` directly into native ARM64 Android code—**no Wine, no Box64, no x86 emulator overhead**—paired with Vulkan rendering via DXVK-Native, an Android launcher UI (English & German), built-in Mod Manager / SKSE64 support, and an authoritative Rust Co-op server.

> [!IMPORTANT]
> **Legal / Bring Your Own Game (BYOG)**
> This repository contains **zero copyrighted game files, Bethesda assets, or DirectX redistributables**.
> You must supply your own legally purchased copy of **GOG Skyrim Special Edition `1.6.1179.0`** (`SkyrimSE.exe` SHA-256 `9b0fc7880c4b12d436bfb59bcae64868f176dbc04010adbd9bc2ecb64bc8ed3f`).
> - **Lazy JIT APK (`--lazy` / `-Lazy`)**: **Ready to download directly from [GitHub Releases](https://github.com/zwaetschge/skyrim-se64-android/releases)** — 100% clean-room (~67 MiB, zero `SkyrimSE.exe` input, no PC or Docker needed). Install on Android, point the in-app launcher to your legally owned GOG Skyrim SE `1.6.1179.0` folder + mods, and play — functions compile on-device via Cranelift ARM64 JIT (with native 128-bit NEON vector codegen) into a persistent cache alongside 41 Clang `-O2` NEON hot kernels.
> - **Expert AOT APK (`--gog-dir` / `-GogDir`)**: Full ahead-of-time Clang `-O2` static recompile of all ~230,000 functions on your PC for peak out-of-the-box frame pacing (plus bundled `libse64jit.so` safety-net fallback). **Never upload or redistribute Expert AOT APKs or `libse64body*.so` / `libse64native.so`**, as they are derived from your `SkyrimSE.exe`.

---

## Quick Download (No PC Needed): Direct Lazy JIT APK

1. Download **`skyrim-se64-android-lazy.apk`** (~67 MiB) from **[GitHub Releases](https://github.com/zwaetschge/skyrim-se64-android/releases/latest)** and install it on your ARM64 Android device.
2. Open the app, follow the **Quick Start** banner -> **Game Data**, pick your legally owned **GOG Skyrim SE `1.6.1179.0`** folder (and optionally a Steam AE folder for the 70 Creation Club packs), and tap **Build / Verify**.
3. Tap **PLAY**. First boot builds the persistent on-device JIT cache (`se64jit-v4`, live progress shown on screen); every subsequent launch loads straight from cache in seconds.

---

## Two Editions: Lazy JIT vs. Expert AOT

| | **Lazy JIT Edition** (`--lazy`) | **Expert AOT Edition** (`--gog-dir`) |
| :--- | :--- | :--- |
| **APK Size** | **~68 MiB** (100% clean-room, zero game bytes) | ~2.4 GB (contains statically lifted ARM64 code) |
| **PC Build Required?** | **No** (can be built without `SkyrimSE.exe` in minutes) | Yes (1–3 h AOT compile with your GOG folder) |
| **How Game Code Runs** | On-device **Cranelift ARM64 JIT** + **persistent disk cache** + **41 SHA-256-verified Clang `-O2` NEON hot kernels** + parallel NT (`128` direct Win32 imports & direct D3D11 bridge) | All ~230k functions pre-compiled by **Clang `-O2`** + parallel NT |
| **First Launch** | Compiles cold functions once into on-device cache (~10–25 s); subsequent launches load straight from cache (< 1 s warm) | Instant launch (precompiled) |
| **Mods / SKSE64 / Co-op / Vulkan** | Identical (full DXVK-Native, 839 SKSE64 natives, Mod Manager, Co-op) | Identical |

---

## Screenshots (Captured Directly on Android)

| Modded NPC Dialogue & Adaptive Touch Controls | First-Person Magic & Lighting (Vulkan / Adreno) |
| :---: | :---: |
| ![Modded NPC Dialogue & Touch Controls](docs/screenshots/01-riverwood-modded-npc.jpg) | ![First-Person Magic in Sleeping Giant Inn](docs/screenshots/02-first-person-magic-inn.jpg) |
| **In-Game Co-op & 3D Proximity Voice Drawer** | **Live Co-op Peer-to-Peer Item Trading** |
| ![In-Game Co-op & 3D Voice Drawer](docs/screenshots/03-coop-drawer-riverwood.jpg) | ![Live Co-op Item Trading](docs/screenshots/04-coop-item-trade.jpg) |
| **Android Launcher — Graphics, FSR & Controls** | **Built-in Mod Manager (BodySlide, FNIS, SKSE64)** |
| ![Android Launcher Options](docs/screenshots/05-launcher-options.jpg) | ![Built-in Android Mod Manager](docs/screenshots/06-launcher-mod-manager.jpg) |

---

## Features

- **Native ARM64 Static Recompiler (`engine/`)**: AOT-lifts `SkyrimSE.exe` into ARM64 native code (`libse64bodybaseline.so` + `libse64native.so` + `libse64_driver_exec.so`) with 16 KiB ELF page alignment, direct D3D11 multi-draw batching, and native ARM64/NEON scene-graph culling, shadow-accumulation, and job-scheduler kernels (`nt_mnfix64.h`).
- **Vulkan Graphics (`DXVK-Native`)**: Direct3D 11 -> Vulkan translation built with `-O2 -march=armv8.2-a+lse`, fused IB+VB0+DrawIndexed and WRITE_DISCARD constant-buffer upload paths, automatic fullscreen `LOAD_OP_DONT_CARE` tile discard, 8x AF cap, exact FP32 shader precision, and Adreno-specific stability fixes (`d3d11.floatControls = False`, BGRA vertex swizzle, AHB presenter) for **native 1920x1080 60 FPS without FSR**.
- **Audio & Video**: Native SDL2 + OpenSL/AAudio output, vectorized XAudio2.7 block mixer, FFmpeg static subset for Bink video and xWMA audio, optional lifted XAudio2.7 reverb (or approximate reverb fallback).
- **Android App UI (EN / DE) & Native SKSE64**: Automatically follows your Android system language (English or German) with **16:9 / 16:10 / 4:3 (Z Fold)** aspect ratios + 50–100% render scale + optional FSR 1.0, FPS controls, touch layout editor, gamepad support, **1-tap in-game Console (`~`) + virtual keyboard shortcut**, Vortex-class Mod Manager (with Joy of Perspective / XPMSE / Alternate Conversation Camera load-order rules), BodySlide/FNIS integration, universal 1st-person body ARMA guard, and native ARM64 SKSE64 runtimes (**839 Papyrus natives**: SkyUI/MCM Helper, JContainers, PapyrusUtil, PO3 Tweaks/Papyrus Extender, RaceMenu/SKEE, CBPC, FSMP, OAR + OAR-IED Conditions, Alternate Conversation Camera, SmoothCam 1.8.1, TrueHUD 1.1.10, Simple Dual Sheath / IED, Go to bed, Actor Limit Fix, Scrambled Bugs, HipGuard).
- **Dedicated Co-op Server (`coop-server/`)**: Self-hosted Rust server with `se64coop://` join links, live remote player synchronization, shared world state, peer-to-peer item trading, and BG3-style shared NPC dialogue.

---

## Requirements

### Build Host (Windows 10/11, Linux, macOS, or WSL2)
- **Docker** (**Docker Desktop** on Windows/macOS — must be installed **and running**; Docker Engine 24+ on Linux)
- **RAM**: 16 GB minimum, **32 GB+ recommended** for the full AOT compile (`--jobs 4` / `-Jobs 4` recommended on 16 GB machines)
- **Disk Space**: ~40 GB free (builder image + intermediate AOT build cache)
- **Game Copy**: Legally owned **GOG Skyrim Special Edition `1.6.1179.0`** installed or extracted on your computer (folder containing `SkyrimSE.exe`, `Skyrim.ccc`, `Skyrim_Default.ini`, and `Data/` — Steam `1.6.1170` will not match)
  - Optional: `XAudio2_7.dll` (`SHA-256: f8636ccc37bbfc84107992b60e4226eb7237417112267ed64b08f72983ac4314`) from DirectX redistributables placed next to `SkyrimSE.exe` for original lifted XAPO reverb. If omitted, the build succeeds cleanly using the approximate reverb profile.

### Android Device
- **ARM64 (`arm64-v8a`)** device running **Android 10 – 15** (API 29+)
- **Vulkan 1.1+ GPU** (tested on Qualcomm Adreno 730 / 8xx; e.g., Galaxy Tab S8 Ultra, AYN Odin 3)
- **8 GB+ RAM** (12 GB+ recommended for heavy mod lists)
- **~18 GB free internal storage** for vanilla Skyrim SE data files

---

## Step 1: Build the APK from Your GOG Copy

### Option A: Windows (PowerShell — Recommended)
1. Install and start **[Docker Desktop for Windows](https://www.docker.com/products/docker-desktop/)** (wait until it shows **Running**).
2. Open **PowerShell**, clone the repo, and run `build-apk.ps1` (**always quote paths containing spaces**):

```powershell
git clone https://github.com/zwaetschge/skyrim-se64-android.git
cd skyrim-se64-android

# Lazy JIT APK (~68 MiB, clean-room, no GOG folder needed at build time):
.\scripts\build-apk.ps1 -Lazy

# OR Expert AOT APK (full static Clang -O2 recompile using your GOG folder):
.\scripts\build-apk.ps1 -GogDir "C:\GOG Games\Skyrim Special Edition"
```
*(On 16 GB RAM PCs add `-Jobs 4`. You can also use **Git Bash** with `./scripts/build-apk.sh --lazy` or `./scripts/build-apk.sh --gog-dir "C:/GOG Games/Skyrim Special Edition"` — Windows path conversion is handled automatically.)*

### Option B: Linux / macOS / WSL2
```bash
git clone https://github.com/zwaetschge/skyrim-se64-android.git
cd skyrim-se64-android

# Lazy JIT APK (~68 MiB, clean-room, zero SkyrimSE.exe input):
./scripts/build-apk.sh --lazy

# OR Expert AOT APK (full static Clang -O2 recompile):
./scripts/build-apk.sh --gog-dir "/path/to/SkyrimSE-GOG"
```

### Option C: No PC? Build Privately via GitHub Actions (BYOG)
If you don't own a PC, you can compile your own APK privately on GitHub's cloud runners without ever sharing game files:
1. **Fork** this repository on GitHub (recommended: keep your fork private or delete the artifact right after downloading).
2. Zip **only these 5 files** from your legally owned GOG `1.6.1179.0` copy (`SkyrimSE.exe`, `Skyrim.ccc`, `Skyrim_Default.ini`, `d3dx9_42.dll`, `X3DAudio1_7.dll` — plus optional `XAudio2_7.dll`) and host that `.zip`/`.7z` on a private direct-download URL you control.
3. In your fork, open **Settings -> Secrets and variables -> Actions -> New repository secret** and create `BYOG_GOG_BUNDLE_URL` with that private URL.
4. Open the **Actions** tab -> **Build APK (BYOG Private Cloud)** -> **Run workflow** (uses `--jobs 3` + prebuilt clean-room builder image; download your private `skyrim-se64-android-apk` artifact once finished, auto-deleted after 3 days).

What the build does:
1. Builds (or pulls with `--pull-image`) the clean-room `skyrim-se64-builder:latest` Docker image (Android NDK r27c, SDK 34, OpenJDK 17, Rust, Python/Capstone/Unicorn, FFmpeg 6.1.2, patched DXVK-Native + SDL2).
2. Verifies your `SkyrimSE.exe` matches the pinned GOG `1.6.1179.0` SHA-256.
3. Compiles all native dependencies, clean-room `SE64Coop.esp`, Rust Android Co-op sidecar, static AOT recompiled game libraries, driver, and Java UI completely offline (`--network none`).
4. Packages, 16 KiB-aligns, and signs the APK at:
   ```text
   out/skyrim-se64-android.apk
   out/SHA256SUMS.txt
   ```

### Useful Build Options
```bash
# Limit CPU threads on 16 GB RAM hosts
./scripts/build-apk.sh --gog-dir "/path/to/SkyrimSE-GOG" --jobs 4

# Pull prebuilt clean-room builder image instead of building NDK/SDK/FFmpeg locally (~15 min faster)
./scripts/build-apk.sh --gog-dir "/path/to/SkyrimSE-GOG" \
  --pull-image ghcr.io/zwaetschge/skyrim-se64-builder:latest

# Use your own Android release keystore (default generates a local debug keystore in work/)
./scripts/build-apk.sh --gog-dir "/path/to/SkyrimSE-GOG" \
  --keystore /path/to/release.jks \
  --key-alias mykey --ks-pass pass:secret --key-pass pass:secret

# Run an individual build stage (deps | esp | sidecar | lift | java | apk | all)
./scripts/build-apk.sh --gog-dir "/path/to/SkyrimSE-GOG" --stage deps
```

> [!NOTE]
> The `lift` stage statically lifts and compiles all ~230,000 functions in `SkyrimSE.exe`. Expect **1–3 hours** on a modern multi-core CPU (cached in `work/` on subsequent runs).

### Common Build Troubleshooting
- **`docker: command not found` / daemon not running**: Install and **start** [Docker Desktop](https://www.docker.com/products/docker-desktop/) before running `build-apk.ps1` / `build-apk.sh`, then reopen your terminal.
- **`SkyrimSE.exe not found` (Windows / Git Bash)**: Wrap paths with spaces in double quotes (`"C:\GOG Games\Skyrim Special Edition"`), point to the main game folder (not `Data\`), or use PowerShell (`.\scripts\build-apk.ps1`).
- **Stopped after `Resolving deltas: 100%, done.`**: `git clone` only downloads the source code (takes seconds). Next run `cd skyrim-se64-android` and run `build-apk.ps1` or `build-apk.sh` to start the actual APK build.
- **Built the packs (`build-packs.py`), but `out/` has no APK**: `build-packs.py` only packages the game `Data/` files for Android; the APK itself is produced by Step 1 (`build-apk.ps1` / `build-apk.sh`) via Docker.

---

## Step 2: Build SE Base Pack, AE Upgrade Pack & Community Modpack

See the complete step-by-step guide with verified Nexus Mods download links in **[docs/PACKS-AND-MODS.md](docs/PACKS-AND-MODS.md)**:

- **Skyrim SE Base Pack** (select only your voice language(s) to save ~12 GiB; works directly with the in-app Setup wizard):
  ```bash
  python3 scripts/build-packs.py se --gog-dir /path/to/SkyrimSE-GOG --lang en,de --out-dir ./packs/se64-se-base
  ```
- **Anniversary Edition (AE) Upgrade Pack** (packages all 70 AE creations / 140 files from GOG AE or Steam AE with atomic ON/OFF toggle in the Android launcher):
  ```bash
  python3 scripts/build-packs.py ae --ae-dir "/path/to/Skyrim Anniversary Edition" --out-dir ./packs/se64-ae-pack
  ```
- **Community Modpack** (download mods yourself from [docs/PACKS-AND-MODS.md](docs/PACKS-AND-MODS.md), verify & assemble for 1-tap Android import):
  ```bash
  python3 scripts/build-packs.py modpack --downloads-dir ~/skyrim-mod-downloads --out-dir ./packs/se64-modpack
  ```

### Direct ADB Transfer (Alternative)
```bash
adb install -r out/skyrim-se64-android.apk

./scripts/prepare-game-files.sh \
  --gog-dir /path/to/SkyrimSE-GOG \
  --serial <ADB_DEVICE_SERIAL>
```
On first launch, grant **"All files access"** (`MANAGE_EXTERNAL_STORAGE`) when prompted so the engine can read `/sdcard/Android/obb/com.plum.se64/run/`.

---

## Step 3: In-App Configuration & Mods

Open **Skyrim SE (SE64)** on your Android device:
- **Language**: Automatically adapts to your Android system locale (`de` -> German, all others -> English).
- **Graphics & Performance**: Choose render resolution, aspect ratio, FPS cap, and Adreno/Vulkan options right in the launcher.
- **Mod Manager**: Import `.zip` / `.7z` mod archives, manage load order, enable SKSE64, or run BodySlide / FNIS workflows directly from the launcher menu.
- **Controls**: Full Bluetooth/USB gamepad support plus a customizable on-screen touch layout editor.

---

## Step 4: Self-Hosting the Co-op Server (Optional)

You can host a private Skyrim Co-op server on any Linux/Docker machine:

```bash
cd coop-server
sh scripts/gen-secrets.sh
COOP_BIND=0.0.0.0 COOP_PUBLIC_ADDR=<your-lan-or-tailscale-ip>:27500 \
  docker compose -f ../docker/docker-compose.coop.yml up -d
```

- Default listening port: **`27500/udp`** (QUIC / TLS 1.3).
- Forward or expose `27500/udp` (or connect via Tailscale/WireGuard), generate an invite link (`se64coop://...`), and paste it into the **Co-op** tab inside the Android launcher.
- All players join the same world with synchronized positions/animations, peer-to-peer item trading, and shared NPC dialogue.

---

## Repository Structure

```text
.
├── engine/                 # Static x86-64->ARM64 recompiler, runtime, D3D11/DXVK bridges, Android Java/NDK app
├── coop-server/            # Authoritative Rust Co-op server + Android client sidecar crate
├── docker/
│   ├── Dockerfile.builder  # Clean-room reproducible Android APK builder image
│   └── docker-compose.coop.yml # Dedicated Co-op server compose stack
├── patches/
│   └── dxvk-android-se64.patch # Minimal DXVK-Native Android patches on top of upstream
├── .github/workflows/      # Clean-room GHCR builder publisher & BYOG private Cloud APK workflow
├── scripts/
│   ├── build-apk.sh        # Linux / macOS / WSL2 / Git Bash Docker APK build wrapper
│   ├── build-apk.ps1       # Native Windows PowerShell Docker APK build wrapper
│   ├── build-inside-docker.sh  # 8-stage reproducible build pipeline inside Docker
│   ├── prepare-game-files.sh   # Verify GOG files & stage/push to Android device
│   └── audit-clean-tree.py # IP & privacy audit (verifies zero game assets or private paths)
├── LICENSE                 # MIT License
└── THIRD_PARTY_NOTICES.md  # Upstream component attributions & licenses
```

### Verify Repository Cleanliness
Before publishing forks or PRs, run:
```bash
python3 scripts/audit-clean-tree.py
```

---

## License & Credits

- SE64 recompiler, runtime, Android app, and Co-op server are licensed under the **MIT License** (see [LICENSE](LICENSE)).
- Third-party open-source components (DXVK-Native, SDL2, Berkeley SoftFloat-3e, FFmpeg 6.1.2, Rust crates) retain their respective licenses—see [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
- *The Elder Scrolls V: Skyrim* is a trademark of ZeniMax Media Inc. / Bethesda Softworks LLC. This project is an independent open-source clean-room compatibility & recompilation tool and is not affiliated with or endorsed by Bethesda, ZeniMax, or GOG.

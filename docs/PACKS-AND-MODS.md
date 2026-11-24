# SE Base Pack, Anniversary Edition (AE) Pack & Community Modpack Guide

[Deutsch (PACKS-AND-MODS.de.md)](PACKS-AND-MODS.de.md)

This guide explains step by step how to package:
1. **Skyrim SE Base Game Pack** (from your legally owned GOG `1.6.1179.0` copy)
2. **Skyrim Anniversary Edition (AE) Upgrade Pack** (all 70 Creation Club creations = 140 files, from your legally owned GOG AE or Steam AE copy)
3. **Community Modpack** (self-downloaded from Nexus Mods using the curated link list below, verified & assembled with `scripts/build-packs.py`)

> [!IMPORTANT]
> **Bring Your Own Game & Mods**
> No game assets, Creation Club files, or third-party Nexus mod archives are hosted in this repository. Everything is packaged locally from your own legally obtained files.

---

## 1. Building the Skyrim SE Base Pack

SE64 Android needs your GOG `1.6.1179.0` `SkyrimSE.exe`, `Skyrim.ccc`, `Skyrim_Default.ini`, the two GOG DirectX redistributable CABs (`Aug2009_d3dx9_42_x64.cab`, `Feb2010_X3DAudio_x64.cab`), the core SE `.esm`/`.bsa` files, the 5 free SE creations (Fishing, Saints & Seducers, Rare Curios, Survival Mode, ResourcePack), and at least one voice language BSA.

> [!TIP]
> GOG ships 8 voice languages (~15 GiB total). Selecting only the voice language(s) you play (e.g. `--lang en` or `--lang de,en`) saves **~11–13 GiB** of phone storage!

### Step 1A: Package on PC (Recommended)
```bash
# Dry-run first to verify SHA-256 and see exact size
python3 scripts/build-packs.py se \
  --gog-dir /path/to/SkyrimSE-GOG \
  --lang en,de \
  --dry-run

# Create a clean staged SE Base Pack folder (and optionally a ZIP)
python3 scripts/build-packs.py se \
  --gog-dir /path/to/SkyrimSE-GOG \
  --lang en,de \
  --out-dir ./packs/se64-se-base
```

Optional: add `--zip ./packs/se64-se-base.zip` if you want a single uncompressed archive, or `--push-adb <ADB_SERIAL>` to push directly to `/sdcard/Download/SE64-SE-Base-Pack` on your Android device.

### Step 1B: Import on Android
1. Copy `./packs/se64-se-base` to your Android device (e.g. `/sdcard/Download/SE64-SE-Base-Pack/`).
2. Open the **Skyrim SE (SE64)** launcher app and grant **All files access** when prompted.
3. Open **Game Files / Setup** and select the `SE64-SE-Base-Pack` folder.
4. The built-in `Se64GameBuilder` automatically:
   - verifies `SkyrimSE.exe` (`9b0fc788...`),
   - builds `Game-image.bin` (58.9 MB), `Game-input.bin` (48 B), `redist-d3dx9_42.image`, `redist-x3daudio1_7.image`, and `source-file.bin` directly on-device,
   - copies `Game/Skyrim.ccc` and `Game/Data/`.

*(Alternative: if you prefer pushing directly to `/sdcard/Android/obb/com.plum.se64/run/Game/Data/` via ADB, you can also use `./scripts/prepare-game-files.sh --gog-dir ... --serial <ADB_SERIAL>`.)*

---

## 2. Building the Anniversary Edition (AE) Upgrade Pack

If you own the **Skyrim Anniversary Upgrade** (either **GOG AE** or **Steam AE**), you can package the exact **70 Creation Club Upgrade creations (140 files: 70 `.esm`/`.esl` + 70 `.bsa`)** as a clean add-on pack.

### Step 2A: Package the 70 AE Creations on PC
```bash
# Verify all 70 AE plugins + 70 BSAs (140 files) exist in your GOG AE or Steam AE folder
python3 scripts/build-packs.py ae \
  --ae-dir "/path/to/Skyrim Anniversary Edition" \
  --dry-run

# Build the AE Upgrade Pack folder (normalized to canonical Skyrim.ccc filenames)
python3 scripts/build-packs.py ae \
  --ae-dir "/path/to/Skyrim Anniversary Edition" \
  --out-dir ./packs/se64-ae-pack
```
*(You can also point `--ae-dir` directly at the `Data/` subfolder, add `--zip ./packs/se64-ae-pack.zip`, or pass `--push-adb <ADB_SERIAL>` to install all 140 files straight into `/sdcard/Android/obb/com.plum.se64/run/Game/Data/`.)*

### Step 2B: Import & Toggle AE on Android
1. Copy `./packs/se64-ae-pack` onto your Android device (or push with `--push-adb`).
2. In the **SE64 Launcher → Game Files / Setup**, tap **Import AE Upgrade** and pick the `se64-ae-pack` (or `se64-ae-pack/Data`) folder.
3. Once imported, you can **toggle Anniversary Edition ON / OFF atomically** in the launcher at any time—it moves the 140 AE files cleanly between `Game/Data/` and `Game/AE-Disabled/` without touching your base SE files, `Skyrim.ccc`, or savegames.

---

## 3. Building the Community Modpack (Self-Download List)

SE64 includes a **Vortex-class Android Mod Manager** with built-in **FOMOD installer**, **native SKSE64 script support**, **native Android FNIS behavior generator**, and **native Android BodySlide builder** (no PC `.exe` tools required!).

### Step 3A: Download Mods Directly from Nexus Mods
Create an empty folder on your PC (e.g. `~/skyrim-mod-downloads/`) and download the archives (`.zip` / `.7z`) for the mods you want from the official links below.

#### A. Core Fixes, UI & Frameworks
| Mod | Tier | Official Link | Notes |
| --- | --- | --- | --- |
| Unofficial Skyrim Special Edition Patch (USSEP) | **Core** | [Nexus #266](https://www.nexusmods.com/skyrimspecialedition/mods/266) | Match Skyrim SE `1.6.1170`/`1.6.1179` |
| SkyUI SE | **Core** | [Nexus #12604](https://www.nexusmods.com/skyrimspecialedition/mods/12604) | Enable built-in SKSE64 in SE64 launcher |
| MCM Helper | **Core** | [Nexus #53004](https://www.nexusmods.com/skyrimspecialedition/mods/53004) | MCM settings framework |
| UIExtensions | **Core** | [Nexus #17561](https://www.nexusmods.com/skyrimspecialedition/mods/17561) | Required for AddItemMenu & menu mods |
| Cutting Room Floor - SSE | **Core** | [Nexus #276](https://www.nexusmods.com/skyrimspecialedition/mods/276) | Restored vanilla content |
| Landscape and Water Fixes | **Core** | [Nexus #26138](https://www.nexusmods.com/skyrimspecialedition/mods/26138) | Pick matching AE/ELFX FOMOD patches |
| Dlizzio's Mesh Fixes | **Core** | [Nexus #39260](https://www.nexusmods.com/skyrimspecialedition/mods/39260) | Mesh & collision fixes |
| Multiple Floors Sandboxing | Recommended | [Nexus #4524](https://www.nexusmods.com/skyrimspecialedition/mods/4524) | Multi-floor NPC AI |
| AddItemMenu - Ultimate Mod Explorer | Recommended | [Nexus #17563](https://www.nexusmods.com/skyrimspecialedition/mods/17563) | Optional in-game item browser |
| Alternate Start - Live Another Life | Recommended | [Nexus #272](https://www.nexusmods.com/skyrimspecialedition/mods/272) | Load near bottom (above `SE64Coop.esp`) |

#### B. Characters, Body, Skeleton & Animations
| Mod | Tier | Official Link | Notes |
| --- | --- | --- | --- |
| Caliente's Beautiful Bodies Enhancer (CBBE) | Recommended | [Nexus #198](https://www.nexusmods.com/skyrimspecialedition/mods/198) | Works with SE64's in-app BodySlide |
| CBBE 3BA (3BBB) | Recommended | [Nexus #30174](https://www.nexusmods.com/skyrimspecialedition/mods/30174) | Extended CBBE body meshes |
| BodySlide and Outfit Studio (Presets/Data) | Recommended | [Nexus #201](https://www.nexusmods.com/skyrimspecialedition/mods/201) | Presets only; SE64 runs BodySlide natively |
| XP32 Maximum Skeleton Special Extended (XPMSSE) | Recommended | [Nexus #1988](https://www.nexusmods.com/skyrimspecialedition/mods/1988) | Required skeleton for custom animations |
| Fores New Idles in Skyrim SE (FNIS SE) | Recommended | [Nexus #3038](https://www.nexusmods.com/skyrimspecialedition/mods/3038) | Run native **FNIS** inside SE64 Mod Manager |
| RaceMenu | Recommended | [Nexus #19080](https://www.nexusmods.com/skyrimspecialedition/mods/19080) | Character creation overhaul |
| RaceMenu High Heels (Height Fixes) | Optional | [Nexus #18045](https://www.nexusmods.com/skyrimspecialedition/mods/18045) | Height offsets for footwear mods |
| Expressive Facegen Morphs SE | Recommended | [Nexus #35785](https://www.nexusmods.com/skyrimspecialedition/mods/35785) | Expanded face morphs |
| KS Hairdos SSE | Recommended | [Nexus #6817](https://www.nexusmods.com/skyrimspecialedition/mods/6817) | Hairstyle pack |
| Fair Skin Complexion (+ optional `12FemaleBrows`) | Recommended | [Nexus #798](https://www.nexusmods.com/skyrimspecialedition/mods/798) | CBBE skin textures |
| Bijin Warmaidens SE | Recommended | [Nexus #1825](https://www.nexusmods.com/skyrimspecialedition/mods/1825) | Follower/NPC overhaul |
| Bijin Wives SE | Recommended | [Nexus #11282](https://www.nexusmods.com/skyrimspecialedition/mods/11282) | Spouse NPC overhaul |
| Bijin NPCs SE | Recommended | [Nexus #11287](https://www.nexusmods.com/skyrimspecialedition/mods/11287) | Named NPC overhaul |
| Seranaholic by rxkx22 - SSE | Recommended | [Nexus #1308](https://www.nexusmods.com/skyrimspecialedition/mods/1308) | Serana overhaul |
| Pandorable's NPCs | Recommended | [Nexus #19012](https://www.nexusmods.com/skyrimspecialedition/mods/19012) | NPC visual overhaul |
| RS Children Overhaul | Recommended | [Nexus #2650](https://www.nexusmods.com/skyrimspecialedition/mods/2650) | Include CRF patch if using CRF |
| Realistic Skin Shaders - Falmer and Hagravens | Optional | [Nexus #16310](https://www.nexusmods.com/skyrimspecialedition/mods/16310) | Creature skin shaders |

#### C. Cities, Interiors, Lighting, Weather & Audio
| Mod | Tier | Official Link | Notes |
| --- | --- | --- | --- |
| JK's Skyrim | Recommended | [Nexus #6289](https://www.nexusmods.com/skyrimspecialedition/mods/6289) | All-in-One city exteriors |
| JK's Interiors & Outskirts Series | Optional | [jkrojmal on Nexus](https://www.nexusmods.com/skyrimspecialedition/users/1305814?tab=user+files) | Pick any inns/shops/palaces/outskirts you want |
| JK's Interiors Patch Collection | Optional | [Nexus #35910](https://www.nexusmods.com/skyrimspecialedition/mods/35910) | FOMOD auto-picks ELFX/AI/USSEP/Rugnarok/AE patches |
| Enhanced Lights and FX (ELFX) | Recommended | [Nexus #2424](https://www.nexusmods.com/skyrimspecialedition/mods/2424) | Interior & exterior lighting |
| Lanterns of Skyrim SE | Recommended | [Nexus #2429](https://www.nexusmods.com/skyrimspecialedition/mods/2429) | Roadside lanterns |
| Vivid Weathers Definitive Edition | Recommended | [Nexus #2187](https://www.nexusmods.com/skyrimspecialedition/mods/2187) | Weather & skies |
| Skyrim Flora Overhaul SE | Recommended | [Nexus #2154](https://www.nexusmods.com/skyrimspecialedition/mods/2154) | Trees & flora |
| Skyrim Better Roads (SkyBeRoads) | Recommended | [Nexus #2640](https://www.nexusmods.com/skyrimspecialedition/mods/2640) | All-in-One Merged |
| RUGNAROK - Special Edition | Recommended | [Nexus #5436](https://www.nexusmods.com/skyrimspecialedition/mods/5436) | Pick 1K/2K on 8 GB RAM devices |
| Stendarr Rising - Hall of the Vigilant Rebuild | Optional | [Nexus #49346](https://www.nexusmods.com/skyrimspecialedition/mods/49346) | Rebuildable Hall of the Vigilant |
| Immersive Sounds - Compendium | Recommended | [Nexus #523](https://www.nexusmods.com/skyrimspecialedition/mods/523) | Audio overhaul |

#### D. Gameplay, AI, Combat, Magic & Gear
| Mod | Tier | Official Link | Notes |
| --- | --- | --- | --- |
| AI Overhaul SSE | Recommended | [Nexus #21654](https://www.nexusmods.com/skyrimspecialedition/mods/21654) | Realistic NPC schedules (+ USSEP/Fishing patches) |
| Relationship Dialogue Overhaul (RDO SE) | Recommended | [Nexus #1187](https://www.nexusmods.com/skyrimspecialedition/mods/1187) | Expanded voiced vanilla dialogue |
| Apocalypse - Magic of Skyrim | Recommended | [Nexus #1090](https://www.nexusmods.com/skyrimspecialedition/mods/1090) | 155+ new spells |
| Immersive Armors | Recommended | [Nexus #3479](https://www.nexusmods.com/skyrimspecialedition/mods/3479) | Lore-friendly armors |
| Immersive Weapons | Recommended | [Nexus #16788](https://www.nexusmods.com/skyrimspecialedition/mods/16788) | Lore-friendly weapons |
| Immersive Patrols SE | Recommended | [Nexus #718](https://www.nexusmods.com/skyrimspecialedition/mods/718) | Road patrols & skirmishes |
| VioLens - A Killmove Mod SE | Recommended | [Nexus #668](https://www.nexusmods.com/skyrimspecialedition/mods/668) | Customizable killmoves |
| Ultimate Combat SE | Recommended | [Nexus #17196](https://www.nexusmods.com/skyrimspecialedition/mods/17196) | Enhanced enemy combat AI |
| Enhanced Blood Textures SE | Recommended | [Nexus #2357](https://www.nexusmods.com/skyrimspecialedition/mods/2357) | High-res blood effects |
| Deadly Spell Impacts | Recommended | [Nexus #12939](https://www.nexusmods.com/skyrimspecialedition/mods/12939) | Spell impact decals |
| Frozen Electrocuted Combustion (FEC) | Optional | [Nexus #3532](https://www.nexusmods.com/skyrimspecialedition/mods/3532) | Elemental death visuals |
| Joy of Perspective | Optional | [Nexus #9358](https://www.nexusmods.com/skyrimspecialedition/mods/9358) | First-person visible body |

#### E. Optional 18+ / Adult Add-ons *(Skip for a 100% SFW Modpack)*
| Mod | Tier | Official Link | Notes |
| --- | --- | --- | --- |
| Flower Girls SE and VR | Optional (18+) | [Nexus #5941](https://www.nexusmods.com/skyrimspecialedition/mods/5941) | Run in-app FNIS after installing |
| Amorous Adventures (Flower Girls Edition) | Optional (18+) | [Nexus #7305](https://www.nexusmods.com/skyrimspecialedition/mods/7305) | Optional questline add-on |
| The Amazing World of Bikini Armor (CBBE SE) | Optional (18+) | [Nexus #9547](https://www.nexusmods.com/skyrimspecialedition/mods/9547) | Build meshes via in-app BodySlide |

---

### Step 3B: Audit & Assemble Your Downloaded Modpack on PC
```bash
# 1. Check which mods are already in your downloads folder (and list links for any missing ones)
python3 scripts/build-packs.py modpack \
  --downloads-dir ~/skyrim-mod-downloads \
  --check-only

# 2. Assemble your clean Modpack folder (+ optional --include-adult and/or --include-custom)
python3 scripts/build-packs.py modpack \
  --downloads-dir ~/skyrim-mod-downloads \
  --include-custom \
  --out-dir ./packs/se64-modpack

# Optional: push directly via ADB to /sdcard/Download/SE64-Modpack
python3 scripts/build-packs.py modpack \
  --downloads-dir ~/skyrim-mod-downloads \
  --include-custom \
  --out-dir ./packs/se64-modpack \
  --push-adb <ADB_SERIAL>
```

### Step 3C: Import & Build Animations/Meshes Directly on Android
1. Copy `./packs/se64-modpack` to `/sdcard/Download/SE64-Modpack/` (if you didn't use `--push-adb`).
2. Open **Skyrim SE (SE64)** → **Mods** tab → **Import Modpack Folder** → select `SE64-Modpack`.
3. The built-in pre-flight auditor (`Se64ModpackAudit`) scans every `.zip`/`.7z`/`.rar` header in seconds, flags any PC-only native SKSE `.dll` mods, and walks you through FOMOD choices automatically.
4. After importing:
   - Enable **SKSE64** in the launcher if you installed SkyUI / MCM mods.
   - Tap **Run FNIS** in the Mods tab if you installed FNIS / XPMSSE / animation mods.
   - Tap **BodySlide** in the Mods tab if you installed CBBE / 3BA / outfit mods to generate matching meshes on-device.
   - Keep **`SE64Coop.esp`** at the bottom of your load order if playing Co-op (all Co-op players must share the exact same active plugin list).

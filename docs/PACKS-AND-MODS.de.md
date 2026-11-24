# Anleitung: SE-Basispack, Anniversary-Edition-(AE)-Pack & Community-Modpack

[English (PACKS-AND-MODS.md)](PACKS-AND-MODS.md)

Diese Anleitung erklärt Schritt für Schritt, wie du aus deinen eigenen legal erworbenen Dateien die drei Pakete baust:
1. **Skyrim SE Basispack** (aus deiner GOG `1.6.1179.0`-Installation)
2. **Anniversary Edition (AE) Upgrade-Pack** (alle 70 Creation-Club-Inhalte = 140 Dateien aus GOG AE oder Steam AE)
3. **Community-Modpack** (selbst heruntergeladene Nexus-Mods anhand der Link-Liste unten, geprüft & zusammengestellt mit `scripts/build-packs.py`)

> [!IMPORTANT]
> **Rechtlicher Hinweis (BYOG / Selbst-Download)**
> Dieses Repository enthält keine Spielassets, keine Creation-Club-Dateien und keine Nexus-Mod-Archive. Alles wird lokal auf deinem Rechner aus deinen eigenen legal erworbenen Dateien bzw. deinen eigenen Nexus-Downloads gebaut.

---

## 1. Skyrim SE Basispack bauen

SE64 Android benötigt aus deiner GOG `1.6.1179.0`-Kopie `SkyrimSE.exe`, `Skyrim.ccc`, `Skyrim_Default.ini`, die zwei DirectX-Redistributable-CABs (`Aug2009_d3dx9_42_x64.cab`, `Feb2010_X3DAudio_x64.cab`), die Basis-`.esm`/`.bsa`-Dateien, die 5 kostenlosen SE-Creations (Angeln, Heilige & Verführer, Seltene Kuriositäten, Überlebensmodus, ResourcePack) sowie mindestens eine Sprach-BSA.

> [!TIP]
> GOG liefert 8 Sprachpakete (~15 GiB gesamt) mit. Wenn du mit `--lang de` oder `--lang de,en` nur deine gespielten Sprachen übernimmst, sparst du **~11–13 GiB** Speicherplatz auf dem Android-Gerät!

### Schritt 1A: Auf dem PC paketieren (Empfohlen)
```bash
# Erst Trockenlauf: SHA-256 von SkyrimSE.exe und exakte Paketgröße prüfen
python3 scripts/build-packs.py se \
  --gog-dir /pfad/zu/SkyrimSE-GOG \
  --lang de,en \
  --dry-run

# Sauberes SE-Basispack erzeugen
python3 scripts/build-packs.py se \
  --gog-dir /pfad/zu/SkyrimSE-GOG \
  --lang de,en \
  --out-dir ./packs/se64-se-base
```

Optional: Mit `--zip ./packs/se64-se-base.zip` entsteht zusätzlich eine einzelne unkomprimierte ZIP-Datei, oder mit `--push-adb <ADB_SERIAL>` wird der Ordner direkt nach `/sdcard/Download/SE64-SE-Base-Pack` aufs Gerät geschoben.

### Schritt 1B: Auf Android importieren
1. Kopiere `./packs/se64-se-base` auf dein Android-Gerät (z. B. nach `/sdcard/Download/SE64-SE-Base-Pack/`).
2. Starte die **Skyrim SE (SE64)**-App und erteile **Zugriff auf alle Dateien**.
3. Öffne **Spieldateien / Setup** und wähle den Ordner `SE64-SE-Base-Pack`.
4. Der integrierte `Se64GameBuilder` erledigt alles automatisch direkt auf dem Gerät:
   - prüft `SkyrimSE.exe` (`9b0fc788...`),
   - baut `Game-image.bin` (58,9 MB), `Game-input.bin` (48 B), `redist-d3dx9_42.image`, `redist-x3daudio1_7.image` und `source-file.bin`,
   - kopiert `Game/Skyrim.ccc` und `Game/Data/`.

*(Alternativ kannst du die Dateien per `./scripts/prepare-game-files.sh --gog-dir ... --serial <ADB_SERIAL>` direkt nach `/sdcard/Android/obb/com.plum.se64/run/Game/Data/` schieben.)*

---

## 2. Anniversary Edition (AE) Upgrade-Pack bauen

Wenn du das **Skyrim Anniversary Upgrade** besitzt (**GOG AE** oder **Steam AE**), kannst du die exakt **70 AE-Creation-Club-Inhalte (140 Dateien: 70 `.esm`/`.esl` + 70 `.bsa`)** sauber als eigenes Add-on-Pack zusammenstellen.

### Schritt 2A: Die 70 AE-Creations auf dem PC paketieren
```bash
# Prüfen, ob alle 70 AE-Plugins + 70 BSAs (140 Dateien) vorhanden sind
python3 scripts/build-packs.py ae \
  --ae-dir "/pfad/zu/Skyrim Anniversary Edition" \
  --dry-run

# AE-Upgrade-Pack erzeugen (inkl. exakter Skyrim.ccc-Groß-/Kleinschreibung)
python3 scripts/build-packs.py ae \
  --ae-dir "/pfad/zu/Skyrim Anniversary Edition" \
  --out-dir ./packs/se64-ae-pack
```
*(`--ae-dir` akzeptiert sowohl den Hauptordner als auch direkt den `Data/`-Unterordner. Optional: `--zip ./packs/se64-ae-pack.zip` oder `--push-adb <ADB_SERIAL>` für die direkte Installation nach `/sdcard/Android/obb/com.plum.se64/run/Game/Data/`.)*

### Schritt 2B: Auf Android importieren & jederzeit umschalten
1. Kopiere `./packs/se64-ae-pack` auf dein Gerät (oder schiebe es per `--push-adb`).
2. Wähle im **SE64-Launcher → Spieldateien / Setup** den Button **AE-Upgrade importieren** und wähle `se64-ae-pack` (bzw. `se64-ae-pack/Data`).
3. Danach kannst du die **Anniversary Edition jederzeit atomar AN / AUS schalten** – der Launcher verschiebt die 140 Dateien sauber zwischen `Game/Data/` und `Game/AE-Disabled/`, ohne Basisdateien, `Skyrim.ccc` oder Spielstände anzufassen.

---

## 3. Community-Modpack bauen (Download-Liste mit Nexus-Links)

SE64 besitzt einen **integrierten Android-Mod-Manager** (Vortex-Klasse) inklusive **FOMOD-Installer**, **nativer SKSE64-Unterstützung**, **nativem Android-FNIS-Generator** und **nativem Android-BodySlide-Builder** – es werden keine Windows-`.exe`-Tools benötigt!

### Schritt 3A: Mods selbst bei Nexus Mods herunterladen
Lege auf deinem PC einen leeren Ordner an (z. B. `~/skyrim-mod-downloads/`) und lade die gewünschten Archive (`.zip` / `.7z`) direkt über die offiziellen Links herunter.

#### A. Basis-Fixes, UI & Frameworks
| Mod | Stufe | Offizieller Link | Hinweis |
| --- | --- | --- | --- |
| Unofficial Skyrim Special Edition Patch (USSEP) | **Pflicht** | [Nexus #266](https://www.nexusmods.com/skyrimspecialedition/mods/266) | Version passend zu SE `1.6.1170`/`1.6.1179` |
| SkyUI SE | **Pflicht** | [Nexus #12604](https://www.nexusmods.com/skyrimspecialedition/mods/12604) | Im SE64-Launcher integriertes SKSE64 aktivieren |
| MCM Helper | **Pflicht** | [Nexus #53004](https://www.nexusmods.com/skyrimspecialedition/mods/53004) | Framework für Mod-Menüs |
| UIExtensions | **Pflicht** | [Nexus #17561](https://www.nexusmods.com/skyrimspecialedition/mods/17561) | Benötigt für AddItemMenu & Menü-Mods |
| Cutting Room Floor - SSE | **Pflicht** | [Nexus #276](https://www.nexusmods.com/skyrimspecialedition/mods/276) | Gestrichene Vanilla-Inhalte |
| Landscape and Water Fixes | **Pflicht** | [Nexus #26138](https://www.nexusmods.com/skyrimspecialedition/mods/26138) | Im FOMOD passende AE-/ELFX-Patches wählen |
| Dlizzio's Mesh Fixes | **Pflicht** | [Nexus #39260](https://www.nexusmods.com/skyrimspecialedition/mods/39260) | Mesh- & Kollisions-Fixes |
| Multiple Floors Sandboxing | Empfohlen | [Nexus #4524](https://www.nexusmods.com/skyrimspecialedition/mods/4524) | NPC-KI über mehrere Etagen |
| AddItemMenu - Ultimate Mod Explorer | Empfohlen | [Nexus #17563](https://www.nexusmods.com/skyrimspecialedition/mods/17563) | Optionaler In-Game-Item-Browser |
| Alternate Start - Live Another Life | Empfohlen | [Nexus #272](https://www.nexusmods.com/skyrimspecialedition/mods/272) | Ganz unten laden (direkt über `SE64Coop.esp`) |

#### B. Charaktere, Körper, Skelett & Animationen
| Mod | Stufe | Offizieller Link | Hinweis |
| --- | --- | --- | --- |
| Caliente's Beautiful Bodies Enhancer (CBBE) | Empfohlen | [Nexus #198](https://www.nexusmods.com/skyrimspecialedition/mods/198) | Funktioniert mit dem In-App-BodySlide |
| CBBE 3BA (3BBB) | Empfohlen | [Nexus #30174](https://www.nexusmods.com/skyrimspecialedition/mods/30174) | Erweiterte CBBE-Meshes |
| BodySlide and Outfit Studio (Presets/Daten) | Empfohlen | [Nexus #201](https://www.nexusmods.com/skyrimspecialedition/mods/201) | Nur Presets/Daten; BodySlide läuft nativ auf Android |
| XP32 Maximum Skeleton Special Extended (XPMSSE) | Empfohlen | [Nexus #1988](https://www.nexusmods.com/skyrimspecialedition/mods/1988) | Pflicht-Skelett für Custom-Animationen |
| Fores New Idles in Skyrim SE (FNIS SE) | Empfohlen | [Nexus #3038](https://www.nexusmods.com/skyrimspecialedition/mods/3038) | Danach nativ **FNIS** im SE64-Mod-Manager ausführen |
| RaceMenu | Empfohlen | [Nexus #19080](https://www.nexusmods.com/skyrimspecialedition/mods/19080) | Erweiterte Charaktererstellung |
| RaceMenu High Heels (Height Fixes) | Optional | [Nexus #18045](https://www.nexusmods.com/skyrimspecialedition/mods/18045) | Höhenanpassung für Schuh-/Rüstungs-Mods |
| Expressive Facegen Morphs SE | Empfohlen | [Nexus #35785](https://www.nexusmods.com/skyrimspecialedition/mods/35785) | Erweiterte Gesichts-Morphs |
| KS Hairdos SSE | Empfohlen | [Nexus #6817](https://www.nexusmods.com/skyrimspecialedition/mods/6817) | Frisuren-Sammlung |
| Fair Skin Complexion (+ optional `12FemaleBrows`) | Empfohlen | [Nexus #798](https://www.nexusmods.com/skyrimspecialedition/mods/798) | CBBE-Hauttexturen |
| Bijin Warmaidens SE | Empfohlen | [Nexus #1825](https://www.nexusmods.com/skyrimspecialedition/mods/1825) | Begleiterinnen-Overhaul |
| Bijin Wives SE | Empfohlen | [Nexus #11282](https://www.nexusmods.com/skyrimspecialedition/mods/11282) | Ehepartnerinnen-Overhaul |
| Bijin NPCs SE | Empfohlen | [Nexus #11287](https://www.nexusmods.com/skyrimspecialedition/mods/11287) | Benannte NPCs |
| Seranaholic by rxkx22 - SSE | Empfohlen | [Nexus #1308](https://www.nexusmods.com/skyrimspecialedition/mods/1308) | Serana-Overhaul |
| Pandorable's NPCs | Empfohlen | [Nexus #19012](https://www.nexusmods.com/skyrimspecialedition/mods/19012) | NPC-Overhaul |
| RS Children Overhaul | Empfohlen | [Nexus #2650](https://www.nexusmods.com/skyrimspecialedition/mods/2650) | Bei CRF den CRF-Patch mitnehmen |
| Realistic Skin Shaders - Falmer and Hagravens | Optional | [Nexus #16310](https://www.nexusmods.com/skyrimspecialedition/mods/16310) | Kreaturen-Hautshader |

#### C. Städte, Innenräume, Beleuchtung, Wetter & Audio
| Mod | Stufe | Offizieller Link | Hinweis |
| --- | --- | --- | --- |
| JK's Skyrim | Empfohlen | [Nexus #6289](https://www.nexusmods.com/skyrimspecialedition/mods/6289) | All-in-One Stadt-Außenbereiche |
| JK's Interiors & Outskirts Serie | Optional | [jkrojmal auf Nexus](https://www.nexusmods.com/skyrimspecialedition/users/1305814?tab=user+files) | Beliebige Tavernen/Läden/Paläste/Outskirts wählen |
| JK's Interiors Patch Collection | Optional | [Nexus #35910](https://www.nexusmods.com/skyrimspecialedition/mods/35910) | FOMOD wählt ELFX/AI/USSEP/Rugnarok/AE-Patches automatisch |
| Enhanced Lights and FX (ELFX) | Empfohlen | [Nexus #2424](https://www.nexusmods.com/skyrimspecialedition/mods/2424) | Innen- & Außenbeleuchtung |
| Lanterns of Skyrim SE | Empfohlen | [Nexus #2429](https://www.nexusmods.com/skyrimspecialedition/mods/2429) | Straßenlaternen |
| Vivid Weathers Definitive Edition | Empfohlen | [Nexus #2187](https://www.nexusmods.com/skyrimspecialedition/mods/2187) | Wetter & Himmel |
| Skyrim Flora Overhaul SE | Empfohlen | [Nexus #2154](https://www.nexusmods.com/skyrimspecialedition/mods/2154) | Bäume & Pflanzen |
| Skyrim Better Roads (SkyBeRoads) | Empfohlen | [Nexus #2640](https://www.nexusmods.com/skyrimspecialedition/mods/2640) | All-in-One Merged wählen |
| RUGNAROK - Special Edition | Empfohlen | [Nexus #5436](https://www.nexusmods.com/skyrimspecialedition/mods/5436) | Auf 8-GB-Geräten 1K/2K wählen |
| Stendarr Rising - Hall of the Vigilant Rebuild | Optional | [Nexus #49346](https://www.nexusmods.com/skyrimspecialedition/mods/49346) | Wiederaufbau der Halle der Wächter |
| Immersive Sounds - Compendium | Empfohlen | [Nexus #523](https://www.nexusmods.com/skyrimspecialedition/mods/523) | Audio-Overhaul |

#### D. Gameplay, KI, Kampf, Magie & Ausrüstung
| Mod | Stufe | Offizieller Link | Hinweis |
| --- | --- | --- | --- |
| AI Overhaul SSE | Empfohlen | [Nexus #21654](https://www.nexusmods.com/skyrimspecialedition/mods/21654) | Realistische NPC-Tagesabläufe (+ USSEP/Fishing-Patches) |
| Relationship Dialogue Overhaul (RDO SE) | Empfohlen | [Nexus #1187](https://www.nexusmods.com/skyrimspecialedition/mods/1187) | Mehr vertonte Vanilla-Dialoge |
| Apocalypse - Magic of Skyrim | Empfohlen | [Nexus #1090](https://www.nexusmods.com/skyrimspecialedition/mods/1090) | 155+ neue Zauber |
| Immersive Armors | Empfohlen | [Nexus #3479](https://www.nexusmods.com/skyrimspecialedition/mods/3479) | Lore-freundliche Rüstungen |
| Immersive Weapons | Empfohlen | [Nexus #16788](https://www.nexusmods.com/skyrimspecialedition/mods/16788) | Lore-freundliche Waffen |
| Immersive Patrols SE | Empfohlen | [Nexus #718](https://www.nexusmods.com/skyrimspecialedition/mods/718) | Patrouillen auf den Straßen |
| VioLens - A Killmove Mod SE | Empfohlen | [Nexus #668](https://www.nexusmods.com/skyrimspecialedition/mods/668) | Konfigurierbare Killmoves |
| Ultimate Combat SE | Empfohlen | [Nexus #17196](https://www.nexusmods.com/skyrimspecialedition/mods/17196) | Verbesserte Kampf-KI |
| Enhanced Blood Textures SE | Empfohlen | [Nexus #2357](https://www.nexusmods.com/skyrimspecialedition/mods/2357) | Verbesserte Blut-Effekte |
| Deadly Spell Impacts | Empfohlen | [Nexus #12939](https://www.nexusmods.com/skyrimspecialedition/mods/12939) | Zauber-Treffereffekte |
| Frozen Electrocuted Combustion (FEC) | Optional | [Nexus #3532](https://www.nexusmods.com/skyrimspecialedition/mods/3532) | Elementare Todeseffekte |
| Joy of Perspective | Optional | [Nexus #9358](https://www.nexusmods.com/skyrimspecialedition/mods/9358) | Ego-Perspektive mit sichtbarem Körper |

#### E. Optionale 18+-Erweiterungen *(für ein 100 % SFW-Pack einfach weglassen)*
| Mod | Stufe | Offizieller Link | Hinweis |
| --- | --- | --- | --- |
| Flower Girls SE and VR | Optional (18+) | [Nexus #5941](https://www.nexusmods.com/skyrimspecialedition/mods/5941) | Nach Installation in der App FNIS ausführen |
| Amorous Adventures (Flower Girls Edition) | Optional (18+) | [Nexus #7305](https://www.nexusmods.com/skyrimspecialedition/mods/7305) | Optionale Quest-Erweiterung |
| The Amazing World of Bikini Armor (CBBE SE) | Optional (18+) | [Nexus #9547](https://www.nexusmods.com/skyrimspecialedition/mods/9547) | Meshes über In-App-BodySlide bauen |

---

### Schritt 3B: Heruntergeladenes Modpack auf dem PC prüfen & zusammenstellen
```bash
# 1. Prüfen, welche Mods schon da sind (und fehlende Nexus-Links anzeigen)
python3 scripts/build-packs.py modpack \
  --downloads-dir ~/skyrim-mod-downloads \
  --check-only

# 2. Fertigen Modpack-Ordner bauen (optional --include-adult und/oder --include-custom)
python3 scripts/build-packs.py modpack \
  --downloads-dir ~/skyrim-mod-downloads \
  --include-custom \
  --out-dir ./packs/se64-modpack

# Optional: Direkt per ADB nach /sdcard/Download/SE64-Modpack aufs Gerät schieben
python3 scripts/build-packs.py modpack \
  --downloads-dir ~/skyrim-mod-downloads \
  --include-custom \
  --out-dir ./packs/se64-modpack \
  --push-adb <ADB_SERIAL>
```

### Schritt 3C: Auf Android importieren & FNIS / BodySlide nativ ausführen
1. Kopiere `./packs/se64-modpack` nach `/sdcard/Download/SE64-Modpack/` (falls nicht schon per `--push-adb` übertragen).
2. Öffne **Skyrim SE (SE64)** → Tab **Mods** → **Modpack-Ordner importieren** → wähle `SE64-Modpack`.
3. Der integrierte Pre-Flight-Prüfer (`Se64ModpackAudit`) prüft alle `.zip`/`.7z`/`.rar`-Header in Sekunden, warnt vor PC-only SKSE-`.dll`-Mods und führt dich automatisch durch FOMOD-Auswahlen.
4. Nach dem Import:
   - **SKSE64** im Launcher aktivieren (für SkyUI / MCM-Mods).
   - Im Mods-Tab **FNIS ausführen** starten (wenn FNIS / XPMSSE / Animations-Mods installiert sind).
   - Im Mods-Tab **BodySlide** ausführen (wenn CBBE / 3BA / Rüstungs-Mods installiert sind).
   - Für Koop **`SE64Coop.esp`** ganz unten in der Ladereihenfolge belassen (alle Mitspieler müssen dieselbe aktive Plugin-Liste verwenden).

<p align="center">
  <img src="docs/icon.png" alt="Skyrim SE64 Android App Icon" width="160" />
</p>

# Skyrim SE Nativer ARM64 Android-Port (SE64)

[English (README.md)](README.md)

**SE64** ist ein quelloffener **nativer ARM64-Recompiler (Expert AOT + Lazy On-Device JIT), eine Android-Runtime und ein dedizierter Koop-Server** für *The Elder Scrolls V: Skyrim Special Edition* (GOG `1.6.1179.0`).

Das Projekt übersetzt deine legal erworbene Windows-Datei `SkyrimSE.exe` direkt in nativen ARM64-Android-Code – **ohne Wine, ohne Box64 und ohne x86-Emulator-Overhead** – kombiniert mit Vulkan-Rendering über DXVK-Native, einem zweisprachigen Android-Launcher (Deutsch & Englisch), integriertem Mod-Manager / SKSE64-Support sowie einem autoritativen Rust-Koop-Server.

> [!IMPORTANT]
> **Rechtlicher Hinweis / Bring Your Own Game (BYOG)**
> Dieses Repository enthält **keinerlei urheberrechtlich geschützte Spieldateien, Bethesda-Assets oder DirectX-Redistributables**.
> Du benötigst deine eigene, legal gekaufte Kopie von **GOG Skyrim Special Edition `1.6.1179.0`** (`SkyrimSE.exe` SHA-256 `9b0fc7880c4b12d436bfb59bcae64868f176dbc04010adbd9bc2ecb64bc8ed3f`).
> - **Lazy-JIT-APK (`--lazy` / `-Lazy`)**: **Direkt herunterladbar unter [GitHub Releases](https://github.com/zwaetschge/skyrim-se64-android/releases)** – 100 % Clean-Room (~67 MiB, komplett ohne `SkyrimSE.exe`, kein PC und kein Docker nötig). APK auf Android installieren, im Launcher den legal erworbenen GOG-Ordner (`1.6.1179.0`) + Mods auswählen und losspielen – Funktionen werden direkt auf dem Gerät per Cranelift-ARM64-JIT (inkl. nativer 128-Bit-NEON-Vektorisierung) in einen persistenten Cache kompiliert, ergänzt um 41 Clang-`-O2`-NEON-Hot-Kernels.
> - **Expert-AOT-APK (`--gog-dir` / `-GogDir`)**: Vollständiges statisches Clang-`-O2`-Recompile aller ~230.000 Funktionen auf dem PC für maximale Out-of-the-Box-Frametimes (inkl. `libse64jit.so` als Sicherheitsnetz). **Lade niemals Expert-AOT-APKs oder `libse64body*.so` / `libse64native.so` hoch**, da diese direkt aus deiner `SkyrimSE.exe` abgeleitet sind.

---

## Schnellstart-Download (ohne PC): Direkte Lazy-JIT-APK

1. Lade **`skyrim-se64-android-lazy.apk`** (~67 MiB) direkt unter **[GitHub Releases](https://github.com/zwaetschge/skyrim-se64-android/releases/latest)** herunter und installiere sie auf deinem ARM64-Android-Gerät.
2. App öffnen, dem **Schnellstart-Banner** → **Spieldaten** folgen, deinen legal erworbenen **GOG-Skyrim-SE-`1.6.1179.0`-Ordner** (und optional einen Steam-AE-Ordner für die 70 Creation-Club-Pakete) wählen und auf **Bauen / Prüfen** tippen.
3. Auf **SPIELEN** tippen. Der erste Start baut einmalig den persistenten Geräte-JIT-Cache (`se64jit-v4`, Live-Fortschritt im Ladebildschirm); jeder weitere Start lädt in Sekunden direkt aus dem Cache.

---

## Zwei Editionen: Lazy JIT vs. Expert AOT

| | **Lazy JIT Edition** (`--lazy`) | **Expert AOT Edition** (`--gog-dir`) |
| :--- | :--- | :--- |
| **APK-Größe** | **~68 MiB** (100 % Clean-Room, keine Spielbytes) | ~2,4 GB (enthält statisch gelifteten ARM64-Code) |
| **PC-Build mit GOG nötig?** | **Nein** (ohne `SkyrimSE.exe` in wenigen Minuten baubar) | Ja (1–3 Std. AOT-Compile mit deinem GOG-Ordner) |
| **Ausführung** | On-Device **Cranelift-ARM64-JIT** + **persistenter Disk-Cache** + **41 SHA-256-verifizierte Clang-`-O2`-NEON-Hot-Kernels** + paralleler NT-Pfad (`128` direkte Win32-Imports & direkte D3D11-Bridge) | Alle ~230k Funktionen per **Clang `-O2`** vorkompiliert + paralleler NT-Pfad |
| **Erster Start** | Kompiliert benötigte Funktionen einmalig in den Geräte-Cache (~10–25 s); Folge-Starts laden direkt aus dem Cache (< 1 s warm) | Sofortiger Start (vorkompiliert) |
| **Mods / SKSE64 / Koop / Vulkan** | Identisch (volles DXVK-Native, 839 SKSE64-Natives, Mod-Manager, Koop) | Identisch |

---

## Screenshots (Direkt auf Android aufgenommen)

| Gemoddeter NPC-Dialog & Adaptives Touch-Layout | Ego-Perspektive, Magie & Beleuchtung (Vulkan / Adreno) |
| :---: | :---: |
| ![Gemoddeter NPC-Dialog & Touch-Layout](docs/screenshots/01-riverwood-modded-npc.jpg) | ![Ego-Perspektive im Schlafenden Riesen](docs/screenshots/02-first-person-magic-inn.jpg) |
| **In-Game Koop- & 3D-Voice-Menü in Flusswald** | **Live Koop-Item-Tausch zwischen Spielern** |
| ![In-Game Koop- & 3D-Voice-Menü](docs/screenshots/03-coop-drawer-riverwood.jpg) | ![Live Koop-Item-Tausch](docs/screenshots/04-coop-item-trade.jpg) |
| **Android-Launcher – Grafik, FSR & Steuerung** | **Integrierter Mod-Manager (BodySlide, FNIS, SKSE64)** |
| ![Android-Launcher Optionen](docs/screenshots/05-launcher-options.jpg) | ![Integrierter Android-Mod-Manager](docs/screenshots/06-launcher-mod-manager.jpg) |

---

## Funktionen

- **Statischer ARM64-Recompiler (`engine/`)**: Übersetzt `SkyrimSE.exe` per AOT-Kompilierung in nativen ARM64-Code (`libse64bodybaseline.so`, `libse64native.so`, `libse64_driver_exec.so`) inkl. 16-KiB-ELF-Ausrichtung, direktem D3D11-Multi-Draw-Batching sowie nativen ARM64/NEON-Kernels für Scene-Graph-Culling, Schatten-Akkumulation und Job-Scheduling (`nt_mnfix64.h`).
- **Vulkan-Grafik (`DXVK-Native`)**: Direct3D 11 -> Vulkan-Übersetzung kompiliert mit `-O2 -march=armv8.2-a+lse`, fusioniertem IB+VB0+DrawIndexed- und Constant-Buffer-Upload-Pfad, automatischem Fullscreen-`LOAD_OP_DONT_CARE`-Tile-Discard, 8×-AF-Cap, exakter FP32-Shader-Präzision sowie Adreno-Stabilitätsfixes (`d3d11.floatControls = False`, BGRA-Vertex-Swizzle, AHB-Presenter) für **natives 1920×1080 mit 60 FPS ohne FSR**.
- **Audio & Video**: Native SDL2/Android-Audioausgabe, vektorisierter XAudio2.7-Block-Mixer, statisches FFmpeg-Subset für Bink-Videos und xWMA-Audio, optional gelifteter Original-XAudio2.7-Hall (oder Näherungs-Hall als Fallback).
- **Android-App-Oberfläche (DE / EN) & Natives SKSE64**: Passt sich automatisch an die Android-Systemsprache an (Deutsch oder Englisch) mit **16:9 / 16:10 / 4:3 (Z Fold)**-Seitenverhältnissen + 50–100 % Render-Skala + optionalem FSR 1.0, FPS-Optionen, Touch-Steuerungs-Editor, Gamepad-Unterstützung, **1-Tap-In-Game-Konsole (`~`) + Bildschirmtastatur-Shortcut**, Mod-Manager (inkl. Joy-of-Perspective-/XPMSE-/Alternate-Conversation-Camera-Regeln), BodySlide-/FNIS-Integration, universellem Ego-Perspektiven-Body-ARMA-Guard und nativen ARM64-SKSE64-Runtimes (**839 Papyrus-Natives**: SkyUI/MCM Helper, JContainers, PapyrusUtil, PO3 Tweaks/Papyrus Extender, RaceMenu/SKEE, CBPC, FSMP, OAR + OAR-IED Conditions, Alternate Conversation Camera, SmoothCam 1.8.1, TrueHUD 1.1.10, Simple Dual Sheath / IED, Go to bed, Actor Limit Fix, Scrambled Bugs, HipGuard).
- **Dedizierter Koop-Server (`coop-server/`)**: Selbst gehosteter Rust-Server mit `se64coop://`-Einladungslinks, Live-Spieler-Synchronisation, gemeinsamer Welt, Item-Tausch zwischen Spielern und gemeinsamen NPC-Gesprächen im BG3-Stil.

---

## Voraussetzungen

### Build-Rechner (Windows 10/11, Linux, macOS oder WSL2)
- **Docker** (**Docker Desktop** unter Windows/macOS – muss installiert **und gestartet** sein; Docker Engine 24+ unter Linux)
- **RAM**: Mindestens 16 GB, **32 GB+ empfohlen** für den vollständigen AOT-Build (auf 16-GB-Rechnern `--jobs 4` / `-Jobs 4` nutzen)
- **Speicherplatz**: ca. 40 GB frei (Builder-Image + AOT-Build-Cache)
- **Spielkopie**: Legal erworbene **GOG Skyrim Special Edition `1.6.1179.0`** (Ordner mit `SkyrimSE.exe`, `Skyrim_Default.ini` und `Data/` – Steam `1.6.1170` passt nicht)
  - Optional: `XAudio2_7.dll` (`SHA-256: f8636ccc37bbfc84107992b60e4226eb7237417112267ed64b08f72983ac4314`) aus DirectX-Redistributables neben `SkyrimSE.exe` für den original gelifteten XAPO-Hall. Ohne diese Datei läuft der Build sauber mit dem Näherungs-Hall durch.

### Android-Gerät
- **ARM64 (`arm64-v8a`)** mit **Android 10 – 15** (API 29+)
- **Vulkan 1.1+ GPU** (getestet auf Qualcomm Adreno 730 / 8xx, z. B. Galaxy Tab S8 Ultra, AYN Odin 3)
- **Mindestens 8 GB RAM** (12 GB+ empfohlen für größere Mod-Listen)
- **ca. 18 GB freier interner Speicher** für die Vanilla-Spieldateien

---

## Schritt 1: APK aus deiner GOG-Kopie bauen

### Option A: Windows (PowerShell – Empfohlen)
1. **[Docker Desktop für Windows](https://www.docker.com/products/docker-desktop/)** installieren und starten (warten, bis der Status **Running** anzeigt).
2. **PowerShell** öffnen, Repository klonen und `build-apk.ps1` ausführen (**Pfade mit Leerzeichen immer in Anführungszeichen setzen**):

```powershell
git clone https://github.com/zwaetschge/skyrim-se64-android.git
cd skyrim-se64-android

# Lazy-JIT-APK (~68 MiB, Clean-Room, kein GOG-Ordner beim Build nötig):
.\scripts\build-apk.ps1 -Lazy

# ODER Expert-AOT-APK (vollständiges statisches Clang -O2 Recompile mit GOG-Ordner):
.\scripts\build-apk.ps1 -GogDir "C:\GOG Games\Skyrim Special Edition"
```
*(Auf 16-GB-RAM-PCs `-Jobs 4` anhängen. Alternativ funktioniert auch **Git Bash** mit `./scripts/build-apk.sh --lazy` oder `./scripts/build-apk.sh --gog-dir "C:/GOG Games/Skyrim Special Edition"` – Windows-Pfadkonvertierung passiert automatisch.)*

### Option B: Linux / macOS / WSL2
```bash
git clone https://github.com/zwaetschge/skyrim-se64-android.git
cd skyrim-se64-android

# Lazy-JIT-APK (~68 MiB, Clean-Room, ohne SkyrimSE.exe):
./scripts/build-apk.sh --lazy

# ODER Expert-AOT-APK (vollständiges statisches Clang -O2 Recompile):
./scripts/build-apk.sh --gog-dir "/pfad/zu/SkyrimSE-GOG"
```

### Option C: Kein PC? Privat über GitHub Actions bauen (BYOG)
Falls du keinen PC hast, kannst du deine APK komplett privat auf GitHub-Actions-Runnern bauen, ohne Spieldateien öffentlich zu teilen:
1. Repository auf GitHub **forken** (empfohlen: privater Fork bzw. Artifact direkt nach dem Download löschen).
2. **Nur diese 4 Dateien** aus deiner legalen GOG-`1.6.1179.0`-Kopie in ein `.zip`/`.7z` packen (`SkyrimSE.exe`, `Skyrim_Default.ini`, `d3dx9_42.dll`, `X3DAudio1_7.dll`, optional `XAudio2_7.dll`) und über eine eigene private Direkt-URL bereitstellen.
3. Im Fork unter **Settings -> Secrets and variables -> Actions -> New repository secret** ein Secret namens `BYOG_GOG_BUNDLE_URL` mit dieser privaten URL anlegen.
4. Im Tab **Actions** -> **Build APK (BYOG Private Cloud)** -> **Run workflow** starten (nutzt `--jobs 3` + vorgebautes Clean-Room-Builder-Image; die fertige private APK `skyrim-se64-android-apk` nach Fertigstellung herunterladen, automatische Löschung nach 3 Tagen).

Das Skript erledigt automatisch:
1. Bau (oder Pull per `--pull-image`) des sauberen Docker-Images `skyrim-se64-builder:latest` (Android NDK r27c, SDK 34, OpenJDK 17, Rust, Python/Capstone/Unicorn, FFmpeg 6.1.2, gepatchtes DXVK-Native + SDL2).
2. Prüfung der SHA-256-Prüfsumme deiner `SkyrimSE.exe` (GOG `1.6.1179.0`).
3. Kompilierung aller nativen Abhängigkeiten, Clean-Room `SE64Coop.esp`, Rust-Koop-Sidecar, statischer AOT-Spielbibliotheken, Driver und Android-UI komplett offline (`--network none`).
4. Paketierung, 16-KiB-Ausrichtung und Signatur der fertigen APK unter:
   ```text
   out/skyrim-se64-android.apk
   out/SHA256SUMS.txt
   ```

### Nützliche Build-Optionen
```bash
# CPU-Threads auf 16-GB-Rechnern begrenzen
./scripts/build-apk.sh --gog-dir "/pfad/zu/SkyrimSE-GOG" --jobs 4

# Vorgebautes Clean-Room-Builder-Image ziehen statt NDK/SDK/FFmpeg lokal zu bauen (~15 Min. schneller)
./scripts/build-apk.sh --gog-dir "/pfad/zu/SkyrimSE-GOG" \
  --pull-image ghcr.io/zwaetschge/skyrim-se64-builder:latest

# Eigenen Android-Release-Keystore verwenden (sonst lokaler Debug-Keystore in work/)
./scripts/build-apk.sh --gog-dir "/pfad/zu/SkyrimSE-GOG" \
  --keystore /pfad/zu/release.jks \
  --key-alias mein-key --ks-pass pass:geheim --key-pass pass:geheim

# Einzelne Build-Phase ausführen (deps | esp | sidecar | lift | java | apk | all)
./scripts/build-apk.sh --gog-dir "/pfad/zu/SkyrimSE-GOG" --stage deps
```

> [!NOTE]
> Die Phase `lift` übersetzt und kompiliert alle ~230.000 Funktionen von `SkyrimSE.exe` statisch nach ARM64. Plane dafür je nach CPU **1–3 Stunden** ein (Zwischenergebnisse werden in `work/` gecacht).

### Häufige Build-Fehler & Lösungen
- **`docker: command not found` / Daemon läuft nicht**: [Docker Desktop](https://www.docker.com/products/docker-desktop/) installieren, **starten** und danach PowerShell / Git Bash neu öffnen.
- **`SkyrimSE.exe not found` (Windows / Git Bash)**: Pfade mit Leerzeichen in Anführungszeichen setzen (`"C:\GOG Games\Skyrim Special Edition"`), auf den Hauptordner (nicht `Data\`) zeigen oder PowerShell (`.\scripts\build-apk.ps1`) verwenden.
- **Nach `Resolving deltas: 100%, done.` passiert nichts mehr**: `git clone` lädt nur den Quellcode herunter. Danach mit `cd skyrim-se64-android` in den Ordner wechseln und `build-apk.ps1` bzw. `build-apk.sh` starten.
- **Packs (`build-packs.py`) gebaut, aber keine APK im `out/`-Ordner**: `build-packs.py` packt nur die Spiel-Assets (`Data/`); die APK selbst entsteht in Schritt 1 über Docker (`build-apk.ps1` / `build-apk.sh`).

---

## Schritt 2: SE-Basispack, AE-Upgrade-Pack & Community-Modpack bauen

Die vollständige Schritt-für-Schritt-Anleitung inklusive geprüfter Nexus-Mods-Download-Links findest du in **[docs/PACKS-AND-MODS.de.md](docs/PACKS-AND-MODS.de.md)**:

- **Skyrim SE Basispack** (nur benötigte Sprach-BSAs mitnehmen → spart ~12 GiB; direkt über das In-App-Setup importierbar):
  ```bash
  python3 scripts/build-packs.py se --gog-dir /pfad/zu/SkyrimSE-GOG --lang de,en --out-dir ./packs/se64-se-base
  ```
- **Anniversary Edition (AE) Upgrade-Pack** (paketiert exakt alle 70 AE-Creations / 140 Dateien aus GOG AE oder Steam AE; im Android-Launcher jederzeit AN/AUS schaltbar):
  ```bash
  python3 scripts/build-packs.py ae --ae-dir "/pfad/zu/Skyrim Anniversary Edition" --out-dir ./packs/se64-ae-pack
  ```
- **Community-Modpack** (Mods selbst anhand der Liste in [docs/PACKS-AND-MODS.de.md](docs/PACKS-AND-MODS.de.md) laden, prüfen & für den 1-Klick-Import in der Android-App zusammenstellen):
  ```bash
  python3 scripts/build-packs.py modpack --downloads-dir ~/skyrim-mod-downloads --out-dir ./packs/se64-modpack
  ```

### Direkte ADB-Übertragung (Alternative)
```bash
adb install -r out/skyrim-se64-android.apk

./scripts/prepare-game-files.sh \
  --gog-dir /pfad/zu/SkyrimSE-GOG \
  --serial <ADB_GERAETE_SERIAL>
```
Erteile beim ersten Start die Berechtigung **„Zugriff auf alle Dateien“** (`MANAGE_EXTERNAL_STORAGE`), damit die Engine `/sdcard/Android/obb/com.plum.se64/run/` lesen kann.

---

## Schritt 3: Einstellungen & Mods in der App

Starte **Skyrim SE (SE64)** auf deinem Android-Gerät:
- **Sprache**: Richtet sich automatisch nach der Android-Systemsprache (`de` -> Deutsch, sonst Englisch).
- **Grafik & Leistung**: Auflösung, Seitenverhältnis, FPS-Limit und Vulkan/Adreno-Optionen direkt im Launcher einstellbar.
- **Mod-Manager**: `.zip`- / `.7z`-Mods importieren, Ladereihenfolge verwalten, SKSE64 aktivieren sowie BodySlide-/FNIS-Workflows direkt nutzen.
- **Steuerung**: Volle Gamepad-Unterstützung (Bluetooth/USB) sowie frei anpassbarer Touch-Steuerungs-Editor.

---

## Schritt 4: Eigenen Koop-Server betreiben (Optional)

Du kannst deinen eigenen Skyrim-Koop-Server auf jedem Linux-/Docker-System starten:

```bash
cd coop-server
sh scripts/gen-secrets.sh
COOP_BIND=0.0.0.0 COOP_PUBLIC_ADDR=<deine-lan-oder-tailscale-ip>:27500 \
  docker compose -f ../docker/docker-compose.coop.yml up -d
```

- Standard-Port: **`27500/udp`** (QUIC / TLS 1.3).
- Port `27500/udp` freigeben (oder per Tailscale/WireGuard verbinden), Einladungslink (`se64coop://...`) generieren und im **Koop**-Tab des Android-Launchers eintragen.
- Alle Spieler teilen sich dieselbe Welt inklusive Bewegungs-/Animations-Sync, Item-Tausch und gemeinsamen NPC-Gesprächen.

---

## Repository-Struktur

```text
.
├── engine/                 # Statischer x86-64->ARM64 Recompiler, Runtime, D3D11/DXVK-Bridges, Android-App
├── coop-server/            # Autoritativer Rust-Koop-Server + Android Client-Sidecar
├── docker/
│   ├── Dockerfile.builder  # Reproduzierbares Clean-Room-Docker-Image für den APK-Build
│   └── docker-compose.coop.yml # Docker-Compose-Stack für den Koop-Server
├── patches/
│   └── dxvk-android-se64.patch # Minimale DXVK-Native Android-Patches auf Upstream-Basis
├── .github/workflows/      # Clean-Room GHCR-Builder & privater BYOG-Cloud-APK-Workflow
├── scripts/
│   ├── build-apk.sh        # Linux / macOS / WSL2 / Git Bash Docker-APK-Build-Skript
│   ├── build-apk.ps1       # Natives Windows-PowerShell Docker-APK-Build-Skript
│   ├── build-inside-docker.sh  # 8-stufige reproduzierbare Build-Pipeline im Container
│   ├── prepare-game-files.sh   # GOG-Prüfung & Übertragung der Spieldateien aufs Android-Gerät
│   └── audit-clean-tree.py # IP- & Privacy-Audit (prüft auf 0 Spielassets / 0 private Pfade)
├── LICENSE                 # MIT-Lizenz
└── THIRD_PARTY_NOTICES.md  # Hinweise & Lizenzen zu Drittanbieter-Komponenten
```

### Sauberkeits-Prüfung vor einem Upload / PR
```bash
python3 scripts/audit-clean-tree.py
```

---

## Lizenz & Hinweise

- SE64 Recompiler, Runtime, Android-App und Koop-Server stehen unter der **MIT-Lizenz** (siehe [LICENSE](LICENSE)).
- Eingebundene Open-Source-Komponenten (DXVK-Native, SDL2, Berkeley SoftFloat-3e, FFmpeg 6.1.2, Rust-Crates) behalten ihre jeweiligen Lizenzen – siehe [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
- *The Elder Scrolls V: Skyrim* ist eine eingetragene Marke von ZeniMax Media Inc. / Bethesda Softworks LLC. Dieses Projekt ist ein unabhängiges Open-Source-Clean-Room-Werkzeug und steht in keiner Verbindung zu Bethesda, ZeniMax oder GOG.

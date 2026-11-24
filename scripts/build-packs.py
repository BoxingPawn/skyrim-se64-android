#!/usr/bin/env python3
"""SE64 Pack Builder: build clean, reproducible SE Base, AE Upgrade, and Community Modpacks.

Zero copyrighted game files or third-party mod archives are shipped in this repository.
This script packages ONLY files supplied locally by the user:

  1) SE Base Pack (`se`):
     Verifies GOG Skyrim SE 1.6.1179.0 (`SkyrimSE.exe` SHA-256), includes required DirectX
     redistributable CABs/DLLs, `Skyrim.ccc`, `Skyrim_Default.ini`, core ESMs, free SE
     creations, BSAs, and ONLY the user-selected voice language(s) (saves ~12 GB!).
     The output folder/ZIP is directly importable via SE64 Android Launcher -> Setup Game Files.

  2) Anniversary Edition Upgrade Pack (`ae`):
     Extracts and verifies the exact 70 Anniversary Edition Upgrade Creations (140 files:
     70 .esm/.esl + 70 .bsa) from the user's legally owned GOG AE or Steam AE `Data/` folder,
     normalizing filenames to canonical `Skyrim.ccc` casing. Directly importable via
     SE64 Android Launcher -> Import AE Upgrade (supports atomic ON/OFF toggle).

  3) Community Modpack Assembler (`modpack`):
     Audits a folder of user-downloaded Nexus Mods archives (.zip/.7z/.rar) against
     `docs/modlist.json`, reports present vs missing downloads with direct Nexus links,
     and assembles a clean transfer folder ready for SE64 Android Launcher ->
     Mods -> Import Modpack Folder.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
import zipfile
from pathlib import Path

PINNED_GOG_EXE_SHA256 = "9b0fc7880c4b12d436bfb59bcae64868f176dbc04010adbd9bc2ecb64bc8ed3f"

CORE_SE_FILES = [
    "Skyrim.esm",
    "Update.esm",
    "Dawnguard.esm",
    "HearthFires.esm",
    "Dragonborn.esm",
    "Skyrim - Animations.bsa",
    "Skyrim - Interface.bsa",
    "Skyrim - Meshes0.bsa",
    "Skyrim - Meshes1.bsa",
    "Skyrim - Misc.bsa",
    "Skyrim - Shaders.bsa",
    "Skyrim - Sounds.bsa",
    "Skyrim - Textures0.bsa",
    "Skyrim - Textures1.bsa",
    "Skyrim - Textures2.bsa",
    "Skyrim - Textures3.bsa",
    "Skyrim - Textures4.bsa",
    "Skyrim - Textures5.bsa",
    "Skyrim - Textures6.bsa",
    "Skyrim - Textures7.bsa",
    "Skyrim - Textures8.bsa",
    "MarketplaceTextures.bsa",
]

FREE_SE_CREATIONS = [
    "ccBGSSSE001-Fish.esm",
    "ccBGSSSE001-Fish.bsa",
    "ccBGSSSE025-AdvDSGS.esm",
    "ccBGSSSE025-AdvDSGS.bsa",
    "ccBGSSSE037-Curios.esl",
    "ccBGSSSE037-Curios.bsa",
    "ccQDRSSE001-SurvivalMode.esl",
    "ccQDRSSE001-SurvivalMode.bsa",
    "_ResourcePack.esl",
    "_ResourcePack.bsa",
]

# Exact 70 Anniversary Edition Upgrade creations (matches Se64GameBuilder.AE_UPGRADE_PLUGINS)
AE_UPGRADE_PLUGINS = [
    "ccASVSSE001-ALMSIVI.esm",
    "ccBGSSSE002-ExoticArrows.esl",
    "ccBGSSSE003-Zombies.esl",
    "ccBGSSSE004-RuinsEdge.esl",
    "ccBGSSSE005-Goldbrand.esl",
    "ccBGSSSE006-StendarsHammer.esl",
    "ccBGSSSE007-Chrysamere.esl",
    "ccBGSSSE010-PetDwarvenArmoredMudcrab.esl",
    "ccBGSSSE011-HrsArmrElvn.esl",
    "ccBGSSSE012-HrsArmrStl.esl",
    "ccBGSSSE014-SpellPack01.esl",
    "ccBGSSSE019-StaffofSheogorath.esl",
    "ccBGSSSE020-GrayCowl.esl",
    "ccBGSSSE021-LordsMail.esl",
    "ccMTYSSE001-KnightsoftheNine.esl",
    "ccTWBSSE001-PuzzleDungeon.esm",
    "ccEEJSSE001-Hstead.esm",
    "ccQDRSSE002-Firewood.esl",
    "ccBGSSSE018-Shadowrend.esl",
    "ccBGSSSE035-PetNHound.esl",
    "ccFSVSSE001-Backpacks.esl",
    "ccEEJSSE002-Tower.esl",
    "ccEDHSSE001-NorJewel.esl",
    "ccVSVSSE002-Pets.esl",
    "ccBGSSSE034-MntUni.esl",
    "ccBGSSSE045-Hasedoki.esl",
    "ccBGSSSE008-Wraithguard.esl",
    "ccBGSSSE036-PetBWolf.esl",
    "ccFFBSSE001-ImperialDragon.esl",
    "ccMTYSSE002-VE.esl",
    "ccBGSSSE043-CrossElv.esl",
    "ccVSVSSE001-Winter.esl",
    "ccEEJSSE003-Hollow.esl",
    "ccBGSSSE016-Umbra.esm",
    "ccBGSSSE031-AdvCyrus.esm",
    "ccBGSSSE038-BowofShadows.esl",
    "ccBGSSSE040-AdvObGobs.esl",
    "ccBGSSSE050-BA_Daedric.esl",
    "ccBGSSSE052-BA_Iron.esl",
    "ccBGSSSE054-BA_Orcish.esl",
    "ccBGSSSE058-BA_Steel.esl",
    "ccBGSSSE059-BA_Dragonplate.esl",
    "ccBGSSSE061-BA_Dwarven.esl",
    "ccPEWSSE002-ArmsOfChaos.esl",
    "ccBGSSSE041-NetchLeather.esl",
    "ccEDHSSE002-SplKntSet.esl",
    "ccBGSSSE064-BA_Elven.esl",
    "ccBGSSSE063-BA_Ebony.esl",
    "ccBGSSSE062-BA_DwarvenMail.esl",
    "ccBGSSSE060-BA_Dragonscale.esl",
    "ccBGSSSE056-BA_Silver.esl",
    "ccBGSSSE055-BA_OrcishScaled.esl",
    "ccBGSSSE053-BA_Leather.esl",
    "ccBGSSSE051-BA_DaedricMail.esl",
    "ccBGSSSE057-BA_Stalhrim.esl",
    "ccBGSSSE066-Staves.esl",
    "ccBGSSSE067-DaedInv.esm",
    "ccBGSSSE068-Bloodfall.esl",
    "ccBGSSSE069-Contest.esl",
    "ccVSVSSE003-NecroArts.esl",
    "ccVSVSSE004-BeAFarmer.esl",
    "ccFFBSSE002-CrossbowPack.esl",
    "ccBGSSSE013-Dawnfang.esl",
    "ccRMSSSE001-NecroHouse.esl",
    "ccEDHSSE003-Redguard.esl",
    "ccEEJSSE004-Hall.esl",
    "ccEEJSSE005-Cave.esm",
    "ccKRTSSE001_Altar.esl",
    "ccCBHSSE001-Gaunt.esl",
    "ccAFDSSE001-DweSanctuary.esm",
]

DIRECTX_REDIST_SOURCES = [
    ("__redist/DirectX/Aug2009_d3dx9_42_x64.cab", "Aug2009_d3dx9_42_x64.cab", "d3dx9_42.dll"),
    ("__redist/DirectX/Feb2010_X3DAudio_x64.cab", "Feb2010_X3DAudio_x64.cab", "X3DAudio1_7.dll"),
]

ARCHIVE_EXTS = (".zip", ".7z", ".rar")


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def index_dir_ci(directory: Path) -> dict[str, Path]:
    if not directory.is_dir():
        return {}
    return {p.name.lower(): p for p in directory.iterdir() if p.is_file()}


def fmt_gb(nbytes: int) -> str:
    return f"{nbytes / (1024 ** 3):.2f} GiB"


def emit_pack(files: list[tuple[Path, str]], out_dir: Path | None, zip_path: Path | None, dry_run: bool) -> None:
    total_bytes = sum(src.stat().st_size for src, _ in files)
    print(f"Pack summary: {len(files)} files, {fmt_gb(total_bytes)}")
    if dry_run:
        print("DRY RUN: no files copied.")
        return

    if out_dir is not None:
        out_dir.mkdir(parents=True, exist_ok=True)
        for src, rel in files:
            dst = out_dir / rel
            dst.parent.mkdir(parents=True, exist_ok=True)
            if dst.exists() and dst.stat().st_size == src.stat().st_size:
                continue
            shutil.copy2(src, dst)
        print(f"Wrote pack folder: {out_dir}")

    if zip_path is not None:
        zip_path.parent.mkdir(parents=True, exist_ok=True)
        # BSA/archive payloads are already compressed; ZIP_STORED is vastly faster & avoids double compression.
        with zipfile.ZipFile(zip_path, "w", compression=zipfile.ZIP_STORED, allowZip64=True) as zf:
            for src, rel in files:
                zf.write(src, arcname=rel)
        print(f"Wrote pack ZIP: {zip_path} ({fmt_gb(zip_path.stat().st_size)})")


def cmd_se(args: argparse.Namespace) -> int:
    gog = Path(args.gog_dir).resolve()
    exe = gog / "SkyrimSE.exe"
    if not exe.is_file():
        print(f"ERROR: {exe} not found.", file=sys.stderr)
        return 2

    print("Verifying GOG SkyrimSE.exe (1.6.1179.0) SHA-256...")
    got_sha = sha256_file(exe)
    if got_sha != PINNED_GOG_EXE_SHA256:
        print(f"ERROR: SHA-256 mismatch!\n  Expected: {PINNED_GOG_EXE_SHA256}\n  Found:    {got_sha}", file=sys.stderr)
        return 2
    print(f"  OK: {got_sha}")

    data_dir = gog / "Data"
    if not data_dir.is_dir():
        print(f"ERROR: {data_dir} not found.", file=sys.stderr)
        return 2

    root_ci = index_dir_ci(gog)
    data_ci = index_dir_ci(data_dir)
    pack: list[tuple[Path, str]] = [(exe, "SkyrimSE.exe")]

    for top_name in ("Skyrim.ccc", "Skyrim_Default.ini"):
        hit = root_ci.get(top_name.lower())
        if hit:
            pack.append((hit, top_name))
        else:
            print(f"WARNING: {top_name} not found in {gog}")

    # Locate DirectX redistributable CABs or DLLs (needed by SE64 on-device runtime builder)
    for rel_cab, cab_name, dll_name in DIRECTX_REDIST_SOURCES:
        candidates = [
            gog / rel_cab,
            gog / "DirectX" / cab_name,
            gog / cab_name,
            gog / dll_name,
        ]
        found = next((c for c in candidates if c.is_file()), None)
        if found:
            dst_rel = rel_cab if found.name.lower().endswith(".cab") else found.name
            pack.append((found, dst_rel))
        else:
            print(f"WARNING: Neither {rel_cab} nor {dll_name} found in {gog}. "
                  f"In-app Game Builder needs DirectX redist CABs/DLLs.")

    missing_core: list[str] = []
    for name in CORE_SE_FILES + FREE_SE_CREATIONS:
        hit = data_ci.get(name.lower())
        if hit:
            pack.append((hit, f"Data/{name}"))
        else:
            missing_core.append(name)

    if missing_core:
        print(f"ERROR: Missing required SE Data files: {', '.join(missing_core)}", file=sys.stderr)
        return 2

    # Voice language BSAs (default: en,de to save ~12 GiB compared to copying all 8 languages)
    langs = [x.strip().lower() for x in args.lang.split(",") if x.strip()]
    voices_added = []
    for lang in langs:
        vname = f"Skyrim - Voices_{lang}0.bsa"
        hit = data_ci.get(vname.lower())
        if hit:
            pack.append((hit, f"Data/{vname}"))
            voices_added.append(lang)
        else:
            print(f"WARNING: Voice BSA for language '{lang}' ({vname}) not found in {data_dir}")
    if not voices_added:
        print("ERROR: At least one valid Voice BSA is required (e.g. --lang en or --lang de,en).", file=sys.stderr)
        return 2

    # Optional Video/ folder (intro Bink)
    video_dir = data_dir / "Video"
    if video_dir.is_dir():
        for vf in sorted(video_dir.rglob("*")):
            if vf.is_file():
                rel = vf.relative_to(data_dir).as_posix()
                pack.append((vf, f"Data/{rel}"))

    print(f"SE Base Pack verified: {len(CORE_SE_FILES)} core files, {len(FREE_SE_CREATIONS)} free SE creations, voices={voices_added}")
    emit_pack(pack, Path(args.out_dir) if args.out_dir else None, Path(args.zip) if args.zip else None, args.dry_run)

    if args.push_adb and not args.dry_run:
        if not args.out_dir:
            print("ERROR: --push-adb requires --out-dir.", file=sys.stderr)
            return 2
        remote = "/sdcard/Download/SE64-SE-Base-Pack"
        print(f"Pushing SE Base Pack to {args.push_adb}:{remote} (import in SE64 Launcher -> Setup Game Files)...")
        subprocess.run(["adb", "-s", args.push_adb, "shell", f"mkdir -p '{remote}'"], check=True)
        subprocess.run(["adb", "-s", args.push_adb, "push", f"{args.out_dir}/.", remote], check=True)
        print(f"DONE! Open SE64 Launcher -> Setup Game Files and select '{remote}'.")
    return 0


def cmd_ae(args: argparse.Namespace) -> int:
    ae_root = Path(args.ae_dir).resolve()
    data_dir = ae_root / "Data" if (ae_root / "Data").is_dir() else ae_root
    if not data_dir.is_dir():
        print(f"ERROR: Directory not found: {data_dir}", file=sys.stderr)
        return 2

    data_ci = index_dir_ci(data_dir)
    pack: list[tuple[Path, str]] = []
    missing_plugins: list[str] = []
    missing_bsas: list[str] = []

    for plug in AE_UPGRADE_PLUGINS:
        stem = plug.rsplit(".", 1)[0]
        bsa = f"{stem}.bsa"
        p_hit = data_ci.get(plug.lower())
        b_hit = data_ci.get(bsa.lower())
        if p_hit:
            pack.append((p_hit, f"Data/{plug}"))
        else:
            missing_plugins.append(plug)
        if b_hit:
            pack.append((b_hit, f"Data/{bsa}"))
        else:
            missing_bsas.append(bsa)

    found_plugins = len(AE_UPGRADE_PLUGINS) - len(missing_plugins)
    found_bsas = len(AE_UPGRADE_PLUGINS) - len(missing_bsas)
    print(f"AE Upgrade scan in {data_dir}: {found_plugins}/70 plugins, {found_bsas}/70 BSAs found ({len(pack)}/140 files)")

    if missing_plugins or missing_bsas:
        print(f"NOTE: Missing {len(missing_plugins)} plugins and {len(missing_bsas)} BSAs.")
        if found_plugins == 0:
            print("ERROR: No Anniversary Edition Upgrade creations found in that folder.", file=sys.stderr)
            print("Make sure you point --ae-dir at a Skyrim Anniversary Edition installation (GOG AE or Steam AE).", file=sys.stderr)
            return 2
        if not args.allow_partial:
            print("First missing items:", ", ".join((missing_plugins + missing_bsas)[:8]), file=sys.stderr)
            print("Re-run with --allow-partial to package an incomplete subset anyway.", file=sys.stderr)
            return 2

    emit_pack(pack, Path(args.out_dir) if args.out_dir else None, Path(args.zip) if args.zip else None, args.dry_run)

    if args.push_adb and not args.dry_run:
        if not args.out_dir:
            print("ERROR: --push-adb requires --out-dir.", file=sys.stderr)
            return 2
        remote = "/sdcard/Android/obb/com.plum.se64/run/Game/Data"
        print(f"Pushing {len(pack)} AE files directly into {args.push_adb}:{remote} ...")
        subprocess.run(["adb", "-s", args.push_adb, "shell", f"mkdir -p '{remote}'"], check=True)
        subprocess.run(["adb", "-s", args.push_adb, "push", f"{args.out_dir}/Data/.", remote], check=True)
        print("DONE! Anniversary Edition creations installed. Toggle ON/OFF anytime in the SE64 Launcher.")
    return 0


def cmd_modpack(args: argparse.Namespace) -> int:
    repo_root = Path(__file__).resolve().parent.parent
    manifest_path = Path(args.manifest) if args.manifest else repo_root / "docs" / "modlist.json"
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))

    dl_dir = Path(args.downloads_dir).resolve()
    if not dl_dir.is_dir():
        print(f"ERROR: Downloads directory not found: {dl_dir}", file=sys.stderr)
        return 2

    archives = sorted(
        [p for p in dl_dir.rglob("*") if p.is_file() and p.suffix.lower() in ARCHIVE_EXTS],
        key=lambda p: p.name.lower(),
    )
    print(f"Found {len(archives)} mod archive(s) in {dl_dir}")

    matched_archives: dict[Path, str] = {}
    missing_required: list[dict] = []
    missing_optional: list[dict] = []
    matched_plugins: list[str] = []

    for cat in manifest["categories"]:
        if cat["id"] == "optional_adult" and not args.include_adult:
            continue
        print(f"\n[{cat['title_en']}]")
        for mod in cat["mods"]:
            pats = [p.lower() for p in mod.get("archive_patterns", [])]
            hits = [a for a in archives if any(pat in a.name.lower() for pat in pats)]
            if hits:
                for h in hits:
                    matched_archives[h] = mod["id"]
                matched_plugins.extend(mod.get("plugins", []))
                names = ", ".join(h.name for h in hits[:3])
                more = f" (+{len(hits) - 3} more)" if len(hits) > 3 else ""
                print(f"  [OK]      {mod['name']} -> {names}{more}")
            else:
                tag = "MISSING" if mod["tier"] == "core" else "optional"
                print(f"  [{tag:7s}] {mod['name']} -> {mod['url']}")
                if mod["tier"] == "core":
                    missing_required.append(mod)
                else:
                    missing_optional.append(mod)

    unmatched = [a for a in archives if a not in matched_archives]
    if unmatched:
        print(f"\nAdditional custom archives in {dl_dir} ({len(unmatched)}):")
        for a in unmatched:
            print(f"  [CUSTOM]  {a.name}")

    print(
        f"\nSummary: {len(matched_archives)} matched archive(s), "
        f"{len(unmatched)} extra archive(s), "
        f"{len(missing_required)} missing core mod(s), "
        f"{len(missing_optional)} missing recommended/optional mod(s)."
    )

    if args.check_only:
        return 0 if not missing_required else 1

    selected = list(matched_archives.keys()) + (unmatched if args.include_custom else [])
    if not selected:
        print("ERROR: No archives to package. Download mods from docs/PACKS-AND-MODS.md first.", file=sys.stderr)
        return 2

    pack: list[tuple[Path, str]] = [(p, p.name) for p in sorted(selected, key=lambda x: x.name.lower())]
    emit_pack(pack, Path(args.out_dir) if args.out_dir else None, Path(args.zip) if args.zip else None, args.dry_run)

    # Write a clean reference loadorder hint alongside the folder
    if args.out_dir and not args.dry_run:
        out_path = Path(args.out_dir)
        lines = ["# Reference load order generated by SE64 scripts/build-packs.py"]
        seen: set[str] = set()
        for plug in matched_plugins:
            if plug.lower() not in seen:
                seen.add(plug.lower())
                lines.append("*" + plug)
        lines.append("*SE64Coop.esp")
        (out_path / "se64.plugins.reference").write_text("\n".join(lines) + "\n", encoding="utf-8")
        print(f"Wrote load-order reference: {out_path / 'se64.plugins.reference'}")

    if args.push_adb and not args.dry_run:
        if not args.out_dir:
            print("ERROR: --push-adb requires --out-dir.", file=sys.stderr)
            return 2
        remote = "/sdcard/Download/SE64-Modpack"
        print(f"Pushing modpack archives to {args.push_adb}:{remote} ...")
        subprocess.run(["adb", "-s", args.push_adb, "shell", f"mkdir -p '{remote}'"], check=True)
        subprocess.run(["adb", "-s", args.push_adb, "push", f"{args.out_dir}/.", remote], check=True)
        print(f"DONE! Open SE64 Launcher -> Mods -> Import Modpack Folder and select '{remote}'.")
    return 0


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)

    p_se = sub.add_parser("se", help="Package Skyrim SE Base Game files from your GOG 1.6.1179.0 folder")
    p_se.add_argument("--gog-dir", required=True, help="Path to GOG Skyrim SE 1.6.1179.0 install directory")
    p_se.add_argument("--lang", default="en,de", help="Comma-separated voice languages to include (default: en,de)")
    p_se.add_argument("--out-dir", help="Destination folder for the staged SE Base Pack")
    p_se.add_argument("--zip", help="Optional output ZIP archive path (ZIP_STORED)")
    p_se.add_argument("--push-adb", help="Optional ADB device serial to push staged pack to /sdcard/Download/")
    p_se.add_argument("--dry-run", action="store_true", help="Verify files & print size without copying")
    p_se.set_defaults(func=cmd_se)

    p_ae = sub.add_parser("ae", help="Package the 70 Anniversary Edition Upgrade creations (140 files)")
    p_ae.add_argument("--ae-dir", required=True, help="Path to GOG AE or Steam AE Skyrim folder (or its Data/ folder)")
    p_ae.add_argument("--out-dir", help="Destination folder for the AE Upgrade Pack")
    p_ae.add_argument("--zip", help="Optional output ZIP archive path (ZIP_STORED)")
    p_ae.add_argument("--push-adb", help="Optional ADB device serial to install AE files into Game/Data/")
    p_ae.add_argument("--allow-partial", action="store_true", help="Allow packaging if fewer than 70 AE creations exist")
    p_ae.add_argument("--dry-run", action="store_true", help="Verify files & print size without copying")
    p_ae.set_defaults(func=cmd_ae)

    p_mod = sub.add_parser("modpack", help="Verify & assemble your self-downloaded Nexus mod archives")
    p_mod.add_argument("--downloads-dir", required=True, help="Folder containing your downloaded .zip/.7z/.rar mods")
    p_mod.add_argument("--manifest", help="Custom modlist JSON (default: docs/modlist.json)")
    p_mod.add_argument("--include-adult", action="store_true", help="Include optional 18+ add-ons from modlist.json")
    p_mod.add_argument("--include-custom", action="store_true", help="Also copy extra unmatched archives from downloads-dir")
    p_mod.add_argument("--out-dir", help="Destination folder for the assembled Modpack")
    p_mod.add_argument("--zip", help="Optional output ZIP archive path (ZIP_STORED)")
    p_mod.add_argument("--push-adb", help="Optional ADB device serial to push modpack folder to /sdcard/Download/")
    p_mod.add_argument("--check-only", action="store_true", help="Only audit downloads and list missing Nexus links")
    p_mod.add_argument("--dry-run", action="store_true", help="Audit without copying")
    p_mod.set_defaults(func=cmd_modpack)

    args = ap.parse_args()
    return args.func(args)


if __name__ == "__main__":
    raise SystemExit(main())

package com.plum.se64;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.Comparator;
import java.util.LinkedHashMap;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.zip.CRC32;

/**
 * Pure-Java in-app FNIS / Havok behavior generator for Skyrim SE 64-bit ARM64 (zero Windows PC /
 * {@code GenerateFNISforUsers.exe} / {@code hkxcmd.exe} needed).
 *
 * <p>Scans enabled mod sources (always excluding {@code fnis-output} for strict idempotency),
 * parses {@code FNIS_*_List.txt}, links per-mod {@code FNIS_*_Behavior.hkx} into {@code 0_master.hkx},
 * compiles {@code ofa}/{@code fu}/{@code fuo} states into {@code mt_behavior.hkx}, generates
 * {@code Alternate Animations} ({@code XPMSE} etc.) across behavior graphs + {@code FNIS_aa2.pex},
 * registers all animation paths &amp; {@code SKELETON Arm Fix} into {@code defaultfemale/defaultmale.hkx},
 * extracts {@code -md} motion data into {@code animationdatasinglefile.txt}, and writes everything into
 * highest-priority managed mod {@code fnis-output}.
 */
public final class Se64FnisGenerator {
    public static final String GENERATED_MOD_ID = "fnis-output";
    private static final int MAX_IO_BYTES = 32 * 1024 * 1024;

    /* Verified 25-entry $B1$/$B0$ mask over the 99-bone hkbBoneWeightArray slots in defaultfemale/male.hkx */
    private static final int[] DEFAULT_BW_B1_GLOBAL_INDICES = {2, 3, 5, 8, 10, 20, 21, 22};

    /* Standard 54 FNIS Alternate Animation group names in ID order 0..53 (from Alternate_AnimationGroups.txt) */
    private static final String[] AA_GROUP_NAMES = {
        "_mtidle", "_1hmidle", "_2hmidle", "_2hwidle", "_bowidle", "_cbowidle", "_h2hidle", "_magidle", "_sneakidle", "_staffidle",
        "_mt", "_mtx", "_mtturn", "_1hmmt", "_2hmmt", "_2hwmt", "_magmt", "_magcastmt", "_sneakmt", "_1hmatk",
        "_1hmatkpow", "_1hmblock", "_1hmstag", "_2hmatk", "_2hmatkpow", "_2hmblock", "_2hmstag", "_2hwatk", "_2hwatkpow", "_2hwblock",
        "_2hwstag", "_bowatk", "_bowblock", "_h2hatk", "_h2hatkpow", "_h2hstag", "_magatk", "_1hmeqp", "_2hweqp", "_2hmeqp",
        "_axeeqp", "_boweqp", "_cboweqp", "_dageqp", "_h2heqp", "_maceqp", "_mageqp", "_stfeqp", "_shout", "_magcon",
        "_dw", "_jump", "_sprint", "_shield"
    };

    private Se64FnisGenerator() {}

    public interface ProgressCallback {
        void onProgress(int done, int total, String label);
    }

    public static final class FnisVarDef {
        public String name = "";
        public byte type = Se64HavokPackfile.VAR_TYPE_BOOL;
        public int initWordValue;
    }

    public static final class FnisAnimEntry {
        public String type = ""; // b, o, s, so, fu, fuo, +, ofa, pa, km
        public final Set<String> options = new LinkedHashSet<>();
        public String eventName = "";
        public String animFile = "";
        public String resolvedCharRelPath = "";
        public File resolvedDiskFile;
        public final List<String> animObjects = new ArrayList<>();
        public float duration;
        public boolean hasMotionData;
        public boolean acyclic;
        public boolean headTracking;
        public boolean animObjFlag;
        public final List<FnisAnimEntry> sequenceTail = new ArrayList<>();

        boolean hasOpt(String o) {
            return options.contains(o.toLowerCase(Locale.ROOT));
        }
    }

    public static final class TriggerSpec {
        public String eventName = "";
        public float localTime;
        public boolean relativeToEnd;
    }

    public static final class AaModDef {
        public String modName = "";
        public String prefix = "";
        public final LinkedHashMap<String, Integer> groupCounts = new LinkedHashMap<>();
        public final LinkedHashMap<String, List<TriggerSpec>> clipTriggers = new LinkedHashMap<>();
    }

    public static final class FnisModDef {
        public String modName = "";
        public String version = "";
        public File listFile;
        public File animDir;
        public File behaviorFile;
        public String behaviorRelPath = "";
        public final List<FnisAnimEntry> entries = new ArrayList<>();
        public final List<FnisVarDef> animVars = new ArrayList<>();
        public AaModDef aaMod;
        public int le32ClipCount;
        public int totalClipCount;
    }

    public static final class AaGroupSlot {
        public String groupName = "";
        public int groupId = -1;
        public int maxVanillaSlots;
        public final List<String> vanillaClips = new ArrayList<>();
    }

    public static final class WorkspaceScan {
        public File runDir;
        public boolean hasFnisBase;
        public boolean hasBsaFallback;
        public File animationsBsaFile;
        public int detectedBoneCount = 99;
        public int totalCustomAnimations;
        public int totalAaAnimations;
        public int totalLe32Warnings;
        public final List<FnisModDef> fnisMods = new ArrayList<>();
        public final List<FnisModDef> aaMods = new ArrayList<>();
        public final Map<String, File> baseFilesLower = new LinkedHashMap<>();
        public final Map<String, File> existingAnimFilesLower = new LinkedHashMap<>();
        public final List<String> sourceRootsSummary = new ArrayList<>();
    }

    public static final class GenerateOptions {
        public boolean skeletonArmFix = true;
        public boolean enableAlternateAnims = true;
        public boolean includeMotionData = true;
        public ProgressCallback progressCb;
    }

    public static final class GenerateResult {
        public Se64VortexCatalog.ManagedMod outputMod;
        public int modsProcessed;
        public int animationsRegistered;
        public int behaviorsWritten;
        public int offsetArmCount;
        public int furnitureGroupCount;
        public int aaSetsGenerated;
        public int motionEntriesWritten;
        public int skeletonBonesApplied = 99;
        public int pexScriptsPatched;
        public final List<String> warnings = new ArrayList<>();
        public String error = "";
    }

    /* ==================== Clean Idempotent Workspace Scanner ==================== */

    public static WorkspaceScan scanWorkspace(File runDir, Se64VortexCatalog.VortexState state) {
        WorkspaceScan scan = new WorkspaceScan();
        scan.runDir = runDir;
        if (runDir == null || !runDir.isDirectory()) return scan;

        File bsaCandidate = new File(new File(new File(runDir, "Game"), "Data"), "Skyrim - Animations.bsa");
        if (bsaCandidate.isFile()) {
            scan.hasBsaFallback = true;
            scan.animationsBsaFile = bsaCandidate;
        }

        List<File> sourceRoots = collectCleanSourceRoots(runDir, state);
        if (sourceRoots.isEmpty()) return scan;

        Map<String, FnisModDef> modsByNameLower = new LinkedHashMap<>();
        for (File root : sourceRoots) {
            scan.sourceRootsSummary.add(root.getName());
            indexSourceRoot(root, scan, modsByNameLower);
        }

        // Fallback: look for FNIS_*_Behavior.hkx matching mods that didn't have it in same root
        scan.fnisMods.addAll(modsByNameLower.values());
        Collections.sort(scan.fnisMods, new Comparator<FnisModDef>() {
            @Override public int compare(FnisModDef a, FnisModDef b) {
                if ("FNISBase".equalsIgnoreCase(a.modName) && !"FNISBase".equalsIgnoreCase(b.modName)) return -1;
                if (!"FNISBase".equalsIgnoreCase(a.modName) && "FNISBase".equalsIgnoreCase(b.modName)) return 1;
                return a.modName.compareToIgnoreCase(b.modName);
            }
        });

        for (FnisModDef fm : scan.fnisMods) {
            if (fm.behaviorFile == null) {
                String key = ("meshes/actors/character/behaviors/fnis_" + fm.modName + "_behavior.hkx")
                        .toLowerCase(Locale.ROOT);
                File bf = scan.baseFilesLower.get(key);
                if (bf != null && bf.isFile()) {
                    fm.behaviorFile = bf;
                    fm.behaviorRelPath = "Behaviors\\FNIS_" + fm.modName + "_Behavior.hkx";
                }
            }
            if (fm.aaMod != null && !fm.aaMod.groupCounts.isEmpty()) {
                scan.aaMods.add(fm);
                for (int c : fm.aaMod.groupCounts.values()) scan.totalAaAnimations += c;
            }
            scan.totalCustomAnimations += fm.entries.size();
            scan.totalLe32Warnings += fm.le32ClipCount;
        }

        scan.hasFnisBase = scan.baseFilesLower.containsKey("meshes/actors/character/behaviors/0_master.hkx")
                && scan.baseFilesLower.containsKey("meshes/actors/character/behaviors/mt_behavior.hkx")
                && scan.baseFilesLower.containsKey("meshes/actors/character/characters female/defaultfemale.hkx");
        return scan;
    }

    private static List<File> collectCleanSourceRoots(File runDir, Se64VortexCatalog.VortexState state) {
        List<File> roots = new ArrayList<>();
        if (state != null && !state.modsById.isEmpty()) {
            Se64VortexCatalog.ModProfile prof = state.activeProfile();
            for (String modId : prof.enabledModIds) {
                if (GENERATED_MOD_ID.equalsIgnoreCase(modId) || "bodyslide-output".equalsIgnoreCase(modId)) {
                    continue;
                }
                File fdir = Se64VortexCatalog.modFilesDir(runDir, modId);
                if (fdir.isDirectory()) roots.add(fdir);
            }
            return roots;
        }
        File modsDir = findChildCI(runDir, "Mods");
        if (modsDir != null && modsDir.isDirectory()) roots.add(modsDir);
        return roots;
    }

    private static void indexSourceRoot(
            File root, WorkspaceScan scan, Map<String, FnisModDef> modsByNameLower) {
        List<File> allFiles = new ArrayList<>();
        collectFilesRecursive(root, allFiles);
        Collections.sort(allFiles, new Comparator<File>() {
            @Override public int compare(File a, File b) {
                return a.getPath().compareToIgnoreCase(b.getPath());
            }
        });

        String base = root.getPath();
        for (File f : allFiles) {
            String rel = relativeTo(base, f);
            if (rel == null) continue;
            String low = rel.toLowerCase(Locale.ROOT);
            scan.baseFilesLower.put(low, f);
            if (low.startsWith("meshes/actors/character/animations/") && low.endsWith(".hkx")) {
                String sub = rel.substring("meshes/actors/character/".length());
                scan.existingAnimFilesLower.put(sub.toLowerCase(Locale.ROOT).replace('\\', '/'), f);
            }

            if (low.endsWith("skeleton_female.hkx") || low.endsWith("skeleton.hkx")) {
                if (low.contains("character assets")) {
                    try {
                        int bc = Se64HavokPackfile.readSkeletonBoneCount(readFileBounded(f, MAX_IO_BYTES));
                        if (bc > scan.detectedBoneCount) scan.detectedBoneCount = bc;
                    } catch (Exception ignore) {}
                }
            }

            if (low.startsWith("meshes/actors/character/animations/") && low.endsWith("_list.txt")) {
                String nameLeaf = f.getName();
                if (nameLeaf.toLowerCase(Locale.ROOT).startsWith("fnis_")) {
                    String modName = f.getParentFile() != null ? f.getParentFile().getName() : "";
                    if (modName.isEmpty()) {
                        modName = nameLeaf.substring(5, nameLeaf.length() - "_List.txt".length());
                    }
                    try {
                        FnisModDef def = parseFnisListFile(modName, f);
                        modsByNameLower.put(modName.toLowerCase(Locale.ROOT), def);
                    } catch (Exception ignore) {}
                }
            }
        }
    }

    /* ==================== FNIS_*_List.txt Parser ==================== */

    public static FnisModDef parseFnisListFile(String modName, File listFile) throws IOException {
        String txt = new String(readFileBounded(listFile, MAX_IO_BYTES), StandardCharsets.UTF_8);
        FnisModDef def = new FnisModDef();
        def.modName = modName;
        def.listFile = listFile;
        def.animDir = listFile.getParentFile();

        Map<String, File> diskClipsByLower = new LinkedHashMap<>();
        if (def.animDir != null && def.animDir.isDirectory()) {
            List<File> clips = new ArrayList<>();
            collectFilesRecursive(def.animDir, clips);
            String abase = def.animDir.getPath();
            for (File cf : clips) {
                if (cf.getName().toLowerCase(Locale.ROOT).endsWith(".hkx")) {
                    String r = relativeTo(abase, cf);
                    if (r != null) diskClipsByLower.put(r.toLowerCase(Locale.ROOT), cf);
                    diskClipsByLower.putIfAbsent(cf.getName().toLowerCase(Locale.ROOT), cf);
                }
            }
        }

        FnisAnimEntry curHead = null;
        String[] lines = txt.split("\\r?\\n");
        for (String rawLine : lines) {
            int commentIdx = rawLine.indexOf('\'');
            String clean = (commentIdx >= 0 ? rawLine.substring(0, commentIdx) : rawLine).trim();
            if (clean.isEmpty()) continue;
            String[] tok = clean.split("\\s+");
            if (tok.length == 0) continue;
            String cmd = tok[0];
            String cmdLow = cmd.toLowerCase(Locale.ROOT);

            if ("version".equals(cmdLow)) {
                if (tok.length >= 2) def.version = tok[1];
                continue;
            }
            if ("animvar".equals(cmdLow)) {
                if (tok.length >= 4) {
                    FnisVarDef v = new FnisVarDef();
                    v.name = tok[1];
                    String tLow = tok[2].toLowerCase(Locale.ROOT);
                    if ("bool".equals(tLow)) v.type = Se64HavokPackfile.VAR_TYPE_BOOL;
                    else if ("real".equals(tLow) || "float".equals(tLow)) v.type = Se64HavokPackfile.VAR_TYPE_REAL;
                    else v.type = Se64HavokPackfile.VAR_TYPE_INT32;
                    try {
                        v.initWordValue = (v.type == Se64HavokPackfile.VAR_TYPE_REAL)
                                ? Float.floatToRawIntBits(Float.parseFloat(tok[3]))
                                : Integer.parseInt(tok[3]);
                    } catch (NumberFormatException ignore) {}
                    def.animVars.add(v);
                }
                continue;
            }
            if ("aaprefix".equals(cmdLow)) {
                if (tok.length >= 2) {
                    if (def.aaMod == null) def.aaMod = new AaModDef();
                    def.aaMod.modName = modName;
                    def.aaMod.prefix = tok[1];
                }
                continue;
            }
            if ("aaset".equals(cmdLow)) {
                if (tok.length >= 3) {
                    if (def.aaMod == null) def.aaMod = new AaModDef();
                    def.aaMod.modName = modName;
                    try {
                        int cnt = Integer.parseInt(tok[2]);
                        if (cnt > 0) def.aaMod.groupCounts.put(tok[1].toLowerCase(Locale.ROOT), cnt);
                    } catch (NumberFormatException ignore) {}
                }
                continue;
            }
            if ("t".equals(cmdLow)) {
                if (tok.length >= 4) {
                    if (def.aaMod == null) def.aaMod = new AaModDef();
                    def.aaMod.modName = modName;
                    String clipNameLow = new File(tok[1].replace('\\', '/')).getName().toLowerCase(Locale.ROOT);
                    List<TriggerSpec> tList = new ArrayList<>();
                    for (int k = 2; k + 1 < tok.length; k += 2) {
                        TriggerSpec ts = new TriggerSpec();
                        ts.eventName = tok[k];
                        String tStr = tok[k + 1];
                        ts.relativeToEnd = tStr.startsWith("-");
                        try {
                            ts.localTime = Float.parseFloat(tStr);
                        } catch (NumberFormatException ignore) {}
                        tList.add(ts);
                    }
                    if (!tList.isEmpty()) def.aaMod.clipTriggers.put(clipNameLow, tList);
                }
                continue;
            }

            if (!isKnownFnisAnimType(cmdLow)) continue;
            int idx = 1;
            FnisAnimEntry entry = new FnisAnimEntry();
            entry.type = cmdLow;
            if (idx < tok.length && tok[idx].startsWith("-")) {
                parseAnimOptions(tok[idx].substring(1), entry);
                idx++;
            }
            if (idx + 1 >= tok.length) continue;
            entry.eventName = tok[idx++];
            entry.animFile = tok[idx++].replace('/', '\\');
            while (idx < tok.length) {
                entry.animObjects.add(tok[idx++]);
            }
            if (!entry.animObjects.isEmpty() || "o".equals(cmdLow) || "so".equals(cmdLow) || "fuo".equals(cmdLow)) {
                entry.animObjFlag = true;
            }

            String relFromAnimRoot = resolveModAnimRel(modName, entry.animFile);
            entry.resolvedCharRelPath = "Animations\\" + relFromAnimRoot.replace('/', '\\');
            File diskHit = diskClipsByLower.get(entry.animFile.replace('\\', '/').toLowerCase(Locale.ROOT));
            if (diskHit == null) {
                diskHit = diskClipsByLower.get(new File(entry.animFile.replace('\\', '/')).getName().toLowerCase(Locale.ROOT));
            }
            entry.resolvedDiskFile = diskHit;
            if (diskHit != null && diskHit.isFile()) {
                def.totalClipCount++;
                if (is32BitHkxFile(diskHit)) def.le32ClipCount++;
            }

            def.entries.add(entry);
            if ("+".equals(cmdLow)) {
                if (curHead != null) curHead.sequenceTail.add(entry);
            } else if ("s".equals(cmdLow) || "so".equals(cmdLow) || "fu".equals(cmdLow) || "fuo".equals(cmdLow)) {
                curHead = entry;
            } else {
                curHead = null;
            }
        }
        return def;
    }

    private static boolean isKnownFnisAnimType(String t) {
        return "b".equals(t) || "o".equals(t) || "s".equals(t) || "so".equals(t)
                || "fu".equals(t) || "fuo".equals(t) || "+".equals(t)
                || "ofa".equals(t) || "pa".equals(t) || "km".equals(t);
    }

    private static void parseAnimOptions(String raw, FnisAnimEntry e) {
        for (String o : raw.split(",")) {
            String t = o.trim();
            if (t.isEmpty()) continue;
            String low = t.toLowerCase(Locale.ROOT);
            e.options.add(low);
            if ("a".equals(low)) e.acyclic = true;
            else if ("h".equals(low)) e.headTracking = true;
            else if ("md".equals(low)) e.hasMotionData = true;
            else if ("o".equals(low)) e.animObjFlag = true;
            else if (low.startsWith("d") && low.length() > 1) {
                try {
                    e.duration = Float.parseFloat(low.substring(1));
                } catch (NumberFormatException ignore) {}
            }
        }
    }

    private static String resolveModAnimRel(String modName, String animFile) {
        String s = animFile.replace('\\', '/');
        if (s.startsWith("../")) {
            String rest = s.substring(3);
            while (rest.startsWith("../")) rest = rest.substring(3);
            return rest;
        }
        return modName + "/" + s;
    }

    private static boolean is32BitHkxFile(File f) {
        byte[] head = new byte[20];
        try (FileInputStream in = new FileInputStream(f)) {
            if (in.read(head) < 18) return false;
            return head[16] == 4;
        } catch (IOException e) {
            return false;
        }
    }

    /* ==================== Main Generator Pipeline ==================== */

    public static GenerateResult generateIntoManagedMod(
            File runDir,
            Se64VortexCatalog.VortexState state,
            WorkspaceScan scan,
            GenerateOptions opts) {
        GenerateResult res = new GenerateResult();
        if (runDir == null || state == null || scan == null) {
            res.error = "Ungueltige FNIS Generator-Parameter";
            return res;
        }
        GenerateOptions eff = opts != null ? opts : new GenerateOptions();
        File tmpFilesDir = new File(runDir, "ModCatalog/" + GENERATED_MOD_ID + "/.files-tmp-" + System.currentTimeMillis());

        try {
            if (!tmpFilesDir.mkdirs() && !tmpFilesDir.isDirectory()) {
                throw new IOException("Kann FNIS Temp-Verzeichnis nicht anlegen: " + tmpFilesDir);
            }

            if (eff.progressCb != null) eff.progressCb.onProgress(0, 6, "Lade Basis-Behaviors...");

            Set<String> coreBaseNeed = new LinkedHashSet<>(Arrays.asList(
                    "meshes/actors/character/characters female/defaultfemale.hkx",
                    "meshes/actors/character/characters/defaultmale.hkx",
                    "meshes/actors/character/behaviors/0_master.hkx",
                    "meshes/actors/character/behaviors/mt_behavior.hkx",
                    "meshes/animationdatasinglefile.txt",
                    "meshes/animationsetdatasinglefile.txt"
            ));
            Map<String, byte[]> baseData = loadBaseFiles(scan, coreBaseNeed);

            byte[] dfRaw = baseData.get("meshes/actors/character/characters female/defaultfemale.hkx");
            byte[] dmRaw = baseData.get("meshes/actors/character/characters/defaultmale.hkx");
            byte[] m0Raw = baseData.get("meshes/actors/character/behaviors/0_master.hkx");
            byte[] mtRaw = baseData.get("meshes/actors/character/behaviors/mt_behavior.hkx");
            if (dfRaw == null || dmRaw == null || m0Raw == null || mtRaw == null) {
                throw new IOException("Basis-Behavior-Dateien nicht gefunden (FNIS Behavior SE aktivieren oder Skyrim - Animations.bsa pruefen).");
            }

            // Collect custom animation paths + AA animation groups
            Map<String, AaGroupSlot> aaGroupsByName = loadAaGroupTable(scan);
            List<String> allNewAnimPaths = new ArrayList<>();
            Map<String, Integer> aaBaseByModAndGroup = new LinkedHashMap<>();
            Map<String, List<AaClipVariant>> variantsByGroup = new LinkedHashMap<>();
            List<AaModDef> activeAaMods = new ArrayList<>();
            if (eff.enableAlternateAnims) {
                for (FnisModDef fm : scan.aaMods) {
                    if (fm.aaMod != null) {
                        activeAaMods.add(fm.aaMod);
                    }
                }
            }

            if (eff.enableAlternateAnims && !activeAaMods.isEmpty()) {
                Map<String, Integer> runningBase = new LinkedHashMap<>();
                for (int mi = 0; mi < activeAaMods.size(); mi++) {
                    AaModDef am = activeAaMods.get(mi);
                    FnisModDef fm = findModDefByName(scan, am.modName);
                    for (Map.Entry<String, Integer> ge : am.groupCounts.entrySet()) {
                        String gName = ge.getKey();
                        int count = ge.getValue();
                        AaGroupSlot gSlot = aaGroupsByName.get(gName);
                        if (gSlot == null) continue;
                        int baseVal = runningBase.containsKey(gName) ? runningBase.get(gName) : 1;
                        runningBase.put(gName, baseVal + count);
                        aaBaseByModAndGroup.put(mi + "#" + gSlot.groupId, baseVal);

                        List<AaClipVariant> vList = variantsByGroup.get(gName);
                        if (vList == null) {
                            vList = new ArrayList<>();
                            variantsByGroup.put(gName, vList);
                        }
                        for (int s = 0; s < count; s++) {
                            AaClipVariant cv = new AaClipVariant();
                            cv.prefix = am.prefix;
                            cv.slotIndex = s;
                            cv.modName = am.modName;
                            cv.clipTriggers = am.clipTriggers;
                            cv.modAnimFilesByLeaf = indexModClipsByLeaf(fm);
                            vList.add(cv);
                        }
                    }
                }
            }

            for (FnisModDef fm : scan.fnisMods) {
                if (fm.entries.isEmpty() && fm.aaMod == null && fm.behaviorRelPath.isEmpty()) continue;
                res.modsProcessed++;
                for (FnisAnimEntry e : fm.entries) {
                    if (!e.resolvedCharRelPath.isEmpty()) allNewAnimPaths.add(e.resolvedCharRelPath);
                }
            }
            for (AaModDef am : activeAaMods) {
                FnisModDef fm = findModDefByName(scan, am.modName);
                Map<String, String> modClips = indexModClipsByLeaf(fm);
                for (Map.Entry<String, Integer> ge : am.groupCounts.entrySet()) {
                    AaGroupSlot gs = aaGroupsByName.get(ge.getKey());
                    if (gs == null) continue;
                    for (int s = 0; s < ge.getValue(); s++) {
                        for (String vc : gs.vanillaClips) {
                            String relPath = resolveAaClipCharacterPath(am.modName, am.prefix, s, vc, modClips);
                            allNewAnimPaths.add(relPath);
                            res.aaSetsGenerated++;
                        }
                    }
                }
            }

            if (eff.progressCb != null) eff.progressCb.onProgress(1, 6, "Aktualisiere Character-Daten & Skelett...");
            int targetBones = (eff.skeletonArmFix && scan.detectedBoneCount > 99) ? scan.detectedBoneCount : 0;
            res.skeletonBonesApplied = targetBones > 0 ? targetBones : 99;

            byte[] dfOut = buildCharacterHkx(dfRaw, allNewAnimPaths, targetBones);
            byte[] dmOut = buildCharacterHkx(dmRaw, allNewAnimPaths, targetBones);
            writeRelBytes(tmpFilesDir, "meshes/actors/character/characters female/defaultfemale.hkx", dfOut);
            writeRelBytes(tmpFilesDir, "meshes/actors/character/characters/defaultmale.hkx", dmOut);
            res.behaviorsWritten += 2;
            res.animationsRegistered = new LinkedHashSet<>(allNewAnimPaths).size();

            if (eff.progressCb != null) eff.progressCb.onProgress(2, 6, "Verknuepfe 0_master.hkx...");
            List<String> aaGroupNamesOrdered = collectActiveAaGroupVarOrder(variantsByGroup);
            byte[] m0Out = buildMasterBehavior(
                    m0Raw, scan, eff.enableAlternateAnims ? Arrays.asList(AA_GROUP_NAMES) : aaGroupNamesOrdered,
                    variantsByGroup, aaGroupsByName);
            writeRelBytes(tmpFilesDir, "meshes/actors/character/behaviors/0_master.hkx", m0Out);
            res.behaviorsWritten++;

            if (eff.progressCb != null) eff.progressCb.onProgress(3, 6, "Kompiliere mt_behavior.hkx (Offset + Furniture)...");
            MtBuildStats mtStats = new MtBuildStats();
            byte[] mtOut = buildMtBehavior(mtRaw, scan, variantsByGroup, aaGroupsByName, mtStats);
            writeRelBytes(tmpFilesDir, "meshes/actors/character/behaviors/mt_behavior.hkx", mtOut);
            res.behaviorsWritten++;
            res.offsetArmCount = mtStats.ofaCount;
            res.furnitureGroupCount = mtStats.furnitureGroups;

            if (eff.progressCb != null) eff.progressCb.onProgress(4, 6, "Generiere Alternate Animations Behaviors & PEX...");
            if (eff.enableAlternateAnims && !variantsByGroup.isEmpty()) {
                String[] extraBehaviors = {
                    "weapequip.hkx", "1hm_behavior.hkx", "1hm_locomotion.hkx",
                    "magicbehavior.hkx", "magicmountedbehavior.hkx", "magic_readied_direction_behavior.hkx",
                    "bow_direction_behavior.hkx", "crossbow_direction_behavior.hkx",
                    "sprintbehavior.hkx", "blockbehavior.hkx", "bashbehavior.hkx",
                    "idlebehavior.hkx", "shout_behavior.hkx", "shoutmounted_behavior.hkx", "staggerbehavior.hkx"
                };
                Set<String> extraNeed = new LinkedHashSet<>();
                for (String b : extraBehaviors) extraNeed.add("meshes/actors/character/behaviors/" + b);
                Map<String, byte[]> extraBase = loadBaseFiles(scan, extraNeed);
                for (String rel : extraNeed) {
                    byte[] raw = extraBase.get(rel);
                    if (raw == null) continue;
                    AaWrapOutcome wrap = applyAaWrappersToPackfile(raw, variantsByGroup, aaGroupsByName);
                    if (wrap.wrappedClips > 0) {
                        writeRelBytes(tmpFilesDir, rel, wrap.bytes);
                        res.behaviorsWritten++;
                    }
                }
                patchAndWriteAaPexScripts(scan, activeAaMods, aaGroupsByName, aaBaseByModAndGroup, tmpFilesDir, res);
            }

            if (eff.progressCb != null) eff.progressCb.onProgress(5, 6, "Extrahiere Motion Data (-md) & AnimData...");
            byte[] adRaw = baseData.get("meshes/animationdatasinglefile.txt");
            if (eff.includeMotionData && adRaw != null) {
                byte[] adOut = buildAnimationDataSingleFile(adRaw, scan, res);
                writeRelBytes(tmpFilesDir, "meshes/animationdatasinglefile.txt", adOut);
            }

            if (eff.progressCb != null) eff.progressCb.onProgress(6, 6, "Deploy fnis-output...");
            Se64VortexCatalog.ManagedMod mod = Se64VortexCatalog.registerGeneratedOutputMod(
                    runDir,
                    state,
                    GENERATED_MOD_ID,
                    "FNIS Output (" + res.animationsRegistered + " Anims)",
                    "In-App FNIS (" + scan.fnisMods.size() + " Mods)",
                    Se64VortexCatalog.ModCategory.ANIMATION,
                    tmpFilesDir);
            Se64VortexCatalog.DeployResult dr = Se64VortexCatalog.deployActiveProfile(runDir, state, null);
            if (!dr.error.isEmpty()) throw new IOException(dr.error);
            res.outputMod = mod;
            if (scan.totalLe32Warnings > 0) {
                res.warnings.add(scan.totalLe32Warnings + " 32-bit LE .hkx Animationsdateien erkannt (koennen unter SSE starr wirken).");
            }
            return res;
        } catch (Exception e) {
            deleteRecursive(tmpFilesDir);
            res.error = e.getMessage() == null ? e.getClass().getSimpleName() : e.getMessage();
            return res;
        }
    }

    private static Map<String, byte[]> loadBaseFiles(WorkspaceScan scan, Set<String> relPathsLower)
            throws IOException {
        Map<String, byte[]> out = new LinkedHashMap<>();
        Set<String> needBsa = new LinkedHashSet<>();
        for (String r : relPathsLower) {
            File hit = scan.baseFilesLower.get(r);
            if (hit != null && hit.isFile()) {
                out.put(r, readFileBounded(hit, MAX_IO_BYTES));
            } else {
                needBsa.add(r);
            }
        }
        if (!needBsa.isEmpty() && scan.animationsBsaFile != null && scan.animationsBsaFile.isFile()) {
            out.putAll(Se64HavokPackfile.extractFromBsa(scan.animationsBsaFile, needBsa));
        }
        return out;
    }

    /* ==================== Character HKX (defaultfemale / defaultmale) ==================== */

    private static byte[] buildCharacterHkx(byte[] rawHkx, List<String> newAnimPaths, int targetBones)
            throws IOException {
        Se64HavokPackfile.Packfile pf = Se64HavokPackfile.parse(rawHkx);
        Se64HavokPackfile.appendBehaviorAnimationPaths(pf, newAnimPaths);

        if (targetBones > 99) {
            for (Se64HavokPackfile.HkObject msi : Se64HavokPackfile.findAllByClass(pf, "hkbMirroredSkeletonInfo")) {
                Se64HavokPackfile.extendMirroredSkeletonInfo(msi, targetBones);
            }
            Set<Integer> b1IdxSet = new LinkedHashSet<>();
            for (int v : DEFAULT_BW_B1_GLOBAL_INDICES) b1IdxSet.add(v);
            List<Se64HavokPackfile.HkObject> bwas = Se64HavokPackfile.findAllByClass(pf, "hkbBoneWeightArray");
            for (int i = 0; i < bwas.size(); i++) {
                Se64HavokPackfile.extendBoneWeightArray(bwas.get(i), targetBones, b1IdxSet.contains(i) ? 1.0f : 0.0f);
            }
        }
        byte[] out = Se64HavokPackfile.serialize(pf);
        Se64HavokPackfile.AuditResult ar = Se64HavokPackfile.auditPackfile(out);
        if (!ar.valid) throw new IOException("Character HKX Audit fehlgeschlagen: " + ar.error);
        return out;
    }

    /* ==================== 0_master.hkx Builder ==================== */

    private static byte[] buildMasterBehavior(
            byte[] m0Raw,
            WorkspaceScan scan,
            List<String> aaGroupNamesOrdered,
            Map<String, List<AaClipVariant>> variantsByGroup,
            Map<String, AaGroupSlot> aaGroupsByName) throws IOException {
        Se64HavokPackfile.Packfile pf = Se64HavokPackfile.parse(m0Raw);

        Se64HavokPackfile.HkObject rootSm = Se64HavokPackfile.findStateMachineByName(pf, "RootBehaviorGraph");
        if (rootSm == null) throw new IOException("RootBehaviorGraph in 0_master.hkx nicht gefunden");

        List<Integer> addedStateIds = new ArrayList<>();
        int nextStateId = 1001;
        int modCounter = 1;
        for (FnisModDef fm : scan.fnisMods) {
            if (fm.behaviorRelPath.isEmpty()) continue;
            int bfrId = Se64HavokPackfile.createBehaviorReferenceGenerator(
                    pf, "FNISRoot_BFR" + modCounter, fm.behaviorRelPath);
            int stId = Se64HavokPackfile.createStateInfo(
                    pf, "FNIS_State" + modCounter, nextStateId++, bfrId, -1, -1, -1, -1);
            addedStateIds.add(stId);
            modCounter++;
        }
        Se64HavokPackfile.appendStateMachineStates(pf, rootSm, addedStateIds);

        // Register FNISaa_* INT32 variables in 0_master.hkx (for GetAnimationVariableInt / SetAnimationVariableInt)
        if (!aaGroupNamesOrdered.isEmpty()) {
            List<String> varNames = new ArrayList<>(aaGroupNamesOrdered.size() * 2 + 1);
            for (String g : aaGroupNamesOrdered) varNames.add("FNISaa" + g);
            for (String g : aaGroupNamesOrdered) varNames.add("FNISaa" + g + "_crc");
            varNames.add("FNISaa_crc");
            byte[] types = new byte[varNames.size()];
            Arrays.fill(types, Se64HavokPackfile.VAR_TYPE_INT32);
            int[] inits = new int[varNames.size()];
            Se64HavokPackfile.ensureBehaviorVariables(pf, varNames, types, inits);
        }

        if (!variantsByGroup.isEmpty()) {
            wrapMatchingClipsInPackfile(pf, variantsByGroup, aaGroupsByName);
        }

        byte[] out = Se64HavokPackfile.serialize(pf);
        Se64HavokPackfile.AuditResult ar = Se64HavokPackfile.auditPackfile(out);
        if (!ar.valid) throw new IOException("0_master.hkx Audit fehlgeschlagen: " + ar.error);
        return out;
    }

    /* ==================== mt_behavior.hkx Builder (OFA + Furniture + AnimVars + AA) ==================== */

    private static final class MtBuildStats {
        int ofaCount;
        int furnitureGroups;
    }

    private static byte[] buildMtBehavior(
            byte[] mtRaw,
            WorkspaceScan scan,
            Map<String, List<AaClipVariant>> variantsByGroup,
            Map<String, AaGroupSlot> aaGroupsByName,
            MtBuildStats stats) throws IOException {
        Se64HavokPackfile.Packfile pf = Se64HavokPackfile.parse(mtRaw);

        // 1) Custom AnimVars + Animation Event Names
        List<FnisVarDef> customVars = new ArrayList<>();
        List<FnisAnimEntry> ofaList = new ArrayList<>();
        List<FnisAnimEntry> fuGroups = new ArrayList<>();
        List<String> neededEvents = new ArrayList<>(Arrays.asList(
                "IdleFurnitureExit", "IdleChairSitting", "IdleChairGetUp",
                "HeadTrackingOn", "HeadTrackingOff", "IdleForceDefaultState",
                "IdleChairExitStart", "AnimObjectUnequip", "OffsetStop",
                "AnimObjLoad", "AnimObjDraw"
        ));

        for (FnisModDef fm : scan.fnisMods) {
            customVars.addAll(fm.animVars);
            for (FnisAnimEntry e : fm.entries) {
                if ("ofa".equals(e.type)) {
                    ofaList.add(e);
                    neededEvents.add(e.eventName);
                } else if ("fu".equals(e.type) || "fuo".equals(e.type)) {
                    fuGroups.add(e);
                    neededEvents.add(e.eventName);
                    for (FnisAnimEntry sub : e.sequenceTail) neededEvents.add(sub.eventName);
                    if ("fu".equals(e.type)) neededEvents.add("FNIS_FurnDone_" + fuGroups.size());
                }
            }
        }

        List<String> reqVarNames = new ArrayList<>(Arrays.asList(
                "bAnimationDriven", "bHeadTrackSpine", "bHumanoidFootIKEnable", "bEquipOK", "IsSneaking"
        ));
        for (FnisVarDef cv : customVars) reqVarNames.add(cv.name);
        byte[] reqVarTypes = new byte[reqVarNames.size()];
        int[] reqVarInits = new int[reqVarNames.size()];
        for (int i = 0; i < 5; i++) reqVarTypes[i] = Se64HavokPackfile.VAR_TYPE_BOOL;
        for (int i = 0; i < customVars.size(); i++) {
            reqVarTypes[5 + i] = customVars.get(i).type;
            reqVarInits[5 + i] = customVars.get(i).initWordValue;
        }
        Map<String, Integer> varIds = Se64HavokPackfile.ensureBehaviorVariables(pf, reqVarNames, reqVarTypes, reqVarInits);
        Map<String, Integer> evIds = Se64HavokPackfile.ensureBehaviorEvents(pf, neededEvents);

        Se64HavokPackfile.HkObject defaultBlend = Se64HavokPackfile.findBlendingTransitionByName(pf, "DefaultBlendTransition");
        if (defaultBlend == null) {
            int bId = Se64HavokPackfile.createBlendingTransitionEffect(pf, "FNIS_DefaultBlend02", 0.2f, 0, 1);
            defaultBlend = pf.getObject(bId);
        }
        Se64HavokPackfile.HkObject toFurnBlend = Se64HavokPackfile.findBlendingTransitionByName(pf, "DefaultBlend_ToFurniture");
        if (toFurnBlend == null) toFurnBlend = defaultBlend;

        // 2) Offset Arm Animations (CarryRightArmBehavior & CarryLeftArmBehavior)
        if (!ofaList.isEmpty()) {
            Se64HavokPackfile.HkObject rightSm = Se64HavokPackfile.findStateMachineByName(pf, "CarryRightArmBehavior");
            Se64HavokPackfile.HkObject leftSm = Se64HavokPackfile.findStateMachineByName(pf, "CarryLeftArmBehavior");
            if (rightSm != null && leftSm != null) {
                int rightExitTransId = findCarryArmExitTransId(pf, rightSm);
                int leftExitTransId = findCarryArmExitTransId(pf, leftSm);
                List<Integer> newRightStates = new ArrayList<>();
                List<Integer> newLeftStates = new ArrayList<>();
                List<Se64HavokPackfile.TransitionSpec> newRightWild = new ArrayList<>();
                List<Se64HavokPackfile.TransitionSpec> newLeftWild = new ArrayList<>();

                int idx = 1;
                for (FnisAnimEntry e : ofaList) {
                    int rClipId = Se64HavokPackfile.createClipGenerator(
                            pf, "FNIS_RightOffsetCG" + idx, e.resolvedCharRelPath, !e.acyclic, -1);
                    int rStateId = Se64HavokPackfile.createStateInfo(
                            pf, "FNIS_RightOffset" + idx, 99, rClipId, -1, -1, rightExitTransId, -1);
                    newRightStates.add(rStateId);

                    int lClipId = Se64HavokPackfile.createClipGenerator(
                            pf, "FNIS_LeftOffsetCG" + idx, e.resolvedCharRelPath, !e.acyclic, -1);
                    int enterNotifyId = buildOfaEnterNotify(pf, evIds, e);
                    int exitNotifyId = buildOfaExitNotify(pf, evIds, e);
                    int lStateId = Se64HavokPackfile.createStateInfo(
                            pf, "FNIS_LeftOffset" + idx, 99, lClipId, enterNotifyId, exitNotifyId, leftExitTransId, -1);
                    newLeftStates.add(lStateId);

                    int evId = evIds.get(e.eventName.toLowerCase(Locale.ROOT));
                    Se64HavokPackfile.TransitionSpec trR = new Se64HavokPackfile.TransitionSpec();
                    trR.eventId = evId;
                    trR.toStateId = 99;
                    trR.transitionObjId = defaultBlend.id;
                    trR.flags = Se64HavokPackfile.FLAG_IS_LOCAL_WILDCARD
                            | Se64HavokPackfile.FLAG_IS_GLOBAL_WILDCARD
                            | Se64HavokPackfile.FLAG_DISABLE_CONDITION;
                    newRightWild.add(trR);

                    Se64HavokPackfile.TransitionSpec trL = new Se64HavokPackfile.TransitionSpec();
                    trL.eventId = evId;
                    trL.toStateId = 99;
                    trL.transitionObjId = defaultBlend.id;
                    trL.flags = trR.flags;
                    newLeftWild.add(trL);
                    idx++;
                }
                Se64HavokPackfile.appendStateMachineStates(pf, rightSm, newRightStates);
                Se64HavokPackfile.appendStateMachineStates(pf, leftSm, newLeftStates);
                Integer rwId = Se64HavokPackfile.getGlobalDst(rightSm, 160);
                Integer lwId = Se64HavokPackfile.getGlobalDst(leftSm, 160);
                if (rwId != null) Se64HavokPackfile.appendTransitions(pf.getObject(rwId), newRightWild);
                if (lwId != null) Se64HavokPackfile.appendTransitions(pf.getObject(lwId), newLeftWild);
                stats.ofaCount = ofaList.size();
            }
        }

        // 3) Furniture Sequences (FNIS_Furniture stateId=555 in MT_RootBehavior)
        if (!fuGroups.isEmpty()) {
            Se64HavokPackfile.HkObject mtRootSm = Se64HavokPackfile.findStateMachineByName(pf, "MT_RootBehavior");
            if (mtRootSm != null) {
                int evChairSitting = evIds.get("idlechairsitting");
                int evChairGetUp = evIds.get("idlechairgetup");
                int evChairExitStart = evIds.get("idlechairexitstart");
                int evFurnExit = evIds.get("idlefurnitureexit");
                int evForceDef = evIds.get("idleforcedefaultstate");
                int evHtOn = evIds.get("headtrackingon");
                int evHtOff = evIds.get("headtrackingoff");
                int evAoLoad = evIds.get("animobjload");
                int evAoDraw = evIds.get("animobjdraw");
                int evAoUnequip = evIds.get("animobjectunequip");

                int varBAnimDriven = varIds.get("banimationdriven");
                int varBHtSpine = varIds.get("bheadtrackspine");
                int varBFootIk = varIds.get("bhumanoidfootikenable");
                int varBEquipOk = varIds.get("bequipok");

                int[] furnGroupOuterStates = new int[fuGroups.size()];
                List<Se64HavokPackfile.TransitionSpec> rootWildAdditions = new ArrayList<>();

                for (int gi = 0; gi < fuGroups.size(); gi++) {
                    FnisAnimEntry head = fuGroups.get(gi);
                    int groupId = gi + 1;
                    List<FnisAnimEntry> stages = new ArrayList<>(1 + head.sequenceTail.size());
                    stages.add(head);
                    stages.addAll(head.sequenceTail);

                    int[] stageStateIds = new int[stages.size()];
                    List<Se64HavokPackfile.TransitionSpec> groupWild = new ArrayList<>();
                    int doneEvId = evIds.containsKey("fnis_furndone_" + groupId)
                            ? evIds.get("fnis_furndone_" + groupId) : evFurnExit;

                    for (int si = 0; si < stages.size(); si++) {
                        FnisAnimEntry st = stages.get(si);
                        boolean isLast = (si == stages.size() - 1);
                        List<Se64HavokPackfile.ClipTriggerSpec> triggers = new ArrayList<>();
                        if (isLast && "fu".equals(head.type)) {
                            Se64HavokPackfile.ClipTriggerSpec tDone = new Se64HavokPackfile.ClipTriggerSpec();
                            tDone.localTime = -0.2f;
                            tDone.eventId = doneEvId;
                            tDone.relativeToEndOfClip = true;
                            triggers.add(tDone);
                            Se64HavokPackfile.ClipTriggerSpec tExit = new Se64HavokPackfile.ClipTriggerSpec();
                            tExit.localTime = -0.2f;
                            tExit.eventId = evFurnExit;
                            tExit.relativeToEndOfClip = true;
                            triggers.add(tExit);
                        } else if (!isLast && st.acyclic) {
                            Se64HavokPackfile.ClipTriggerSpec tNext = new Se64HavokPackfile.ClipTriggerSpec();
                            tNext.localTime = -0.3f;
                            tNext.eventId = evIds.get(stages.get(si + 1).eventName.toLowerCase(Locale.ROOT));
                            tNext.relativeToEndOfClip = true;
                            triggers.add(tNext);
                        }
                        int trigArrId = triggers.isEmpty() ? -1 : Se64HavokPackfile.createClipTriggerArray(pf, triggers);
                        int clipId = Se64HavokPackfile.createClipGenerator(
                                pf, "FNIS_Furn_" + groupId + "_" + (si + 1) + "_CG",
                                st.resolvedCharRelPath, !st.acyclic, trigArrId);

                        int enterId = buildFurnStageEnterNotify(pf, st, evHtOff, evAoLoad, evAoDraw);
                        int exitId = buildFurnStageExitNotify(pf, st, isLast, evAoUnequip, evHtOn, evChairSitting);

                        int stTransId = -1;
                        if (isLast) {
                            Se64HavokPackfile.TransitionSpec ts = new Se64HavokPackfile.TransitionSpec();
                            ts.eventId = evChairExitStart;
                            ts.toStateId = si + 1;
                            ts.transitionObjId = defaultBlend.id;
                            ts.flags = Se64HavokPackfile.FLAG_DISABLE_CONDITION;
                            stTransId = Se64HavokPackfile.createTransitionInfoArray(pf, Collections.singletonList(ts));
                        }
                        stageStateIds[si] = Se64HavokPackfile.createStateInfo(
                                pf, st.eventName, si + 1, clipId, enterId, exitId, stTransId, -1);

                        Se64HavokPackfile.TransitionSpec gw = new Se64HavokPackfile.TransitionSpec();
                        gw.eventId = evIds.get(st.eventName.toLowerCase(Locale.ROOT));
                        gw.toStateId = si + 1;
                        gw.transitionObjId = defaultBlend.id;
                        gw.flags = Se64HavokPackfile.FLAG_IS_LOCAL_WILDCARD | Se64HavokPackfile.FLAG_DISABLE_CONDITION;
                        groupWild.add(gw);
                    }
                    int groupWildId = Se64HavokPackfile.createTransitionInfoArray(pf, groupWild);
                    int groupSmId = Se64HavokPackfile.createStateMachine(
                            pf, "FNIS_Furniture" + groupId + "_Behavior", -1, 1, 0, stageStateIds, groupWildId);
                    furnGroupOuterStates[gi] = Se64HavokPackfile.createStateInfo(
                            pf, "FNIS_Furniture" + groupId + "_State", groupId, groupSmId, -1, -1, -1, -1);

                    Se64HavokPackfile.TransitionSpec rw = new Se64HavokPackfile.TransitionSpec();
                    rw.eventId = evIds.get(head.eventName.toLowerCase(Locale.ROOT));
                    rw.toStateId = 555;
                    rw.toNestedStateId = groupId;
                    rw.transitionObjId = toFurnBlend.id;
                    rw.flags = Se64HavokPackfile.FLAG_TO_NESTED_STATE_ID_IS_VALID
                            | Se64HavokPackfile.FLAG_IS_LOCAL_WILDCARD
                            | Se64HavokPackfile.FLAG_IS_GLOBAL_WILDCARD
                            | Se64HavokPackfile.FLAG_ALLOW_SELF_TRANSITION
                            | Se64HavokPackfile.FLAG_DISABLE_CONDITION;
                    rootWildAdditions.add(rw);
                }

                // Build outer FNIS_Furniture_BehaviorGraph (stateId=555) + FNIS_Furniture_MG
                int bAnimBindId = Se64HavokPackfile.createVariableBindingSet(
                        pf, new String[]{"isActive"}, new int[]{varBAnimDriven}, new byte[]{0});
                int furnSmId = Se64HavokPackfile.createStateMachine(
                        pf, "FNIS_Furniture_BehaviorGraph", bAnimBindId, 1, 2, furnGroupOuterStates, -1);

                int htFootBindId = Se64HavokPackfile.createVariableBindingSet(
                        pf, new String[]{"bIsActive0", "bIsActive1"},
                        new int[]{varBHtSpine, varBFootIk}, new byte[]{0, 0});
                int modHtFootId = Se64HavokPackfile.createIsActiveModifier(
                        pf, "FNIS_HtFoot_IsActive", htFootBindId, new boolean[]{true, true, false, false, false});
                int modSneakFalseId = Se64HavokPackfile.createExpressionSetVarModifier(
                        pf, "FNIS_SetSneakFalse", "IsSneaking = 0");
                int eqOkBindId = Se64HavokPackfile.createVariableBindingSet(
                        pf, new String[]{"bIsActive0"}, new int[]{varBEquipOk}, new byte[]{0});
                int modEqOkId = Se64HavokPackfile.createIsActiveModifier(
                        pf, "FNIS_EquipOk_IsActive", eqOkBindId, new boolean[]{true, false, false, false, false});
                int modDeactChairUpId = Se64HavokPackfile.createEventOnDeactivateModifier(
                        pf, "FNIS_IdleChairGetUp_Deact", evChairGetUp, -1);
                int modListId = Se64HavokPackfile.createModifierList(
                        pf, "FNIS_Furniture_ModifierList",
                        new int[]{modHtFootId, modSneakFalseId, modEqOkId, modDeactChairUpId});
                int furnMgId = Se64HavokPackfile.createModifierGenerator(pf, "FNIS_Furniture_MG", modListId, furnSmId);

                List<Se64HavokPackfile.TransitionSpec> exitTr = new ArrayList<>();
                for (int exitEv : new int[]{evFurnExit, evForceDef}) {
                    Se64HavokPackfile.TransitionSpec t = new Se64HavokPackfile.TransitionSpec();
                    t.eventId = exitEv;
                    t.toStateId = 0;
                    t.transitionObjId = defaultBlend.id;
                    t.flags = Se64HavokPackfile.FLAG_DISABLE_CONDITION;
                    exitTr.add(t);
                }
                int furnExitTrId = Se64HavokPackfile.createTransitionInfoArray(pf, exitTr);
                int furnRootStateId = Se64HavokPackfile.createStateInfo(
                        pf, "FNIS_Furniture", 555, furnMgId, -1, -1, furnExitTrId, -1);

                Se64HavokPackfile.appendStateMachineStates(pf, mtRootSm, Collections.singletonList(furnRootStateId));
                Integer mtWildId = Se64HavokPackfile.getGlobalDst(mtRootSm, 160);
                if (mtWildId != null) Se64HavokPackfile.appendTransitions(pf.getObject(mtWildId), rootWildAdditions);
                stats.furnitureGroups = fuGroups.size();
            }
        }

        // 4) Alternate Animations on mt_behavior.hkx if any group clips live here
        if (!variantsByGroup.isEmpty()) {
            wrapMatchingClipsInPackfile(pf, variantsByGroup, aaGroupsByName);
        }

        byte[] out = Se64HavokPackfile.serialize(pf);
        Se64HavokPackfile.AuditResult ar = Se64HavokPackfile.auditPackfile(out);
        if (!ar.valid) throw new IOException("mt_behavior.hkx Audit fehlgeschlagen: " + ar.error);
        return out;
    }

    private static int findCarryArmExitTransId(Se64HavokPackfile.Packfile pf, Se64HavokPackfile.HkObject sm) {
        ByteBuffer bb = ByteBuffer.wrap(sm.rawBytes).order(ByteOrder.LITTLE_ENDIAN);
        int cnt = bb.getInt(152);
        Integer arr = Se64HavokPackfile.getLocalDst(sm, 144);
        if (arr != null && cnt > 0) {
            Integer st0 = Se64HavokPackfile.getGlobalDst(sm, arr);
            if (st0 != null) {
                Integer tr = Se64HavokPackfile.getGlobalDst(pf.getObject(st0), 80);
                if (tr != null) return tr;
            }
        }
        return -1;
    }

    private static int buildOfaEnterNotify(
            Se64HavokPackfile.Packfile pf, Map<String, Integer> evIds, FnisAnimEntry e) {
        List<Integer> ids = new ArrayList<>();
        List<Integer> pay = new ArrayList<>();
        if (!e.headTracking) {
            ids.add(evIds.get("headtrackingoff"));
            pay.add(-1);
        }
        for (String ao : e.animObjects) {
            int pid = Se64HavokPackfile.createStringEventPayload(pf, ao);
            ids.add(evIds.get("animobjload"));
            pay.add(pid);
            ids.add(evIds.get("animobjdraw"));
            pay.add(pid);
        }
        if (ids.isEmpty()) return -1;
        return Se64HavokPackfile.createEventPropertyArray(pf, toIntArray(ids), toIntArray(pay));
    }

    private static int buildOfaExitNotify(
            Se64HavokPackfile.Packfile pf, Map<String, Integer> evIds, FnisAnimEntry e) {
        List<Integer> ids = new ArrayList<>();
        if (!e.animObjects.isEmpty() && !e.hasOpt("st")) {
            ids.add(evIds.get("animobjectunequip"));
        }
        if (!e.headTracking) {
            ids.add(evIds.get("headtrackingon"));
        }
        if (ids.isEmpty()) return -1;
        int[] p = new int[ids.size()];
        Arrays.fill(p, -1);
        return Se64HavokPackfile.createEventPropertyArray(pf, toIntArray(ids), p);
    }

    private static int buildFurnStageEnterNotify(
            Se64HavokPackfile.Packfile pf, FnisAnimEntry e, int evHtOff, int evAoLoad, int evAoDraw) {
        List<Integer> ids = new ArrayList<>();
        List<Integer> pay = new ArrayList<>();
        if (!e.headTracking) {
            ids.add(evHtOff);
            pay.add(-1);
        }
        for (String ao : e.animObjects) {
            int pid = Se64HavokPackfile.createStringEventPayload(pf, ao);
            ids.add(evAoLoad);
            pay.add(pid);
            ids.add(evAoDraw);
            pay.add(pid);
        }
        if (ids.isEmpty()) return -1;
        return Se64HavokPackfile.createEventPropertyArray(pf, toIntArray(ids), toIntArray(pay));
    }

    private static int buildFurnStageExitNotify(
            Se64HavokPackfile.Packfile pf, FnisAnimEntry e, boolean isLast,
            int evAoUnequip, int evHtOn, int evChairSitting) {
        List<Integer> ids = new ArrayList<>();
        if (!e.animObjects.isEmpty() && !e.hasOpt("st")) ids.add(evAoUnequip);
        if (!e.headTracking) ids.add(evHtOn);
        if (isLast) ids.add(evChairSitting);
        if (ids.isEmpty()) return -1;
        int[] p = new int[ids.size()];
        Arrays.fill(p, -1);
        return Se64HavokPackfile.createEventPropertyArray(pf, toIntArray(ids), p);
    }

    /* ==================== Alternate Animations & PEX Patcher ==================== */

    private static final class AaClipVariant {
        String modName;
        String prefix;
        int slotIndex;
        Map<String, String> modAnimFilesByLeaf;
        Map<String, List<TriggerSpec>> clipTriggers;
    }

    private static final class AaWrapOutcome {
        final byte[] bytes;
        final int wrappedClips;

        AaWrapOutcome(byte[] bytes, int wrappedClips) {
            this.bytes = bytes;
            this.wrappedClips = wrappedClips;
        }
    }

    private static AaWrapOutcome applyAaWrappersToPackfile(
            byte[] raw,
            Map<String, List<AaClipVariant>> variantsByGroup,
            Map<String, AaGroupSlot> aaGroupsByName) throws IOException {
        Se64HavokPackfile.Packfile pf = Se64HavokPackfile.parse(raw);
        int wrapped = wrapMatchingClipsInPackfile(pf, variantsByGroup, aaGroupsByName);
        if (wrapped == 0) return new AaWrapOutcome(raw, 0);
        byte[] out = Se64HavokPackfile.serialize(pf);
        Se64HavokPackfile.AuditResult ar = Se64HavokPackfile.auditPackfile(out);
        if (!ar.valid) throw new IOException("AA Behavior Audit fehlgeschlagen: " + ar.error);
        return new AaWrapOutcome(out, wrapped);
    }

    private static int wrapMatchingClipsInPackfile(
            Se64HavokPackfile.Packfile pf,
            Map<String, List<AaClipVariant>> variantsByGroup,
            Map<String, AaGroupSlot> aaGroupsByName) throws IOException {
        Map<String, String> groupByVanillaClipLeaf = new LinkedHashMap<>();
        for (Map.Entry<String, List<AaClipVariant>> e : variantsByGroup.entrySet()) {
            AaGroupSlot gs = aaGroupsByName.get(e.getKey());
            if (gs == null) continue;
            for (String vc : gs.vanillaClips) {
                groupByVanillaClipLeaf.put(vc.toLowerCase(Locale.ROOT), e.getKey());
                String leaf = new File(vc.replace('\\', '/')).getName().toLowerCase(Locale.ROOT);
                groupByVanillaClipLeaf.putIfAbsent(leaf, e.getKey());
            }
        }

        List<Se64HavokPackfile.HkObject> clips = Se64HavokPackfile.findAllByClass(pf, "hkbClipGenerator");
        List<int[]> wrapTargets = new ArrayList<>(); // { origClipId, groupIdx }
        List<String> matchedGroups = new ArrayList<>();
        Map<String, Integer> groupPosByName = new LinkedHashMap<>();
        Set<String> allTriggerEventNames = new LinkedHashSet<>();

        for (Se64HavokPackfile.HkObject c : clips) {
            String animPath = Se64HavokPackfile.readCStringField(c, 72).replace('\\', '/').toLowerCase(Locale.ROOT);
            if (!animPath.startsWith("animations/")) continue;
            String sub = animPath.substring("animations/".length());
            String grp = groupByVanillaClipLeaf.get(sub);
            if (grp == null) {
                grp = groupByVanillaClipLeaf.get(new File(sub).getName().toLowerCase(Locale.ROOT));
            }
            if (grp == null) continue;

            Integer gIdx = groupPosByName.get(grp);
            if (gIdx == null) {
                gIdx = matchedGroups.size();
                groupPosByName.put(grp, gIdx);
                matchedGroups.add(grp);
                for (AaClipVariant v : variantsByGroup.get(grp)) {
                    for (List<TriggerSpec> tsList : v.clipTriggers.values()) {
                        for (TriggerSpec ts : tsList) allTriggerEventNames.add(ts.eventName);
                    }
                }
            }
            wrapTargets.add(new int[]{c.id, gIdx});
        }
        if (wrapTargets.isEmpty()) return 0;

        Map<String, Integer> evMap = allTriggerEventNames.isEmpty()
                ? Collections.<String, Integer>emptyMap()
                : Se64HavokPackfile.ensureBehaviorEvents(pf, new ArrayList<>(allTriggerEventNames));

        List<String> varNames = new ArrayList<>(matchedGroups.size() * 2 + 1);
        for (String g : matchedGroups) varNames.add("FNISaa" + g);
        for (String g : matchedGroups) varNames.add("FNISaa" + g + "_crc");
        varNames.add("FNISaa_crc");
        byte[] types = new byte[varNames.size()];
        Arrays.fill(types, Se64HavokPackfile.VAR_TYPE_INT32);
        Map<String, Integer> varIds = Se64HavokPackfile.ensureBehaviorVariables(
                pf, varNames, types, new int[varNames.size()]);

        int[] varBindIds = new int[matchedGroups.size()];
        for (int i = 0; i < matchedGroups.size(); i++) {
            int vi = varIds.get("fnisaa" + matchedGroups.get(i));
            varBindIds[i] = Se64HavokPackfile.createVariableBindingSet(
                    pf, new String[]{"selectedGeneratorIndex"}, new int[]{vi}, new byte[]{0});
        }

        int wrapCount = 0;
        for (int[] wt : wrapTargets) {
            Se64HavokPackfile.HkObject origClip = pf.getObject(wt[0]);
            String gName = matchedGroups.get(wt[1]);
            List<AaClipVariant> variants = variantsByGroup.get(gName);
            String origSub = Se64HavokPackfile.readCStringField(origClip, 72)
                    .replace('\\', '/').substring("animations/".length());

            int[] childIds = new int[1 + variants.size()];
            childIds[0] = origClip.id;
            for (int k = 0; k < variants.size(); k++) {
                AaClipVariant av = variants.get(k);
                String altAnim = resolveAaClipCharacterPath(
                        av.modName, av.prefix, av.slotIndex, origSub, av.modAnimFilesByLeaf);
                Se64HavokPackfile.HkObject clone = cloneClipWithNewAnim(pf, origClip, altAnim, av, evMap);
                childIds[1 + k] = clone.id;
            }
            String clipTitle = Se64HavokPackfile.readCStringField(origClip, 56);
            int msgId = Se64HavokPackfile.createManualSelectorGenerator(
                    pf, "FNIS_AA_" + gName + "_" + clipTitle + "_MSG", varBindIds[wt[1]], childIds);
            Se64HavokPackfile.rewireGlobalTargets(pf, origClip.id, msgId, msgId);
            wrapCount++;
        }
        return wrapCount;
    }

    private static Se64HavokPackfile.HkObject cloneClipWithNewAnim(
            Se64HavokPackfile.Packfile pf,
            Se64HavokPackfile.HkObject origClip,
            String newAnimPath,
            AaClipVariant av,
            Map<String, Integer> evMap) {
        int newId = pf.objects.size();
        Se64HavokPackfile.HkObject cp = origClip.deepCopy(newId);
        pf.objects.add(cp);

        // Append new animationName cstring and redirect localFixup(+72)
        byte[] bPath = newAnimPath.replace('/', '\\').getBytes(StandardCharsets.UTF_8);
        int strOff = (cp.rawBytes.length + 15) & ~15;
        byte[] merged = Arrays.copyOf(cp.rawBytes, (strOff + bPath.length + 1 + 15) & ~15);
        System.arraycopy(bPath, 0, merged, strOff, bPath.length);
        cp.rawBytes = merged;
        for (int i = cp.localFixups.size() - 1; i >= 0; i--) {
            if (cp.localFixups.get(i).srcRel == 72) cp.localFixups.remove(i);
        }
        cp.localFixups.add(new Se64HavokPackfile.LocalFixup(72, strOff));

        // Optional T trigger override matching clip leaf filename
        String altLeafLower = new File(newAnimPath.replace('\\', '/')).getName().toLowerCase(Locale.ROOT);
        List<TriggerSpec> tSpecs = av.clipTriggers.get(altLeafLower);
        if (tSpecs != null && !tSpecs.isEmpty()) {
            List<Se64HavokPackfile.ClipTriggerSpec> cts = new ArrayList<>(tSpecs.size());
            for (TriggerSpec ts : tSpecs) {
                Integer evId = evMap.get(ts.eventName.toLowerCase(Locale.ROOT));
                if (evId == null) continue;
                Se64HavokPackfile.ClipTriggerSpec c = new Se64HavokPackfile.ClipTriggerSpec();
                c.localTime = ts.localTime;
                c.eventId = evId;
                c.relativeToEndOfClip = ts.relativeToEnd;
                cts.add(c);
            }
            if (!cts.isEmpty()) {
                int newTrigId = Se64HavokPackfile.createClipTriggerArray(pf, cts);
                for (int i = cp.globalFixups.size() - 1; i >= 0; i--) {
                    if (cp.globalFixups.get(i).srcRel == 80) cp.globalFixups.remove(i);
                }
                cp.globalFixups.add(new Se64HavokPackfile.GlobalFixup(80, newTrigId));
            }
        }
        return cp;
    }

    private static void patchAndWriteAaPexScripts(
            WorkspaceScan scan,
            List<AaModDef> activeAaMods,
            Map<String, AaGroupSlot> aaGroupsByName,
            Map<String, Integer> aaBaseByModAndGroup,
            File tmpFilesDir,
            GenerateResult res) throws IOException {
        File aa2Tmpl = scan.baseFilesLower.get("tools/generatefnis_for_users/templates/fnis_aa2_template.pex");
        if (aa2Tmpl == null) {
            aa2Tmpl = scan.baseFilesLower.get("scripts/fnis_aa2.pex");
        }
        if (aa2Tmpl != null && aa2Tmpl.isFile()) {
            byte[] pex = readFileBounded(aa2Tmpl, MAX_IO_BYTES);
            List<int[]> sortedSets = new ArrayList<>(); // { modId, groupId, base }
            for (int mi = 0; mi < Math.min(30, activeAaMods.size()); mi++) {
                AaModDef am = activeAaMods.get(mi);
                for (String gName : am.groupCounts.keySet()) {
                    AaGroupSlot gs = aaGroupsByName.get(gName);
                    if (gs == null || gs.groupId < 0 || gs.groupId > 53) continue;
                    Integer baseVal = aaBaseByModAndGroup.get(mi + "#" + gs.groupId);
                    if (baseVal == null) continue;
                    sortedSets.add(new int[]{mi, gs.groupId, baseVal});
                }
            }
            Collections.sort(sortedSets, new Comparator<int[]>() {
                @Override public int compare(int[] a, int[] b) {
                    int g = Integer.compare(a[1], b[1]);
                    return g != 0 ? g : Integer.compare(a[0], b[0]);
                }
            });

            CRC32 crc = new CRC32();
            for (int[] s : sortedSets) crc.update((s[0] + ":" + s[1] + ":" + s[2] + ";").getBytes(StandardCharsets.UTF_8));
            int crc6 = 100000 + (int) (crc.getValue() % 900000L);

            Map<String, String> repl = new LinkedHashMap<>();
            repl.put("03", String.format(Locale.US, "%02d", Math.min(30, activeAaMods.size())));
            repl.put("006", String.format(Locale.US, "%03d", Math.min(128, sortedSets.size())));
            repl.put("123456", String.format(Locale.US, "%06d", crc6));
            for (int mi = 0; mi < Math.min(30, activeAaMods.size()); mi++) {
                String ph = mi < 10 ? ("mm" + mi) : ("m" + mi);
                String px = activeAaMods.get(mi).prefix;
                if (px.length() >= 3) repl.put(ph, px.substring(0, 3));
            }
            for (int si = 0; si < Math.min(128, sortedSets.size()); si++) {
                int[] s = sortedSets.get(si);
                String ph = String.format(Locale.US, "010%03d", 100 + si);
                String val = String.format(Locale.US, "%02d%02d%02d", s[0], s[1], Math.min(99, s[2]));
                repl.put(ph, val);
            }
            byte[] patched = patchPexStringTableInPlace(pex, repl);
            writeRelBytes(tmpFilesDir, "scripts/FNIS_aa2.pex", patched);
            res.pexScriptsPatched++;
        }

        File verTmpl = scan.baseFilesLower.get("tools/generatefnis_for_users/templates/fnisversiongenerated_template.pex");
        if (verTmpl == null) verTmpl = scan.baseFilesLower.get("scripts/fnisversiongenerated.pex");
        if (verTmpl != null && verTmpl.isFile()) {
            writeRelBytes(tmpFilesDir, "scripts/FNISVersionGenerated.pex", readFileBounded(verTmpl, MAX_IO_BYTES));
            res.pexScriptsPatched++;
        }
    }

    public static byte[] patchPexStringTableInPlace(byte[] raw, Map<String, String> exactSameLenRepl)
            throws IOException {
        if (raw == null || raw.length < 24) throw new IOException("PEX zu klein");
        ByteBuffer bb = ByteBuffer.wrap(raw).order(ByteOrder.BIG_ENDIAN);
        if (bb.getInt(0) != 0xFA57C0DE) throw new IOException("Keine gueltige Papyrus PEX-Signatur");
        byte[] out = Arrays.copyOf(raw, raw.length);
        int pos = 16;
        for (int k = 0; k < 3; k++) {
            int l = bb.getShort(pos) & 0xFFFF;
            pos += 2 + l;
        }
        int strCnt = bb.getShort(pos) & 0xFFFF;
        pos += 2;
        for (int i = 0; i < strCnt; i++) {
            int l = bb.getShort(pos) & 0xFFFF;
            pos += 2;
            String s = new String(out, pos, l, StandardCharsets.UTF_8);
            String r = exactSameLenRepl.get(s);
            if (r != null) {
                byte[] rb = r.getBytes(StandardCharsets.UTF_8);
                if (rb.length != l) {
                    throw new IOException("PEX Patch-Laenge stimmt nicht fuer '" + s + "' -> '" + r + "'");
                }
                System.arraycopy(rb, 0, out, pos, l);
            }
            pos += l;
        }
        return out;
    }

    private static Map<String, AaGroupSlot> loadAaGroupTable(WorkspaceScan scan) throws IOException {
        Map<String, AaGroupSlot> out = new LinkedHashMap<>();
        File f = scan.baseFilesLower.get("tools/generatefnis_for_users/alternate_animationgroups.txt");
        if (f != null && f.isFile()) {
            String txt = new String(readFileBounded(f, MAX_IO_BYTES), StandardCharsets.UTF_8);
            AaGroupSlot cur = null;
            for (String rawLine : txt.split("\\r?\\n")) {
                String t = rawLine.trim();
                if (t.isEmpty()) continue;
                if (t.startsWith("'")) {
                    String rest = t.substring(1).trim();
                    String[] p = rest.split("\\s+");
                    if (p.length >= 2 && p[0].startsWith("_")) {
                        cur = new AaGroupSlot();
                        cur.groupName = p[0].toLowerCase(Locale.ROOT);
                        try {
                            cur.groupId = Integer.parseInt(p[1]);
                        } catch (NumberFormatException ignore) { cur.groupId = -1; }
                        if (p.length >= 3) {
                            try { cur.maxVanillaSlots = Integer.parseInt(p[2]); } catch (NumberFormatException ignore) {}
                        }
                        if (cur.groupId >= 0) out.put(cur.groupName, cur);
                    }
                    continue;
                }
                if (cur != null) {
                    String[] p = t.split("\\s+");
                    if (p.length >= 1 && p[0].toLowerCase(Locale.ROOT).endsWith(".hkx")) {
                        cur.vanillaClips.add(p[0].replace('/', '\\'));
                    }
                }
            }
            return out;
        }
        // Minimal embedded fallback if Alternate_AnimationGroups.txt wasn't imported
        for (int i = 0; i < AA_GROUP_NAMES.length; i++) {
            AaGroupSlot s = new AaGroupSlot();
            s.groupName = AA_GROUP_NAMES[i];
            s.groupId = i;
            out.put(s.groupName, s);
        }
        return out;
    }

    /* ==================== animationdatasinglefile.txt (-md Motion Data) ==================== */

    private static byte[] buildAnimationDataSingleFile(
            byte[] adRaw, WorkspaceScan scan, GenerateResult res) throws IOException {
        List<FnisAnimEntry> mdEntries = new ArrayList<>();
        for (FnisModDef fm : scan.fnisMods) {
            for (FnisAnimEntry e : fm.entries) {
                if (e.hasMotionData && e.resolvedDiskFile != null && e.resolvedDiskFile.isFile()) {
                    mdEntries.add(e);
                }
            }
        }
        if (mdEntries.isEmpty()) return adRaw;

        String rawTxt = new String(adRaw, StandardCharsets.ISO_8859_1);
        List<String> lines = new ArrayList<>(Arrays.asList(rawTxt.split("\\r?\\n", -1)));
        boolean endsEmpty = lines.size() > 1 && lines.get(lines.size() - 1).isEmpty();
        if (endsEmpty) lines.remove(lines.size() - 1);

        int maxClipId = 2000;
        List<int[]> targetProjects = findCharacterProjectBlocks(lines, maxClipIdHolder(lines));
        if (targetProjects.isEmpty()) return adRaw;

        maxClipId = maxClipIdHolder(lines)[0];
        List<String> clipLinesAdd = new ArrayList<>();
        List<String> motionLinesAdd = new ArrayList<>();
        int nextClipId = maxClipId + 1;
        int written = 0;
        for (FnisAnimEntry e : mdEntries) {
            try {
                Se64HavokPackfile.MotionData md =
                        Se64HavokPackfile.extractClipMotionData(readFileBounded(e.resolvedDiskFile, MAX_IO_BYTES));
                if (md.transT.length == 0 && md.duration <= 0f) continue;
                int cid = nextClipId++;
                clipLinesAdd.add(e.eventName);
                clipLinesAdd.add(Integer.toString(cid));
                clipLinesAdd.add("1");
                clipLinesAdd.add("0");
                clipLinesAdd.add("0");
                clipLinesAdd.add("0");
                clipLinesAdd.add("");

                motionLinesAdd.add(Integer.toString(cid));
                motionLinesAdd.add(fmtFloat(md.duration > 0f ? md.duration : (e.duration > 0f ? e.duration : 1.0f)));
                int nTr = Math.max(1, md.transT.length);
                motionLinesAdd.add(Integer.toString(nTr));
                if (md.transT.length == 0) {
                    motionLinesAdd.add(fmtFloat(md.duration > 0f ? md.duration : 1.0f) + " 0 0 0");
                } else {
                    for (int k = 0; k < md.transT.length; k++) {
                        motionLinesAdd.add(fmtFloat(md.transT[k]) + " " + fmtFloat(md.transX[k])
                                + " " + fmtFloat(md.transY[k]) + " " + fmtFloat(md.transZ[k]));
                    }
                }
                int nRot = Math.max(1, md.rotT.length);
                motionLinesAdd.add(Integer.toString(nRot));
                if (md.rotT.length == 0) {
                    motionLinesAdd.add(fmtFloat(md.duration > 0f ? md.duration : 1.0f) + " 0 0 0 1");
                } else {
                    for (int k = 0; k < md.rotT.length; k++) {
                        motionLinesAdd.add(fmtFloat(md.rotT[k]) + " " + fmtFloat(md.rotX[k]) + " "
                                + fmtFloat(md.rotY[k]) + " " + fmtFloat(md.rotZ[k]) + " " + fmtFloat(md.rotW[k]));
                    }
                }
                motionLinesAdd.add("");
                written++;
            } catch (Exception ignore) {}
        }
        if (written == 0) return adRaw;

        // Splice in reverse file offset order so earlier indices stay valid!
        Collections.sort(targetProjects, new Comparator<int[]>() {
            @Override public int compare(int[] a, int[] b) {
                return Integer.compare(b[0], a[0]);
            }
        });
        for (int[] pb : targetProjects) {
            int b1HdrIdx = pb[0], b1Len = pb[1];
            int b2HdrIdx = pb[2], b2Len = pb[3];
            // pb = { b1HdrIdx, b1Len, b2HdrIdx, b2Len }; splice Block2 first, then Block1!
            lines.addAll(b2HdrIdx + 1 + b2Len, motionLinesAdd);
            lines.set(b2HdrIdx, Integer.toString(b2Len + motionLinesAdd.size()));
            lines.addAll(b1HdrIdx + 1 + b1Len, clipLinesAdd);
            lines.set(b1HdrIdx, Integer.toString(b1Len + clipLinesAdd.size()));
        }
        res.motionEntriesWritten = written;

        StringBuilder sb = new StringBuilder(rawTxt.length() + written * 256);
        for (String l : lines) sb.append(l).append("\r\n");
        return sb.toString().getBytes(StandardCharsets.ISO_8859_1);
    }

    private static int[] maxClipIdHolder(List<String> lines) {
        int max = 2000;
        for (int i = 0; i < lines.size(); i++) {
            String s = lines.get(i).trim();
            if ("Behaviors\\0_Master.hkx".equalsIgnoreCase(s) && i >= 2) {
                try {
                    int n1 = Integer.parseInt(lines.get(i - 2).trim());
                    for (int k = i; k < Math.min(lines.size() - 2, i + n1); k++) {
                        if ("0".equals(lines.get(k).trim()) && "0".equals(lines.get(k + 1).trim()) && k >= 2) {
                            try {
                                int cid = Integer.parseInt(lines.get(k - 2).trim());
                                if (cid > max && cid < 1000000) max = cid;
                            } catch (NumberFormatException ignore) {}
                        }
                    }
                } catch (Exception ignore) {}
            }
        }
        return new int[]{max};
    }

    private static List<int[]> findCharacterProjectBlocks(List<String> lines, int[] outMaxUnused) {
        List<int[]> res = new ArrayList<>();
        if (lines.isEmpty()) return res;
        int nProj;
        try {
            nProj = Integer.parseInt(lines.get(0).trim());
        } catch (NumberFormatException e) {
            return res;
        }
        int cursor = 1 + nProj;
        for (int p = 0; p < nProj && cursor + 2 < lines.size(); p++) {
            int b1HdrIdx = cursor;
            int b1Len = Integer.parseInt(lines.get(b1HdrIdx).trim());
            int b2HdrIdx = b1HdrIdx + 1 + b1Len;
            if (b2HdrIdx >= lines.size()) break;
            int b2Len = Integer.parseInt(lines.get(b2HdrIdx).trim());

            String projName = lines.get(1 + p).trim();
            if ("DefaultFemale.txt".equalsIgnoreCase(projName) || "DefaultMale.txt".equalsIgnoreCase(projName)) {
                res.add(new int[]{b1HdrIdx, b1Len, b2HdrIdx, b2Len});
            }
            cursor = b2HdrIdx + 1 + b2Len;
        }
        return res;
    }

    /* ==================== Small Utilities ==================== */

    private static FnisModDef findModDefByName(WorkspaceScan scan, String modName) {
        for (FnisModDef fm : scan.fnisMods) {
            if (fm.modName.equalsIgnoreCase(modName)) return fm;
        }
        return null;
    }

    private static Map<String, String> indexModClipsByLeaf(FnisModDef fm) {
        Map<String, String> m = new LinkedHashMap<>();
        if (fm == null || fm.animDir == null || !fm.animDir.isDirectory()) return m;
        List<File> list = new ArrayList<>();
        collectFilesRecursive(fm.animDir, list);
        String base = fm.animDir.getPath();
        for (File f : list) {
            if (!f.getName().toLowerCase(Locale.ROOT).endsWith(".hkx")) continue;
            String rel = relativeTo(base, f);
            if (rel != null) {
                String charRel = "Animations\\" + fm.modName + "\\" + rel.replace('/', '\\');
                m.put(f.getName().toLowerCase(Locale.ROOT), charRel);
            }
        }
        return m;
    }

    private static String resolveAaClipCharacterPath(
            String modName, String prefix, int slotIndex, String vanillaSubPath, Map<String, String> modClipsByLeaf) {
        String leaf = new File(vanillaSubPath.replace('\\', '/')).getName();
        String expectedLeaf = prefix + slotIndex + "_" + leaf;
        String exact = modClipsByLeaf.get(expectedLeaf.toLowerCase(Locale.ROOT));
        if (exact != null) return exact;
        return "Animations\\" + modName + "\\" + expectedLeaf;
    }

    private static List<String> collectActiveAaGroupVarOrder(Map<String, List<AaClipVariant>> variantsByGroup) {
        List<String> out = new ArrayList<>(variantsByGroup.size());
        for (String g : AA_GROUP_NAMES) {
            if (variantsByGroup.containsKey(g)) out.add(g);
        }
        for (String g : variantsByGroup.keySet()) {
            if (!out.contains(g)) out.add(g);
        }
        return out;
    }

    private static int[] toIntArray(List<Integer> list) {
        int[] out = new int[list.size()];
        for (int i = 0; i < list.size(); i++) out[i] = list.get(i);
        return out;
    }

    private static String fmtFloat(float v) {
        if (!Float.isFinite(v) || Math.abs(v) < 1e-6f) return "0";
        String s = String.format(Locale.US, "%.6f", v);
        while (s.contains(".") && (s.endsWith("0") || s.endsWith("."))) {
            boolean dot = s.endsWith(".");
            s = s.substring(0, s.length() - 1);
            if (dot) break;
        }
        return s.isEmpty() ? "0" : s;
    }

    private static void writeRelBytes(File rootDir, String rel, byte[] data) throws IOException {
        String norm = rel.replace('\\', '/');
        File dst = new File(rootDir, norm);
        File parent = dst.getParentFile();
        if (parent != null && !parent.isDirectory() && !parent.mkdirs()) {
            throw new IOException("Kann Verzeichnis nicht erstellen: " + parent);
        }
        File part = new File(parent, dst.getName() + ".part");
        try (FileOutputStream out = new FileOutputStream(part)) {
            out.write(data);
            out.getFD().sync();
        } catch (IOException e) {
            part.delete();
            throw e;
        }
        if (!part.renameTo(dst)) {
            if (dst.exists()) dst.delete();
            if (!part.renameTo(dst)) {
                part.delete();
                throw new IOException("Atomares Schreiben fehlgeschlagen: " + dst);
            }
        }
    }

    private static byte[] readFileBounded(File f, int maxBytes) throws IOException {
        long len = f.length();
        if (len > maxBytes) throw new IOException("Datei zu gross (" + len + " B): " + f.getName());
        byte[] buf = new byte[(int) len];
        try (FileInputStream in = new FileInputStream(f)) {
            int off = 0;
            while (off < buf.length) {
                int r = in.read(buf, off, buf.length - off);
                if (r < 0) break;
                off += r;
            }
            return off == buf.length ? buf : Arrays.copyOf(buf, off);
        }
    }

    private static File findChildCI(File dir, String targetName) {
        if (dir == null || !dir.isDirectory()) return null;
        File[] list = dir.listFiles();
        if (list == null) return null;
        for (File f : list) {
            if (f.getName().equalsIgnoreCase(targetName)) return f;
        }
        return null;
    }

    private static void collectFilesRecursive(File dir, List<File> out) {
        File[] list = dir.listFiles();
        if (list == null) return;
        for (File f : list) {
            if (f.isDirectory()) collectFilesRecursive(f, out);
            else if (f.isFile()) out.add(f);
        }
    }

    private static String relativeTo(String basePath, File child) {
        String p = child.getPath();
        if (p.equals(basePath)) return "";
        String prefix = basePath.endsWith(File.separator) ? basePath : (basePath + File.separator);
        if (!p.startsWith(prefix)) return null;
        return p.substring(prefix.length()).replace('\\', '/');
    }

    private static void deleteRecursive(File f) {
        if (f == null || !f.exists()) return;
        if (f.isDirectory()) {
            File[] kids = f.listFiles();
            if (kids != null) {
                for (File k : kids) deleteRecursive(k);
            }
        }
        f.delete();
    }
}

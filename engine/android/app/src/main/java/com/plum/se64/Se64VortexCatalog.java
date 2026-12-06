package com.plum.se64;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Collections;
import java.util.Comparator;
import java.util.Enumeration;
import java.util.LinkedHashMap;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.PriorityQueue;
import java.util.Set;
import java.util.regex.Matcher;
import java.util.regex.Pattern;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;

/**
 * Pure-Java Vortex-inspired Mod Manager engine for SE64 Android (zero {@code android.*} imports).
 *
 * <p>Architecture tailored to {@code mods_overlay64.h} + {@code directory64.h}:
 * <ul>
 *   <li>Isolated mod staging under {@code <runDir>/ModStaging/<modId>/files/}.</li>
 *   <li>Manifest-tracked incremental deployment into {@code <runDir>/Mods/} using real regular
 *       files (no symlinks — {@code directory64.h} uses {@code O_NOFOLLOW} and Android OBB is FUSE).</li>
 *   <li>Deterministic per-file conflict detection, Before/After mod rules, and DFS cycle checks.</li>
 *   <li>LOOT-style topological plugin sorter honoring ESM flags, TES4 {@code MAST} dependencies,
 *       plugin groups, custom rules, AE-Disabled detection, and {@code se64.plugins} parity.</li>
 *   <li>Multi-profile switching and automatic SE64 compatibility warnings (SKSE64 DLLs, non-ASCII,
 *       compressed TES4 headers, missing masters, 255-plugin limit).</li>
 * </ul>
 */
public final class Se64VortexCatalog {
    public static final String CATALOG_DIR_NAME = "ModStaging";
    public static final String PROFILES_DIR_NAME = "ModProfiles";
    private static final String CATALOG_FILE = "catalog.json";
    private static final String MANIFEST_FILE = "deploy-manifest.json";
    private static final String PROFILES_FILE = "profiles.json";
    private static final int COPY_BUF_BYTES = 65536;
    private static final long MAX_STAGED_MOD_BYTES = 32L * 1024L * 1024L * 1024L;
    private static final long MAX_DIRECT_7Z_FOMOD_OFFSET = 32L * 1024L * 1024L;

    private static final Pattern NEXUS_2026_RE = Pattern.compile(
            "^(.+?)\\s+(\\d{1,7})\\s+([A-Za-z0-9._-]+)\\s+(\\d{4}-\\d{2}-\\d{2}T\\d{2}-\\d{2}Z)\\s+([A-Za-z0-9]{6,16})$");
    private static final Pattern DUP_COPY_RE = Pattern.compile("^(.*?)\\s*\\((\\d{1,2})\\)$");

    private static final Set<String> SKY_DATA_ROOTS = new LinkedHashSet<>();
    static {
        String[] dirs = {
            "meshes", "textures", "scripts", "interface", "sound", "music", "strings",
            "seq", "skse", "shadersfx", "grass", "lodsettings", "video", "distantlod",
            "dialogueviews", "facegen", "misc", "menus", "calientetools", "prismaui"
        };
        Collections.addAll(SKY_DATA_ROOTS, dirs);
    }

    private Se64VortexCatalog() {}

    public enum ModCategory {
        ALL("Alle Kategorien", "All Categories"),
        PATCHES("Patches & Fixes", "Patches & Fixes"),
        GRAPHICS("Grafik & Texturen", "Graphics & Textures"),
        GAMEPLAY("Gameplay", "Gameplay"),
        WORLD("Quests & Welt", "Quests & World"),
        UI_AUDIO("UI & Audio", "UI & Audio"),
        GEAR("R\u00FCstung & Waffen", "Armor & Weapons"),
        ANIMATION("Animationen", "Animations"),
        COOP("Co-op", "Co-op"),
        OTHER("Sonstige", "Other");

        public final String label;
        public final String labelEn;

        ModCategory(String label, String labelEn) {
            this.label = label;
            this.labelEn = labelEn;
        }

        public String label(boolean de) {
            return de ? label : labelEn;
        }

        public static ModCategory fromName(String raw) {
            if (raw != null) {
                for (ModCategory c : values()) {
                    if (c.name().equalsIgnoreCase(raw)) return c;
                }
            }
            return OTHER;
        }
    }

    public enum PluginGroup {
        MASTER("Master / Basis", "Master / Base"),
        FIXES("Patches & Fixes", "Patches & Fixes"),
        WORLD("Welt & Overhauls", "World & Overhauls"),
        GAMEPLAY("Gameplay & Items", "Gameplay & Items"),
        UI_AUDIO("UI & Audio", "UI & Audio"),
        LATE("Sp\u00E4te Overrides", "Late Overrides"),
        COOP("Co-op", "Co-op");

        public final String label;
        public final String labelEn;

        PluginGroup(String label, String labelEn) {
            this.label = label;
            this.labelEn = labelEn;
        }

        public String label(boolean de) {
            return de ? label : labelEn;
        }

        public static PluginGroup fromName(String raw) {
            if (raw != null) {
                for (PluginGroup g : values()) {
                    if (g.name().equalsIgnoreCase(raw)) return g;
                }
            }
            return GAMEPLAY;
        }
    }

    public interface ProgressCb {
        void onProgress(int done, int total, String label);
    }

    public static final class StagedFile {
        public String relPath = "";
        public long size;
        public long mtime;
    }

    public static final class ManagedMod {
        public String id = "";
        public String name = "";
        public String version = "";
        public String author = "";
        public String nexusId = "";
        public String sourceArchive = "";
        public ModCategory category = ModCategory.OTHER;
        public String notes = "";
        public long installedAtMs;
        public boolean fomodInstalled;
        public long totalBytes;
        public boolean hasAssets;
        public boolean hasWindowsExe;
        public boolean hasCustomAnimations;
        public boolean hasFnisList;
        public boolean isBodySlideSourceOnly;
        public boolean hasSkyUiWithoutSkse;
        public final List<StagedFile> files = new ArrayList<>();
        public final List<String> pluginFiles = new ArrayList<>();
        public final List<String> bsaFiles = new ArrayList<>();
        public final List<String> skseDlls = new ArrayList<>();
        public final List<String> nonAsciiPaths = new ArrayList<>();
        public final List<String> invalidPlugins = new ArrayList<>();

        public boolean hasWarnings() {
            return !skseDlls.isEmpty() || !nonAsciiPaths.isEmpty() || !invalidPlugins.isEmpty()
                    || hasWindowsExe || isBodySlideSourceOnly;
        }
    }

    public static final class OrderRule {
        public String beforeId = "";
        public String afterId = "";

        public OrderRule() {}

        public OrderRule(String beforeId, String afterId) {
            this.beforeId = beforeId;
            this.afterId = afterId;
        }
    }

    public static final class PluginPref {
        public String filename = "";
        public boolean enabled = true;
        public PluginGroup group = PluginGroup.GAMEPLAY;
    }

    public static final class ModProfile {
        public String id = "default";
        public String name = "Standard";
        public final List<String> enabledModIds = new ArrayList<>();
        public final List<OrderRule> modRules = new ArrayList<>();
        public final List<PluginPref> pluginOrder = new ArrayList<>();
        public final List<OrderRule> pluginRules = new ArrayList<>();
        public boolean needsDeploy;

        public boolean isModEnabled(String modId) {
            return enabledModIds.contains(modId);
        }
    }

    public static final class DeployedFileRecord {
        public String modId = "";
        public String relPath = "";
        public long size;
        public long mtime;
    }

    public static final class VortexState {
        public final Map<String, ManagedMod> modsById = new LinkedHashMap<>();
        public final List<ModProfile> profiles = new ArrayList<>();
        public String activeProfileId = "default";
        public final Map<String, DeployedFileRecord> manifest = new LinkedHashMap<>();

        public ModProfile activeProfile() {
            for (ModProfile p : profiles) {
                if (p.id.equals(activeProfileId)) return p;
            }
            if (profiles.isEmpty()) {
                ModProfile def = new ModProfile();
                profiles.add(def);
                activeProfileId = def.id;
                return def;
            }
            activeProfileId = profiles.get(0).id;
            return profiles.get(0);
        }

        public ModProfile findProfile(String id) {
            for (ModProfile p : profiles) {
                if (p.id.equals(id)) return p;
            }
            return null;
        }
    }

    public static final class ConflictPair {
        public String modAId = "";
        public String modBId = "";
        public String winnerModId = "";
        public final List<String> files = new ArrayList<>();
        public boolean hasExplicitRule;
        /** 0 = no rule, 1 = A before B (B wins), -1 = B before A (A wins). */
        public int ruleDirection;
    }

    public static final class DeploymentPlan {
        public final List<String> resolvedModOrder = new ArrayList<>();
        public boolean hasCycle;
        public final List<String> cycleModIds = new ArrayList<>();
        public String cycleDescription = "";
        public final Map<String, String> fileWinnerModId = new LinkedHashMap<>();
        public final Map<String, String> fileWinnerRelPath = new LinkedHashMap<>();
        public final List<ConflictPair> conflicts = new ArrayList<>();
        public final Map<String, Integer> conflictCountByMod = new LinkedHashMap<>();
    }

    public static final class DeployResult {
        public int copiedFiles;
        public int skippedUnchanged;
        public int removedFiles;
        public int totalDeployedFiles;
        public int activePlugins;
        public String error = "";
    }

    public static final class PluginDiagnostic {
        public enum Status {
            OK,
            MISSING_MASTER,
            MASTER_IN_AE_DISABLED,
            WRONG_ORDER,
            HEADER_INVALID
        }

        public String filename = "";
        public String ownerModId = "";
        public String ownerModName = "";
        public boolean enabled;
        public PluginGroup group = PluginGroup.GAMEPLAY;
        public Se64ModManager.PluginHeader header = new Se64ModManager.PluginHeader();
        public long fileBytes;
        public Status status = Status.OK;
        public String detail = "";
        public int slotIndex = -1;
    }

    public static final class PluginStateReport {
        public final List<PluginDiagnostic> plugins = new ArrayList<>();
        public int enabledCount;
        public int fullSlotCount;
        public int lightSlotCount;
        public int warningCount;
        public boolean exceeds255Limit;
        public boolean hasPluginRuleCycle;
        public String pluginCycleDescription = "";
        public String compatHash = "vanilla";
    }

    public static final class NexusMeta {
        public String displayName = "";
        public String nexusId = "";
        public String version = "";
        public boolean hasDuplicateCopyTag;
    }

    public static final class InspectArchiveResult {
        public boolean hasFomod;
        public boolean hasBain;
        public boolean fomodDeepInSolid;
        public Se64FomodParser.FomodConfig fomodConfig;
        public final List<String> allEntries = new ArrayList<>();
        public NexusMeta nexusMeta = new NexusMeta();
        public boolean hasZipSlipSkipped;
        public int totalEntries;
    }

    /* ==================== Nexus Filename Metadata ==================== */

    public static NexusMeta parseNexusArchiveName(String filename) {
        NexusMeta meta = new NexusMeta();
        if (filename == null || filename.trim().isEmpty()) {
            meta.displayName = "Mod";
            return meta;
        }
        String leaf = new File(filename.replace('\\', '/')).getName().trim();
        int dot = leaf.lastIndexOf('.');
        String stem = dot > 0 ? leaf.substring(0, dot) : leaf;

        Matcher dupM = DUP_COPY_RE.matcher(stem);
        if (dupM.matches()) {
            meta.hasDuplicateCopyTag = true;
            stem = dupM.group(1).trim();
        }

        Matcher m2026 = NEXUS_2026_RE.matcher(stem);
        if (m2026.matches()) {
            meta.displayName = m2026.group(1).replace('_', ' ').trim();
            meta.nexusId = m2026.group(2);
            meta.version = m2026.group(3);
            if (meta.displayName.isEmpty()) meta.displayName = stem;
            return meta;
        }

        String[] tok = stem.split("-");
        int n = tok.length;

        /* Strip optional Unix upload timestamp at tail (10 digits, e.g. 1509536744). */
        if (n >= 4 && tok[n - 1].matches("\\d{9,11}")) {
            try {
                long ts = Long.parseLong(tok[n - 1]);
                if (ts >= 1_200_000_000L && ts <= 2_999_999_999L) {
                    n--;
                }
            } catch (NumberFormatException ignore) {}
        }

        int nexusIdx = -1;
        /* Prefer rightmost token >= 1 that looks like a Nexus Mod ID with <= 4 version segments after it. */
        for (int i = 1; i < n; i++) {
            if (!tok[i].matches("\\d{1,7}")) continue;
            int tailCount = n - 1 - i;
            if (tailCount >= 1 && tailCount <= 4) {
                if (nexusIdx < 0 || tok[i].length() >= 3) {
                    nexusIdx = i;
                }
            }
        }
        /* Handle "<Name>-<ModId>" without version tail only if ModId has >= 3 digits. */
        if (nexusIdx < 0 && n >= 2 && tok[n - 1].matches("\\d{3,7}")) {
            nexusIdx = n - 1;
        }

        if (nexusIdx >= 1) {
            StringBuilder nameSb = new StringBuilder();
            for (int i = 0; i < nexusIdx; i++) {
                if (i > 0) nameSb.append('-');
                nameSb.append(tok[i]);
            }
            meta.displayName = nameSb.toString().replace('_', ' ').trim();
            meta.nexusId = tok[nexusIdx];
            if (nexusIdx + 1 < n) {
                StringBuilder verSb = new StringBuilder();
                for (int i = nexusIdx + 1; i < n; i++) {
                    if (verSb.length() > 0) verSb.append('.');
                    verSb.append(tok[i]);
                }
                meta.version = verSb.toString();
            }
        } else {
            meta.displayName = stem.replace('_', ' ').trim();
        }
        if (meta.displayName.isEmpty()) meta.displayName = stem;
        return meta;
    }

    /* ==================== State Load / Save / Unmanaged Adoption ==================== */

    public static VortexState load(File runDir) {
        VortexState state = new VortexState();
        if (runDir == null) {
            state.activeProfile();
            return state;
        }
        File stagingDir = new File(runDir, CATALOG_DIR_NAME);
        File catalogFile = new File(stagingDir, CATALOG_FILE);
        File manifestFile = new File(stagingDir, MANIFEST_FILE);
        File profilesFile = new File(new File(runDir, PROFILES_DIR_NAME), PROFILES_FILE);

        if (catalogFile.isFile()) {
            loadCatalogJson(catalogFile, state);
        }
        if (manifestFile.isFile()) {
            loadManifestJson(manifestFile, state);
        }
        if (profilesFile.isFile()) {
            loadProfilesJson(profilesFile, state);
        }
        state.activeProfile();

        /* Clean out stale IDs referencing deleted staging mods. */
        for (ModProfile p : state.profiles) {
            List<String> validIds = new ArrayList<>();
            for (String id : p.enabledModIds) {
                if (state.modsById.containsKey(id) && !validIds.contains(id)) validIds.add(id);
            }
            p.enabledModIds.clear();
            p.enabledModIds.addAll(validIds);

            List<OrderRule> validRules = new ArrayList<>();
            for (OrderRule r : p.modRules) {
                if (state.modsById.containsKey(r.beforeId) && state.modsById.containsKey(r.afterId)
                        && !r.beforeId.equals(r.afterId)) {
                    validRules.add(r);
                }
            }
            p.modRules.clear();
            p.modRules.addAll(validRules);
        }

        boolean adopted = adoptUnmanagedMods(runDir, state);
        if (adopted || !catalogFile.isFile() || !profilesFile.isFile()) {
            try {
                save(runDir, state);
            } catch (IOException ignore) {}
        }
        return state;
    }

    public static void save(File runDir, VortexState state) throws IOException {
        if (runDir == null || state == null) return;
        File stagingDir = new File(runDir, CATALOG_DIR_NAME);
        File profilesDir = new File(runDir, PROFILES_DIR_NAME);
        ensureDir(stagingDir);
        ensureDir(profilesDir);

        Se64ConfigStore.atomicWrite(new File(stagingDir, CATALOG_FILE),
                serializeCatalogJson(state).getBytes(StandardCharsets.UTF_8));
        Se64ConfigStore.atomicWrite(new File(stagingDir, MANIFEST_FILE),
                serializeManifestJson(state).getBytes(StandardCharsets.UTF_8));
        Se64ConfigStore.atomicWrite(new File(profilesDir, PROFILES_FILE),
                serializeProfilesJson(state).getBytes(StandardCharsets.UTF_8));
    }

    /**
     * Adopts pre-existing files inside {@code run/Mods/} that are not tracked in
     * {@code deploy-manifest.json} (e.g. legacy upgrades or ADB-pushed mods) without data loss.
     */
    private static boolean adoptUnmanagedMods(File runDir, VortexState state) {
        File modsDir = new File(runDir, "Mods");
        if (!modsDir.isDirectory()) return false;

        List<File> untracked = new ArrayList<>();
        collectFilesRecursive(modsDir, untracked);
        List<String> untrackedRel = new ArrayList<>();
        String modsBase = modsDir.getPath();
        for (File f : untracked) {
            String rel = relativeTo(modsBase, f);
            if (rel == null) continue;
            if (!state.manifest.containsKey(rel.toLowerCase(Locale.ROOT))) {
                untrackedRel.add(rel);
            }
        }
        if (untrackedRel.isEmpty()) return false;

        Set<String> enabledPluginsLower = new LinkedHashSet<>();
        List<String> existingPluginsOrder = Se64ModManager.readSe64PluginsList(runDir);
        for (String p : existingPluginsOrder) enabledPluginsLower.add(p.toLowerCase(Locale.ROOT));

        /* Group top-level plugins with matching <stem>*.bsa archives cleanly. */
        List<String> topPlugins = new ArrayList<>();
        for (String rel : untrackedRel) {
            if (rel.indexOf('/') < 0 && Se64ModManager.isPluginFilename(rel)) {
                topPlugins.add(rel);
            }
        }
        /* Keep previous se64.plugins relative order when adopting. */
        Collections.sort(topPlugins, new Comparator<String>() {
            @Override public int compare(String a, String b) {
                int ia = indexOfIgnoreCase(existingPluginsOrder, a);
                int ib = indexOfIgnoreCase(existingPluginsOrder, b);
                if (ia >= 0 && ib >= 0) return Integer.compare(ia, ib);
                if (ia >= 0) return -1;
                if (ib >= 0) return 1;
                return a.compareToIgnoreCase(b);
            }
        });

        Set<String> claimed = new LinkedHashSet<>();
        ModProfile prof = state.activeProfile();

        for (String plugRel : topPlugins) {
            boolean isCoop = "se64coop.esp".equalsIgnoreCase(plugRel);
            String stem = stripExtension(plugRel);
            List<String> groupFiles = new ArrayList<>();
            groupFiles.add(plugRel);
            claimed.add(plugRel.toLowerCase(Locale.ROOT));

            for (String cand : untrackedRel) {
                String cl = cand.toLowerCase(Locale.ROOT);
                if (claimed.contains(cl)) continue;
                if (cand.indexOf('/') < 0 && cl.endsWith(".bsa")
                        && cl.startsWith(stem.toLowerCase(Locale.ROOT))) {
                    groupFiles.add(cand);
                    claimed.add(cl);
                }
            }

            String modId = isCoop ? "se64coop" : uniqueModId(state, "legacy-" + stem);
            ManagedMod existing = state.modsById.get(modId);
            ManagedMod mod = existing != null ? existing : new ManagedMod();
            mod.id = modId;
            if (mod.name.isEmpty()) {
                mod.name = isCoop ? "SE64 Co-op (SE64Coop.esp)" : stem;
            }
            mod.category = isCoop ? ModCategory.COOP : ModCategory.OTHER;
            mod.installedAtMs = mod.installedAtMs == 0 ? System.currentTimeMillis() : mod.installedAtMs;

            try {
                copyDeployedGroupIntoStaging(runDir, state, modsDir, mod, groupFiles);
                state.modsById.put(mod.id, mod);
                boolean enableMod = isCoop
                        ? (enabledPluginsLower.contains("se64coop.esp") || existingPluginsOrder.isEmpty())
                        : (enabledPluginsLower.contains(plugRel.toLowerCase(Locale.ROOT)) || existingPluginsOrder.isEmpty());
                if (enableMod && !prof.enabledModIds.contains(mod.id)) {
                    prof.enabledModIds.add(mod.id);
                }
                ensurePluginPref(prof, plugRel, enabledPluginsLower.contains(plugRel.toLowerCase(Locale.ROOT)),
                        inferPluginGroup(plugRel, mod.category, mod.files.isEmpty() ? null : new File(new File(runDir, "Mods"), plugRel)));
            } catch (IOException ignore) {}
        }

        List<String> leftover = new ArrayList<>();
        for (String rel : untrackedRel) {
            if (!claimed.contains(rel.toLowerCase(Locale.ROOT))) leftover.add(rel);
        }
        if (!leftover.isEmpty()) {
            String modId = uniqueModId(state, "unmanaged-assets");
            ManagedMod mod = new ManagedMod();
            mod.id = modId;
            mod.name = "Vorhandene Dateien (Mods/)";
            mod.category = ModCategory.OTHER;
            mod.installedAtMs = System.currentTimeMillis();
            mod.notes = "Automatisch \u00FCbernommen aus bestehendem run/Mods/-Verzeichnis.";
            try {
                copyDeployedGroupIntoStaging(runDir, state, modsDir, mod, leftover);
                state.modsById.put(mod.id, mod);
                if (!prof.enabledModIds.contains(mod.id)) prof.enabledModIds.add(mod.id);
            } catch (IOException ignore) {}
        }
        syncPluginOrderList(runDir, state, collectActiveDeployedPluginFiles(runDir, state));
        return true;
    }

    private static void copyDeployedGroupIntoStaging(
            File runDir, VortexState state, File modsDir, ManagedMod mod, List<String> relPaths) throws IOException {
        File stageFilesDir = modFilesDir(runDir, mod.id);
        ensureDir(stageFilesDir);
        for (String rel : relPaths) {
            File src = new File(modsDir, rel);
            if (!src.isFile()) continue;
            File dst = safeResolveChild(stageFilesDir, rel);
            if (dst == null) continue;
            streamFileCopy(src, dst);
            long mtime = src.lastModified();
            if (mtime > 0) dst.setLastModified(mtime);

            DeployedFileRecord rec = new DeployedFileRecord();
            rec.modId = mod.id;
            rec.relPath = rel;
            rec.size = dst.length();
            rec.mtime = dst.lastModified();
            state.manifest.put(rel.toLowerCase(Locale.ROOT), rec);
        }
        rescanStagedMod(runDir, mod);
    }

    /* ==================== Inspection & Streaming Staging ==================== */

    public static InspectArchiveResult inspectZipArchive(File zipFile, String originalName) throws IOException {
        InspectArchiveResult res = new InspectArchiveResult();
        res.nexusMeta = parseNexusArchiveName(originalName);
        if (zipFile == null || !zipFile.isFile()) {
            throw new IOException("ZIP-Datei nicht gefunden");
        }
        String infoPath = null;
        String modulePath = null;
        String fomodPrefix = "";

        try (ZipFile zf = new ZipFile(zipFile)) {
            Enumeration<? extends ZipEntry> en = zf.entries();
            while (en.hasMoreElements()) {
                ZipEntry ze = en.nextElement();
                res.totalEntries++;
                if (ze.isDirectory()) continue;
                String norm = Se64FomodParser.normalizeArchiveRel(ze.getName());
                if (norm == null) {
                    res.hasZipSlipSkipped = true;
                    continue;
                }
                res.allEntries.add(norm);
                String low = norm.toLowerCase(Locale.ROOT);
                if (low.equals("fomod/info.xml") || low.endsWith("/fomod/info.xml")) {
                    if (infoPath == null || norm.length() < infoPath.length()) infoPath = norm;
                } else if (low.equals("fomod/moduleconfig.xml") || low.endsWith("/fomod/moduleconfig.xml")) {
                    if (modulePath == null || norm.length() < modulePath.length()) {
                        modulePath = norm;
                        int idx = low.lastIndexOf("fomod/moduleconfig.xml");
                        fomodPrefix = idx > 0 ? norm.substring(0, idx) : "";
                    }
                }
            }
            if (modulePath != null) {
                Se64FomodParser.FomodInfo info = infoPath != null
                        ? Se64FomodParser.parseInfoXml(readZipEntryBounded(zf, infoPath, 2 * 1024 * 1024))
                        : new Se64FomodParser.FomodInfo();
                byte[] mcBytes = readZipEntryBounded(zf, modulePath, 16 * 1024 * 1024);
                try {
                    res.fomodConfig = Se64FomodParser.parseModuleConfig(mcBytes, info, fomodPrefix);
                    res.hasFomod = true;
                    applyFomodInfoToMeta(res.fomodConfig, res.nexusMeta);
                } catch (Exception xmlErr) {
                    throw new IOException("FOMOD ModuleConfig.xml ung\u00FCltig: " + xmlErr.getMessage(), xmlErr);
                }
            } else {
                Se64FomodParser.FomodConfig bain = Se64FomodParser.detectBainOptions(
                        res.allEntries, res.nexusMeta.displayName);
                if (bain != null) {
                    res.hasBain = true;
                    res.fomodConfig = bain;
                }
            }
        } catch (IOException zipFallback) {
            return inspectZipViaExtractor(zipFile, originalName);
        }
        return res;
    }

    private static InspectArchiveResult inspectZipViaExtractor(File zipFile, String originalName) throws IOException {
        InspectArchiveResult res = new InspectArchiveResult();
        res.nexusMeta = parseNexusArchiveName(originalName);
        Se64SevenZipExtractor.ZipEntryRecord infoRec = null;
        Se64SevenZipExtractor.ZipEntryRecord moduleRec = null;
        String infoNorm = null;
        String moduleNorm = null;
        String fomodPrefix = "";
        try (Se64SevenZipExtractor.FileByteSource src = new Se64SevenZipExtractor.FileByteSource(zipFile)) {
            List<Se64SevenZipExtractor.ZipEntryRecord> recs = Se64SevenZipExtractor.inspectZipEntries(src);
            for (Se64SevenZipExtractor.ZipEntryRecord rec : recs) {
                res.totalEntries++;
                if (rec.isDir) continue;
                String norm = Se64FomodParser.normalizeArchiveRel(rec.name);
                if (norm == null) {
                    res.hasZipSlipSkipped = true;
                    continue;
                }
                res.allEntries.add(norm);
                String low = norm.toLowerCase(Locale.ROOT);
                if (low.equals("fomod/info.xml") || low.endsWith("/fomod/info.xml")) {
                    if (infoNorm == null || norm.length() < infoNorm.length()) {
                        infoNorm = norm; infoRec = rec;
                    }
                } else if (low.equals("fomod/moduleconfig.xml") || low.endsWith("/fomod/moduleconfig.xml")) {
                    if (moduleNorm == null || norm.length() < moduleNorm.length()) {
                        moduleNorm = norm; moduleRec = rec;
                        int idx = low.lastIndexOf("fomod/moduleconfig.xml");
                        fomodPrefix = idx > 0 ? norm.substring(0, idx) : "";
                    }
                }
            }
            if (moduleRec != null) {
                Se64FomodParser.FomodInfo info = infoRec != null
                        ? Se64FomodParser.parseInfoXml(Se64SevenZipExtractor.readZipEntryBytes(src, infoRec, 2 * 1024 * 1024))
                        : new Se64FomodParser.FomodInfo();
                byte[] mcBytes = Se64SevenZipExtractor.readZipEntryBytes(src, moduleRec, 16 * 1024 * 1024);
                try {
                    res.fomodConfig = Se64FomodParser.parseModuleConfig(mcBytes, info, fomodPrefix);
                    res.hasFomod = true;
                    applyFomodInfoToMeta(res.fomodConfig, res.nexusMeta);
                } catch (Exception xmlErr) {
                    throw new IOException("FOMOD ModuleConfig.xml ung\u00FCltig: " + xmlErr.getMessage(), xmlErr);
                }
            } else {
                Se64FomodParser.FomodConfig bain = Se64FomodParser.detectBainOptions(
                        res.allEntries, res.nexusMeta.displayName);
                if (bain != null) {
                    res.hasBain = true;
                    res.fomodConfig = bain;
                }
            }
        }
        return res;
    }

    public static InspectArchiveResult inspectExtractedDir(File rootDir, String folderName) throws IOException {
        InspectArchiveResult res = new InspectArchiveResult();
        res.nexusMeta = parseNexusArchiveName(folderName);
        if (rootDir == null || !rootDir.isDirectory()) {
            throw new IOException("Ordner nicht gefunden");
        }
        List<File> files = new ArrayList<>();
        collectFilesRecursive(rootDir, files);
        String base = rootDir.getPath();
        String infoPath = null;
        String modulePath = null;
        String fomodPrefix = "";

        for (File f : files) {
            res.totalEntries++;
            String rel = relativeTo(base, f);
            String norm = Se64FomodParser.normalizeArchiveRel(rel);
            if (norm == null) {
                res.hasZipSlipSkipped = true;
                continue;
            }
            res.allEntries.add(norm);
            String low = norm.toLowerCase(Locale.ROOT);
            if (low.equals("fomod/info.xml") || low.endsWith("/fomod/info.xml")) {
                if (infoPath == null || norm.length() < infoPath.length()) infoPath = norm;
            } else if (low.equals("fomod/moduleconfig.xml") || low.endsWith("/fomod/moduleconfig.xml")) {
                if (modulePath == null || norm.length() < modulePath.length()) {
                    modulePath = norm;
                    int idx = low.lastIndexOf("fomod/moduleconfig.xml");
                    fomodPrefix = idx > 0 ? norm.substring(0, idx) : "";
                }
            }
        }

        if (modulePath != null) {
            Se64FomodParser.FomodInfo info = infoPath != null
                    ? Se64FomodParser.parseInfoXml(Se64ConfigStore.readBounded(new File(rootDir, infoPath), 2 * 1024 * 1024))
                    : new Se64FomodParser.FomodInfo();
            byte[] mcBytes = Se64ConfigStore.readBounded(new File(rootDir, modulePath), 16 * 1024 * 1024);
            try {
                res.fomodConfig = Se64FomodParser.parseModuleConfig(mcBytes, info, fomodPrefix);
                res.hasFomod = true;
                applyFomodInfoToMeta(res.fomodConfig, res.nexusMeta);
            } catch (Exception xmlErr) {
                throw new IOException("FOMOD ModuleConfig.xml ung\u00FCltig: " + xmlErr.getMessage(), xmlErr);
            }
        } else {
            Se64FomodParser.FomodConfig bain = Se64FomodParser.detectBainOptions(
                    res.allEntries, res.nexusMeta.displayName);
            if (bain != null) {
                res.hasBain = true;
                res.fomodConfig = bain;
            }
        }
        return res;
    }

    private static void applyFomodInfoToMeta(Se64FomodParser.FomodConfig cfg, NexusMeta meta) {
        if (cfg == null) return;
        String candName = !cfg.info.name.isEmpty() ? cfg.info.name : cfg.moduleName;
        if (candName != null && !candName.trim().isEmpty()) meta.displayName = candName.trim();
        if (!cfg.info.version.isEmpty()) meta.version = cfg.info.version;
        if (!cfg.info.nexusId.isEmpty() && meta.nexusId.isEmpty()) meta.nexusId = cfg.info.nexusId;
    }

    public static ManagedMod stageZipArchive(
            File runDir,
            VortexState state,
            File zipFile,
            String originalName,
            List<Se64FomodParser.CopyOp> fomodPlanOrNull,
            Se64FomodParser.FomodInfo infoOrNull,
            ProgressCb cb) throws IOException {
        InspectArchiveResult insp = inspectZipArchive(zipFile, originalName);
        final Map<String, List<String>> srcToDests = buildCopyMapping(
                insp.allEntries, fomodPlanOrNull);
        if (srcToDests.isEmpty()) {
            throw new IOException("Keine installierbaren Mod-Dateien in " + originalName);
        }

        ManagedMod mod = createNewManagedModMeta(state, insp.nexusMeta, infoOrNull, originalName, fomodPlanOrNull != null);
        File stageFilesDir = modFilesDir(runDir, mod.id);
        ensureDir(stageFilesDir);

        List<Map.Entry<String, List<String>>> copyOrder = new ArrayList<>();
        if (fomodPlanOrNull != null) {
            for (Se64FomodParser.CopyOp op : fomodPlanOrNull) {
                List<String> single = Collections.singletonList(op.destDataRelPath);
                copyOrder.add(new LinkedHashMap.SimpleEntry<>(op.sourceArchivePath, single));
            }
        } else {
            copyOrder.addAll(srcToDests.entrySet());
        }

        int total = countMappedDestinations(srcToDests);
        byte[] buf = new byte[COPY_BUF_BYTES];

        boolean fallbackExtractor = false;
        try (ZipFile zf = new ZipFile(zipFile)) {
            int done = 0;
            long totalCopied = 0;
            for (Map.Entry<String, List<String>> kv : copyOrder) {
                ZipEntry ze = findZipEntryExact(zf, kv.getKey());
                if (ze == null || ze.isDirectory()) continue;
                for (String destRel : kv.getValue()) {
                    File dst = safeResolveChild(stageFilesDir, destRel);
                    if (dst == null) continue;
                    try (InputStream in = zf.getInputStream(ze)) {
                        totalCopied += streamToFileBounded(in, dst, buf, MAX_STAGED_MOD_BYTES - totalCopied);
                    }
                    done++;
                    if (cb != null) cb.onProgress(done, total, destRel);
                }
            }
        } catch (IOException zipMethodErr) {
            fallbackExtractor = true;
        }

        if (fallbackExtractor) {
            deleteRecursive(stageFilesDir);
            ensureDir(stageFilesDir);
            try (Se64SevenZipExtractor.FileByteSource src = new Se64SevenZipExtractor.FileByteSource(zipFile)) {
                List<Se64SevenZipExtractor.ZipEntryRecord> recs = Se64SevenZipExtractor.inspectZipEntries(src);
                Map<String, Se64SevenZipExtractor.ZipEntryRecord> byNorm = new LinkedHashMap<>();
                Map<String, Se64SevenZipExtractor.ZipEntryRecord> byLower = new LinkedHashMap<>();
                for (Se64SevenZipExtractor.ZipEntryRecord rec : recs) {
                    if (rec.isDir) continue;
                    String norm = Se64FomodParser.normalizeArchiveRel(rec.name);
                    if (norm != null) {
                        byNorm.put(norm, rec);
                        byLower.put(norm.toLowerCase(Locale.ROOT), rec);
                    }
                    byLower.put(rec.name.replace('\\', '/').toLowerCase(Locale.ROOT), rec);
                }
                int done = 0;
                long totalCopied = 0;
                for (Map.Entry<String, List<String>> kv : copyOrder) {
                    Se64SevenZipExtractor.ZipEntryRecord rec = byNorm.get(kv.getKey());
                    if (rec == null) rec = byLower.get(kv.getKey().replace('\\', '/').toLowerCase(Locale.ROOT));
                    if (rec == null || rec.isDir) continue;
                    for (String destRel : kv.getValue()) {
                        File dst = safeResolveChild(stageFilesDir, destRel);
                        if (dst == null) continue;
                        java.util.zip.CRC32 crc = new java.util.zip.CRC32();
                        try (InputStream rawIn = Se64SevenZipExtractor.openZipEntryStream(src, rec);
                             java.util.zip.CheckedInputStream cin = new java.util.zip.CheckedInputStream(rawIn, crc)) {
                            long n = streamToFileBounded(cin, dst, buf, MAX_STAGED_MOD_BYTES - totalCopied);
                            totalCopied += n;
                        }
                        if (rec.uncompSize > 0 && (int) crc.getValue() != (int) rec.crc32) {
                            throw new IOException(String.format(Locale.US,
                                    "ZIP CRC32-Fehler f\u00FCr %s (got %08x want %08x)",
                                    rec.name, (int) crc.getValue(), (int) rec.crc32));
                        }
                        done++;
                        if (cb != null) cb.onProgress(done, total, destRel);
                    }
                }
            } catch (IOException e) {
                deleteRecursive(new File(new File(runDir, CATALOG_DIR_NAME), mod.id));
                throw e;
            }
        }

        finalizeStagedMod(runDir, state, mod);
        return mod;
    }

    public static InspectArchiveResult inspectSevenZipArchive(File szFile, String originalName) throws IOException {
        InspectArchiveResult res = new InspectArchiveResult();
        res.nexusMeta = parseNexusArchiveName(originalName);
        if (szFile == null || !szFile.isFile()) {
            throw new IOException("7z-Datei nicht gefunden");
        }
        try (Se64SevenZipExtractor.FileByteSource src = new Se64SevenZipExtractor.FileByteSource(szFile)) {
            Se64SevenZipExtractor.ArchiveIndex idx = Se64SevenZipExtractor.inspectArchive(src);
            Se64SevenZipExtractor.EntryInfo infoEntry = null;
            Se64SevenZipExtractor.EntryInfo moduleEntry = null;
            String fomodPrefix = "";

            for (Se64SevenZipExtractor.EntryInfo e : idx.entries) {
                res.totalEntries++;
                if (e.isDir) continue;
                String norm = Se64FomodParser.normalizeArchiveRel(e.path);
                if (norm == null) {
                    res.hasZipSlipSkipped = true;
                    continue;
                }
                res.allEntries.add(norm);
                String low = norm.toLowerCase(Locale.ROOT);
                if (low.equals("fomod/info.xml") || low.endsWith("/fomod/info.xml")) {
                    if (infoEntry == null || norm.length() < infoEntry.path.length()) infoEntry = e;
                } else if (low.equals("fomod/moduleconfig.xml") || low.endsWith("/fomod/moduleconfig.xml")) {
                    if (moduleEntry == null || norm.length() < moduleEntry.path.length()) {
                        moduleEntry = e;
                        int pos = low.lastIndexOf("fomod/moduleconfig.xml");
                        fomodPrefix = pos > 0 ? norm.substring(0, pos) : "";
                    }
                }
            }

            if (moduleEntry != null) {
                long needMax = moduleEntry.offsetInFolder + moduleEntry.size;
                if (infoEntry != null && infoEntry.folderIndex == moduleEntry.folderIndex) {
                    needMax = Math.max(needMax, infoEntry.offsetInFolder + infoEntry.size);
                }
                if (needMax > MAX_DIRECT_7Z_FOMOD_OFFSET) {
                    res.hasFomod = true;
                    res.fomodDeepInSolid = true;
                } else {
                    Se64FomodParser.FomodInfo info = infoEntry != null
                            ? Se64FomodParser.parseInfoXml(
                                    Se64SevenZipExtractor.readEntryBytes(src, idx, infoEntry, 2 * 1024 * 1024))
                            : new Se64FomodParser.FomodInfo();
                    byte[] mcBytes = Se64SevenZipExtractor.readEntryBytes(src, idx, moduleEntry, 16 * 1024 * 1024);
                    try {
                        res.fomodConfig = Se64FomodParser.parseModuleConfig(mcBytes, info, fomodPrefix);
                        res.hasFomod = true;
                        applyFomodInfoToMeta(res.fomodConfig, res.nexusMeta);
                    } catch (Exception xmlErr) {
                        throw new IOException("FOMOD ModuleConfig.xml ung\u00FCltig: " + xmlErr.getMessage(), xmlErr);
                    }
                }
            } else {
                Se64FomodParser.FomodConfig bain = Se64FomodParser.detectBainOptions(
                        res.allEntries, res.nexusMeta.displayName);
                if (bain != null) {
                    res.hasBain = true;
                    res.fomodConfig = bain;
                }
            }
        }
        return res;
    }

    public static InspectArchiveResult inspectRarArchive(File rarFile, String originalName) throws IOException {
        InspectArchiveResult res = new InspectArchiveResult();
        res.nexusMeta = parseNexusArchiveName(originalName);
        if (rarFile == null || !rarFile.isFile()) {
            throw new IOException("RAR-Datei nicht gefunden");
        }
        try (Se64SevenZipExtractor.FileByteSource src = new Se64SevenZipExtractor.FileByteSource(rarFile)) {
            Se64SevenZipExtractor.RarInspection rar = Se64SevenZipExtractor.inspectRar4(src);
            if ((!rar.isRar4 && !rar.isRar5) || !rar.allSupportedLz29) {
                throw new IOException("RAR5 oder nicht unterstuetzte RAR-Kompression; bitte entpacken.");
            }
            int infoIdx = -1;
            int moduleIdx = -1;
            String infoNorm = null;
            String moduleNorm = null;
            String fomodPrefix = "";

            for (int i = 0; i < rar.entries.size(); i++) {
                res.totalEntries++;
                String norm = rar.entries.get(i);
                res.allEntries.add(norm);
                String low = norm.toLowerCase(Locale.ROOT);
                if (low.equals("fomod/info.xml") || low.endsWith("/fomod/info.xml")) {
                    if (infoNorm == null || norm.length() < infoNorm.length()) {
                        infoNorm = norm;
                        infoIdx = i;
                    }
                } else if (low.equals("fomod/moduleconfig.xml") || low.endsWith("/fomod/moduleconfig.xml")) {
                    if (moduleNorm == null || norm.length() < moduleNorm.length()) {
                        moduleNorm = norm;
                        moduleIdx = i;
                        int pos = low.lastIndexOf("fomod/moduleconfig.xml");
                        fomodPrefix = pos > 0 ? norm.substring(0, pos) : "";
                    }
                }
            }
            if (moduleIdx >= 0) {
                Se64FomodParser.FomodInfo info = infoIdx >= 0
                        ? Se64FomodParser.parseInfoXml(
                                Se64SevenZipExtractor.readRar4EntryBytes(src, rar, infoIdx, 2 * 1024 * 1024))
                        : new Se64FomodParser.FomodInfo();
                byte[] mcBytes = Se64SevenZipExtractor.readRar4EntryBytes(src, rar, moduleIdx, 16 * 1024 * 1024);
                try {
                    res.fomodConfig = Se64FomodParser.parseModuleConfig(mcBytes, info, fomodPrefix);
                    res.hasFomod = true;
                    applyFomodInfoToMeta(res.fomodConfig, res.nexusMeta);
                } catch (Exception xmlErr) {
                    throw new IOException("FOMOD ModuleConfig.xml ung\u00FCltig: " + xmlErr.getMessage(), xmlErr);
                }
            } else {
                Se64FomodParser.FomodConfig bain = Se64FomodParser.detectBainOptions(
                        res.allEntries, res.nexusMeta.displayName);
                if (bain != null) {
                    res.hasBain = true;
                    res.fomodConfig = bain;
                }
            }
        }
        return res;
    }

    public static ManagedMod stageRarArchive(
            File runDir,
            VortexState state,
            File rarFile,
            String originalName,
            List<Se64FomodParser.CopyOp> fomodPlanOrNull,
            Se64FomodParser.FomodInfo infoOrNull,
            ProgressCb cb) throws IOException {
        InspectArchiveResult insp = inspectRarArchive(rarFile, originalName);
        Map<String, List<String>> srcToDests = buildCopyMapping(insp.allEntries, fomodPlanOrNull);
        if (srcToDests.isEmpty()) {
            throw new IOException("Keine installierbaren Mod-Dateien in " + originalName);
        }

        ManagedMod mod = createNewManagedModMeta(state, insp.nexusMeta, infoOrNull, originalName, fomodPlanOrNull != null);
        File stageFilesDir = modFilesDir(runDir, mod.id);
        ensureDir(stageFilesDir);

        try (Se64SevenZipExtractor.FileByteSource src = new Se64SevenZipExtractor.FileByteSource(rarFile)) {
            Se64SevenZipExtractor.RarInspection rar = Se64SevenZipExtractor.inspectRar4(src);
            Map<String, Integer> idxByLower = new LinkedHashMap<>();
            for (int i = 0; i < rar.entries.size(); i++) {
                idxByLower.put(rar.entries.get(i).toLowerCase(Locale.ROOT), i);
            }
            List<Map.Entry<String, List<String>>> copyOrder = new ArrayList<>();
            if (fomodPlanOrNull != null) {
                for (Se64FomodParser.CopyOp op : fomodPlanOrNull) {
                    copyOrder.add(new LinkedHashMap.SimpleEntry<>(
                            op.sourceArchivePath, Collections.singletonList(op.destDataRelPath)));
                }
            } else {
                copyOrder.addAll(srcToDests.entrySet());
            }

            int done = 0;
            int total = countMappedDestinations(srcToDests);
            long totalCopied = 0;
            for (Map.Entry<String, List<String>> kv : copyOrder) {
                Integer entryIdx = idxByLower.get(kv.getKey().toLowerCase(Locale.ROOT));
                if (entryIdx == null) continue;
                long unpSz = rar.unpackedSizes.get(entryIdx);
                if (totalCopied + unpSz > MAX_STAGED_MOD_BYTES) {
                    throw new IOException("Mod ueberschreitet Groessenlimit (32 GiB)");
                }
                int maxRead = (int) Math.min(256L * 1024 * 1024, MAX_STAGED_MOD_BYTES - totalCopied);
                byte[] bytes = Se64SevenZipExtractor.readRar4EntryBytes(src, rar, entryIdx, maxRead);
                for (String destRel : kv.getValue()) {
                    File dst = safeResolveChild(stageFilesDir, destRel);
                    if (dst == null) continue;
                    totalCopied += bytes.length;
                    if (totalCopied > MAX_STAGED_MOD_BYTES) {
                        throw new IOException("Mod ueberschreitet Groessenlimit (32 GiB)");
                    }
                    ensureDir(dst.getParentFile());
                    Se64ConfigStore.atomicWrite(dst, bytes);
                    done++;
                    if (cb != null) cb.onProgress(done, total, destRel);
                }
            }
        } catch (IOException e) {
            deleteRecursive(new File(new File(runDir, CATALOG_DIR_NAME), mod.id));
            throw e;
        }

        finalizeStagedMod(runDir, state, mod);
        return mod;
    }

    public static ManagedMod stageSevenZipArchive(
            File runDir,
            VortexState state,
            File szFile,
            String originalName,
            List<Se64FomodParser.CopyOp> fomodPlanOrNull,
            Se64FomodParser.FomodInfo infoOrNull,
            final ProgressCb cb) throws IOException {
        InspectArchiveResult insp = inspectSevenZipArchive(szFile, originalName);
        final Map<String, List<String>> srcToDests = buildCopyMapping(
                insp.allEntries, fomodPlanOrNull);
        if (srcToDests.isEmpty()) {
            throw new IOException("Keine installierbaren Mod-Dateien in " + originalName);
        }

        ManagedMod mod = createNewManagedModMeta(state, insp.nexusMeta, infoOrNull, originalName, fomodPlanOrNull != null);
        File stageFilesDir = modFilesDir(runDir, mod.id);
        ensureDir(stageFilesDir);

        try (Se64SevenZipExtractor.FileByteSource src = new Se64SevenZipExtractor.FileByteSource(szFile)) {
            Se64SevenZipExtractor.ArchiveIndex idx = Se64SevenZipExtractor.inspectArchive(src);
            Map<String, File> primaryDstByLowerSrc = new LinkedHashMap<>();
            Map<String, File> firstDestFileBySrc = new LinkedHashMap<>();
            List<Map.Entry<String, List<String>>> dupCopies = new ArrayList<>();

            for (Map.Entry<String, List<String>> kv : srcToDests.entrySet()) {
                List<String> dests = kv.getValue();
                if (dests == null || dests.isEmpty()) continue;
                File firstDst = safeResolveChild(stageFilesDir, dests.get(0));
                if (firstDst == null) continue;
                primaryDstByLowerSrc.put(kv.getKey().toLowerCase(Locale.ROOT), firstDst);
                firstDestFileBySrc.put(kv.getKey(), firstDst);
                if (dests.size() > 1) dupCopies.add(kv);
            }

            Se64SevenZipExtractor.extractSelected(src, idx, primaryDstByLowerSrc, cb == null ? null
                    : new Se64SevenZipExtractor.ProgressCb() {
                        @Override public void onProgress(int done, int total, String label) {
                            cb.onProgress(done, total, label);
                        }
                    });
            for (Map.Entry<String, List<String>> kv : dupCopies) {
                File primary = firstDestFileBySrc.get(kv.getKey());
                if (primary == null || !primary.isFile()) continue;
                for (int i = 1; i < kv.getValue().size(); i++) {
                    File extraDst = safeResolveChild(stageFilesDir, kv.getValue().get(i));
                    if (extraDst != null) streamFileCopy(primary, extraDst);
                }
            }
        } catch (IOException e) {
            deleteRecursive(new File(new File(runDir, CATALOG_DIR_NAME), mod.id));
            throw e;
        }

        finalizeStagedMod(runDir, state, mod);
        return mod;
    }

    public static ManagedMod stageDirectoryTree(
            File runDir,
            VortexState state,
            File sourceDir,
            String folderName,
            List<Se64FomodParser.CopyOp> fomodPlanOrNull,
            Se64FomodParser.FomodInfo infoOrNull,
            ProgressCb cb) throws IOException {
        return stageDirectoryTree(runDir, state, sourceDir, folderName, fomodPlanOrNull, infoOrNull, false, cb);
    }

    public static ManagedMod stageDirectoryTree(
            File runDir,
            VortexState state,
            File sourceDir,
            String folderName,
            List<Se64FomodParser.CopyOp> fomodPlanOrNull,
            Se64FomodParser.FomodInfo infoOrNull,
            boolean moveFiles,
            ProgressCb cb) throws IOException {
        InspectArchiveResult insp = inspectExtractedDir(sourceDir, folderName);
        Map<String, List<String>> srcToDests = buildCopyMapping(insp.allEntries, fomodPlanOrNull);
        if (srcToDests.isEmpty()) {
            throw new IOException("Keine installierbaren Mod-Dateien im Ordner " + folderName);
        }

        ManagedMod mod = createNewManagedModMeta(state, insp.nexusMeta, infoOrNull, folderName, fomodPlanOrNull != null);
        File stageFilesDir = modFilesDir(runDir, mod.id);
        ensureDir(stageFilesDir);

        try {
            List<Map.Entry<String, List<String>>> copyOrder = new ArrayList<>();
            if (fomodPlanOrNull != null) {
                for (Se64FomodParser.CopyOp op : fomodPlanOrNull) {
                    copyOrder.add(new LinkedHashMap.SimpleEntry<>(
                            op.sourceArchivePath, Collections.singletonList(op.destDataRelPath)));
                }
            } else {
                copyOrder.addAll(srcToDests.entrySet());
            }
            int done = 0;
            int total = countMappedDestinations(srcToDests);
            long totalCopied = 0;
            for (Map.Entry<String, List<String>> kv : copyOrder) {
                File src = resolveCaseInsensitiveRel(sourceDir, kv.getKey());
                if (src == null || !src.isFile()) continue;
                List<String> dests = kv.getValue();
                for (int di = 0; di < dests.size(); di++) {
                    String destRel = dests.get(di);
                    File dst = safeResolveChild(stageFilesDir, destRel);
                    if (dst == null) continue;
                    totalCopied += src.length();
                    if (totalCopied > MAX_STAGED_MOD_BYTES) {
                        throw new IOException("Mod ueberschreitet Groessenlimit (32 GiB)");
                    }
                    boolean canMove = moveFiles && dests.size() == 1 && di == 0;
                    if (canMove) {
                        ensureDir(dst.getParentFile());
                        if (dst.exists()) dst.delete();
                        if (!src.renameTo(dst)) streamFileCopy(src, dst);
                    } else {
                        streamFileCopy(src, dst);
                    }
                    done++;
                    if (cb != null) cb.onProgress(done, total, destRel);
                }
            }
        } catch (IOException e) {
            deleteRecursive(new File(new File(runDir, CATALOG_DIR_NAME), mod.id));
            throw e;
        }

        finalizeStagedMod(runDir, state, mod);
        return mod;
    }

    public static ManagedMod stageSingleFile(File runDir, VortexState state, File srcFile, String filename)
            throws IOException {
        String leaf = new File(filename.replace('\\', '/')).getName().trim();
        if (!Se64ModManager.isSafeModLeafName(leaf)) {
            throw new IOException("Unsicherer oder nicht-ASCII Dateiname: " + leaf);
        }
        String low = leaf.toLowerCase(Locale.ROOT);
        if (!(Se64ModManager.isPluginFilename(low) || low.endsWith(".bsa"))) {
            throw new IOException("Nur .esp/.esm/.esl/.bsa/.zip werden unterstuetzt: " + leaf);
        }
        boolean isCoop = "se64coop.esp".equals(low);
        NexusMeta meta = new NexusMeta();
        meta.displayName = isCoop ? "SE64 Co-op (SE64Coop.esp)" : stripExtension(leaf);

        ManagedMod mod = isCoop && state.modsById.containsKey("se64coop")
                ? state.modsById.get("se64coop")
                : createNewManagedModMeta(state, meta, null, leaf, false);
        if (isCoop) {
            mod.id = "se64coop";
            mod.category = ModCategory.COOP;
        }
        File stageFilesDir = modFilesDir(runDir, mod.id);
        ensureDir(stageFilesDir);
        File dst = safeResolveChild(stageFilesDir, leaf);
        if (dst == null) throw new IOException("Ungueltiger Zielpfad: " + leaf);
        streamFileCopy(srcFile, dst);
        finalizeStagedMod(runDir, state, mod);
        return mod;
    }

    public static DeployResult ensureCoopModStagedAndEnabled(
            File runDir, VortexState state, InputStream coopEspStream) throws IOException {
        if (coopEspStream == null) throw new IOException("SE64Coop.esp Stream null");
        byte[] data = readStreamBounded(coopEspStream, 4 * 1024 * 1024);
        if (data.length < 24 || data[0] != 'T' || data[1] != 'E' || data[2] != 'S' || data[3] != '4') {
            throw new IOException("Ung\u00FCltige SE64Coop.esp");
        }
        ManagedMod mod = state.modsById.get("se64coop");
        if (mod == null) {
            mod = new ManagedMod();
            mod.id = "se64coop";
            mod.name = "SE64 Co-op (SE64Coop.esp)";
            mod.category = ModCategory.COOP;
            mod.sourceArchive = "bundled-assets";
            mod.installedAtMs = System.currentTimeMillis();
        }
        File stageFilesDir = modFilesDir(runDir, mod.id);
        ensureDir(stageFilesDir);
        Se64ConfigStore.atomicWrite(new File(stageFilesDir, "SE64Coop.esp"), data);
        rescanStagedMod(runDir, mod);
        state.modsById.put(mod.id, mod);

        ModProfile prof = state.activeProfile();
        if (!prof.enabledModIds.contains(mod.id)) {
            prof.enabledModIds.add(mod.id);
        }
        ensurePluginPref(prof, "SE64Coop.esp", true, PluginGroup.COOP);

        /* Fast path: if SE64Coop.esp is already deployed in Mods/ with identical bytes and no
         * profile deploy is pending, avoid a full re-deploy (critical on low-storage devices that
         * run pre-deployed Hub packs without 27 GB duplicate copies under ModStaging/). */
        File deployedCoop = new File(new File(runDir, "Mods"), "SE64Coop.esp");
        if (!prof.needsDeploy && deployedCoop.isFile() && deployedCoop.length() == data.length) {
            DeployedFileRecord rec = state.manifest.get("se64coop.esp");
            if (rec == null) {
                rec = new DeployedFileRecord();
                rec.modId = mod.id;
                rec.relPath = "SE64Coop.esp";
                rec.size = deployedCoop.length();
                rec.mtime = deployedCoop.lastModified();
                state.manifest.put("se64coop.esp", rec);
            }
            syncPluginOrderList(runDir, state, collectActiveDeployedPluginFiles(runDir, state));
            writeNativeOverlayFiles(runDir, state, state.manifest.size());
            save(runDir, state);
            DeployResult fastRes = new DeployResult();
            fastRes.skippedUnchanged = 1;
            return fastRes;
        }
        return deployActiveProfile(runDir, state, null);
    }

    private static ManagedMod createNewManagedModMeta(
            VortexState state, NexusMeta meta, Se64FomodParser.FomodInfo infoOrNull,
            String sourceArchive, boolean fomodInstalled) {
        ManagedMod mod = new ManagedMod();
        mod.id = uniqueModId(state, meta.displayName);
        mod.name = meta.displayName;
        mod.version = meta.version;
        mod.nexusId = meta.nexusId;
        mod.sourceArchive = sourceArchive == null ? "" : sourceArchive;
        mod.installedAtMs = System.currentTimeMillis();
        mod.fomodInstalled = fomodInstalled;
        if (infoOrNull != null) {
            if (!infoOrNull.name.isEmpty()) mod.name = infoOrNull.name;
            if (!infoOrNull.author.isEmpty()) mod.author = infoOrNull.author;
            if (!infoOrNull.version.isEmpty()) mod.version = infoOrNull.version;
            if (!infoOrNull.nexusId.isEmpty()) mod.nexusId = infoOrNull.nexusId;
            if (!infoOrNull.description.isEmpty()) mod.notes = infoOrNull.description;
        }
        return mod;
    }

    /**
     * Atomically installs or replaces a deterministic in-app generated output mod (e.g.
     * {@code bodyslide-output}), placing it at highest active profile priority without cycles.
     */
    public static ManagedMod registerGeneratedOutputMod(
            File runDir,
            VortexState state,
            String fixedId,
            String displayName,
            String sourceLabel,
            ModCategory category,
            File stagedFilesSourceDir) throws IOException {
        if (runDir == null || state == null || fixedId == null || fixedId.isEmpty()
                || stagedFilesSourceDir == null || !stagedFilesSourceDir.isDirectory()) {
            throw new IOException("Ungueltige Parameter fuer Output-Mod-Registrierung");
        }
        File targetFilesDir = modFilesDir(runDir, fixedId);
        File modRoot = new File(new File(runDir, CATALOG_DIR_NAME), fixedId);
        ensureDir(modRoot);
        if (targetFilesDir.exists() && !targetFilesDir.equals(stagedFilesSourceDir)) {
            deleteRecursive(targetFilesDir);
        }
        if (!targetFilesDir.equals(stagedFilesSourceDir) && !stagedFilesSourceDir.renameTo(targetFilesDir)) {
            ensureDir(targetFilesDir);
            copyTree(stagedFilesSourceDir, targetFilesDir);
            deleteRecursive(stagedFilesSourceDir);
        }

        ManagedMod mod = state.modsById.get(fixedId);
        if (mod == null) {
            mod = new ManagedMod();
            mod.id = fixedId;
        }
        mod.name = displayName;
        mod.version = "1.0";
        mod.sourceArchive = sourceLabel;
        mod.category = category != null ? category : ModCategory.GEAR;
        mod.installedAtMs = System.currentTimeMillis();
        mod.fomodInstalled = false;
        rescanStagedMod(runDir, mod);
        state.modsById.put(mod.id, mod);

        ModProfile prof = state.activeProfile();
        prof.enabledModIds.remove(mod.id);
        prof.enabledModIds.add(mod.id);
        for (int i = prof.modRules.size() - 1; i >= 0; i--) {
            if (mod.id.equals(prof.modRules.get(i).beforeId)) {
                prof.modRules.remove(i);
            }
        }
        prof.needsDeploy = true;
        save(runDir, state);
        return mod;
    }

    private static void finalizeStagedMod(File runDir, VortexState state, ManagedMod mod) throws IOException {
        rescanStagedMod(runDir, mod);
        if (mod.category == ModCategory.OTHER) {
            mod.category = inferModCategory(mod);
        }
        state.modsById.put(mod.id, mod);
        ModProfile prof = state.activeProfile();
        if (!prof.enabledModIds.contains(mod.id)) {
            prof.enabledModIds.add(mod.id);
        }
        prof.needsDeploy = true;
        save(runDir, state);
    }

    private static Map<String, List<String>> buildCopyMapping(
            List<String> allEntries, List<Se64FomodParser.CopyOp> fomodPlanOrNull) {
        Map<String, List<String>> map = new LinkedHashMap<>();
        if (fomodPlanOrNull != null) {
            for (Se64FomodParser.CopyOp op : fomodPlanOrNull) {
                List<String> list = map.get(op.sourceArchivePath);
                if (list == null) {
                    list = new ArrayList<>();
                    map.put(op.sourceArchivePath, list);
                }
                list.add(op.destDataRelPath);
            }
            return map;
        }

        String prefix = detectSmartRootPrefix(allEntries);
        String prefixLower = prefix.toLowerCase(Locale.ROOT);
        boolean stripOutsidePrefix = !prefix.isEmpty() && prefixLower.endsWith("data/");
        for (String rel : allEntries) {
            String stripped = rel;
            if (!prefix.isEmpty()) {
                if (stripped.toLowerCase(Locale.ROOT).startsWith(prefixLower)) {
                    stripped = stripped.substring(prefix.length());
                } else if (stripOutsidePrefix) {
                    continue;
                }
            }
            if (stripped.isEmpty() || isIgnoredMetaFile(stripped)) continue;
            map.put(rel, Collections.singletonList(stripped));
        }
        return map;
    }

    /** Strips {@code Data/} wrappers or single top-level wrapper directory over Skyrim asset roots. */
    static String detectSmartRootPrefix(List<String> entries) {
        List<String> active = new ArrayList<>();
        for (String e : entries) {
            if (!isIgnoredMetaFile(e)) active.add(e);
        }
        if (active.isEmpty()) return "";

        /* 1. Check explicit Data/ or <topDir>/Data/ wrapper when real Skyrim payload sits under it. */
        String dataPrefix = null;
        boolean multiData = false;
        for (String e : active) {
            String low = e.toLowerCase(Locale.ROOT);
            String cand = null;
            if (low.startsWith("data/")) {
                cand = e.substring(0, 5);
            } else {
                int idx = low.indexOf("/data/");
                if (idx > 0 && e.indexOf('/') == idx) {
                    cand = e.substring(0, idx + 6);
                }
            }
            if (cand != null) {
                if (dataPrefix == null) dataPrefix = cand;
                else if (!dataPrefix.equalsIgnoreCase(cand)) { multiData = true; break; }
            }
        }
        if (!multiData && dataPrefix != null) {
            String dpLow = dataPrefix.toLowerCase(Locale.ROOT);
            boolean dataHasSkyrim = false;
            boolean outsideHasSkyrim = false;
            for (String e : active) {
                String low = e.toLowerCase(Locale.ROOT);
                if (low.startsWith(dpLow)) {
                    String tail = low.substring(dpLow.length());
                    int s = tail.indexOf('/');
                    if (s > 0) {
                        String top = tail.substring(0, s);
                        if (SKY_DATA_ROOTS.contains(top) || "tools".equals(top)) {
                            dataHasSkyrim = true;
                        }
                    } else if (Se64ModManager.isPluginFilename(tail) || tail.endsWith(".bsa")) {
                        dataHasSkyrim = true;
                    }
                } else {
                    int s = low.indexOf('/');
                    if (s < 0) {
                        if (Se64ModManager.isPluginFilename(low) || low.endsWith(".bsa")) {
                            outsideHasSkyrim = true;
                            break;
                        }
                    } else {
                        String top = low.substring(0, s);
                        if (SKY_DATA_ROOTS.contains(top)) {
                            outsideHasSkyrim = true;
                            break;
                        }
                        String rest = low.substring(s + 1);
                        int rs = rest.indexOf('/');
                        if (rs > 0 && SKY_DATA_ROOTS.contains(rest.substring(0, rs))) {
                            outsideHasSkyrim = true;
                            break;
                        } else if (rs < 0 && (Se64ModManager.isPluginFilename(rest) || rest.endsWith(".bsa"))) {
                            outsideHasSkyrim = true;
                            break;
                        }
                    }
                }
            }
            if (dataHasSkyrim && !outsideHasSkyrim) return dataPrefix;
        }

        /* 2. Check single top-level wrapper folder over recognized Skyrim roots/plugins/BSAs. */
        Set<String> topDirs = new LinkedHashSet<>();
        boolean hasSignificantRootFile = false;
        boolean seesWrappedDataShape = false;
        for (String e : active) {
            int slash = e.indexOf('/');
            if (slash < 0) {
                if (!e.toLowerCase(Locale.ROOT).endsWith(".txt")) {
                    hasSignificantRootFile = true;
                }
            } else {
                String top = e.substring(0, slash);
                topDirs.add(top);
                String rest = e.substring(slash + 1);
                String rl = rest.toLowerCase(Locale.ROOT);
                int rSlash = rest.indexOf('/');
                if (rSlash > 0 && SKY_DATA_ROOTS.contains(rl.substring(0, rSlash))) {
                    seesWrappedDataShape = true;
                } else if (rSlash < 0 && (Se64ModManager.isPluginFilename(rl) || rl.endsWith(".bsa"))) {
                    seesWrappedDataShape = true;
                }
            }
        }
        if (!hasSignificantRootFile && topDirs.size() == 1 && seesWrappedDataShape) {
            String only = topDirs.iterator().next();
            if (!SKY_DATA_ROOTS.contains(only.toLowerCase(Locale.ROOT))) {
                return only + "/";
            }
        }
        return "";
    }

    private static boolean isIgnoredMetaFile(String rel) {
        String low = rel.toLowerCase(Locale.ROOT);
        if (low.startsWith("__macosx/") || low.startsWith("fomod/") || low.contains("/fomod/")) return true;
        return low.equals("meta.ini") || low.endsWith("/meta.ini")
                || low.equals("desktop.ini") || low.endsWith("/desktop.ini")
                || low.equals("__folder_managed_by_vortex") || low.endsWith("/__folder_managed_by_vortex")
                || low.equals("thumbs.db") || low.endsWith("/thumbs.db")
                || low.equals(".ds_store") || low.endsWith("/.ds_store");
    }

    private static Map<String, String> createCanonicalDirMap(boolean canonicalizeUpperScripts) {
        Map<String, String> map = new LinkedHashMap<>();
        seedCanonDirPrefixes(map,
                "meshes",
                "meshes/actors/character/animations/OpenAnimationReplacer",
                "meshes/actors/character/animations/DynamicAnimationReplacer/_CustomConditions",
                "DynamicAnimationReplacer/_CustomConditions",
                "meshes/actors/character/FaceGenData/FaceGeom",
                "FaceGenData/FaceGeom",
                "Textures",
                "Textures/Actors/Character/FaceGenData/FaceTint",
                "Source/Scripts",
                "Interface/ImGuiIcons/Icons",
                "Interface/Translations",
                "Sound/Voice",
                "Music",
                "SKSE/Plugins/hdtSkinnedMeshConfigs",
                "SKSE/Plugins/hdtSMP64",
                "SKSE/Plugins/DBVO2",
                "SKSE/Plugins/MPF/morphs",
                "SKSE/Plugins/MuDynamicNormalMap",
                "SKSE/Plugins/StorageUtilData",
                "SKSE/Plugins/JCUser",
                "SKSE/Plugins/CharGen/Presets",
                "MCM/Config",
                "MCM/Settings",
                "PrismaUI/views",
                "ModernPhysiqueFramework",
                "CalienteTools/BodySlide/ShapeData",
                "CalienteTools/BodySlide/SliderGroups",
                "CalienteTools/BodySlide/SliderPresets",
                "CalienteTools/BodySlide/SliderSets",
                "Strings",
                "SEQ",
                "ShadersFX",
                "Grass",
                "LODSettings",
                "Video",
                "DialogueViews",
                "Docs"
        );
        if (canonicalizeUpperScripts) {
            seedCanonDirPrefixes(map, "Scripts", "Scripts/Source");
        }
        return map;
    }

    private static void seedCanonDirPrefixes(Map<String, String> map, String... paths) {
        for (String p : paths) {
            String[] segs = p.split("/");
            StringBuilder low = new StringBuilder();
            StringBuilder canon = new StringBuilder();
            for (String seg : segs) {
                if (seg.isEmpty()) continue;
                if (low.length() > 0) {
                    low.append('/');
                    canon.append('/');
                }
                low.append(seg.toLowerCase(Locale.ROOT));
                canon.append(seg);
                map.put(low.toString(), canon.toString());
            }
        }
    }

    private static String canonicalizeDeployRelPath(String rawRel, Map<String, String> canonDirMap) {
        if (rawRel == null) return "";
        String norm = rawRel.replace('\\', '/');
        while (norm.startsWith("/")) norm = norm.substring(1);
        String[] parts = norm.split("/");
        if (parts.length <= 1) return norm;
        StringBuilder lowDir = new StringBuilder();
        String curCanon = "";
        for (int i = 0; i < parts.length - 1; i++) {
            String seg = parts[i];
            if (seg.isEmpty()) continue;
            if (lowDir.length() > 0) lowDir.append('/');
            lowDir.append(seg.toLowerCase(Locale.ROOT));
            String key = lowDir.toString();
            String existing = canonDirMap.get(key);
            if (existing != null) {
                curCanon = existing;
            } else {
                curCanon = curCanon.isEmpty() ? seg : (curCanon + "/" + seg);
                canonDirMap.put(key, curCanon);
            }
        }
        String leaf = parts[parts.length - 1];
        return curCanon.isEmpty() ? leaf : (curCanon + "/" + leaf);
    }

    private static void ensureCanonicalParentDirs(
            File modsDir, String canonRel, Set<String> verifiedCanonDirs) {
        int lastSlash = canonRel.lastIndexOf('/');
        if (lastSlash <= 0) return;
        String parentRel = canonRel.substring(0, lastSlash);
        if (verifiedCanonDirs.contains(parentRel)) return;
        String[] segs = parentRel.split("/");
        File cur = modsDir;
        StringBuilder prefix = new StringBuilder();
        for (String seg : segs) {
            if (seg.isEmpty()) continue;
            if (prefix.length() > 0) prefix.append('/');
            prefix.append(seg);
            String curKey = prefix.toString();
            File target = new File(cur, seg);
            if (!verifiedCanonDirs.contains(curKey)) {
                if (cur.isDirectory()) {
                    File[] kids = cur.listFiles();
                    if (kids != null) {
                        for (File k : kids) {
                            if (k.getName().equalsIgnoreCase(seg) && !k.getName().equals(seg)) {
                                if (k.isDirectory()) {
                                    mergeCaseCollidingDir(k, target);
                                } else if (k.isFile()) {
                                    k.delete();
                                }
                            }
                        }
                    }
                }
                verifiedCanonDirs.add(curKey);
            }
            cur = target;
        }
    }

    private static void mergeCaseCollidingDir(File srcDir, File dstDir) {
        if (!dstDir.exists()) {
            if (srcDir.renameTo(dstDir)) return;
        }
        if (!dstDir.isDirectory() && !dstDir.mkdirs()) return;
        File[] kids = srcDir.listFiles();
        if (kids != null) {
            for (File k : kids) {
                File dstChild = new File(dstDir, k.getName());
                if (k.isDirectory()) {
                    mergeCaseCollidingDir(k, dstChild);
                } else if (!dstChild.exists()) {
                    if (!k.renameTo(dstChild)) k.delete();
                } else {
                    k.delete();
                }
            }
        }
        srcDir.delete();
    }

    /**
     * Canonical deployment layer rank (lower loads earlier, higher loads later and wins file conflicts).
     */
    public static int canonicalModLayerRank(ManagedMod m) {
        if (m == null) return 32;
        if ("bodyslide-output".equals(m.id) || "fnis-output".equals(m.id)) return 90;
        if (m.category == ModCategory.COOP) return 85;
        String n = ((m.name == null ? "" : m.name) + " "
                + (m.sourceArchive == null ? "" : m.sourceArchive)).toLowerCase(Locale.ROOT);
        if (n.contains("se64coop")) return 85;
        if ("se64-skse-core".equals(m.id)) return 8;

        /* Late overrides & compatibility patches (win over base mods) */
        if (n.contains("patch collection") || n.contains("jk's interiors patch")) return 65;
        if (n.contains("open cities")) return 62;
        if (n.contains("landscape and water fixes") || n.contains("slwf")) return 60;
        if (n.contains("cinematic conversation camera")
                || (n.contains("conversation camera") && n.contains("preset"))) return 56;
        if (n.contains("tawoba 6.1 unofficial tweaks") || n.contains("random tawoba")
                || n.contains("resqueeze")) return 55;
        if (n.contains("yuriana") && n.contains("holiday")) return 50;
        if (n.contains("cbbe 3ba") || n.contains("3bbb")) return 48;
        if (n.contains("fair skin")) return 46;
        if (n.contains("fnis sexy move") || n.contains("sexy move")) return 44;
        if (n.contains("faster hdt-smp") || n.contains("fsmp")) return 42;

        /* Quests, NPCs & Gameplay */
        if (n.contains("cutting room floor") || n.contains("alternate start")) return 40;
        if (n.contains("pan_npcs") || n.contains("pandorable")
                || n.contains("bijin") || n.contains("seranaholic")) return 38;
        if (n.contains("yuriana") || n.contains("buxom wench")) return 36;
        if (n.contains("ai overhaul") || n.contains("stendarr rising")
                || n.contains("violens") || n.contains("deadly spell")
                || n.contains("frozen electrocuted combustion") || n.contains("fec")
                || n.contains("immersive armors") || n.contains("immersive sounds")) return 34;

        /* World / Interiors / Lighting / Cities */
        if (n.contains("jk's") || n.contains("jks ")) return 30;
        if (n.contains("enhanced lights and fx") || n.contains("elfx")
                || n.contains("vivid weathers") || n.contains("lanterns of skyrim")
                || n.contains("skyrim better roads") || n.contains("rskyrimchildren")
                || n.contains("rs children") || n.contains("holidays")
                || n.contains("point the way")) return 28;

        /* Armor / Body / Skeleton foundations */
        if (n.contains("tawoba") || n.contains("bikini armor")) return 25;
        if (n.contains("xp32") || n.contains("xpmse")
                || n.contains("fores new idles") || n.contains("fnis")
                || n.contains("cbpc") || n.contains("racemenu") || n.contains("skee")
                || n.contains("mu dynamic normalmap") || n.contains("modern physique")) return 20;
        if (n.contains("joy of perspective")) return 19;
        if (n.contains("caliente's beautiful bodies") || n.contains("cbbe")) return 18;
        if (n.contains("alternate conversation camera")) return 16;

        /* UI & Core SKSE Frameworks */
        if (n.contains("skyui") || n.contains("uiextensions")
                || n.contains("prismaui") || n.contains("skse menu framework")
                || n.contains("compass navigation") || n.contains("physique wheel")
                || n.contains("awww")) return 15;
        if (n.contains("unofficial skyrim special edition patch") || n.contains("ussep")
                || n.contains("address library") || n.contains("engine fixes")
                || n.contains("papyrus extender") || n.contains("powerofthree")
                || n.contains("papyrusutil") || n.contains("jcontainers")
                || n.contains("mcm helper") || n.contains("fuz ro")
                || n.contains("open animation replacer") || n.contains("paired animation")
                || n.contains("animation queue") || n.contains("crash logger")
                || n.contains("crashlogger") || n.contains("prioritymod")
                || n.contains("mediakeys")) return 10;

        if (m.category == ModCategory.PATCHES) return 52;
        return 32;
    }

    private static boolean canReachMod(Map<String, Set<String>> adj, String start, String target) {
        if (start == null || target == null) return false;
        if (start.equals(target)) return true;
        Set<String> visited = new LinkedHashSet<>();
        List<String> queue = new ArrayList<>();
        visited.add(start);
        queue.add(start);
        for (int qi = 0; qi < queue.size(); qi++) {
            String cur = queue.get(qi);
            Set<String> nexts = adj.get(cur);
            if (nexts == null) continue;
            for (String nx : nexts) {
                if (nx.equals(target)) return true;
                if (visited.add(nx)) queue.add(nx);
            }
        }
        return false;
    }

    /**
     * Deterministically resolves active mod file conflicts with cycle-safe layer rules.
     * Returns the number of mod rules added or updated.
     */
    public static int autoResolveModConflicts(VortexState state) {
        if (state == null) return 0;
        ModProfile prof = state.activeProfile();
        DeploymentPlan plan = computeDeploymentPlan(state);
        if (plan.conflicts.isEmpty()) return 0;

        Map<String, Integer> prio = new LinkedHashMap<>();
        for (int i = 0; i < prof.enabledModIds.size(); i++) {
            prio.put(prof.enabledModIds.get(i), i);
        }

        Map<String, Set<String>> adj = new LinkedHashMap<>();
        for (String id : prof.enabledModIds) {
            adj.put(id, new LinkedHashSet<String>());
        }
        for (OrderRule r : prof.modRules) {
            if (r == null || r.beforeId == null || r.afterId == null) continue;
            Set<String> edges = adj.get(r.beforeId);
            if (edges != null && !r.beforeId.equals(r.afterId)) edges.add(r.afterId);
        }

        int changes = 0;
        for (ConflictPair cp : plan.conflicts) {
            ManagedMod mA = state.modsById.get(cp.modAId);
            ManagedMod mB = state.modsById.get(cp.modBId);
            if (mA == null || mB == null) continue;

            int rA = canonicalModLayerRank(mA);
            int rB = canonicalModLayerRank(mB);
            String beforeId;
            String afterId;
            if (rA != rB) {
                beforeId = rA < rB ? cp.modAId : cp.modBId;
                afterId = rA < rB ? cp.modBId : cp.modAId;
            } else if (mA.files.size() != mB.files.size()) {
                beforeId = mA.files.size() > mB.files.size() ? cp.modAId : cp.modBId;
                afterId = beforeId.equals(cp.modAId) ? cp.modBId : cp.modAId;
            } else {
                Integer pA = prio.get(cp.modAId);
                Integer pB = prio.get(cp.modBId);
                if (pA != null && pB != null && !pA.equals(pB)) {
                    beforeId = pA < pB ? cp.modAId : cp.modBId;
                    afterId = beforeId.equals(cp.modAId) ? cp.modBId : cp.modAId;
                } else {
                    beforeId = cp.modAId.compareTo(cp.modBId) <= 0 ? cp.modAId : cp.modBId;
                    afterId = beforeId.equals(cp.modAId) ? cp.modBId : cp.modAId;
                }
            }

            boolean alreadyExact = cp.hasExplicitRule
                    && ((cp.ruleDirection == 1 && beforeId.equals(cp.modAId))
                    || (cp.ruleDirection == -1 && beforeId.equals(cp.modBId)));
            if (alreadyExact) continue;

            Set<String> reverseEdges = adj.get(afterId);
            boolean hadReverse = reverseEdges != null && reverseEdges.remove(beforeId);
            if (canReachMod(adj, afterId, beforeId)) {
                if (hadReverse) reverseEdges.add(beforeId);
                continue;
            }

            setModRule(prof, beforeId, afterId);
            Set<String> fwdEdges = adj.get(beforeId);
            if (fwdEdges == null) {
                fwdEdges = new LinkedHashSet<>();
                adj.put(beforeId, fwdEdges);
            }
            fwdEdges.add(afterId);
            changes++;
        }
        return changes;
    }

    /* ==================== Staged Mod Scanning & Compatibility Diagnostics ==================== */

    public static void rescanStagedMod(File runDir, ManagedMod mod) {
        mod.files.clear();
        mod.pluginFiles.clear();
        mod.bsaFiles.clear();
        mod.skseDlls.clear();
        mod.nonAsciiPaths.clear();
        mod.invalidPlugins.clear();
        mod.totalBytes = 0;
        mod.hasAssets = false;
        mod.hasWindowsExe = false;
        mod.hasCustomAnimations = false;
        mod.hasFnisList = false;
        mod.isBodySlideSourceOnly = false;
        mod.hasSkyUiWithoutSkse = false;

        File filesRoot = modFilesDir(runDir, mod.id);
        if (!filesRoot.isDirectory()) return;

        List<File> list = new ArrayList<>();
        collectFilesRecursive(filesRoot, list);
        Collections.sort(list, new Comparator<File>() {
            @Override public int compare(File a, File b) {
                return a.getPath().compareToIgnoreCase(b.getPath());
            }
        });

        boolean hasCalienteTools = false;
        boolean hasNonBodySlideGameContent = false;
        String base = filesRoot.getPath();
        for (File f : list) {
            String rel = relativeTo(base, f);
            if (rel == null) continue;
            StagedFile sf = new StagedFile();
            sf.relPath = rel;
            sf.size = f.length();
            sf.mtime = f.lastModified();
            mod.files.add(sf);
            mod.totalBytes += sf.size;

            if (!isAsciiPrintablePath(rel)) {
                mod.nonAsciiPaths.add(rel);
            }
            String low = rel.toLowerCase(Locale.ROOT);
            if ((low.startsWith("skse/") || low.endsWith(".dll")) && low.endsWith(".dll")) {
                mod.skseDlls.add(rel);
            } else if (low.endsWith(".exe")) {
                mod.hasWindowsExe = true;
            } else if (rel.indexOf('/') < 0 && Se64ModManager.isPluginFilename(low)) {
                mod.pluginFiles.add(rel);
                if ("skyui_se.esp".equals(low)) mod.hasSkyUiWithoutSkse = true;
                Se64ModManager.PluginHeader hdr = Se64ModManager.parseTes4Header(f);
                if (!hdr.valid) {
                    mod.invalidPlugins.add(rel + " (" + hdr.errorReason + ")");
                }
            } else if (rel.indexOf('/') < 0 && low.endsWith(".bsa")) {
                mod.bsaFiles.add(rel);
            } else {
                if (low.endsWith(".hkx")) mod.hasCustomAnimations = true;
                if (low.contains("fnis_") && (low.endsWith("_list.txt") || low.endsWith("_behavior.hkx"))) {
                    mod.hasFnisList = true;
                }
                if (low.startsWith("calientetools/") || low.contains("/bodyslide/")) {
                    hasCalienteTools = true;
                } else if (!low.endsWith(".txt") && !low.endsWith(".md")) {
                    mod.hasAssets = true;
                    if (low.startsWith("meshes/")) hasNonBodySlideGameContent = true;
                }
            }
        }
        mod.isBodySlideSourceOnly = hasCalienteTools && !hasNonBodySlideGameContent
                && mod.pluginFiles.isEmpty() && mod.bsaFiles.isEmpty();
    }

    private static ModCategory inferModCategory(ManagedMod mod) {
        if ("se64coop".equals(mod.id)) return ModCategory.COOP;
        String nl = mod.name.toLowerCase(Locale.ROOT);
        if (nl.contains("open cities")) return ModCategory.WORLD;
        if (nl.contains("patch") || nl.contains("fix") || nl.contains("ussep")) return ModCategory.PATCHES;
        if (nl.contains("skyui") || nl.contains("hud") || nl.contains("ui") || nl.contains("sound") || nl.contains("audio")) {
            return ModCategory.UI_AUDIO;
        }
        boolean hasTexOrMesh = false;
        boolean hasUiOrSound = false;
        for (StagedFile sf : mod.files) {
            String l = sf.relPath.toLowerCase(Locale.ROOT);
            if (l.startsWith("textures/") || l.startsWith("meshes/")) hasTexOrMesh = true;
            if (l.startsWith("interface/") || l.startsWith("sound/") || l.startsWith("music/")) hasUiOrSound = true;
        }
        if (mod.hasFnisList) return ModCategory.ANIMATION;
        if (mod.pluginFiles.isEmpty() && mod.bsaFiles.isEmpty()) {
            if (hasUiOrSound) return ModCategory.UI_AUDIO;
            if (mod.hasCustomAnimations) return ModCategory.ANIMATION;
            if (hasTexOrMesh) return ModCategory.GRAPHICS;
        }
        return ModCategory.OTHER;
    }

    /* ==================== Conflict Matrix, Topological Rules & Cycle Detection ==================== */

    public static DeploymentPlan computeDeploymentPlan(VortexState state) {
        DeploymentPlan plan = new DeploymentPlan();
        if (state == null) return plan;
        ModProfile prof = state.activeProfile();

        List<String> enabled = new ArrayList<>();
        final Map<String, Integer> prioIdx = new LinkedHashMap<>();
        for (String id : prof.enabledModIds) {
            if (state.modsById.containsKey(id) && !prioIdx.containsKey(id)) {
                prioIdx.put(id, enabled.size());
                enabled.add(id);
            }
        }

        /* Build DAG using ONLY explicit mod Before/After rules; tie-break by profile priority index. */
        Map<String, Set<String>> adj = new LinkedHashMap<>();
        Map<String, Integer> indeg = new LinkedHashMap<>();
        for (String id : enabled) {
            adj.put(id, new LinkedHashSet<String>());
            indeg.put(id, 0);
        }
        for (OrderRule r : prof.modRules) {
            if (!prioIdx.containsKey(r.beforeId) || !prioIdx.containsKey(r.afterId)) continue;
            if (r.beforeId.equals(r.afterId)) continue;
            if (adj.get(r.beforeId).add(r.afterId)) {
                indeg.put(r.afterId, indeg.get(r.afterId) + 1);
            }
        }

        PriorityQueue<String> q = new PriorityQueue<>(Math.max(1, enabled.size()), new Comparator<String>() {
            @Override public int compare(String a, String b) {
                return Integer.compare(prioIdx.get(a), prioIdx.get(b));
            }
        });
        for (String id : enabled) {
            if (indeg.get(id) == 0) q.add(id);
        }
        while (!q.isEmpty()) {
            String cur = q.poll();
            plan.resolvedModOrder.add(cur);
            for (String nxt : adj.get(cur)) {
                int nd = indeg.get(nxt) - 1;
                indeg.put(nxt, nd);
                if (nd == 0) q.add(nxt);
            }
        }

        if (plan.resolvedModOrder.size() < enabled.size()) {
            plan.hasCycle = true;
            Set<String> unresolved = new LinkedHashSet<>(enabled);
            unresolved.removeAll(plan.resolvedModOrder);
            List<String> cycle = findCycle(unresolved, adj);
            plan.cycleModIds.addAll(cycle);
            StringBuilder sb = new StringBuilder("Regel-Zyklus erkannt: ");
            for (int i = 0; i < cycle.size(); i++) {
                if (i > 0) sb.append(" \u2192 ");
                ManagedMod m = state.modsById.get(cycle.get(i));
                sb.append(m != null ? m.name : cycle.get(i));
            }
            plan.cycleDescription = sb.toString();
            /* Keep fallback display order for inspector/conflict views even during cycle alert. */
            plan.resolvedModOrder.clear();
            plan.resolvedModOrder.addAll(enabled);
        }

        /* Compute file-level winners (later in resolvedModOrder overwrites earlier) & pairwise conflicts. */
        Map<String, List<String>> modsByLowerFile = new LinkedHashMap<>();
        Map<String, String> relByModAndLowerFile = new LinkedHashMap<>();

        for (String modId : plan.resolvedModOrder) {
            ManagedMod mod = state.modsById.get(modId);
            if (mod == null) continue;
            for (StagedFile sf : mod.files) {
                String low = sf.relPath.toLowerCase(Locale.ROOT);
                plan.fileWinnerModId.put(low, modId);
                plan.fileWinnerRelPath.put(low, sf.relPath);
                List<String> owners = modsByLowerFile.get(low);
                if (owners == null) {
                    owners = new ArrayList<>();
                    modsByLowerFile.put(low, owners);
                }
                owners.add(modId);
                relByModAndLowerFile.put(modId + "\0" + low, sf.relPath);
            }
        }

        Map<String, Integer> resolvedPos = new LinkedHashMap<>();
        for (int i = 0; i < plan.resolvedModOrder.size(); i++) {
            resolvedPos.put(plan.resolvedModOrder.get(i), i);
        }

        Map<String, ConflictPair> pairMap = new LinkedHashMap<>();
        for (Map.Entry<String, List<String>> kv : modsByLowerFile.entrySet()) {
            List<String> owners = kv.getValue();
            if (owners.size() < 2) continue;
            for (int i = 0; i < owners.size(); i++) {
                for (int j = i + 1; j < owners.size(); j++) {
                    String a = owners.get(i);
                    String b = owners.get(j);
                    String key = a.compareTo(b) <= 0 ? (a + "\0" + b) : (b + "\0" + a);
                    String modA = a.compareTo(b) <= 0 ? a : b;
                    String modB = a.compareTo(b) <= 0 ? b : a;
                    ConflictPair cp = pairMap.get(key);
                    if (cp == null) {
                        cp = new ConflictPair();
                        cp.modAId = modA;
                        cp.modBId = modB;
                        int posA = resolvedPos.get(modA);
                        int posB = resolvedPos.get(modB);
                        cp.winnerModId = posB >= posA ? modB : modA;
                        cp.ruleDirection = findDirectRuleDirection(prof.modRules, modA, modB);
                        cp.hasExplicitRule = cp.ruleDirection != 0;
                        pairMap.put(key, cp);
                    }
                    String sampleRel = relByModAndLowerFile.get(cp.winnerModId + "\0" + kv.getKey());
                    cp.files.add(sampleRel != null ? sampleRel : kv.getKey());
                }
            }
        }

        plan.conflicts.addAll(pairMap.values());
        for (ConflictPair cp : plan.conflicts) {
            Integer ca = plan.conflictCountByMod.get(cp.modAId);
            plan.conflictCountByMod.put(cp.modAId, (ca == null ? 0 : ca) + 1);
            Integer cb = plan.conflictCountByMod.get(cp.modBId);
            plan.conflictCountByMod.put(cp.modBId, (cb == null ? 0 : cb) + 1);
        }
        return plan;
    }

    private static int findDirectRuleDirection(List<OrderRule> rules, String modA, String modB) {
        boolean aBeforeB = false;
        boolean bBeforeA = false;
        for (OrderRule r : rules) {
            if (r.beforeId.equals(modA) && r.afterId.equals(modB)) aBeforeB = true;
            if (r.beforeId.equals(modB) && r.afterId.equals(modA)) bBeforeA = true;
        }
        if (aBeforeB && !bBeforeA) return 1;
        if (bBeforeA && !aBeforeB) return -1;
        return 0;
    }

    public static void setModRule(ModProfile prof, String beforeId, String afterId) {
        if (prof == null || beforeId == null || afterId == null || beforeId.equals(afterId)) return;
        removeRulesBetween(prof.modRules, beforeId, afterId);
        prof.modRules.add(new OrderRule(beforeId, afterId));
        prof.needsDeploy = true;
    }

    public static void removeModRuleBetween(ModProfile prof, String modA, String modB) {
        if (prof == null) return;
        removeRulesBetween(prof.modRules, modA, modB);
        prof.needsDeploy = true;
    }

    public static void setPluginRule(ModProfile prof, String beforeFilename, String afterFilename) {
        if (prof == null || beforeFilename == null || afterFilename == null
                || beforeFilename.equalsIgnoreCase(afterFilename)) return;
        removePluginRulesBetween(prof.pluginRules, beforeFilename, afterFilename);
        prof.pluginRules.add(new OrderRule(beforeFilename, afterFilename));
    }

    public static void removePluginRuleBetween(ModProfile prof, String plugA, String plugB) {
        if (prof == null) return;
        removePluginRulesBetween(prof.pluginRules, plugA, plugB);
    }

    private static void removeRulesBetween(List<OrderRule> rules, String a, String b) {
        for (int i = rules.size() - 1; i >= 0; i--) {
            OrderRule r = rules.get(i);
            if ((r.beforeId.equals(a) && r.afterId.equals(b))
                    || (r.beforeId.equals(b) && r.afterId.equals(a))) {
                rules.remove(i);
            }
        }
    }

    private static void removePluginRulesBetween(List<OrderRule> rules, String a, String b) {
        for (int i = rules.size() - 1; i >= 0; i--) {
            OrderRule r = rules.get(i);
            if ((r.beforeId.equalsIgnoreCase(a) && r.afterId.equalsIgnoreCase(b))
                    || (r.beforeId.equalsIgnoreCase(b) && r.afterId.equalsIgnoreCase(a))) {
                rules.remove(i);
            }
        }
    }

    private static List<String> findCycle(Set<String> nodes, Map<String, Set<String>> adj) {
        Map<String, Integer> color = new LinkedHashMap<>();
        List<String> stack = new ArrayList<>();
        for (String start : nodes) {
            if (color.get(start) != null) continue;
            List<String> cyc = dfsCycle(start, nodes, adj, color, stack);
            if (!cyc.isEmpty()) return cyc;
        }
        return new ArrayList<>(nodes);
    }

    private static List<String> dfsCycle(
            String u, Set<String> allowed, Map<String, Set<String>> adj,
            Map<String, Integer> color, List<String> stack) {
        color.put(u, 1);
        stack.add(u);
        Set<String> outs = adj.get(u);
        if (outs != null) {
            for (String v : outs) {
                if (!allowed.contains(v)) continue;
                Integer cv = color.get(v);
                if (Integer.valueOf(1).equals(cv)) {
                    int idx = stack.indexOf(v);
                    List<String> res = new ArrayList<>(stack.subList(idx, stack.size()));
                    res.add(v);
                    return res;
                }
                if (cv == null) {
                    List<String> sub = dfsCycle(v, allowed, adj, color, stack);
                    if (!sub.isEmpty()) return sub;
                }
            }
        }
        stack.remove(stack.size() - 1);
        color.put(u, 2);
        return Collections.emptyList();
    }

    /* ==================== Incremental Deployment & Purge (Regular Files Only) ==================== */

    public static DeployResult deployActiveProfile(File runDir, VortexState state, ProgressCb cb)
            throws IOException {
        DeployResult res = new DeployResult();
        if (runDir == null || state == null) {
            res.error = "Ung\u00FCltige Parameter";
            return res;
        }

        DeploymentPlan plan = computeDeploymentPlan(state);
        if (plan.hasCycle) {
            res.error = plan.cycleDescription;
            return res;
        }

        File modsDir = new File(runDir, "Mods");
        ensureDir(modsDir);

        /* 0. Resolve canonical directory & file casing across all active winners so directory64.h never hits SE_TARGET. */
        boolean hasUpperScripts = false;
        boolean hasMixedScripts = false;
        String firstScriptsSeg = null;
        for (Map.Entry<String, String> kv : plan.fileWinnerRelPath.entrySet()) {
            String low = kv.getKey();
            String rawRel = kv.getValue();
            if (!isAsciiPrintablePath(rawRel)) continue;
            if (low.endsWith(".dll") || low.endsWith(".exe") || low.endsWith(".pdb")) continue;
            String norm = rawRel.replace('\\', '/');
            while (norm.startsWith("/")) norm = norm.substring(1);
            int sl = norm.indexOf('/');
            if (sl > 0) {
                String top = norm.substring(0, sl);
                if ("scripts".equalsIgnoreCase(top)) {
                    if ("Scripts".equals(top)) hasUpperScripts = true;
                    if (firstScriptsSeg == null) firstScriptsSeg = top;
                    else if (!firstScriptsSeg.equals(top)) hasMixedScripts = true;
                }
            }
        }
        Map<String, String> canonDirMap = createCanonicalDirMap(hasUpperScripts || hasMixedScripts);
        Map<String, String> canonicalRelByLower = new LinkedHashMap<>();
        for (Map.Entry<String, String> kv : plan.fileWinnerRelPath.entrySet()) {
            String low = kv.getKey();
            String rawRel = kv.getValue();
            if (!isAsciiPrintablePath(rawRel)) continue;
            if (low.endsWith(".dll") || low.endsWith(".exe") || low.endsWith(".pdb")) continue;
            canonicalRelByLower.put(low, canonicalizeDeployRelPath(rawRel, canonDirMap));
        }

        /* 1. Remove previously deployed files that no longer have a winning enabled mod (or whose canonical case changed). */
        Map<String, DeployedFileRecord> nextManifest = new LinkedHashMap<>();
        for (Map.Entry<String, DeployedFileRecord> kv : state.manifest.entrySet()) {
            String low = kv.getKey();
            DeployedFileRecord old = kv.getValue();
            String newWinnerRel = canonicalRelByLower.get(low);
            if (newWinnerRel == null || !old.relPath.equals(newWinnerRel)) {
                File oldFile = safeResolveChild(modsDir, old.relPath);
                if (oldFile != null && oldFile.isFile() && oldFile.delete()) {
                    res.removedFiles++;
                    pruneEmptyParents(oldFile.getParentFile(), modsDir);
                }
            }
        }

        /* 2. Copy new or changed winners incrementally as regular files (zero symlinks, zero case collisions). */
        Set<String> verifiedCanonDirs = new LinkedHashSet<>();
        Map<File, Map<String, List<String>>> dirLeafCache = new LinkedHashMap<>();
        int total = canonicalRelByLower.size();
        int done = 0;
        for (Map.Entry<String, String> kv : canonicalRelByLower.entrySet()) {
            String low = kv.getKey();
            String rel = kv.getValue();
            String modId = plan.fileWinnerModId.get(low);
            String rawRel = plan.fileWinnerRelPath.get(low);
            if (modId == null || rawRel == null) continue;
            File src = safeResolveChild(modFilesDir(runDir, modId), rawRel);
            File dst = safeResolveChild(modsDir, rel);
            if (src == null || dst == null || !src.isFile()) {
                /* Preserve pre-deployed files (e.g. Hub pack extracted directly into Mods/ on
                 * low-storage devices without duplicate ModStaging/ copies) so deploying a single
                 * mod never drops existing deployed plugins or assets from deploy-manifest.json. */
                if (dst != null && dst.isFile()) {
                    DeployedFileRecord keep = state.manifest.get(low);
                    if (keep != null) {
                        nextManifest.put(low, keep);
                    } else {
                        DeployedFileRecord rec = new DeployedFileRecord();
                        rec.modId = modId;
                        rec.relPath = rel;
                        rec.size = dst.length();
                        rec.mtime = dst.lastModified();
                        nextManifest.put(low, rec);
                    }
                    res.skippedUnchanged++;
                }
                continue;
            }

            ensureCanonicalParentDirs(modsDir, rel, verifiedCanonDirs);
            File dstParent = dst.getParentFile();
            if (dstParent != null) {
                Map<String, List<String>> leafMap = dirLeafCache.get(dstParent);
                if (leafMap == null) {
                    leafMap = new LinkedHashMap<>();
                    if (dstParent.isDirectory()) {
                        File[] kids = dstParent.listFiles();
                        if (kids != null) {
                            for (File k : kids) {
                                if (k.isFile()) {
                                    String kLow = k.getName().toLowerCase(Locale.ROOT);
                                    List<String> list = leafMap.get(kLow);
                                    if (list == null) {
                                        list = new ArrayList<>(1);
                                        leafMap.put(kLow, list);
                                    }
                                    list.add(k.getName());
                                }
                            }
                        }
                    }
                    dirLeafCache.put(dstParent, leafMap);
                }
                String dstName = dst.getName();
                String leafLow = dstName.toLowerCase(Locale.ROOT);
                List<String> existing = leafMap.get(leafLow);
                if (existing != null) {
                    for (int ei = existing.size() - 1; ei >= 0; ei--) {
                        String diskName = existing.get(ei);
                        if (!diskName.equals(dstName)) {
                            new File(dstParent, diskName).delete();
                            existing.remove(ei);
                        }
                    }
                }
            }

            long srcSize = src.length();
            long srcMtime = src.lastModified();
            DeployedFileRecord old = state.manifest.get(low);
            boolean unchanged = old != null
                    && modId.equals(old.modId)
                    && rel.equals(old.relPath)
                    && old.size == srcSize
                    && old.mtime == srcMtime
                    && dst.isFile()
                    && dst.length() == srcSize;

            if (unchanged) {
                res.skippedUnchanged++;
            } else {
                streamFileCopy(src, dst);
                if (srcMtime > 0) dst.setLastModified(srcMtime);
                res.copiedFiles++;
                if (dstParent != null) {
                    Map<String, List<String>> leafMap = dirLeafCache.get(dstParent);
                    if (leafMap != null) {
                        List<String> one = new ArrayList<>(1);
                        one.add(dst.getName());
                        leafMap.put(dst.getName().toLowerCase(Locale.ROOT), one);
                    }
                }
            }

            DeployedFileRecord rec = new DeployedFileRecord();
            rec.modId = modId;
            rec.relPath = rel;
            rec.size = srcSize;
            rec.mtime = srcMtime;
            nextManifest.put(low, rec);
            done++;
            if (cb != null) cb.onProgress(done, total, rel);
        }

        state.manifest.clear();
        state.manifest.putAll(nextManifest);
        res.totalDeployedFiles = nextManifest.size();

        /* 3. Sync deployed plugins with profile pluginOrder & write se64.plugins / se64.mods. */
        List<DeployedPluginRef> deployedPlugins = collectActiveDeployedPluginFiles(runDir, state);
        syncPluginOrderList(runDir, state, deployedPlugins);
        writeNativeOverlayFiles(runDir, state, nextManifest.size());

        state.activeProfile().needsDeploy = false;
        save(runDir, state);

        PluginStateReport pr = buildPluginReport(runDir, state);
        res.activePlugins = pr.enabledCount;
        return res;
    }

    public static int purgeDeployedMods(File runDir, VortexState state) throws IOException {
        if (runDir == null || state == null) return 0;
        File modsDir = new File(runDir, "Mods");
        int removed = 0;
        if (modsDir.isDirectory()) {
            for (DeployedFileRecord rec : state.manifest.values()) {
                File f = safeResolveChild(modsDir, rec.relPath);
                if (f != null && f.isFile() && f.delete()) {
                    removed++;
                    pruneEmptyParents(f.getParentFile(), modsDir);
                }
            }
        }
        state.manifest.clear();
        state.activeProfile().needsDeploy = true;

        /* Remove se64.plugins and se64.mods only if no untracked files remain in Mods/. */
        boolean anyLeft = false;
        if (modsDir.isDirectory()) {
            List<File> left = new ArrayList<>();
            collectFilesRecursive(modsDir, left);
            anyLeft = !left.isEmpty();
        }
        if (!anyLeft) {
            new File(runDir, "se64.plugins").delete();
            new File(runDir, "se64.mods").delete();
        }
        save(runDir, state);
        return removed;
    }

    public static DeployResult uninstallMod(File runDir, VortexState state, String modId) throws IOException {
        if (runDir == null || state == null || modId == null) return new DeployResult();
        state.modsById.remove(modId);
        for (ModProfile p : state.profiles) {
            p.enabledModIds.remove(modId);
            for (int i = p.modRules.size() - 1; i >= 0; i--) {
                OrderRule r = p.modRules.get(i);
                if (r.beforeId.equals(modId) || r.afterId.equals(modId)) {
                    p.modRules.remove(i);
                }
            }
        }
        deleteRecursive(new File(new File(runDir, CATALOG_DIR_NAME), modId));
        return deployActiveProfile(runDir, state, null);
    }

    /* ==================== Native Overlay Sync & LOOT-Style Plugin Sorter ==================== */

    private static final class DeployedPluginRef {
        final String filename;
        final File diskFile;
        final String ownerModId;
        final ModCategory ownerCat;

        DeployedPluginRef(String filename, File diskFile, String ownerModId, ModCategory ownerCat) {
            this.filename = filename;
            this.diskFile = diskFile;
            this.ownerModId = ownerModId;
            this.ownerCat = ownerCat;
        }
    }

    private static List<DeployedPluginRef> collectActiveDeployedPluginFiles(File runDir, VortexState state) {
        List<DeployedPluginRef> out = new ArrayList<>();
        if (runDir == null) return out;
        File modsDir = new File(runDir, "Mods");
        Set<String> ccc = Se64ModManager.readSkyrimCcc(runDir);
        Set<String> seen = new LinkedHashSet<>();

        for (DeployedFileRecord rec : state.manifest.values()) {
            if (rec.relPath.indexOf('/') >= 0 || !Se64ModManager.isPluginFilename(rec.relPath)) continue;
            if (Se64ModManager.isVanillaOrCcc(rec.relPath, ccc)) continue;
            String low = rec.relPath.toLowerCase(Locale.ROOT);
            if (!seen.add(low)) continue;
            File disk = new File(modsDir, rec.relPath);
            if (!disk.isFile()) continue;
            ManagedMod m = state.modsById.get(rec.modId);
            out.add(new DeployedPluginRef(rec.relPath, disk, rec.modId,
                    m != null ? m.category : ModCategory.OTHER));
        }
        return out;
    }

    private static void syncPluginOrderList(
            File runDir, VortexState state, List<DeployedPluginRef> deployedPlugins) {
        ModProfile prof = state.activeProfile();
        Map<String, DeployedPluginRef> byLower = new LinkedHashMap<>();
        for (DeployedPluginRef ref : deployedPlugins) {
            byLower.put(ref.filename.toLowerCase(Locale.ROOT), ref);
        }

        List<PluginPref> next = new ArrayList<>();
        Set<String> placed = new LinkedHashSet<>();
        for (PluginPref pref : prof.pluginOrder) {
            String low = pref.filename.toLowerCase(Locale.ROOT);
            DeployedPluginRef ref = byLower.get(low);
            if (ref == null || !placed.add(low)) continue;
            PluginPref copy = new PluginPref();
            copy.filename = ref.filename;
            copy.enabled = pref.enabled;
            copy.group = pref.group;
            next.add(copy);
        }

        /* Append newly deployed plugins that were not yet in this profile's pluginOrder. */
        List<DeployedPluginRef> additions = new ArrayList<>();
        for (DeployedPluginRef ref : deployedPlugins) {
            if (!placed.contains(ref.filename.toLowerCase(Locale.ROOT))) {
                additions.add(ref);
            }
        }
        Collections.sort(additions, new Comparator<DeployedPluginRef>() {
            @Override public int compare(DeployedPluginRef a, DeployedPluginRef b) {
                return a.filename.compareToIgnoreCase(b.filename);
            }
        });
        for (DeployedPluginRef ref : additions) {
            PluginPref pref = new PluginPref();
            pref.filename = ref.filename;
            pref.enabled = true;
            pref.group = inferPluginGroup(ref.filename, ref.ownerCat, ref.diskFile);
            next.add(pref);
        }
        prof.pluginOrder.clear();
        prof.pluginOrder.addAll(next);
    }

    public static int lootPluginTier(String filenameLower, Se64ModManager.PluginHeader hdr) {
        String low = filenameLower == null ? "" : filenameLower.toLowerCase(Locale.ROOT);
        if (low.equals("unofficial skyrim special edition patch.esp")) return 0;
        if (low.equals("rskyrimchildren.esm")) return 10;
        if (low.contains("lanterns of skyrim")) return 20;
        if (low.endsWith(".esm")) return 30;
        if (hdr != null && hdr.isEsm) return 40;

        if ("se64coop.esp".equals(low)) return 90;
        if (low.equals("alternate start - live another life.esp")) return 75;
        if ((low.contains("alternate start") || low.contains("live another life"))
                && (low.contains("patch") || !low.startsWith("alternate start"))) {
            return 80;
        }
        if (low.startsWith("alternate start")) return 75;
        if (low.equals("open cities skyrim.esp")) return 70;
        if (low.startsWith("ocs +") || low.startsWith("ocs_")
                || low.contains(" - ocs") || low.contains("open cities")
                || low.endsWith("ocs.esp")) {
            return 72;
        }

        if (low.contains("patch")
                || (low.contains(" - ") && (low.contains("ai overhaul") || low.contains("elfx")
                        || low.contains("jk") || low.contains("crf") || low.contains("ussep")
                        || low.contains("vivid") || low.contains("3ba")
                        || low.contains("rskyrimchildren") || low.contains("stendarr")))) {
            return 65;
        }
        if (low.equals("joy of perspective.esp")) return 62;
        if (low.contains("bijin") || low.contains("seranaholic")
                || low.contains("pan_npcs") || low.contains("pandorable")
                || low.contains("rschildren") || low.contains("rs children")) {
            return 60;
        }
        if (low.contains("skyui") || low.contains("uiextensions")
                || low.contains("mcmhelper") || low.contains("racemenu")
                || low.contains("cbbe") || low.contains("3ba")
                || low.contains("xpmse") || low.contains("fnis")
                || low.contains("violens") || low.contains("fuz ro")
                || low.contains("papyrus")) {
            return 45;
        }
        if (low.contains("ai overhaul") || low.contains("cutting room floor")
                || low.contains("enhancedlightsandfx") || low.contains("elfx")
                || low.contains("vivid weathers") || low.contains("stendarr")
                || low.contains("holidays") || low.contains("yuriana")
                || low.contains("buxom wench") || low.contains("jk's")
                || low.contains("jks ") || low.contains("better roads")
                || low.contains("point the way") || low.contains("landscape and water fixes")
                || low.contains("slwf")) {
            return 50;
        }
        return 55;
    }

    private static PluginGroup inferPluginGroup(String filename, ModCategory modCat, File pluginFile) {
        String low = filename.toLowerCase(Locale.ROOT);
        if ("se64coop.esp".equals(low) || modCat == ModCategory.COOP) return PluginGroup.COOP;
        Se64ModManager.PluginHeader hdr = pluginFile != null && pluginFile.isFile()
                ? Se64ModManager.parseTes4Header(pluginFile) : null;
        if ((hdr != null && hdr.isEsm) || low.endsWith(".esm")) return PluginGroup.MASTER;
        if (low.contains("alternate start")
                || low.equals("open cities skyrim.esp")
                || low.startsWith("ocs +")
                || low.contains(" - ocs")
                || low.endsWith("ocs.esp")
                || (low.contains("patch") && !low.contains("unofficial"))) {
            return PluginGroup.LATE;
        }
        if (modCat == ModCategory.PATCHES || low.contains("patch") || low.contains("fix") || low.contains("ussep")) {
            return PluginGroup.FIXES;
        }
        if (modCat == ModCategory.UI_AUDIO || low.contains("skyui") || low.contains("hud")) {
            return PluginGroup.UI_AUDIO;
        }
        if (modCat == ModCategory.WORLD) return PluginGroup.WORLD;
        return PluginGroup.GAMEPLAY;
    }

    private static void ensurePluginPref(
            ModProfile prof, String filename, boolean enabled, PluginGroup group) {
        for (PluginPref p : prof.pluginOrder) {
            if (p.filename.equalsIgnoreCase(filename)) {
                p.enabled = enabled;
                p.group = group;
                return;
            }
        }
        PluginPref p = new PluginPref();
        p.filename = filename;
        p.enabled = enabled;
        p.group = group;
        prof.pluginOrder.add(p);
    }

    public static void writeNativeOverlayFiles(File runDir, VortexState state, int deployedCount)
            throws IOException {
        if (runDir == null || state == null) return;
        ModProfile prof = state.activeProfile();
        List<Se64ModManager.ModEntry> entries = new ArrayList<>();
        for (PluginPref pref : prof.pluginOrder) {
            if (!Se64ModManager.isSafeModLeafName(pref.filename)
                    || !Se64ModManager.isPluginFilename(pref.filename)) {
                continue;
            }
            Se64ModManager.ModEntry me = new Se64ModManager.ModEntry();
            me.filename = pref.filename;
            me.enabled = pref.enabled;
            entries.add(me);
        }
        /* Defensive guard: never wipe an existing non-empty se64.plugins from an uninitialized empty catalog. */
        if (entries.isEmpty() && state.modsById.isEmpty()) {
            File existing = new File(runDir, "se64.plugins");
            if (existing.isFile() && existing.length() > 40L) {
                return;
            }
        }
        Se64ModManager.saveModList(runDir, entries);
        if (deployedCount > 0 || !entries.isEmpty()) {
            Se64ConfigStore.atomicWrite(new File(runDir, "se64.mods"),
                    "1\n".getBytes(StandardCharsets.US_ASCII));
        }
    }

    public static PluginStateReport buildPluginReport(File runDir, VortexState state) {
        PluginStateReport rep = new PluginStateReport();
        if (runDir == null || state == null) return rep;

        ModProfile prof = state.activeProfile();
        File modsDir = new File(runDir, "Mods");
        File dataDir = new File(new File(runDir, "Game"), "Data");
        File aeDisabledDir = new File(new File(runDir, "Game"), "AE-Disabled");

        Set<String> ccc = Se64ModManager.readSkyrimCcc(runDir);
        Set<String> diskDataLower = new LinkedHashSet<>();
        addDirFilesLower(dataDir, diskDataLower);
        addDirFilesLower(modsDir, diskDataLower);
        Set<String> aeDisabledLower = new LinkedHashSet<>();
        addDirFilesLower(aeDisabledDir, aeDisabledLower);

        Map<String, String> ownerModByPluginLower = new LinkedHashMap<>();
        for (DeployedFileRecord rec : state.manifest.values()) {
            if (rec.relPath.indexOf('/') < 0 && Se64ModManager.isPluginFilename(rec.relPath)) {
                ownerModByPluginLower.put(rec.relPath.toLowerCase(Locale.ROOT), rec.modId);
            }
        }

        /* Index every plugin's position in pluginOrder for order checks. */
        Set<String> earlierEnabledLower = new LinkedHashSet<>();
        Set<String> allKnownPluginLower = new LinkedHashSet<>();
        for (PluginPref p : prof.pluginOrder) {
            allKnownPluginLower.add(p.filename.toLowerCase(Locale.ROOT));
        }

        List<Se64ModManager.ModEntry> hashInput = new ArrayList<>();
        int fullSlots = 0;
        int lightSlots = 0;
        boolean seenNonEsm = false;

        for (PluginPref pref : prof.pluginOrder) {
            String low = pref.filename.toLowerCase(Locale.ROOT);
            File f = new File(modsDir, pref.filename);
            PluginDiagnostic d = new PluginDiagnostic();
            d.filename = pref.filename;
            d.enabled = pref.enabled;
            d.group = pref.group;
            d.fileBytes = f.isFile() ? f.length() : 0;
            d.ownerModId = ownerModByPluginLower.containsKey(low) ? ownerModByPluginLower.get(low) : "";
            ManagedMod owner = state.modsById.get(d.ownerModId);
            d.ownerModName = owner != null ? owner.name : "Unbekannt";
            d.header = Se64ModManager.parseTes4Header(f);

            if (pref.enabled) {
                Se64ModManager.ModEntry he = new Se64ModManager.ModEntry();
                he.filename = pref.filename;
                he.enabled = true;
                hashInput.add(he);

                if (d.header.isEsl) {
                    d.slotIndex = lightSlots++;
                    rep.lightSlotCount++;
                } else {
                    d.slotIndex = fullSlots++;
                    rep.fullSlotCount++;
                }
                rep.enabledCount++;

                if (!d.header.valid) {
                    d.status = PluginDiagnostic.Status.HEADER_INVALID;
                    d.detail = "Ung\u00FCltiger TES4-Header (" + d.header.errorReason + ")";
                    rep.warningCount++;
                } else {
                    boolean plugEsmFlag = d.header.isEsm || low.endsWith(".esm");
                    if (plugEsmFlag && seenNonEsm) {
                        d.status = PluginDiagnostic.Status.WRONG_ORDER;
                        d.detail = "ESM-Plugin steht nach ESP/ESL \u2014 Auto-Sort behebt dies.";
                        rep.warningCount++;
                    }
                    if (!plugEsmFlag) seenNonEsm = true;

                    for (String mast : d.header.masters) {
                        String ml = mast.toLowerCase(Locale.ROOT);
                        if (Se64ModManager.isVanillaOrCcc(mast, ccc)) {
                            if (!diskDataLower.contains(ml)) {
                                if (aeDisabledLower.contains(ml)) {
                                    d.status = PluginDiagnostic.Status.MASTER_IN_AE_DISABLED;
                                    d.detail = "Ben\u00F6tigt AE-Master \"" + mast + "\" (aktuell in AE-Disabled/).";
                                } else {
                                    d.status = PluginDiagnostic.Status.MISSING_MASTER;
                                    d.detail = "Basis-Master fehlt auf Datentr\u00E4ger: " + mast;
                                }
                                rep.warningCount++;
                                break;
                            }
                        } else if (!earlierEnabledLower.contains(ml)) {
                            if (allKnownPluginLower.contains(ml)) {
                                d.status = PluginDiagnostic.Status.WRONG_ORDER;
                                d.detail = "Master \"" + mast + "\" ist deaktiviert oder steht sp\u00E4ter in der Ladereihenfolge.";
                            } else if (aeDisabledLower.contains(ml)) {
                                d.status = PluginDiagnostic.Status.MASTER_IN_AE_DISABLED;
                                d.detail = "Master \"" + mast + "\" liegt in AE-Disabled/.";
                            } else {
                                d.status = PluginDiagnostic.Status.MISSING_MASTER;
                                d.detail = "Master fehlt: " + mast;
                            }
                            rep.warningCount++;
                            break;
                        }
                    }
                }
                earlierEnabledLower.add(low);
            }
            rep.plugins.add(d);
        }

        if (rep.fullSlotCount > Se64ModManager.MAX_FULL_PLUGINS || rep.enabledCount > Se64ModManager.MAX_PLUGINS) {
            rep.exceeds255Limit = true;
            rep.warningCount++;
        }
        rep.compatHash = Se64ModManager.computePluginOrderHash(hashInput);
        return rep;
    }

    /**
     * LOOT-style topological plugin auto-sort: ESM-flagged before non-ESM, TES4 {@code MAST} DAG,
     * {@link PluginGroup} ordering, explicit {@code pluginRules}, and DFS cycle diagnostics.
     */
    public static PluginStateReport autoSortPlugins(File runDir, VortexState state) throws IOException {
        if (runDir == null || state == null) return new PluginStateReport();
        ModProfile prof = state.activeProfile();
        File modsDir = new File(runDir, "Mods");

        final Map<String, PluginPref> prefByLower = new LinkedHashMap<>();
        final Map<String, Se64ModManager.PluginHeader> hdrByLower = new LinkedHashMap<>();
        final Map<String, Integer> prevOrder = new LinkedHashMap<>();
        final List<String> allKeys = new ArrayList<>();

        for (PluginPref p : prof.pluginOrder) {
            String low = p.filename.toLowerCase(Locale.ROOT);
            if (prefByLower.containsKey(low)) continue;
            prefByLower.put(low, p);
            hdrByLower.put(low, Se64ModManager.parseTes4Header(new File(modsDir, p.filename)));
            prevOrder.put(low, allKeys.size());
            allKeys.add(low);
        }

        Map<String, Set<String>> adj = new LinkedHashMap<>();
        Map<String, Integer> indeg = new LinkedHashMap<>();
        for (String k : allKeys) {
            adj.put(k, new LinkedHashSet<String>());
            indeg.put(k, 0);
        }

        /* 1. TES4 MAST hard dependency edges: master -> dependent */
        for (String k : allKeys) {
            Se64ModManager.PluginHeader h = hdrByLower.get(k);
            if (h == null || !h.valid) continue;
            for (String mast : h.masters) {
                String ml = mast.toLowerCase(Locale.ROOT);
                if (prefByLower.containsKey(ml) && !ml.equals(k)) {
                    if (adj.get(ml).add(k)) {
                        indeg.put(k, indeg.get(k) + 1);
                    }
                }
            }
        }

        /* 2. Explicit user plugin Before/After rules */
        for (OrderRule r : prof.pluginRules) {
            String bl = r.beforeId.toLowerCase(Locale.ROOT);
            String al = r.afterId.toLowerCase(Locale.ROOT);
            if (prefByLower.containsKey(bl) && prefByLower.containsKey(al) && !bl.equals(al)) {
                if (adj.get(bl).add(al)) {
                    indeg.put(al, indeg.get(al) + 1);
                }
            }
        }

        /* PriorityQueue tie-breaker: (ESM-first, LOOT tier, PluginGroup, previousIndex, filename) */
        PriorityQueue<String> pq = new PriorityQueue<>(Math.max(1, allKeys.size()), new Comparator<String>() {
            @Override public int compare(String a, String b) {
                Se64ModManager.PluginHeader ha = hdrByLower.get(a);
                Se64ModManager.PluginHeader hb = hdrByLower.get(b);
                boolean esmA = (ha != null && ha.isEsm) || a.endsWith(".esm");
                boolean esmB = (hb != null && hb.isEsm) || b.endsWith(".esm");
                if (esmA != esmB) return esmA ? -1 : 1;
                int tCmp = Integer.compare(lootPluginTier(a, ha), lootPluginTier(b, hb));
                if (tCmp != 0) return tCmp;
                PluginPref pa = prefByLower.get(a);
                PluginPref pb = prefByLower.get(b);
                int gCmp = Integer.compare(pa.group.ordinal(), pb.group.ordinal());
                if (gCmp != 0) return gCmp;
                int pCmp = Integer.compare(prevOrder.get(a), prevOrder.get(b));
                if (pCmp != 0) return pCmp;
                return pa.filename.compareToIgnoreCase(pb.filename);
            }
        });
        for (String k : allKeys) {
            if (indeg.get(k) == 0) pq.add(k);
        }

        List<String> sortedKeys = new ArrayList<>(allKeys.size());
        while (!pq.isEmpty()) {
            String cur = pq.poll();
            sortedKeys.add(cur);
            for (String nxt : adj.get(cur)) {
                int nd = indeg.get(nxt) - 1;
                indeg.put(nxt, nd);
                if (nd == 0) pq.add(nxt);
            }
        }

        if (sortedKeys.size() < allKeys.size()) {
            Set<String> unresolved = new LinkedHashSet<>(allKeys);
            unresolved.removeAll(sortedKeys);
            List<String> cyc = findCycle(unresolved, adj);
            StringBuilder sb = new StringBuilder("Plugin-Regelzyklus: ");
            for (int i = 0; i < cyc.size(); i++) {
                if (i > 0) sb.append(" \u2192 ");
                PluginPref pp = prefByLower.get(cyc.get(i));
                sb.append(pp != null ? pp.filename : cyc.get(i));
            }
            PluginStateReport errRep = buildPluginReport(runDir, state);
            errRep.hasPluginRuleCycle = true;
            errRep.pluginCycleDescription = sb.toString();
            return errRep;
        }

        List<PluginPref> nextOrder = new ArrayList<>(sortedKeys.size());
        for (String k : sortedKeys) nextOrder.add(prefByLower.get(k));
        prof.pluginOrder.clear();
        prof.pluginOrder.addAll(nextOrder);

        writeNativeOverlayFiles(runDir, state, state.manifest.size());
        save(runDir, state);
        return buildPluginReport(runDir, state);
    }

    /* ==================== Profiles Management ==================== */

    public static ModProfile createProfile(VortexState state, String name, boolean copyFromActive) {
        String id = uniqueProfileId(state, name);
        ModProfile np = new ModProfile();
        np.id = id;
        np.name = (name == null || name.trim().isEmpty()) ? id : name.trim();
        if (copyFromActive) {
            ModProfile cur = state.activeProfile();
            np.enabledModIds.addAll(cur.enabledModIds);
            for (OrderRule r : cur.modRules) np.modRules.add(new OrderRule(r.beforeId, r.afterId));
            for (PluginPref pp : cur.pluginOrder) {
                PluginPref cp = new PluginPref();
                cp.filename = pp.filename;
                cp.enabled = pp.enabled;
                cp.group = pp.group;
                np.pluginOrder.add(cp);
            }
            for (OrderRule r : cur.pluginRules) np.pluginRules.add(new OrderRule(r.beforeId, r.afterId));
        }
        np.needsDeploy = true;
        state.profiles.add(np);
        return np;
    }

    public static boolean renameProfile(VortexState state, String profileId, String newName) {
        if (newName == null || newName.trim().isEmpty()) return false;
        ModProfile p = state.findProfile(profileId);
        if (p == null) return false;
        p.name = newName.trim();
        return true;
    }

    public static DeployResult switchProfile(
            File runDir, VortexState state, String targetProfileId, ProgressCb cb) throws IOException {
        ModProfile target = state.findProfile(targetProfileId);
        if (target == null) {
            DeployResult err = new DeployResult();
            err.error = "Profil nicht gefunden: " + targetProfileId;
            return err;
        }
        state.activeProfileId = target.id;
        return deployActiveProfile(runDir, state, cb);
    }

    public static DeployResult deleteProfile(
            File runDir, VortexState state, String profileId, ProgressCb cb) throws IOException {
        if (state.profiles.size() <= 1) {
            DeployResult err = new DeployResult();
            err.error = "Das letzte Profil kann nicht gel\u00F6scht werden.";
            return err;
        }
        ModProfile target = state.findProfile(profileId);
        if (target == null) return new DeployResult();
        boolean wasActive = state.activeProfileId.equals(profileId);
        state.profiles.remove(target);
        if (wasActive) {
            state.activeProfileId = state.profiles.get(0).id;
            return deployActiveProfile(runDir, state, cb);
        }
        save(runDir, state);
        return new DeployResult();
    }

    /* ==================== Utilities & File Ops ==================== */

    public static File modFilesDir(File runDir, String modId) {
        return new File(new File(new File(runDir, CATALOG_DIR_NAME), modId), "files");
    }

    public static void moveModPriority(ModProfile prof, String modId, int delta) {
        if (prof == null || modId == null) return;
        int idx = prof.enabledModIds.indexOf(modId);
        int next = idx + delta;
        if (idx < 0 || next < 0 || next >= prof.enabledModIds.size()) return;
        String tmp = prof.enabledModIds.get(next);
        prof.enabledModIds.set(next, modId);
        prof.enabledModIds.set(idx, tmp);
        prof.needsDeploy = true;
    }

    public static void movePluginPriority(ModProfile prof, int index, int delta) {
        if (prof == null) return;
        int next = index + delta;
        if (index < 0 || index >= prof.pluginOrder.size() || next < 0 || next >= prof.pluginOrder.size()) return;
        PluginPref a = prof.pluginOrder.get(index);
        prof.pluginOrder.set(index, prof.pluginOrder.get(next));
        prof.pluginOrder.set(next, a);
    }

    private static String uniqueModId(VortexState state, String seed) {
        String base = slugify(seed, "mod");
        if (!state.modsById.containsKey(base)) return base;
        for (int i = 2; i < 10000; i++) {
            String cand = base + "-" + i;
            if (!state.modsById.containsKey(cand)) return cand;
        }
        return base + "-" + System.currentTimeMillis();
    }

    private static String uniqueProfileId(VortexState state, String seed) {
        String base = slugify(seed, "profile");
        if (state.findProfile(base) == null) return base;
        for (int i = 2; i < 1000; i++) {
            String cand = base + "-" + i;
            if (state.findProfile(cand) == null) return cand;
        }
        return base + "-" + System.currentTimeMillis();
    }

    private static String slugify(String raw, String fallback) {
        if (raw == null) return fallback;
        String s = raw.toLowerCase(Locale.ROOT).replaceAll("[^a-z0-9]+", "-");
        while (s.startsWith("-")) s = s.substring(1);
        while (s.endsWith("-")) s = s.substring(0, s.length() - 1);
        if (s.length() > 40) s = s.substring(0, 40);
        return s.isEmpty() ? fallback : s;
    }

    private static String stripExtension(String name) {
        int dot = name.lastIndexOf('.');
        return dot > 0 ? name.substring(0, dot) : name;
    }

    private static int indexOfIgnoreCase(List<String> list, String target) {
        for (int i = 0; i < list.size(); i++) {
            if (list.get(i).equalsIgnoreCase(target)) return i;
        }
        return -1;
    }

    private static boolean isAsciiPrintablePath(String p) {
        for (int i = 0; i < p.length(); i++) {
            char c = p.charAt(i);
            if (c < 32 || c > 126) return false;
        }
        return true;
    }

    private static void addDirFilesLower(File dir, Set<String> out) {
        if (dir == null || !dir.isDirectory()) return;
        File[] list = dir.listFiles();
        if (list == null) return;
        for (File f : list) {
            if (f.isFile()) out.add(f.getName().toLowerCase(Locale.ROOT));
        }
    }

    private static void collectFilesRecursive(File dir, List<File> out) {
        File[] list = dir.listFiles();
        if (list == null) return;
        for (File f : list) {
            if (f.isDirectory()) collectFilesRecursive(f, out);
            else if (f.isFile()) out.add(f);
        }
    }

    private static String relativeTo(String baseDirPath, File child) {
        String p = child.getPath();
        String prefix = baseDirPath.endsWith(File.separator) ? baseDirPath : (baseDirPath + File.separator);
        if (!p.startsWith(prefix)) return null;
        return p.substring(prefix.length()).replace('\\', '/');
    }

    private static File safeResolveChild(File rootDir, String rel) throws IOException {
        String norm = Se64FomodParser.normalizeArchiveRel(rel);
        if (norm == null) return null;
        File canonRoot = rootDir.getCanonicalFile();
        File target = new File(canonRoot, norm).getCanonicalFile();
        String rootPrefix = canonRoot.getPath() + File.separator;
        if (!target.getPath().startsWith(rootPrefix)) return null;
        return target;
    }

    private static File resolveCaseInsensitiveRel(File rootDir, String rel) {
        String[] parts = rel.split("/");
        File cur = rootDir;
        for (String p : parts) {
            File exact = new File(cur, p);
            if (exact.exists()) {
                cur = exact;
                continue;
            }
            File[] kids = cur.listFiles();
            if (kids == null) return null;
            File found = null;
            for (File k : kids) {
                if (k.getName().equalsIgnoreCase(p)) {
                    found = k;
                    break;
                }
            }
            if (found == null) return null;
            cur = found;
        }
        return cur;
    }

    private static ZipEntry findZipEntryExact(ZipFile zf, String normRel) {
        ZipEntry direct = zf.getEntry(normRel);
        if (direct != null) return direct;
        Enumeration<? extends ZipEntry> en = zf.entries();
        while (en.hasMoreElements()) {
            ZipEntry ze = en.nextElement();
            if (ze.isDirectory()) continue;
            String n = Se64FomodParser.normalizeArchiveRel(ze.getName());
            if (normRel.equals(n) || normRel.equalsIgnoreCase(n)) return ze;
        }
        return null;
    }

    private static byte[] readZipEntryBounded(ZipFile zf, String normRel, int maxBytes) throws IOException {
        ZipEntry ze = findZipEntryExact(zf, normRel);
        if (ze == null) throw new IOException("ZIP-Eintrag fehlt: " + normRel);
        try (InputStream in = zf.getInputStream(ze)) {
            return readStreamBounded(in, maxBytes);
        }
    }

    private static byte[] readStreamBounded(InputStream in, int maxBytes) throws IOException {
        ByteArrayOutputStream baos = new ByteArrayOutputStream();
        byte[] buf = new byte[16384];
        int n;
        while ((n = in.read(buf)) > 0) {
            if (baos.size() + n > maxBytes) throw new IOException("Asset ueberschreitet Groessenlimit");
            baos.write(buf, 0, n);
        }
        return baos.toByteArray();
    }

    private static long streamToFileBounded(InputStream in, File dest, byte[] buf, long maxAllowed) throws IOException {
        File parent = dest.getParentFile();
        ensureDir(parent);
        File part = new File(parent, dest.getName() + ".part");
        long written = 0;
        try (FileOutputStream out = new FileOutputStream(part)) {
            int n;
            while ((n = in.read(buf)) > 0) {
                written += n;
                if (written > maxAllowed) throw new IOException("Mod-Groessenlimit ueberschritten");
                out.write(buf, 0, n);
            }
            out.getFD().sync();
        } catch (IOException e) {
            part.delete();
            throw e;
        }
        atomicRename(part, dest);
        return written;
    }

    private static void streamFileCopy(File src, File dst) throws IOException {
        File parent = dst.getParentFile();
        ensureDir(parent);
        File part = new File(parent, dst.getName() + ".part");
        byte[] buf = new byte[COPY_BUF_BYTES];
        try (FileInputStream in = new FileInputStream(src);
             FileOutputStream out = new FileOutputStream(part)) {
            int n;
            while ((n = in.read(buf)) > 0) {
                out.write(buf, 0, n);
            }
            out.getFD().sync();
        } catch (IOException e) {
            part.delete();
            throw e;
        }
        atomicRename(part, dst);
    }

    private static void atomicRename(File part, File dest) throws IOException {
        if (!part.renameTo(dest)) {
            if (dest.exists()) dest.delete();
            if (!part.renameTo(dest)) {
                part.delete();
                throw new IOException("Atomares Umbenennen fehlgeschlagen: " + dest);
            }
        }
    }

    private static void pruneEmptyParents(File dir, File stopExclusive) {
        File cur = dir;
        while (cur != null && !cur.equals(stopExclusive)) {
            String[] kids = cur.list();
            if (kids != null && kids.length > 0) break;
            cur.delete();
            cur = cur.getParentFile();
        }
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

    private static void copyTree(File srcDir, File dstDir) throws IOException {
        if (srcDir == null || !srcDir.isDirectory()) return;
        ensureDir(dstDir);
        File[] kids = srcDir.listFiles();
        if (kids == null) return;
        for (File k : kids) {
            File target = new File(dstDir, k.getName());
            if (k.isDirectory()) {
                copyTree(k, target);
            } else if (k.isFile()) {
                streamFileCopy(k, target);
            }
        }
    }

    private static void ensureDir(File d) throws IOException {
        if (d != null && !d.isDirectory() && !d.mkdirs()) {
            throw new IOException("Kann Verzeichnis nicht erstellen: " + d);
        }
    }

    private static int countMappedDestinations(Map<String, List<String>> map) {
        int n = 0;
        for (List<String> l : map.values()) n += l.size();
        return n;
    }

    /* ==================== JSON Persistence (Zero-Dependency) ==================== */

    private static String serializeCatalogJson(VortexState state) {
        Map<String, Object> root = new LinkedHashMap<>();
        List<Object> modsList = new ArrayList<>();
        for (ManagedMod m : state.modsById.values()) {
            Map<String, Object> mm = new LinkedHashMap<>();
            mm.put("id", m.id);
            mm.put("name", m.name);
            mm.put("version", m.version);
            mm.put("author", m.author);
            mm.put("nexusId", m.nexusId);
            mm.put("sourceArchive", m.sourceArchive);
            mm.put("category", m.category.name());
            mm.put("notes", m.notes);
            mm.put("installedAtMs", m.installedAtMs);
            mm.put("fomodInstalled", m.fomodInstalled);
            mm.put("totalBytes", m.totalBytes);
            mm.put("hasAssets", m.hasAssets);
            mm.put("hasWindowsExe", m.hasWindowsExe);
            mm.put("hasCustomAnimations", m.hasCustomAnimations);
            mm.put("hasFnisList", m.hasFnisList);
            mm.put("isBodySlideSourceOnly", m.isBodySlideSourceOnly);
            mm.put("hasSkyUiWithoutSkse", m.hasSkyUiWithoutSkse);
            mm.put("pluginFiles", new ArrayList<Object>(m.pluginFiles));
            mm.put("bsaFiles", new ArrayList<Object>(m.bsaFiles));
            mm.put("skseDlls", new ArrayList<Object>(m.skseDlls));
            mm.put("nonAsciiPaths", new ArrayList<Object>(m.nonAsciiPaths));
            mm.put("invalidPlugins", new ArrayList<Object>(m.invalidPlugins));
            List<Object> filesArr = new ArrayList<>(m.files.size());
            for (StagedFile sf : m.files) {
                Map<String, Object> fm = new LinkedHashMap<>();
                fm.put("p", sf.relPath);
                fm.put("s", sf.size);
                fm.put("t", sf.mtime);
                filesArr.add(fm);
            }
            mm.put("files", filesArr);
            modsList.add(mm);
        }
        root.put("mods", modsList);
        return MiniJson.stringify(root);
    }

    @SuppressWarnings("unchecked")
    private static void loadCatalogJson(File file, VortexState state) {
        try {
            String txt = new String(Se64ConfigStore.readBounded(file, 32 * 1024 * 1024), StandardCharsets.UTF_8);
            Map<String, Object> root = (Map<String, Object>) MiniJson.parse(txt);
            List<Object> modsList = asList(root.get("mods"));
            for (Object o : modsList) {
                Map<String, Object> mm = asMap(o);
                if (mm == null) continue;
                ManagedMod m = new ManagedMod();
                m.id = asStr(mm.get("id"));
                if (m.id.isEmpty()) continue;
                m.name = asStr(mm.get("name"));
                m.version = asStr(mm.get("version"));
                m.author = asStr(mm.get("author"));
                m.nexusId = asStr(mm.get("nexusId"));
                m.sourceArchive = asStr(mm.get("sourceArchive"));
                m.category = ModCategory.fromName(asStr(mm.get("category")));
                m.notes = asStr(mm.get("notes"));
                m.installedAtMs = asLong(mm.get("installedAtMs"));
                m.fomodInstalled = asBool(mm.get("fomodInstalled"));
                m.totalBytes = asLong(mm.get("totalBytes"));
                m.hasAssets = asBool(mm.get("hasAssets"));
                m.hasWindowsExe = asBool(mm.get("hasWindowsExe"));
                m.hasCustomAnimations = asBool(mm.get("hasCustomAnimations"));
                m.hasFnisList = asBool(mm.get("hasFnisList"));
                m.isBodySlideSourceOnly = asBool(mm.get("isBodySlideSourceOnly"));
                m.hasSkyUiWithoutSkse = asBool(mm.get("hasSkyUiWithoutSkse"));
                copyStrList(mm.get("pluginFiles"), m.pluginFiles);
                copyStrList(mm.get("bsaFiles"), m.bsaFiles);
                copyStrList(mm.get("skseDlls"), m.skseDlls);
                copyStrList(mm.get("nonAsciiPaths"), m.nonAsciiPaths);
                copyStrList(mm.get("invalidPlugins"), m.invalidPlugins);
                for (Object fo : asList(mm.get("files"))) {
                    Map<String, Object> fm = asMap(fo);
                    if (fm == null) continue;
                    StagedFile sf = new StagedFile();
                    sf.relPath = asStr(fm.get("p"));
                    sf.size = asLong(fm.get("s"));
                    sf.mtime = asLong(fm.get("t"));
                    if (!sf.relPath.isEmpty()) m.files.add(sf);
                }
                state.modsById.put(m.id, m);
            }
        } catch (Exception ignore) {}
    }

    private static String serializeManifestJson(VortexState state) {
        Map<String, Object> root = new LinkedHashMap<>();
        List<Object> arr = new ArrayList<>(state.manifest.size());
        for (DeployedFileRecord r : state.manifest.values()) {
            Map<String, Object> rm = new LinkedHashMap<>();
            rm.put("m", r.modId);
            rm.put("p", r.relPath);
            rm.put("s", r.size);
            rm.put("t", r.mtime);
            arr.add(rm);
        }
        root.put("deployed", arr);
        return MiniJson.stringify(root);
    }

    @SuppressWarnings("unchecked")
    private static void loadManifestJson(File file, VortexState state) {
        try {
            String txt = new String(Se64ConfigStore.readBounded(file, 32 * 1024 * 1024), StandardCharsets.UTF_8);
            Map<String, Object> root = (Map<String, Object>) MiniJson.parse(txt);
            for (Object o : asList(root.get("deployed"))) {
                Map<String, Object> rm = asMap(o);
                if (rm == null) continue;
                DeployedFileRecord r = new DeployedFileRecord();
                r.modId = asStr(rm.get("m"));
                r.relPath = asStr(rm.get("p"));
                r.size = asLong(rm.get("s"));
                r.mtime = asLong(rm.get("t"));
                if (!r.relPath.isEmpty()) {
                    state.manifest.put(r.relPath.toLowerCase(Locale.ROOT), r);
                }
            }
        } catch (Exception ignore) {}
    }

    private static String serializeProfilesJson(VortexState state) {
        Map<String, Object> root = new LinkedHashMap<>();
        root.put("activeProfileId", state.activeProfileId);
        List<Object> list = new ArrayList<>();
        for (ModProfile p : state.profiles) {
            Map<String, Object> pm = new LinkedHashMap<>();
            pm.put("id", p.id);
            pm.put("name", p.name);
            pm.put("needsDeploy", p.needsDeploy);
            pm.put("enabledModIds", new ArrayList<Object>(p.enabledModIds));
            pm.put("modRules", serializeRules(p.modRules));
            pm.put("pluginRules", serializeRules(p.pluginRules));
            List<Object> pOrd = new ArrayList<>();
            for (PluginPref pp : p.pluginOrder) {
                Map<String, Object> xm = new LinkedHashMap<>();
                xm.put("f", pp.filename);
                xm.put("e", pp.enabled);
                xm.put("g", pp.group.name());
                pOrd.add(xm);
            }
            pm.put("pluginOrder", pOrd);
            list.add(pm);
        }
        root.put("profiles", list);
        return MiniJson.stringify(root);
    }

    private static List<Object> serializeRules(List<OrderRule> rules) {
        List<Object> list = new ArrayList<>(rules.size());
        for (OrderRule r : rules) {
            Map<String, Object> rm = new LinkedHashMap<>();
            rm.put("b", r.beforeId);
            rm.put("a", r.afterId);
            list.add(rm);
        }
        return list;
    }

    @SuppressWarnings("unchecked")
    private static void loadProfilesJson(File file, VortexState state) {
        try {
            String txt = new String(Se64ConfigStore.readBounded(file, 8 * 1024 * 1024), StandardCharsets.UTF_8);
            Map<String, Object> root = (Map<String, Object>) MiniJson.parse(txt);
            String activeId = asStr(root.get("activeProfileId"));
            if (!activeId.isEmpty()) state.activeProfileId = activeId;
            for (Object o : asList(root.get("profiles"))) {
                Map<String, Object> pm = asMap(o);
                if (pm == null) continue;
                ModProfile p = new ModProfile();
                p.id = asStr(pm.get("id"));
                if (p.id.isEmpty()) continue;
                p.name = asStr(pm.get("name"));
                if (p.name.isEmpty()) p.name = p.id;
                p.needsDeploy = asBool(pm.get("needsDeploy"));
                copyStrList(pm.get("enabledModIds"), p.enabledModIds);
                readRulesList(pm.get("modRules"), p.modRules);
                readRulesList(pm.get("pluginRules"), p.pluginRules);
                for (Object po : asList(pm.get("pluginOrder"))) {
                    Map<String, Object> xm = asMap(po);
                    if (xm == null) continue;
                    PluginPref pp = new PluginPref();
                    pp.filename = asStr(xm.get("f"));
                    pp.enabled = asBool(xm.get("e"));
                    pp.group = PluginGroup.fromName(asStr(xm.get("g")));
                    if (!pp.filename.isEmpty()) p.pluginOrder.add(pp);
                }
                state.profiles.add(p);
            }
        } catch (Exception ignore) {}
    }

    private static void readRulesList(Object raw, List<OrderRule> out) {
        for (Object o : asList(raw)) {
            Map<String, Object> rm = asMap(o);
            if (rm == null) continue;
            String b = asStr(rm.get("b"));
            String a = asStr(rm.get("a"));
            if (!b.isEmpty() && !a.isEmpty()) out.add(new OrderRule(b, a));
        }
    }

    @SuppressWarnings("unchecked")
    private static Map<String, Object> asMap(Object o) {
        return (o instanceof Map) ? (Map<String, Object>) o : null;
    }

    @SuppressWarnings("unchecked")
    private static List<Object> asList(Object o) {
        return (o instanceof List) ? (List<Object>) o : Collections.emptyList();
    }

    private static String asStr(Object o) {
        return o == null ? "" : String.valueOf(o);
    }

    private static long asLong(Object o) {
        if (o instanceof Number) return ((Number) o).longValue();
        try { return o == null ? 0L : Long.parseLong(String.valueOf(o)); } catch (Exception e) { return 0L; }
    }

    private static boolean asBool(Object o) {
        return Boolean.TRUE.equals(o);
    }

    private static void copyStrList(Object raw, List<String> out) {
        for (Object o : asList(raw)) {
            if (o != null) out.add(String.valueOf(o));
        }
    }

    /** Compact zero-dependency JSON parser/serializer. */
    static final class MiniJson {
        private final String s;
        private int pos;

        private MiniJson(String s) {
            this.s = s == null ? "" : s;
        }

        static Object parse(String txt) {
            MiniJson p = new MiniJson(txt);
            p.skipWs();
            return p.readVal();
        }

        static String stringify(Object v) {
            StringBuilder sb = new StringBuilder();
            writeVal(sb, v, 0);
            sb.append('\n');
            return sb.toString();
        }

        private Object readVal() {
            skipWs();
            if (pos >= s.length()) return null;
            char c = s.charAt(pos);
            if (c == '{') return readObj();
            if (c == '[') return readArr();
            if (c == '"') return readStr();
            if (c == 't' && s.startsWith("true", pos)) { pos += 4; return Boolean.TRUE; }
            if (c == 'f' && s.startsWith("false", pos)) { pos += 5; return Boolean.FALSE; }
            if (c == 'n' && s.startsWith("null", pos)) { pos += 4; return null; }
            return readNum();
        }

        private Map<String, Object> readObj() {
            pos++;
            Map<String, Object> map = new LinkedHashMap<>();
            skipWs();
            if (pos < s.length() && s.charAt(pos) == '}') { pos++; return map; }
            while (pos < s.length()) {
                skipWs();
                String k = readStr();
                skipWs();
                if (pos < s.length() && s.charAt(pos) == ':') pos++;
                Object val = readVal();
                map.put(k, val);
                skipWs();
                if (pos < s.length() && s.charAt(pos) == ',') { pos++; continue; }
                if (pos < s.length() && s.charAt(pos) == '}') { pos++; break; }
                break;
            }
            return map;
        }

        private List<Object> readArr() {
            pos++;
            List<Object> list = new ArrayList<>();
            skipWs();
            if (pos < s.length() && s.charAt(pos) == ']') { pos++; return list; }
            while (pos < s.length()) {
                list.add(readVal());
                skipWs();
                if (pos < s.length() && s.charAt(pos) == ',') { pos++; continue; }
                if (pos < s.length() && s.charAt(pos) == ']') { pos++; break; }
                break;
            }
            return list;
        }

        private String readStr() {
            if (pos < s.length() && s.charAt(pos) == '"') pos++;
            StringBuilder sb = new StringBuilder();
            while (pos < s.length()) {
                char c = s.charAt(pos++);
                if (c == '"') return sb.toString();
                if (c == '\\' && pos < s.length()) {
                    char e = s.charAt(pos++);
                    if (e == 'n') sb.append('\n');
                    else if (e == 'r') sb.append('\r');
                    else if (e == 't') sb.append('\t');
                    else if (e == 'b') sb.append('\b');
                    else if (e == 'f') sb.append('\f');
                    else if (e == 'u' && pos + 4 <= s.length()) {
                        sb.append((char) Integer.parseInt(s.substring(pos, pos + 4), 16));
                        pos += 4;
                    } else {
                        sb.append(e);
                    }
                } else {
                    sb.append(c);
                }
            }
            return sb.toString();
        }

        private Number readNum() {
            int start = pos;
            while (pos < s.length()) {
                char c = s.charAt(pos);
                if ((c >= '0' && c <= '9') || c == '-' || c == '+' || c == '.' || c == 'e' || c == 'E') {
                    pos++;
                } else {
                    break;
                }
            }
            String num = s.substring(start, pos);
            if (num.isEmpty()) return 0L;
            if (num.indexOf('.') >= 0 || num.indexOf('e') >= 0 || num.indexOf('E') >= 0) {
                return Double.valueOf(num);
            }
            return Long.valueOf(num);
        }

        private void skipWs() {
            while (pos < s.length()) {
                char c = s.charAt(pos);
                if (c == ' ' || c == '\n' || c == '\r' || c == '\t') pos++;
                else break;
            }
        }

        @SuppressWarnings("unchecked")
        private static void writeVal(StringBuilder sb, Object v, int indent) {
            if (v == null) {
                sb.append("null");
            } else if (v instanceof Boolean || v instanceof Number) {
                sb.append(v.toString());
            } else if (v instanceof Map) {
                Map<String, Object> map = (Map<String, Object>) v;
                if (map.isEmpty()) { sb.append("{}"); return; }
                sb.append("{\n");
                int i = 0;
                for (Map.Entry<String, Object> kv : map.entrySet()) {
                    if (i++ > 0) sb.append(",\n");
                    indent(sb, indent + 2);
                    writeStr(sb, kv.getKey());
                    sb.append(": ");
                    writeVal(sb, kv.getValue(), indent + 2);
                }
                sb.append('\n');
                indent(sb, indent);
                sb.append('}');
            } else if (v instanceof List) {
                List<Object> list = (List<Object>) v;
                if (list.isEmpty()) { sb.append("[]"); return; }
                sb.append("[\n");
                for (int i = 0; i < list.size(); i++) {
                    if (i > 0) sb.append(",\n");
                    indent(sb, indent + 2);
                    writeVal(sb, list.get(i), indent + 2);
                }
                sb.append('\n');
                indent(sb, indent);
                sb.append(']');
            } else {
                writeStr(sb, String.valueOf(v));
            }
        }

        private static void indent(StringBuilder sb, int n) {
            for (int i = 0; i < n; i++) sb.append(' ');
        }

        private static void writeStr(StringBuilder sb, String str) {
            sb.append('"');
            for (int i = 0; i < str.length(); i++) {
                char c = str.charAt(i);
                if (c == '"') sb.append("\\\"");
                else if (c == '\\') sb.append("\\\\");
                else if (c == '\n') sb.append("\\n");
                else if (c == '\r') sb.append("\\r");
                else if (c == '\t') sb.append("\\t");
                else if (c < 0x20) sb.append(String.format(Locale.US, "\\u%04x", (int) c));
                else sb.append(c);
            }
            sb.append('"');
        }
    }
}

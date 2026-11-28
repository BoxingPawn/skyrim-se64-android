package com.plum.se64;

import java.io.ByteArrayInputStream;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.Comparator;
import java.util.Enumeration;
import java.util.LinkedHashMap;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;

/**
 * Pure-Java pre-flight modpack auditor & compatibility advisor (zero {@code android.*} imports).
 * Scans {@code .zip}, {@code .7z}, and {@code .rar} headers without full extraction so a 13+ GiB
 * Nexus modpack can be classified in seconds before selective or batch import.
 */
public final class Se64ModpackAudit {
    private static final long MAX_QUICK_PLUGIN_PEEK_BYTES = 32L * 1024 * 1024;

    private Se64ModpackAudit() {}

    public enum Verdict {
        READY("Direkt SE64-bereit"),
        READY_WITH_NOTE("SE64-bereit (mit Hinweis)"),
        MISSING_MASTER("Fehlender Master (z.B. USSEP)"),
        CONFLICT_OR_DUPLICATE("Duplikat / Konflikt"),
        RAR_COMPRESSED("Komprimiertes RAR (entpacken)"),
        INCOMPATIBLE_SKSE_OR_TOOL("SKSE64-DLL / PC-Tool / BodySlide-Quelle");

        public final String labelDe;

        Verdict(String labelDe) {
            this.labelDe = labelDe;
        }
    }

    public static final class AuditItem {
        public String filename = "";
        public File localFile;
        public long archiveBytes;
        public String format = "ZIP";
        public Se64VortexCatalog.NexusMeta meta = new Se64VortexCatalog.NexusMeta();
        public Verdict verdict = Verdict.READY;
        public boolean recommendedChecked = true;
        public boolean hasFomod;
        public boolean hasBain;
        public int entryCount;
        public int hkxCount;
        public int pexCount;
        public int nonAsciiCount;
        public final List<String> plugins = new ArrayList<>();
        public final List<String> bsaFiles = new ArrayList<>();
        public final List<String> skseDlls = new ArrayList<>();
        public final List<String> exes = new ArrayList<>();
        public final List<String> requiredMasters = new ArrayList<>();
        public final List<String> missingMasters = new ArrayList<>();
        public String reasonDe = "";
    }

    public static final class AuditReport {
        public final List<AuditItem> items = new ArrayList<>();
        public long totalArchiveBytes;
        public int readyCount;
        public int noteCount;
        public int missingMasterCount;
        public int duplicateOrConflictCount;
        public int rarCount;
        public int skseOrToolCount;
    }

    /** Audits all .zip / .7z / .rar archives in a local folder (HOST JDK or local storage). */
    public static AuditReport auditDirectory(File dir, File optionalRunDir) throws IOException {
        List<ArchiveInput> inputs = new ArrayList<>();
        if (dir != null && dir.isDirectory()) {
            File[] files = dir.listFiles();
            if (files != null) {
                Arrays.sort(files, new Comparator<File>() {
                    @Override public int compare(File a, File b) {
                        return a.getName().compareToIgnoreCase(b.getName());
                    }
                });
                for (final File f : files) {
                    if (!f.isFile()) continue;
                    String low = f.getName().toLowerCase(Locale.ROOT);
                    if (!(low.endsWith(".zip") || low.endsWith(".7z") || low.endsWith(".rar"))) continue;
                    inputs.add(new ArchiveInput(f.getName(), f.length(), f, new ByteSourceOpener() {
                        @Override public Se64SevenZipExtractor.ByteSource open() throws IOException {
                            return new Se64SevenZipExtractor.FileByteSource(f);
                        }
                    }));
                }
            }
        }
        return auditArchiveInputs(inputs, optionalRunDir);
    }

    public interface ByteSourceOpener {
        Se64SevenZipExtractor.ByteSource open() throws IOException;
    }

    public static final class ArchiveInput {
        public final String filename;
        public final long size;
        public final File localFileOrNull;
        public final ByteSourceOpener openerOrNull;

        public ArchiveInput(String filename, long size, File localFileOrNull, ByteSourceOpener openerOrNull) {
            this.filename = filename;
            this.size = size;
            this.localFileOrNull = localFileOrNull;
            this.openerOrNull = openerOrNull;
        }
    }

    public static AuditReport auditArchiveInputs(List<ArchiveInput> inputs, File optionalRunDir) {
        AuditReport report = new AuditReport();
        if (inputs == null) return report;

        Set<String> availableMasters = new LinkedHashSet<>();
        Collections.addAll(availableMasters,
                "skyrim.esm", "update.esm", "dawnguard.esm", "hearthfires.esm", "dragonborn.esm",
                "ccbgssse001-fish.esm", "ccqdrsse001-survivalmode.esl",
                "ccbgssse037-curios.esl", "ccbgssse025-advdsgs.esm", "_resourcepack.esl");
        if (optionalRunDir != null) {
            availableMasters.addAll(Se64ModManager.readSkyrimCcc(optionalRunDir));
            addPluginsInDirLower(new File(new File(optionalRunDir, "Game"), "Data"), availableMasters);
            addPluginsInDirLower(new File(optionalRunDir, "Mods"), availableMasters);
        }

        /* First pass: inspect headers + cheap plugin TES4 masters across every archive. */
        List<RawInspected> rawList = new ArrayList<>();
        Set<String> nonDupBaseKeys = new LinkedHashSet<>();
        Set<String> nonDupNexusIds = new LinkedHashSet<>();
        for (ArchiveInput ai : inputs) {
            RawInspected ri = inspectSingleInput(ai);
            rawList.add(ri);
            report.totalArchiveBytes += ai.size;
            if (!ri.item.meta.hasDuplicateCopyTag) {
                nonDupBaseKeys.add(stripCopyTagKey(ri.item.filename));
                if (!ri.item.meta.nexusId.isEmpty()) nonDupNexusIds.add(ri.item.meta.nexusId);
            }
        }

        /* Identify superseded duplicates/conflicts BEFORE collecting batch-provided masters. */
        Map<String, List<AuditItem>> byNexusId = new LinkedHashMap<>();
        boolean hasAiOverhaul = false;
        boolean hasNewCrashLogger59818 = false;
        for (RawInspected ri : rawList) {
            AuditItem it = ri.item;
            ri.isDuplicateCopyInBatch = it.meta.hasDuplicateCopyTag
                    && (nonDupBaseKeys.contains(stripCopyTagKey(it.filename))
                        || (!it.meta.nexusId.isEmpty() && nonDupNexusIds.contains(it.meta.nexusId)));
            if (!it.meta.nexusId.isEmpty() && !ri.isDuplicateCopyInBatch) {
                List<AuditItem> list = byNexusId.get(it.meta.nexusId);
                if (list == null) {
                    list = new ArrayList<>();
                    byNexusId.put(it.meta.nexusId, list);
                }
                list.add(it);
            }
            String fnLow = it.filename.toLowerCase(Locale.ROOT);
            if ("21654".equals(it.meta.nexusId) || fnLow.startsWith("ai overhaul")) {
                hasAiOverhaul = true;
            }
            if ("59818".equals(it.meta.nexusId) || fnLow.contains("crashlogger 59818")) {
                hasNewCrashLogger59818 = true;
            }
        }

        /* Largest item per Nexus ID stays primary (e.g. KS Hairdos SSE > KS Hairdos Female). */
        Set<AuditItem> supersededDuplicates = Collections.newSetFromMap(
                new java.util.IdentityHashMap<AuditItem, Boolean>());
        for (Map.Entry<String, List<AuditItem>> kv : byNexusId.entrySet()) {
            if (kv.getValue().size() <= 1) continue;
            AuditItem keep = kv.getValue().get(0);
            for (AuditItem cand : kv.getValue()) {
                if (cand.archiveBytes > keep.archiveBytes) keep = cand;
            }
            for (AuditItem cand : kv.getValue()) {
                if (cand != keep) supersededDuplicates.add(cand);
            }
        }

        Set<String> batchProvidedPlugins = new LinkedHashSet<>();
        for (RawInspected ri : rawList) {
            AuditItem it = ri.item;
            String fnLow = it.filename.toLowerCase(Locale.ROOT);
            boolean oldCrashLoggerDup = hasNewCrashLogger59818 && "59596".equals(it.meta.nexusId);
            boolean icConflict = hasAiOverhaul && (fnLow.contains("immersive citizens") || "173".equals(it.meta.nexusId));
            boolean canProvideMasters = ri.inspectError.isEmpty()
                    && !ri.rar5 && !ri.compressedRar
                    && !ri.isDuplicateCopyInBatch
                    && !supersededDuplicates.contains(it)
                    && !oldCrashLoggerDup
                    && !icConflict
                    && (it.skseDlls.isEmpty() || allSkseDllsNativelySupported(it.skseDlls))
                    && (it.exes.isEmpty() || ri.isFnisTool || ri.isBodySlideApp)
                    && !ri.isBodySlideOnly
                    && ri.skseCompanionReason.isEmpty();
            if (canProvideMasters) {
                for (String pl : it.plugins) {
                    batchProvidedPlugins.add(new File(pl).getName().toLowerCase(Locale.ROOT));
                }
            }
        }
        availableMasters.addAll(batchProvidedPlugins);

        /* Second pass: assign clear verdict & German explanation to each archive. */
        for (RawInspected ri : rawList) {
            classifyItem(ri, availableMasters, supersededDuplicates.contains(ri.item),
                    hasAiOverhaul, hasNewCrashLogger59818);
            report.items.add(ri.item);
            switch (ri.item.verdict) {
                case READY: report.readyCount++; break;
                case READY_WITH_NOTE: report.noteCount++; break;
                case MISSING_MASTER: report.missingMasterCount++; break;
                case CONFLICT_OR_DUPLICATE: report.duplicateOrConflictCount++; break;
                case RAR_COMPRESSED: report.rarCount++; break;
                case INCOMPATIBLE_SKSE_OR_TOOL: report.skseOrToolCount++; break;
            }
        }
        return report;
    }

    private static String stripCopyTagKey(String filename) {
        if (filename == null) return "";
        String s = filename.trim();
        int dot = s.lastIndexOf('.');
        if (dot > 0) s = s.substring(0, dot);
        int lp = s.lastIndexOf('(');
        if (lp >= 0 && s.endsWith(")")) {
            String inner = s.substring(lp + 1, s.length() - 1).trim();
            if (!inner.isEmpty() && inner.length() <= 2) {
                boolean digits = true;
                for (int i = 0; i < inner.length(); i++) {
                    if (!Character.isDigit(inner.charAt(i))) { digits = false; break; }
                }
                if (digits) s = s.substring(0, lp).trim();
            }
        }
        return s.toLowerCase(Locale.ROOT);
    }

    private static final class RawInspected {
        final AuditItem item = new AuditItem();
        boolean compressedRar;
        boolean rar5;
        boolean isDuplicateCopyInBatch;
        boolean isBodySlideOnly;
        boolean isBodySlideApp;
        boolean isFnisTool;
        boolean hasFnisDefs;
        boolean hasOarOrDar;
        boolean hasMpfIni;
        boolean hasImGuiIcons;
        String skseCompanionReason = "";
        final Map<String, List<String>> corePluginMasters = new LinkedHashMap<>();
        String inspectError = "";
    }

    private static RawInspected inspectSingleInput(ArchiveInput ai) {
        RawInspected ri = new RawInspected();
        AuditItem it = ri.item;
        it.filename = ai.filename;
        it.localFile = ai.localFileOrNull;
        it.archiveBytes = ai.size;
        it.meta = Se64VortexCatalog.parseNexusArchiveName(ai.filename);
        String low = ai.filename.toLowerCase(Locale.ROOT);
        List<String> entries = new ArrayList<>();

        try {
            if (low.endsWith(".zip") && ai.localFileOrNull != null) {
                it.format = "ZIP";
                try {
                    try (ZipFile zf = new ZipFile(ai.localFileOrNull)) {
                        Enumeration<? extends ZipEntry> en = zf.entries();
                        while (en.hasMoreElements()) {
                            ZipEntry ze = en.nextElement();
                            if (ze.isDirectory()) continue;
                            entries.add(ze.getName());
                            if (ze.getName().toLowerCase(Locale.ROOT).endsWith(".esp")
                                    || ze.getName().toLowerCase(Locale.ROOT).endsWith(".esm")
                                    || ze.getName().toLowerCase(Locale.ROOT).endsWith(".esl")) {
                                if (ze.getSize() <= 8L * 1024 * 1024) {
                                    try (InputStream zin = zf.getInputStream(ze)) {
                                        peekTes4MastersFromStream(ze.getName(), zin, ri.corePluginMasters);
                                    }
                                }
                            }
                        }
                    }
                } catch (IOException zipErr) {
                    entries.clear();
                    ri.corePluginMasters.clear();
                    try (Se64SevenZipExtractor.ByteSource src = ai.openerOrNull != null
                            ? ai.openerOrNull.open()
                            : new Se64SevenZipExtractor.FileByteSource(ai.localFileOrNull)) {
                        inspectZipFromByteSource(src, entries, ri.corePluginMasters);
                    }
                }
            } else if (low.endsWith(".zip") && ai.openerOrNull != null) {
                it.format = "ZIP";
                try (Se64SevenZipExtractor.ByteSource src = ai.openerOrNull.open()) {
                    inspectZipFromByteSource(src, entries, ri.corePluginMasters);
                }
            } else if (low.endsWith(".7z") && ai.openerOrNull != null) {
                it.format = "7Z";
                try (Se64SevenZipExtractor.ByteSource src = ai.openerOrNull.open()) {
                    Se64SevenZipExtractor.ArchiveIndex idx = Se64SevenZipExtractor.inspectArchive(src);
                    boolean hasFomodEntry = false;
                    List<Se64SevenZipExtractor.EntryInfo> pluginCands = new ArrayList<>();
                    for (Se64SevenZipExtractor.EntryInfo e : idx.entries) {
                        if (e.isDir) continue;
                        entries.add(e.path);
                        String el = e.path.replace('\\', '/').toLowerCase(Locale.ROOT);
                        if (el.endsWith("fomod/moduleconfig.xml")) hasFomodEntry = true;
                        if (Se64ModManager.isPluginFilename(el) && e.size > 0 && e.size <= 8L * 1024 * 1024
                                && idx.folderUnpackSize(e.folderIndex) <= MAX_QUICK_PLUGIN_PEEK_BYTES
                                && e.offsetInFolder + e.size <= MAX_QUICK_PLUGIN_PEEK_BYTES) {
                            pluginCands.add(e);
                        }
                    }
                    if (!pluginCands.isEmpty()) {
                        List<Se64SevenZipExtractor.EntryInfo> toPeek = pluginCands;
                        if (hasFomodEntry && pluginCands.size() > 20) {
                            List<Se64SevenZipExtractor.EntryInfo> sub = new ArrayList<>();
                            for (Se64SevenZipExtractor.EntryInfo e : pluginCands) {
                                if (!e.path.toLowerCase(Locale.ROOT).contains("patch")) {
                                    sub.add(e);
                                    if (sub.size() >= 16) break;
                                }
                            }
                            toPeek = sub.isEmpty() ? pluginCands.subList(0, 16) : sub;
                        }
                        try {
                            Map<String, byte[]> plugMap = Se64SevenZipExtractor.readMultipleEntries(
                                    src, idx, toPeek, 8 * 1024 * 1024);
                            for (Map.Entry<String, byte[]> kv : plugMap.entrySet()) {
                                peekTes4MastersFromStream(kv.getKey(),
                                        new ByteArrayInputStream(kv.getValue()), ri.corePluginMasters);
                            }
                        } catch (Exception ignore) {}
                    }
                }
            } else if (low.endsWith(".rar") && ai.openerOrNull != null) {
                it.format = "RAR";
                try (Se64SevenZipExtractor.ByteSource src = ai.openerOrNull.open()) {
                    Se64SevenZipExtractor.RarInspection rar = Se64SevenZipExtractor.inspectRar4(src);
                    if (rar.isRar4 || rar.isRar5) {
                        entries.addAll(rar.entries);
                        ri.rar5 = rar.isRar5 && !rar.allSupportedLz29;
                        ri.compressedRar = !rar.allSupportedLz29;
                        if (rar.allSupportedLz29) {
                            boolean hasFomodEntry = false;
                            int rarPluginCount = 0;
                            for (String ep : rar.entries) {
                                String el = ep.replace('\\', '/').toLowerCase(Locale.ROOT);
                                if (el.endsWith("fomod/moduleconfig.xml")) hasFomodEntry = true;
                                if (Se64ModManager.isPluginFilename(el)) rarPluginCount++;
                            }
                            /* Skip decoding 300+ optional FOMOD patch ESPs during pre-flight scan. */
                            if (!(hasFomodEntry && rarPluginCount > 20)) {
                                for (int ei = 0; ei < rar.entries.size(); ei++) {
                                    String ep = rar.entries.get(ei);
                                    String el = ep.toLowerCase(Locale.ROOT);
                                    if (Se64ModManager.isPluginFilename(el)
                                            && rar.unpackedSizes.get(ei) <= 8L * 1024 * 1024) {
                                        try {
                                            byte[] bytes = Se64SevenZipExtractor.readRar4EntryBytes(
                                                    src, rar, ei, 8 * 1024 * 1024);
                                            peekTes4MastersFromStream(ep, new ByteArrayInputStream(bytes),
                                                    ri.corePluginMasters);
                                        } catch (Exception ignore) {}
                                    }
                                }
                            }
                        }
                    } else {
                        ri.compressedRar = true;
                    }
                }
            }
        } catch (Exception e) {
            ri.inspectError = e.getMessage() == null ? e.getClass().getSimpleName() : e.getMessage();
        }

        analyzeEntryList(it, entries, ri);
        return ri;
    }

    private static void analyzeEntryList(AuditItem it, List<String> entries, RawInspected ri) {
        Set<String> seenPlugins = new LinkedHashSet<>();
        boolean hasGameContent = false;
        boolean hasCalienteTools = false;
        boolean hasRealSkyrimAssets = false;
        boolean hasMpfIni = false;
        boolean hasImGuiIcons = false;
        for (String raw : entries) {
            it.entryCount++;
            String p = raw.replace('\\', '/');
            for (int i = 0; i < p.length(); i++) {
                char c = p.charAt(i);
                if (c < 32 || c > 126) { it.nonAsciiCount++; break; }
            }
            String low = p.toLowerCase(Locale.ROOT);
            if (low.endsWith("fomod/moduleconfig.xml")) it.hasFomod = true;
            if (low.endsWith(".dll")) it.skseDlls.add(p);
            else if (low.endsWith(".exe")) it.exes.add(p);
            else if (low.endsWith(".pex")) { it.pexCount++; hasRealSkyrimAssets = true; }
            else if (low.endsWith(".hkx")) {
                it.hkxCount++;
                hasRealSkyrimAssets = true;
                if (low.contains("fnis_") && low.endsWith("_behavior.hkx")) ri.hasFnisDefs = true;
            }
            else if (low.contains("fnis_") && low.endsWith("_list.txt")) { ri.hasFnisDefs = true; hasRealSkyrimAssets = true; }
            else if (low.endsWith(".bsa")) { it.bsaFiles.add(new File(p).getName()); hasRealSkyrimAssets = true; }
            if (low.contains("openanimationreplacer/") || low.contains("dynamicanimationreplacer/")) {
                ri.hasOarOrDar = true;
            }

            String leaf = new File(p).getName();
            if (Se64ModManager.isPluginFilename(leaf) && !"skyrim.esm".equalsIgnoreCase(leaf)) {
                if (seenPlugins.add(leaf.toLowerCase(Locale.ROOT))) {
                    it.plugins.add(leaf);
                    hasRealSkyrimAssets = true;
                }
            }

            if (low.contains("calientetools/") || low.contains("bodyslide/")) {
                hasCalienteTools = true;
            } else {
                if (low.contains("modernphysiqueframework/")) {
                    hasMpfIni = true;
                    ri.hasMpfIni = true;
                }
                if (low.startsWith("interface/imguiicons/") || low.contains("/interface/imguiicons/")) {
                    hasImGuiIcons = true;
                }
                if (low.startsWith("meshes/") || low.contains("/meshes/")
                        || low.startsWith("textures/") || low.contains("/textures/")
                        || low.startsWith("sound/") || low.contains("/sound/")
                        || low.startsWith("music/") || low.contains("/music/")
                        || low.startsWith("scripts/") || low.contains("/scripts/")
                        || low.startsWith("shadersfx/") || low.contains("/shadersfx/")
                        || low.endsWith(".swf")) {
                    hasRealSkyrimAssets = true;
                }
                if (!low.startsWith("fomod/") && !low.contains("/fomod/")
                        && !low.endsWith(".txt") && !low.endsWith(".md") && !low.endsWith(".xml")
                        && !low.endsWith(".dll") && !low.endsWith(".exe") && !low.endsWith("meta.ini")) {
                    hasGameContent = true;
                }
            }
        }
        if (!entries.isEmpty()) {
            it.hasBain = !it.hasFomod && Se64FomodParser.detectBainOptions(entries, it.meta.displayName) != null;
            /* Ignore packs whose only game assets alongside CalienteTools are non-mesh source files,
               or pure CalienteTools SliderData/ShapeData/SliderSets (no meshes/esp). */
            boolean hasMeshOrEsp = !it.plugins.isEmpty() || !it.bsaFiles.isEmpty();
            if (!hasMeshOrEsp) {
                for (String raw : entries) {
                    String l = raw.replace('\\', '/').toLowerCase(Locale.ROOT);
                    if ((l.startsWith("meshes/") || l.contains("/meshes/"))
                            && !l.contains("calientetools/") && !l.contains("bodyslide/")) {
                        hasMeshOrEsp = true;
                        break;
                    }
                }
            }
            ri.isBodySlideOnly = hasCalienteTools && (!hasGameContent || !hasMeshOrEsp);
            if (!it.exes.isEmpty()) {
                boolean allFnisExe = true;
                boolean allBsExe = true;
                for (String ep : it.exes) {
                    String el = new File(ep).getName().toLowerCase(Locale.ROOT);
                    if (!el.contains("generatefnis") && !el.contains("hkxcmd")) {
                        allFnisExe = false;
                    }
                    if (!el.contains("bodyslide") && !el.contains("outfitstudio")) {
                        allBsExe = false;
                    }
                }
                ri.isFnisTool = allFnisExe && (it.meta.displayName.toLowerCase(Locale.ROOT).contains("fnis") || ri.hasFnisDefs);
                ri.isBodySlideApp = allBsExe;
            }
            if (hasImGuiIcons) {
                ri.hasImGuiIcons = true;
            }
        }
    }

    public static boolean isNativelySupportedSkseDll(String path) {
        if (path == null) return false;
        String low = new File(path.replace('\\', '/')).getName().toLowerCase(Locale.ROOT);
        return "consoleutilsse.dll".equals(low)
                || "papyrusutil.dll".equals(low)
                || "mfgfix.dll".equals(low)
                || "fuz ro d'oh.dll".equals(low)
                || "fuz ro doh.dll".equals(low)
                || "jcontainers64.dll".equals(low)
                || "mcmhelper.dll".equals(low)
                || "additemmenuse.dll".equals(low)
                || "po3_papyrusextender.dll".equals(low)
                || "po3_fec.dll".equals(low)
                || "po3_tweaks.dll".equals(low)
                || "insertattackdata.dll".equals(low)
                || "ultimatecombat.dll".equals(low)
                || "skee64.dll".equals(low)
                || "cbp.dll".equals(low)
                || "mudynamicnormalmap.dll".equals(low)
                || "dbvo.dll".equals(low)
                || "openanimationreplacer.dll".equals(low)
                || "pairedanimationimprovements.dll".equals(low)
                || "animationqueuefix.dll".equals(low)
                || "hdtsmp64.dll".equals(low)
                || "mpf.dll".equals(low)
                || "compassnavigationoverhaul.dll".equals(low)
                || "awww.dll".equals(low)
                || "enginefixes.dll".equals(low)
                || "sksemenuframework.dll".equals(low)
                || "prismaui.dll".equals(low)
                || "appcore.dll".equals(low)
                || "ultralight.dll".equals(low)
                || "ultralightcore.dll".equals(low)
                || "webcore.dll".equals(low)
                || "physiquewheel.dll".equals(low)
                || "prioritymod.dll".equals(low)
                || "mediakeysfix.dll".equals(low)
                || "alternateconversationcamera.dll".equals(low)
                || "crashlogger.dll".equals(low)
                || "msdia140.dll".equals(low);
    }

    private static boolean allSkseDllsNativelySupported(List<String> dlls) {
        if (dlls == null || dlls.isEmpty()) return false;
        for (String d : dlls) {
            if (!isNativelySupportedSkseDll(d)) return false;
        }
        return true;
    }

    private static boolean evaluateMasters(
            RawInspected ri,
            Set<String> availableMasters,
            String fnLow) {
        AuditItem it = ri.item;
        Set<String> allReq = new LinkedHashSet<>();
        boolean anyMissingOnAll = false;
        if (!ri.corePluginMasters.isEmpty()) {
            boolean allNeedMissing = true;
            for (Map.Entry<String, List<String>> kv : ri.corePluginMasters.entrySet()) {
                allReq.addAll(kv.getValue());
                boolean thisOk = true;
                for (String m : kv.getValue()) {
                    if (!availableMasters.contains(m.toLowerCase(Locale.ROOT))) {
                        it.missingMasters.add(m);
                        thisOk = false;
                    }
                }
                if (thisOk) allNeedMissing = false;
            }
            anyMissingOnAll = allNeedMissing;
        } else if ((fnLow.contains("cutting room floor") || fnLow.contains("alternate start")
                || fnLow.contains("open cities"))
                && !availableMasters.contains("unofficial skyrim special edition patch.esp")) {
            it.missingMasters.add("Unofficial Skyrim Special Edition Patch.esp");
            anyMissingOnAll = true;
        }
        it.requiredMasters.clear();
        it.requiredMasters.addAll(allReq);
        return anyMissingOnAll && !it.missingMasters.isEmpty();
    }

    private static void classifyItem(
            RawInspected ri,
            Set<String> availableMasters,
            boolean supersededByLargerDup,
            boolean hasAiOverhaulInBatch,
            boolean hasNewCrashLogger59818) {
        AuditItem it = ri.item;
        String fnLow = it.filename.toLowerCase(Locale.ROOT);

        if (!ri.inspectError.isEmpty()) {
            it.verdict = Verdict.INCOMPATIBLE_SKSE_OR_TOOL;
            it.recommendedChecked = false;
            it.reasonDe = "Archiv-Inspektion fehlgeschlagen: " + ri.inspectError;
            return;
        }
        if (ri.rar5 || ri.compressedRar) {
            it.verdict = Verdict.RAR_COMPRESSED;
            it.recommendedChecked = false;
            it.reasonDe = (ri.rar5 ? "RAR5" : "Komprimiertes RAR4")
                    + " (" + it.entryCount + " Dateien" + (it.hasFomod ? ", FOMOD" : "")
                    + ") \u2014 einmal entpacken und per '+ Ordner' oder als '.zip' importieren.";
            return;
        }
        if (ri.isDuplicateCopyInBatch) {
            it.verdict = Verdict.CONFLICT_OR_DUPLICATE;
            it.recommendedChecked = false;
            it.reasonDe = "Dateikopie '(1)' erkannt \u2014 Duplikat \u00FCberspringen.";
            return;
        }
        if (hasNewCrashLogger59818 && "59596".equals(it.meta.nexusId)) {
            it.verdict = Verdict.CONFLICT_OR_DUPLICATE;
            it.recommendedChecked = false;
            it.reasonDe = "Veralteter Crash Logger 1.0.0 \u2014 durch CrashLogger 1.27.0 (#59818) ersetzt; Duplikat \u00FCberspringen.";
            return;
        }
        if (!it.exes.isEmpty()) {
            if (ri.isFnisTool) {
                it.verdict = Verdict.READY_WITH_NOTE;
                it.recommendedChecked = true;
                it.reasonDe = "FNIS Behavior SE \u2014 Basis-Assets/Scripts importieren (Windows .exe wird ignoriert), danach im Mod-Tab 'FNIS' ausf\u00FChren!";
                return;
            }
            if (ri.isBodySlideApp) {
                it.verdict = Verdict.READY_WITH_NOTE;
                it.recommendedChecked = true;
                it.reasonDe = "BodySlide & Outfit Studio \u2014 Config & SSE-Referenzskelette importieren (Windows .exe wird ignoriert), danach im Mod-Tab 'BodySlide' ausf\u00FChren!";
                return;
            }
            it.verdict = Verdict.INCOMPATIBLE_SKSE_OR_TOOL;
            it.recommendedChecked = false;
            String exeName = new File(it.exes.get(0)).getName();
            String exeLow = exeName.toLowerCase(Locale.ROOT);
            if (exeLow.contains("bodyslide") || exeLow.contains("outfitstudio")) {
                it.reasonDe = "Windows-PC-Tool (" + exeName
                        + ") nicht n\u00F6tig \u2014 SE64 hat einen eingebauten In-App BodySlide-Builder im Mod-Tab!";
            } else {
                it.reasonDe = "Windows-PC-Tool (.exe: " + exeName
                        + ") l\u00E4uft nicht nativ auf Android.";
            }
            return;
        }
        if (fnLow.contains("address library")) {
            it.verdict = Verdict.READY_WITH_NOTE;
            it.recommendedChecked = true;
            it.reasonDe = "SE64-nativer Address-Library-v2-Loader f\u00FCr GOG 1.6.1179.0 aktiv (versionlib-1-6-1179-0.bin wird direkt genutzt).";
            return;
        }
        if (!it.skseDlls.isEmpty()) {
            String dllLeaf = new File(it.skseDlls.get(0)).getName();
            if (allSkseDllsNativelySupported(it.skseDlls)) {
                /* Still verify TES4 masters of any bundled plugins (e.g. AddItemMenuSE -> UIExtensions.esp). */
                if (evaluateMasters(ri, availableMasters, fnLow)) {
                    it.verdict = Verdict.MISSING_MASTER;
                    it.recommendedChecked = false;
                    it.reasonDe = "Fehlender Master: " + joinCommaLimit(it.missingMasters, 2)
                            + " (nicht im Modpack / Data/; SKSE64-Teil ist nativ integriert).";
                    return;
                }
                it.verdict = Verdict.READY_WITH_NOTE;
                it.recommendedChecked = true;
                it.reasonDe = "SKSE64-Plugin nativ in SE64 ARM64 integriert (" + dllLeaf
                        + " wird beim Deploy \u00FCbersprungen; im Mod-Tab 'SKSE64' ausf\u00FChren).";
                return;
            }
            it.verdict = Verdict.INCOMPATIBLE_SKSE_OR_TOOL;
            it.recommendedChecked = false;
            if (fnLow.contains("engine fixes")) {
                it.reasonDe = "Enth\u00E4lt Windows x86-64 DLL (" + dllLeaf
                        + "). SE64 besitzt bereits native ENGFIXES + CTDFIXES.";
            } else if ("mediakeysfix.dll".equalsIgnoreCase(dllLeaf)) {
                it.reasonDe = "Windows-Media-Keys-Hook (" + dllLeaf
                        + ") \u2014 nur f\u00FCr Windows-Tastaturtreiber, auf Android unn\u00F6tig.";
            } else if ("prioritymod.dll".equalsIgnoreCase(dllLeaf)) {
                it.reasonDe = "Windows-Prozesspriorit\u00E4t-DLL (" + dllLeaf
                        + ") \u2014 Windows SetPriorityClass wird auf Android vom Linux-Scheduler verwaltet.";
            } else if ("crashlogger.dll".equalsIgnoreCase(dllLeaf)) {
                it.reasonDe = "Windows-PDB-Crashlogger (" + dllLeaf
                        + ") \u2014 SE64 schreibt eigene native Crash-Logs + Tombstones.";
            } else if (!it.plugins.isEmpty()) {
                it.reasonDe = "Hybrid-Mod mit SKSE64-DLL (" + dllLeaf + ") + " + it.plugins.get(0)
                        + " \u2014 native Funktionen fehlen auf ARM64.";
            } else {
                it.reasonDe = "Reine SKSE64 Windows-x86-64-DLL (" + dllLeaf
                        + ") \u2014 unter SE64 ARM64 nicht lauff\u00E4hig.";
            }
            return;
        }
        if (ri.isBodySlideOnly) {
            it.verdict = Verdict.READY_WITH_NOTE;
            it.recommendedChecked = true;
            it.reasonDe = "BodySlide-Paket (CalienteTools) \u2014 nach Import im Mod-Tab 'BodySlide' ausf\u00FChren.";
            return;
        }
        if (!ri.skseCompanionReason.isEmpty()) {
            it.verdict = Verdict.INCOMPATIBLE_SKSE_OR_TOOL;
            it.recommendedChecked = false;
            it.reasonDe = ri.skseCompanionReason;
            return;
        }
        if (supersededByLargerDup) {
            it.verdict = Verdict.CONFLICT_OR_DUPLICATE;
            it.recommendedChecked = false;
            it.reasonDe = "Gleiche Nexus-ID #" + it.meta.nexusId + " wie ein gr\u00F6\u00DFeres Paket im Ordner \u2014 nur eines ausw\u00E4hlen.";
            return;
        }
        if (hasAiOverhaulInBatch && (fnLow.contains("immersive citizens") || "173".equals(it.meta.nexusId))) {
            it.verdict = Verdict.CONFLICT_OR_DUPLICATE;
            it.recommendedChecked = false;
            it.reasonDe = "Konflikt mit AI Overhaul (#21654) \u2014 beide \u00FCberschreiben Stadt-NPC-Pakete; nur eins nutzen.";
            return;
        }

        if (evaluateMasters(ri, availableMasters, fnLow)) {
            it.verdict = Verdict.MISSING_MASTER;
            it.recommendedChecked = false;
            it.reasonDe = "Fehlender Master: " + joinCommaLimit(it.missingMasters, 2)
                    + " (nicht im Modpack / Data/).";
            return;
        }

        /* Helpful SE64 notes on otherwise playable mods */
        List<String> notes = new ArrayList<>();
        if (containsIgnoreCase(it.plugins, "SkyUI_SE.esp")) {
            notes.add("SkyUI: SE64-SKSE64 nativ aktiv \u2014 im Mod-Tab 'SKSE64' ausf\u00FChren (.pex-Skripte).");
        }
        if (it.hkxCount > 0) {
            if (ri.hasFnisDefs) {
                notes.add(it.hkxCount + " Custom-.hkx Animationen \u2014 nach Import im Mod-Tab 'FNIS' ausf\u00FChren");
            } else if (ri.hasOarOrDar) {
                notes.add(it.hkxCount + " OAR/DAR-Animationen (SE64-OAR nativ aktiv)");
            } else {
                notes.add(it.hkxCount + " Custom-.hkx Animationen (Replacer / ggf. FNIS im Mod-Tab)");
            }
        }
        if (ri.hasMpfIni) {
            notes.add("Modern Physique Framework (MPF) nativ in SE64-SKSE64 aktiv");
        }
        if (ri.hasImGuiIcons) {
            notes.add("imGui Icons nativ im SE64 SKSE-Menu-Framework-Overlay aktiv");
        }
        if (it.nonAsciiCount > 0) {
            notes.add(it.nonAsciiCount + " Nicht-ASCII-Pfade werden beim Laden \u00FCbersprungen");
        }
        if (fnLow.contains("cbbe 3ba") || fnLow.contains("physiques of skyrim")) {
            notes.add("CBPC + FSMP/SMP-Physik nativ in SE64-SKSE64 aktiv (BodySlide optional)");
        }
        if (fnLow.contains("open cities")) {
            notes.add("Sp\u00E4t laden (vor Alternate Start); BSAs nicht entpacken");
        }
        if (!it.missingMasters.isEmpty()) {
            notes.add("Optionale FOMOD-Patches (" + joinCommaLimit(it.missingMasters, 2) + ") weglassen");
        }
        if (it.hasFomod) {
            notes.add("FOMOD-Optionen");
        }

        if (!notes.isEmpty()) {
            it.verdict = Verdict.READY_WITH_NOTE;
            it.recommendedChecked = true;
            it.reasonDe = String.join(" \u00B7 ", notes);
        } else {
            it.verdict = Verdict.READY;
            it.recommendedChecked = true;
            it.reasonDe = it.entryCount + " Dateien"
                    + (it.plugins.isEmpty() ? " (Assets/Replacer)" : (" \u00B7 " + it.plugins.get(0)));
        }
    }

    private static void inspectZipFromByteSource(
            Se64SevenZipExtractor.ByteSource src,
            List<String> entriesOut,
            Map<String, List<String>> pluginMastersOut) throws IOException {
        List<Se64SevenZipExtractor.ZipEntryRecord> recs = Se64SevenZipExtractor.inspectZipEntries(src);
        for (Se64SevenZipExtractor.ZipEntryRecord rec : recs) {
            if (rec.isDir) continue;
            entriesOut.add(rec.name);
            String low = rec.name.toLowerCase(Locale.ROOT);
            if (Se64ModManager.isPluginFilename(low) && rec.uncompSize > 0
                    && rec.uncompSize <= 8L * 1024 * 1024 && rec.compSize <= 8L * 1024 * 1024
                    && (rec.method == 0 || rec.method == 8 || rec.method == 14)) {
                try (InputStream zin = Se64SevenZipExtractor.openZipEntryStream(src, rec)) {
                    peekTes4MastersFromStream(rec.name, zin, pluginMastersOut);
                } catch (Exception ignore) {}
            }
        }
    }

    private static void peekTes4MastersFromStream(
            String path, InputStream in, Map<String, List<String>> out) throws IOException {
        byte[] h = new byte[24];
        int got = readMax(in, h, 24);
        if (got < 24 || h[0] != 'T' || h[1] != 'E' || h[2] != 'S' || h[3] != '4') return;
        long sz = (h[4] & 0xFFL) | ((h[5] & 0xFFL) << 8) | ((h[6] & 0xFFL) << 16) | ((h[7] & 0xFFL) << 24);
        long flags = (h[8] & 0xFFL) | ((h[9] & 0xFFL) << 8) | ((h[10] & 0xFFL) << 16) | ((h[11] & 0xFFL) << 24);
        if ((flags & 0x40000L) != 0 || sz > (1L << 20)) return;
        byte[] b = new byte[(int) sz];
        if (readMax(in, b, b.length) < b.length) return;

        List<String> masters = new ArrayList<>();
        int o = 0;
        long big = 0;
        while (o + 6 <= b.length) {
            long len = (b[o + 4] & 0xFFL) | ((b[o + 5] & 0xFFL) << 8);
            if (big != 0) { len = big; big = 0; }
            if (b[o] == 'X' && b[o + 1] == 'X' && b[o + 2] == 'X' && b[o + 3] == 'X'
                    && len == 4 && o + 10 <= b.length) {
                big = (b[o + 6] & 0xFFL) | ((b[o + 7] & 0xFFL) << 8)
                        | ((b[o + 8] & 0xFFL) << 16) | ((b[o + 9] & 0xFFL) << 24);
                o += 10;
                continue;
            }
            if (len > (long) (b.length - o - 6)) break;
            if (b[o] == 'M' && b[o + 1] == 'A' && b[o + 2] == 'S' && b[o + 3] == 'T'
                    && len > 1 && b[o + 6 + (int) len - 1] == 0) {
                masters.add(new String(b, o + 6, (int) len - 1, StandardCharsets.US_ASCII));
            }
            o += 6 + (int) len;
        }
        out.put(new File(path.replace('\\', '/')).getName(), masters);
    }

    private static int readMax(InputStream in, byte[] dst, int want) throws IOException {
        int off = 0;
        while (off < want) {
            int n = in.read(dst, off, want - off);
            if (n <= 0) break;
            off += n;
        }
        return off;
    }

    private static void addPluginsInDirLower(File dir, Set<String> out) {
        if (!dir.isDirectory()) return;
        File[] list = dir.listFiles();
        if (list == null) return;
        for (File f : list) {
            if (f.isFile() && Se64ModManager.isPluginFilename(f.getName())) {
                out.add(f.getName().toLowerCase(Locale.ROOT));
            }
        }
    }

    private static boolean containsIgnoreCase(List<String> list, String target) {
        for (String s : list) {
            if (s.equalsIgnoreCase(target)) return true;
        }
        return false;
    }

    private static String joinCommaLimit(List<String> list, int max) {
        Set<String> uniq = new LinkedHashSet<>(list);
        StringBuilder sb = new StringBuilder();
        int i = 0;
        for (String s : uniq) {
            if (i >= max) { sb.append("..."); break; }
            if (i++ > 0) sb.append(", ");
            sb.append(s);
        }
        return sb.toString();
    }
}

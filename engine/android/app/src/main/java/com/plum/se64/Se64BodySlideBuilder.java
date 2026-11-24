package com.plum.se64;

import org.w3c.dom.Document;
import org.w3c.dom.Element;
import org.w3c.dom.Node;
import org.w3c.dom.NodeList;
import org.xml.sax.InputSource;

import java.io.ByteArrayInputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.io.StringReader;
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

import javax.xml.parsers.DocumentBuilder;
import javax.xml.parsers.DocumentBuilderFactory;

/**
 * Pure-Java in-app BodySlide ({@code .osp} / {@code .osd} / {@code SliderPresets/*.xml} /
 * {@code SliderGroups/*.xml} / SSE {@code .nif} v20.2.0.7 uver=12 uver2=100) batch mesh builder
 * (zero {@code android.*} dependencies).
 */
public final class Se64BodySlideBuilder {
    private static final int MAX_XML_BYTES = 16 * 1024 * 1024;
    private static final int MAX_BINARY_BYTES = 64 * 1024 * 1024;
    private static final int OSD_MAGIC = 0x4F534400; // "\x00DSO" LE

    private static final int VF_VERTEX = 1 << 0;
    private static final int VF_UV = 1 << 1;
    private static final int VF_NORMAL = 1 << 3;
    private static final int VF_TANGENT = 1 << 4;
    private static final int VF_SKINNED = 1 << 6;
    private static final int VF_FULLPREC = 1 << 8;

    private Se64BodySlideBuilder() {}

    /* ==================== Public Data Model ==================== */

    public interface ProgressCb {
        void onProgress(int done, int total, String label);
    }

    public static final class SliderPreset {
        public String name = "";
        public String set = "";
        public final List<String> groups = new ArrayList<>();
        public final Map<String, Double> smallValues = new LinkedHashMap<>();
        public final Map<String, Double> bigValues = new LinkedHashMap<>();
    }

    public static final class SliderDataRef {
        public String name = "";
        public String target = "";
        public boolean local;
        public String osdFile = "";
        public String osdBlock = "";
    }

    public static final class SliderDef {
        public String name = "";
        public boolean invert;
        public double smallDefault;
        public double bigDefault;
        public boolean zap;
        public boolean uv;
        public boolean hidden;
        public final List<String> zapToggles = new ArrayList<>();
        public final List<SliderDataRef> dataRefs = new ArrayList<>();
    }

    public static final class ShapeDef {
        public String target = "";
        public String name = "";
        public String dataFolder = "";
        public boolean lockNormals;
    }

    public static final class SliderSetDef {
        public String name = "";
        public File ospFile;
        public String dataFolder = "";
        public String sourceFile = "";
        public String outputPath = "";
        public String outputFile = "";
        public boolean genWeights = true;
        public final Map<String, ShapeDef> shapesByTarget = new LinkedHashMap<>();
        public final List<SliderDef> sliders = new ArrayList<>();
        public final Set<String> groups = new LinkedHashSet<>();

        public String normalizedOutputKey() {
            String dir = normalizeDataRel(outputPath);
            String leaf = normalizeDataRel(outputFile);
            if (leaf.isEmpty()) return dir.toLowerCase(Locale.ROOT);
            if (dir.isEmpty()) return leaf.toLowerCase(Locale.ROOT);
            return (dir + "/" + leaf).toLowerCase(Locale.ROOT);
        }
    }

    public static final class WorkspaceScan {
        public final List<File> bodySlideRoots = new ArrayList<>();
        public final List<SliderPreset> presets = new ArrayList<>();
        public final List<SliderSetDef> sliderSets = new ArrayList<>();
        public final Map<String, List<SliderSetDef>> setsByGroup = new LinkedHashMap<>();
        public final List<String> groupNames = new ArrayList<>();
        public final Map<String, File> shapeDataIndexLower = new LinkedHashMap<>();
        public final Map<String, File> shapeDataLeafLower = new LinkedHashMap<>();
        public int ospFileCount;
        public int presetFileCount;
    }

    public static final class BuildOptions {
        public SliderPreset preset;
        public List<SliderSetDef> selectedSets = new ArrayList<>();
        public boolean recalcNormals = true;
        public ProgressCb progressCb;
    }

    public static final class BuildResult {
        public int setsBuilt;
        public int nifFilesWritten;
        public int shapesMorphed;
        public int shapesZapped;
        public int skippedMissingSource;
        public final List<String> warnings = new ArrayList<>();
        public String error = "";
        public Se64VortexCatalog.ManagedMod outputMod;
    }

    public static final class NifShapeAudit {
        public String blockType = "";
        public String name = "";
        public int vertexCount;
        public int triCount;
        public boolean skinned;
        public boolean allFinite = true;
        public double minNormalLen = Double.MAX_VALUE;
        public double maxNormalLen;
        public int checkedNormals;
        public int checkedTangents;
        public double maxNormalTangentDot;
        public int zappedTris;
        public int activeTris;
    }

    public static final class NifAuditResult {
        public boolean valid;
        public String error = "";
        public int totalBlocks;
        public int fileBytes;
        public int parsedEndOffset;
        public final List<NifShapeAudit> shapes = new ArrayList<>();
    }

    public static final class OsdDiffBlock {
        public short[] indices = new short[0];
        public float[] dx = new float[0];
        public float[] dy = new float[0];
        public float[] dz = new float[0];

        public int size() {
            return indices.length;
        }
    }

    /* ==================== Workspace Scanner (Case-Insensitive) ==================== */

    public static WorkspaceScan scanWorkspace(File runDirOrModsRoot) {
        WorkspaceScan scan = new WorkspaceScan();
        if (runDirOrModsRoot == null || !runDirOrModsRoot.isDirectory()) {
            ensureDefaultZeroPreset(scan);
            return scan;
        }

        File modsDir = findChildCI(runDirOrModsRoot, "Mods");
        if (modsDir != null && modsDir.isDirectory()) {
            findBodySlideRoots(modsDir, scan.bodySlideRoots);
        }
        if (scan.bodySlideRoots.isEmpty()) {
            findBodySlideRoots(runDirOrModsRoot, scan.bodySlideRoots);
        }

        Collections.sort(scan.bodySlideRoots, new Comparator<File>() {
            @Override public int compare(File a, File b) {
                return a.getPath().compareToIgnoreCase(b.getPath());
            }
        });

        Map<String, SliderPreset> presetByLower = new LinkedHashMap<>();
        Map<String, SliderSetDef> setByLower = new LinkedHashMap<>();
        Map<String, Set<String>> setGroupsByMemberLower = new LinkedHashMap<>();

        for (File bsRoot : scan.bodySlideRoots) {
            for (File shapeDir : findAllChildrenCI(bsRoot, "ShapeData")) {
                indexShapeDataRecursive(shapeDir, "", scan.shapeDataIndexLower, scan.shapeDataLeafLower);
            }

            for (File presetsDir : findAllChildrenCI(bsRoot, "SliderPresets")) {
                List<File> xmls = new ArrayList<>();
                collectFilesByExt(presetsDir, ".xml", xmls);
                for (File xf : xmls) {
                    scan.presetFileCount++;
                    try {
                        for (SliderPreset p : parsePresetFile(xf)) {
                            presetByLower.put(p.name.toLowerCase(Locale.ROOT), p);
                        }
                    } catch (Exception ignore) {}
                }
            }

            for (File groupsDir : findAllChildrenCI(bsRoot, "SliderGroups")) {
                List<File> xmls = new ArrayList<>();
                collectFilesByExt(groupsDir, ".xml", xmls);
                for (File gf : xmls) {
                    try {
                        parseSliderGroupsFile(gf, setGroupsByMemberLower);
                    } catch (Exception ignore) {}
                }
            }

            for (File setsDir : findAllChildrenCI(bsRoot, "SliderSets")) {
                List<File> osps = new ArrayList<>();
                collectFilesByExt(setsDir, ".osp", osps);
                for (File of : osps) {
                    scan.ospFileCount++;
                    try {
                        for (SliderSetDef ss : parseOspFile(of)) {
                            setByLower.put(ss.name.toLowerCase(Locale.ROOT), ss);
                        }
                    } catch (Exception ignore) {}
                }
            }
        }

        scan.sliderSets.addAll(setByLower.values());
        Collections.sort(scan.sliderSets, new Comparator<SliderSetDef>() {
            @Override public int compare(SliderSetDef a, SliderSetDef b) {
                return a.name.compareToIgnoreCase(b.name);
            }
        });

        for (SliderSetDef ss : scan.sliderSets) {
            Set<String> grps = setGroupsByMemberLower.get(ss.name.toLowerCase(Locale.ROOT));
            if (grps != null) ss.groups.addAll(grps);
            if (ss.groups.isEmpty()) ss.groups.add("Ohne Gruppe");
            for (String g : ss.groups) {
                List<SliderSetDef> list = scan.setsByGroup.get(g);
                if (list == null) {
                    list = new ArrayList<>();
                    scan.setsByGroup.put(g, list);
                }
                list.add(ss);
            }
        }
        scan.groupNames.addAll(scan.setsByGroup.keySet());
        Collections.sort(scan.groupNames, String.CASE_INSENSITIVE_ORDER);

        scan.presets.addAll(presetByLower.values());
        Collections.sort(scan.presets, new Comparator<SliderPreset>() {
            @Override public int compare(SliderPreset a, SliderPreset b) {
                if (a.name.startsWith("-") && !b.name.startsWith("-")) return -1;
                if (!a.name.startsWith("-") && b.name.startsWith("-")) return 1;
                return a.name.compareToIgnoreCase(b.name);
            }
        });
        ensureDefaultZeroPreset(scan);
        return scan;
    }

    private static void ensureDefaultZeroPreset(WorkspaceScan scan) {
        for (SliderPreset p : scan.presets) {
            if ("- Zeroed Sliders -".equalsIgnoreCase(p.name)) return;
        }
        SliderPreset zero = new SliderPreset();
        zero.name = "- Zeroed Sliders -";
        zero.set = "CBBE Body";
        scan.presets.add(0, zero);
    }

    /** Picks one non-alt primary SliderSet per unique output NIF path. */
    public static List<SliderSetDef> pickDefaultNonDuplicateSets(List<SliderSetDef> sets) {
        if (sets == null || sets.isEmpty()) return Collections.emptyList();
        Map<String, SliderSetDef> bestByOut = new LinkedHashMap<>();
        for (SliderSetDef ss : sets) {
            String key = ss.normalizedOutputKey();
            if (key.isEmpty()) continue;
            SliderSetDef cur = bestByOut.get(key);
            if (cur == null || scoreSetPriority(ss) > scoreSetPriority(cur)) {
                bestByOut.put(key, ss);
            }
        }
        return new ArrayList<>(bestByOut.values());
    }

    private static int scoreSetPriority(SliderSetDef ss) {
        String low = ss.name.toLowerCase(Locale.ROOT);
        int score = 0;
        if (low.contains("nevernude") || low.contains("underwear")) score -= 20;
        if (low.contains("uniboob")) score -= 10;
        if (low.contains("alt ") || low.contains(" alt") || low.endsWith("alt2") || low.endsWith("alt3")) score -= 8;
        if (low.contains(" low") || low.contains("_low")) score -= 5;
        if (low.contains("1st person")) score += 5;
        if (low.contains("amazing") || low.contains("cbbe")) score += 3;
        return score;
    }

    /* ==================== XML Parsers (Presets, Groups, OSP) ==================== */

    public static List<SliderPreset> parsePresetFile(File file) throws Exception {
        return parsePresetBytes(readFileBounded(file, MAX_XML_BYTES));
    }

    public static List<SliderPreset> parsePresetBytes(byte[] xmlBytes) throws Exception {
        Document doc = parseXmlDom(xmlBytes);
        Element root = doc.getDocumentElement();
        List<SliderPreset> out = new ArrayList<>();
        if (root == null) return out;
        for (Element pe : childElems(root, "preset")) {
            SliderPreset p = new SliderPreset();
            p.name = attr(pe, "name");
            p.set = attr(pe, "set");
            if (p.name.isEmpty()) continue;
            for (Element ge : childElems(pe, "group")) {
                String gn = attr(ge, "name");
                if (!gn.isEmpty()) p.groups.add(gn);
            }
            for (Element se : childElems(pe, "setslider")) {
                String sn = attr(se, "name");
                String sz = attr(se, "size");
                double val = parseDoubleSafe(attr(se, "value"), 0.0);
                if (sn.isEmpty()) continue;
                if ("small".equalsIgnoreCase(sz)) {
                    p.smallValues.put(sn.toLowerCase(Locale.ROOT), val);
                } else {
                    p.bigValues.put(sn.toLowerCase(Locale.ROOT), val);
                }
            }
            out.add(p);
        }
        return out;
    }

    public static void parseSliderGroupsFile(File file, Map<String, Set<String>> outGroupsByMemberLower)
            throws Exception {
        parseSliderGroupsBytes(readFileBounded(file, MAX_XML_BYTES), outGroupsByMemberLower);
    }

    public static void parseSliderGroupsBytes(byte[] xmlBytes, Map<String, Set<String>> outGroupsByMemberLower)
            throws Exception {
        Document doc = parseXmlDom(xmlBytes);
        Element root = doc.getDocumentElement();
        if (root == null) return;
        for (Element ge : childElems(root, "group")) {
            String gname = attr(ge, "name");
            if (gname.isEmpty()) continue;
            for (Element me : childElems(ge, "member")) {
                String mname = attr(me, "name");
                if (mname.isEmpty()) continue;
                String key = mname.toLowerCase(Locale.ROOT);
                Set<String> set = outGroupsByMemberLower.get(key);
                if (set == null) {
                    set = new LinkedHashSet<>();
                    outGroupsByMemberLower.put(key, set);
                }
                set.add(gname);
            }
        }
    }

    public static List<SliderSetDef> parseOspFile(File ospFile) throws Exception {
        List<SliderSetDef> list = parseOspBytes(readFileBounded(ospFile, MAX_XML_BYTES));
        for (SliderSetDef ss : list) ss.ospFile = ospFile;
        return list;
    }

    public static List<SliderSetDef> parseOspBytes(byte[] xmlBytes) throws Exception {
        Document doc = parseXmlDom(xmlBytes);
        Element root = doc.getDocumentElement();
        List<SliderSetDef> out = new ArrayList<>();
        if (root == null) return out;
        for (Element sse : childElems(root, "sliderset")) {
            SliderSetDef ss = new SliderSetDef();
            ss.name = attr(sse, "name");
            ss.dataFolder = firstChildText(sse, "datafolder");
            ss.sourceFile = firstChildText(sse, "sourcefile");
            ss.outputPath = firstChildText(sse, "outputpath");
            Element ofEl = firstChildElem(sse, "outputfile");
            if (ofEl != null) {
                ss.outputFile = textOf(ofEl);
                String gw = attr(ofEl, "GenWeights");
                ss.genWeights = gw.isEmpty() || !"false".equalsIgnoreCase(gw);
            }
            for (Element shEl : childElems(sse, "shape")) {
                ShapeDef sh = new ShapeDef();
                sh.target = attr(shEl, "target");
                sh.name = textOf(shEl);
                if (sh.name.isEmpty()) sh.name = sh.target;
                if (sh.target.isEmpty()) sh.target = sh.name;
                sh.dataFolder = attr(shEl, "DataFolder");
                sh.lockNormals = "true".equalsIgnoreCase(attr(shEl, "LockNormals"));
                if (!sh.target.isEmpty()) {
                    ss.shapesByTarget.put(sh.target.toLowerCase(Locale.ROOT), sh);
                }
            }
            for (Element slEl : childElems(sse, "slider")) {
                SliderDef sl = new SliderDef();
                sl.name = attr(slEl, "name");
                sl.invert = "true".equalsIgnoreCase(attr(slEl, "invert"));
                double defVal = parseDoubleSafe(attr(slEl, "default"), 0.0);
                sl.smallDefault = parseDoubleSafe(attr(slEl, "small"), defVal);
                sl.bigDefault = parseDoubleSafe(attr(slEl, "big"), defVal);
                sl.zap = "true".equalsIgnoreCase(attr(slEl, "zap"));
                sl.uv = "true".equalsIgnoreCase(attr(slEl, "uv"));
                sl.hidden = "true".equalsIgnoreCase(attr(slEl, "hidden"));
                String zt = attr(slEl, "zaptoggles");
                if (!zt.isEmpty()) {
                    for (String part : zt.split("[;,]")) {
                        String p = part.trim();
                        if (!p.isEmpty()) sl.zapToggles.add(p);
                    }
                }
                for (Element dEl : childElems(slEl, "data")) {
                    SliderDataRef dr = new SliderDataRef();
                    dr.name = attr(dEl, "name");
                    dr.target = attr(dEl, "target");
                    dr.local = "true".equalsIgnoreCase(attr(dEl, "local"));
                    String txt = textOf(dEl).replace('\\', '/');
                    int slash = txt.lastIndexOf('/');
                    if (slash >= 0) {
                        dr.osdFile = txt.substring(0, slash);
                        dr.osdBlock = txt.substring(slash + 1);
                    } else {
                        dr.osdFile = "";
                        dr.osdBlock = !dr.name.isEmpty() ? dr.name : txt;
                    }
                    sl.dataRefs.add(dr);
                }
                if (!sl.name.isEmpty()) ss.sliders.add(sl);
            }
            if (!ss.name.isEmpty() && !ss.sourceFile.isEmpty() && !ss.outputFile.isEmpty()) {
                out.add(ss);
            }
        }
        return out;
    }

    /* ==================== OSD Binary Parser (\x00DSO v1) ==================== */

    public static Map<String, OsdDiffBlock> parseOsdFile(File file) throws IOException {
        return parseOsdBytes(readFileBounded(file, MAX_BINARY_BYTES));
    }

    public static Map<String, OsdDiffBlock> parseOsdBytes(byte[] bytes) throws IOException {
        if (bytes == null || bytes.length < 12) {
            throw new IOException("OSD-Datei zu klein");
        }
        ByteBuffer bb = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN);
        int magic = bb.getInt();
        if (magic != OSD_MAGIC) {
            throw new IOException(String.format(Locale.US, "Ungueltiger OSD-Header: 0x%08x", magic));
        }
        int version = bb.getInt();
        if (version != 1) {
            throw new IOException("Nicht unterstuetzte OSD-Version: " + version);
        }
        int blockCount = bb.getInt();
        if (blockCount < 0 || blockCount > 100000) {
            throw new IOException("Ungueltige OSD-Blockanzahl: " + blockCount);
        }

        Map<String, OsdDiffBlock> out = new LinkedHashMap<>(blockCount);
        for (int b = 0; b < blockCount; b++) {
            if (!bb.hasRemaining()) throw new IOException("OSD unerwartetes Ende bei Block " + b);
            int nameLen = bb.get() & 0xFF;
            if (bb.remaining() < nameLen + 2) throw new IOException("OSD Blockname abgeschnitten");
            byte[] nb = new byte[nameLen];
            bb.get(nb);
            String blockName = new String(nb, StandardCharsets.UTF_8);
            int diffCount = bb.getShort() & 0xFFFF;
            if (bb.remaining() < diffCount * 14) {
                throw new IOException("OSD Diff-Daten abgeschnitten fuer " + blockName);
            }
            OsdDiffBlock blk = new OsdDiffBlock();
            blk.indices = new short[diffCount];
            blk.dx = new float[diffCount];
            blk.dy = new float[diffCount];
            blk.dz = new float[diffCount];
            for (int k = 0; k < diffCount; k++) {
                blk.indices[k] = bb.getShort();
                blk.dx[k] = bb.getFloat();
                blk.dy[k] = bb.getFloat();
                blk.dz[k] = bb.getFloat();
            }
            out.put(blockName, blk);
        }
        return out;
    }

    /* ==================== Batch Builder & Vortex Integration ==================== */

    public static BuildResult buildIntoManagedMod(
            File runDir,
            Se64VortexCatalog.VortexState state,
            WorkspaceScan scan,
            BuildOptions opts) throws IOException {
        BuildResult res = new BuildResult();
        if (runDir == null || state == null || scan == null || opts == null) {
            res.error = "Ungueltige BodySlide Build-Parameter";
            return res;
        }
        SliderPreset preset = opts.preset != null ? opts.preset
                : (!scan.presets.isEmpty() ? scan.presets.get(0) : null);
        if (preset == null) {
            res.error = "Kein BodySlide-Preset verfuegbar";
            return res;
        }
        List<SliderSetDef> sets = opts.selectedSets != null ? opts.selectedSets : Collections.<SliderSetDef>emptyList();
        if (sets.isEmpty()) {
            res.error = "Keine SliderSets zum Bauen ausgewaehlt";
            return res;
        }

        File tmpFilesDir = new File(runDir, "ModCatalog/bodyslide-output/.files-tmp-" + System.currentTimeMillis());
        try {
            if (!tmpFilesDir.mkdirs() && !tmpFilesDir.isDirectory()) {
                throw new IOException("Kann Temp-Verzeichnis nicht anlegen: " + tmpFilesDir);
            }

            int total = sets.size();
            for (int i = 0; i < total; i++) {
                SliderSetDef ss = sets.get(i);
                if (opts.progressCb != null) {
                    opts.progressCb.onProgress(i, total, ss.name);
                }
                File srcNif = resolveSourceNif(scan, ss);
                if (srcNif == null || !srcNif.isFile()) {
                    res.skippedMissingSource++;
                    res.warnings.add("Quell-NIF fehlt fuer " + ss.name + " (" + ss.dataFolder + "/" + ss.sourceFile + ")");
                    continue;
                }

                String relDir = normalizeSafeDataSubdir(ss.outputPath);
                String relBase = normalizeSafeDataSubdir(ss.outputFile);
                if (relBase.isEmpty()) {
                    res.warnings.add("Ungueltiger Output-Pfad in " + ss.name);
                    continue;
                }
                String outPrefix = relDir.isEmpty() ? relBase : (relDir + "/" + relBase);

                byte[] srcBytes = readFileBounded(srcNif, MAX_BINARY_BYTES);
                Map<File, Map<String, OsdDiffBlock>> osdCache = new LinkedHashMap<>();

                if (ss.genWeights) {
                    MorphOutcome m0 = morphSliderSetBytes(scan, ss, preset, 0, opts.recalcNormals, srcBytes, osdCache);
                    MorphOutcome m1 = morphSliderSetBytes(scan, ss, preset, 1, opts.recalcNormals, srcBytes, osdCache);
                    File f0 = safeJoinRel(tmpFilesDir, outPrefix + "_0.nif");
                    File f1 = safeJoinRel(tmpFilesDir, outPrefix + "_1.nif");
                    writeBytesAtomic(f0, m0.nifBytes);
                    writeBytesAtomic(f1, m1.nifBytes);
                    res.nifFilesWritten += 2;
                    res.shapesMorphed += m0.shapesMorphed + m1.shapesMorphed;
                    res.shapesZapped += m0.shapesZapped + m1.shapesZapped;
                } else {
                    MorphOutcome m1 = morphSliderSetBytes(scan, ss, preset, 1, opts.recalcNormals, srcBytes, osdCache);
                    File fOut = safeJoinRel(tmpFilesDir, outPrefix + ".nif");
                    writeBytesAtomic(fOut, m1.nifBytes);
                    res.nifFilesWritten += 1;
                    res.shapesMorphed += m1.shapesMorphed;
                    res.shapesZapped += m1.shapesZapped;
                }
                res.setsBuilt++;
            }

            if (opts.progressCb != null) {
                opts.progressCb.onProgress(total, total, "Deploy...");
            }
            if (res.nifFilesWritten == 0) {
                throw new IOException("Kein NIF erzeugt (fehlende ShapeData-Quellen: " + res.skippedMissingSource + ").");
            }

            Se64VortexCatalog.ManagedMod mod = Se64VortexCatalog.registerGeneratedOutputMod(
                    runDir,
                    state,
                    "bodyslide-output",
                    "BodySlide Output (" + preset.name + ")",
                    "In-App BodySlide (" + res.setsBuilt + " Sets)",
                    Se64VortexCatalog.ModCategory.GEAR,
                    tmpFilesDir);
            Se64VortexCatalog.DeployResult dr = Se64VortexCatalog.deployActiveProfile(runDir, state, null);
            if (!dr.error.isEmpty()) {
                throw new IOException(dr.error);
            }
            res.outputMod = mod;
            return res;
        } catch (Exception e) {
            deleteRecursive(tmpFilesDir);
            res.error = e.getMessage() == null ? e.getClass().getSimpleName() : e.getMessage();
            return res;
        }
    }

    public static byte[] buildSliderSetToBytes(
            WorkspaceScan scan,
            SliderSetDef ss,
            SliderPreset preset,
            int weightMode,
            boolean recalcNormals) throws IOException {
        File srcNif = resolveSourceNif(scan, ss);
        if (srcNif == null || !srcNif.isFile()) {
            throw new IOException("Quell-NIF nicht gefunden: " + ss.dataFolder + "/" + ss.sourceFile);
        }
        byte[] srcBytes = readFileBounded(srcNif, MAX_BINARY_BYTES);
        Map<File, Map<String, OsdDiffBlock>> cache = new LinkedHashMap<>();
        return morphSliderSetBytes(scan, ss, preset, weightMode, recalcNormals, srcBytes, cache).nifBytes;
    }

    /* ==================== NIF Parser, Vertex/UV/Zap Morpher & Normals ==================== */

    private static final class MorphOutcome {
        final byte[] nifBytes;
        int shapesMorphed;
        int shapesZapped;

        MorphOutcome(byte[] nifBytes) {
            this.nifBytes = nifBytes;
        }
    }

    private static final class ParsedNif {
        String headerLine = "";
        int userVer;
        int userVer2;
        int numBlocks;
        String[] blockTypes;
        int[] typeIndices;
        int[] blockSizes;
        String[] strings;
        int[] blockOffsets;
    }

    private static ParsedNif parseNifHeader(byte[] bytes) throws IOException {
        if (bytes == null || bytes.length < 48) throw new IOException("NIF zu klein");
        int nl = -1;
        for (int i = 0; i < Math.min(bytes.length, 128); i++) {
            if (bytes[i] == '\n') { nl = i; break; }
        }
        if (nl <= 0) throw new IOException("Ungueltiger NIF-Textheader");
        String hdr = new String(bytes, 0, nl, StandardCharsets.US_ASCII);
        if (!hdr.startsWith("Gamebryo File Format") && !hdr.startsWith("NetImmerse File Format")) {
            throw new IOException("Keine gueltige NIF-Signatur: " + hdr);
        }

        ByteBuffer bb = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN);
        bb.position(nl + 1);
        bb.getInt(); // version
        bb.get(); // endian
        int uver = bb.getInt();
        int nblocks = bb.getInt();
        if (nblocks <= 0 || nblocks > 50000) {
            throw new IOException("Ungueltige NIF-Blockanzahl: " + nblocks);
        }
        int uver2 = (uver >= 12) ? bb.getInt() : 0;
        if (uver >= 12) {
            for (int s = 0; s < 3; s++) {
                int slen = bb.get() & 0xFF;
                bb.position(bb.position() + slen);
            }
        }

        int ntypes = bb.getShort() & 0xFFFF;
        String[] btypes = new String[ntypes];
        for (int i = 0; i < ntypes; i++) {
            int l = bb.getInt();
            if (l < 0 || l > 512 || bb.remaining() < l) throw new IOException("Ungueltiger Blocktyp");
            byte[] tb = new byte[l];
            bb.get(tb);
            btypes[i] = new String(tb, StandardCharsets.US_ASCII);
        }
        int[] tidx = new int[nblocks];
        for (int i = 0; i < nblocks; i++) tidx[i] = bb.getShort() & 0xFFFF;
        int[] bsizes = new int[nblocks];
        for (int i = 0; i < nblocks; i++) bsizes[i] = bb.getInt();

        int nstrings = bb.getInt();
        bb.getInt(); // maxStrLen
        String[] strings = new String[Math.max(0, nstrings)];
        for (int i = 0; i < nstrings; i++) {
            int l = bb.getInt();
            if (l < 0 || l > 65536 || bb.remaining() < l) throw new IOException("Ungueltiger NIF-String");
            byte[] sb = new byte[l];
            bb.get(sb);
            strings[i] = new String(sb, StandardCharsets.UTF_8);
        }

        int ngroups = bb.getInt();
        if (ngroups < 0 || bb.remaining() < ngroups * 4L) throw new IOException("Ungueltige NIF-Gruppen");
        bb.position(bb.position() + ngroups * 4);

        int[] offs = new int[nblocks];
        long cur = bb.position();
        for (int i = 0; i < nblocks; i++) {
            if (bsizes[i] < 0 || cur + bsizes[i] > bytes.length) {
                throw new IOException("NIF Block " + i + " ausserhalb Dateigrenze");
            }
            offs[i] = (int) cur;
            cur += bsizes[i];
        }

        ParsedNif pn = new ParsedNif();
        pn.headerLine = hdr;
        pn.userVer = uver;
        pn.userVer2 = uver2;
        pn.numBlocks = nblocks;
        pn.blockTypes = btypes;
        pn.typeIndices = tidx;
        pn.blockSizes = bsizes;
        pn.strings = strings;
        pn.blockOffsets = offs;
        return pn;
    }

    private static MorphOutcome morphSliderSetBytes(
            WorkspaceScan scan,
            SliderSetDef ss,
            SliderPreset preset,
            int weightMode,
            boolean recalcNormals,
            byte[] srcBytes,
            Map<File, Map<String, OsdDiffBlock>> osdCache) throws IOException {
        byte[] outBytes = Arrays.copyOf(srcBytes, srcBytes.length);
        MorphOutcome outcome = new MorphOutcome(outBytes);
        ParsedNif nif = parseNifHeader(outBytes);
        if (nif.userVer != 12 || nif.userVer2 < 100) {
            throw new IOException("Nur Skyrim SE NIF (uver=12, uver2>=100) unterstuetzt (got "
                    + nif.userVer + "/" + nif.userVer2 + ")");
        }

        Map<String, SliderDef> slidersByNameLower = new LinkedHashMap<>();
        Map<String, Boolean> zapActiveByLower = new LinkedHashMap<>();
        Map<String, Boolean> zapDefaultByLower = new LinkedHashMap<>();
        for (SliderDef sl : ss.sliders) {
            slidersByNameLower.put(sl.name.toLowerCase(Locale.ROOT), sl);
            if (sl.zap) {
                String lk = sl.name.toLowerCase(Locale.ROOT);
                double defVal = (weightMode == 0) ? sl.smallDefault : sl.bigDefault;
                double val = resolveSliderWeight(sl, preset, weightMode);
                zapDefaultByLower.put(lk, defVal > 0.0001);
                zapActiveByLower.put(lk, val > 0.0001);
            }
        }
        /* Evaluate zapToggles only when a zap slider differs from its OSP default state. */
        Map<String, Boolean> rawZaps = new LinkedHashMap<>(zapActiveByLower);
        for (SliderDef sl : ss.sliders) {
            if (!sl.zap || sl.zapToggles.isEmpty()) continue;
            String lk = sl.name.toLowerCase(Locale.ROOT);
            boolean act = Boolean.TRUE.equals(rawZaps.get(lk));
            boolean defAct = Boolean.TRUE.equals(zapDefaultByLower.get(lk));
            if (act != defAct) {
                for (String tgt : sl.zapToggles) {
                    String tl = tgt.toLowerCase(Locale.ROOT);
                    if (zapActiveByLower.containsKey(tl)) {
                        zapActiveByLower.put(tl, !Boolean.TRUE.equals(zapActiveByLower.get(tl)));
                    }
                }
            }
        }

        /* Index ShapeDefs by NIF block name (fallback target name) */
        Map<String, ShapeDef> shapeByNifNameLower = new LinkedHashMap<>();
        for (ShapeDef sd : ss.shapesByTarget.values()) {
            shapeByNifNameLower.put(sd.name.toLowerCase(Locale.ROOT), sd);
        }

        ByteBuffer bb = ByteBuffer.wrap(outBytes).order(ByteOrder.LITTLE_ENDIAN);

        for (int bi = 0; bi < nif.numBlocks; bi++) {
            String bt = nif.blockTypes[nif.typeIndices[bi]];
            if (!isTriShapeType(bt)) continue;

            int base = nif.blockOffsets[bi];
            int blockEnd = base + nif.blockSizes[bi];
            bb.position(base);
            int nameIdx = bb.getInt();
            String shapeName = (nameIdx >= 0 && nameIdx < nif.strings.length) ? nif.strings[nameIdx] : "";
            int numExtra = bb.getInt();
            if (numExtra < 0 || bb.position() + numExtra * 4L > blockEnd) continue;
            bb.position(bb.position() + numExtra * 4 + 4 + 4 + 52 + 4); // ctrl+flags+xform+collision
            int sphereOff = bb.position();
            bb.position(sphereOff + 16);
            int skinRef = bb.getInt();
            bb.getInt(); // shader
            bb.getInt(); // alpha
            long shapeVdesc = bb.getLong();
            int afterVdesc = bb.position();

            ShapeDef shapeDef = shapeByNifNameLower.get(shapeName.toLowerCase(Locale.ROOT));
            if (shapeDef == null) {
                shapeDef = ss.shapesByTarget.get(shapeName.toLowerCase(Locale.ROOT));
            }
            if (shapeDef == null) continue;

            String targetKey = shapeDef.target;

            if (skinRef >= 0 && skinRef < nif.numBlocks) {
                int skinOff = nif.blockOffsets[skinRef];
                bb.position(skinOff + 4); // skip skinDataRef
                int partRef = bb.getInt();
                if (partRef < 0 || partRef >= nif.numBlocks) continue;
                int partOff = nif.blockOffsets[partRef];
                int partEnd = partOff + nif.blockSizes[partRef];
                bb.position(partOff);
                int numParts = bb.getInt();
                int dataSize = bb.getInt();
                int vertSize = bb.getInt();
                long partVdesc = bb.getLong();
                if (vertSize <= 0 || dataSize <= 0 || partOff + 20L + dataSize > partEnd) continue;
                int numVerts = dataSize / vertSize;
                int vBufOff = partOff + 20;

                boolean anyMoved = false;
                boolean anyUv = false;
                boolean[] zappedVerts = new boolean[numVerts];
                boolean anyZapVert = false;

                float[] posX = new float[numVerts];
                float[] posY = new float[numVerts];
                float[] posZ = new float[numVerts];
                boolean fullPos = isFullPosFormat(partVdesc);
                for (int v = 0; v < numVerts; v++) {
                    int vo = vBufOff + v * vertSize;
                    if (fullPos) {
                        posX[v] = bb.getFloat(vo);
                        posY[v] = bb.getFloat(vo + 4);
                        posZ[v] = bb.getFloat(vo + 8);
                    } else {
                        posX[v] = halfToFloat(bb.getShort(vo));
                        posY[v] = halfToFloat(bb.getShort(vo + 2));
                        posZ[v] = halfToFloat(bb.getShort(vo + 4));
                    }
                }

                int uvOff = ((int) (partVdesc >>> 8) & 0xF) * 4;
                boolean hasUv = hasAttr(partVdesc, VF_UV) && uvOff + 4 <= vertSize;
                float[] uvU = hasUv ? new float[numVerts] : null;
                float[] uvV = hasUv ? new float[numVerts] : null;
                if (hasUv) {
                    for (int v = 0; v < numVerts; v++) {
                        int vo = vBufOff + v * vertSize + uvOff;
                        uvU[v] = halfToFloat(bb.getShort(vo));
                        uvV[v] = halfToFloat(bb.getShort(vo + 2));
                    }
                }

                for (SliderDef sl : ss.sliders) {
                    if (sl.zap) {
                        if (!Boolean.TRUE.equals(zapActiveByLower.get(sl.name.toLowerCase(Locale.ROOT)))) continue;
                        for (SliderDataRef dr : sl.dataRefs) {
                            if (!dr.target.equalsIgnoreCase(targetKey)) continue;
                            OsdDiffBlock blk = loadOsdBlock(scan, ss, shapeDef, dr, osdCache);
                            if (blk == null) continue;
                            for (int k = 0; k < blk.indices.length; k++) {
                                int vi = blk.indices[k] & 0xFFFF;
                                if (vi < numVerts
                                        && (Math.abs(blk.dx[k]) + Math.abs(blk.dy[k]) + Math.abs(blk.dz[k])) > 1e-5f) {
                                    zappedVerts[vi] = true;
                                    anyZapVert = true;
                                }
                            }
                        }
                        continue;
                    }

                    double eff = resolveEffectiveSliderWeight(sl, preset, weightMode);
                    if (Math.abs(eff) < 1e-7) continue;

                    for (SliderDataRef dr : sl.dataRefs) {
                        if (!dr.target.equalsIgnoreCase(targetKey)) continue;
                        OsdDiffBlock blk = loadOsdBlock(scan, ss, shapeDef, dr, osdCache);
                        if (blk == null) continue;
                        if (sl.uv && hasUv) {
                            for (int k = 0; k < blk.indices.length; k++) {
                                int vi = blk.indices[k] & 0xFFFF;
                                if (vi < numVerts) {
                                    uvU[vi] += (float) (blk.dx[k] * eff);
                                    uvV[vi] += (float) (blk.dy[k] * eff);
                                    anyUv = true;
                                }
                            }
                        } else if (!sl.uv) {
                            float fEff = (float) eff;
                            for (int k = 0; k < blk.indices.length; k++) {
                                int vi = blk.indices[k] & 0xFFFF;
                                if (vi < numVerts) {
                                    posX[vi] += blk.dx[k] * fEff;
                                    posY[vi] += blk.dy[k] * fEff;
                                    posZ[vi] += blk.dz[k] * fEff;
                                    anyMoved = true;
                                }
                            }
                        }
                    }
                }

                if (!anyMoved && !anyUv && !anyZapVert) continue;

                for (int v = 0; v < numVerts; v++) {
                    int vo = vBufOff + v * vertSize;
                    if (anyMoved) {
                        if (fullPos) {
                            bb.putFloat(vo, posX[v]);
                            bb.putFloat(vo + 4, posY[v]);
                            bb.putFloat(vo + 8, posZ[v]);
                        } else {
                            bb.putShort(vo, floatToHalf(posX[v]));
                            bb.putShort(vo + 2, floatToHalf(posY[v]));
                            bb.putShort(vo + 4, floatToHalf(posZ[v]));
                        }
                    }
                    if (anyUv) {
                        bb.putShort(vo + uvOff, floatToHalf(uvU[v]));
                        bb.putShort(vo + uvOff + 2, floatToHalf(uvV[v]));
                    }
                }

                /* Parse partitions to find local triangles & SSE global trueTriangles */
                int po = vBufOff + dataSize;
                List<int[]> triRefs = new ArrayList<>();
                boolean[] aliveVerts = new boolean[numVerts];
                boolean haveTrueTris = false;

                for (int pi = 0; pi < numParts; pi++) {
                    if (po + 10 > partEnd) break;
                    int pnv = bb.getShort(po) & 0xFFFF;
                    int pnt = bb.getShort(po + 2) & 0xFFFF;
                    int pnb = bb.getShort(po + 4) & 0xFFFF;
                    int pns = bb.getShort(po + 6) & 0xFFFF;
                    int pnw = bb.getShort(po + 8) & 0xFFFF;
                    po += 10 + pnb * 2;

                    boolean hasVmap = po < partEnd && bb.get(po++) != 0;
                    int vmapOff = po;
                    if (hasVmap) po += pnv * 2;

                    boolean hasW = po < partEnd && bb.get(po++) != 0;
                    if (hasW) po += pnv * pnw * 4;

                    int stripSum = 0;
                    for (int si = 0; si < pns && po + 2 <= partEnd; si++) {
                        stripSum += (bb.getShort(po) & 0xFFFF);
                        po += 2;
                    }

                    boolean hasFaces = po < partEnd && bb.get(po++) != 0;
                    int localFaceOff = po;
                    if (hasFaces) {
                        po += (pns > 0) ? (stripSum * 2) : (pnt * 6);
                    }

                    boolean hasBoneIdx = po < partEnd && bb.get(po++) != 0;
                    if (hasBoneIdx) po += pnv * pnw;

                    int trueTriOff = -1;
                    if (po + 10 + pnt * 6 <= partEnd) {
                        po += 10; // unknownShort(2) + partitionVertexDesc(8)
                        trueTriOff = po;
                        po += pnt * 6;
                    }

                    if (trueTriOff >= 0) {
                        haveTrueTris = true;
                        for (int ti = 0; ti < pnt; ti++) {
                            int tOff = trueTriOff + ti * 6;
                            int i0 = bb.getShort(tOff) & 0xFFFF;
                            int i1 = bb.getShort(tOff + 2) & 0xFFFF;
                            int i2 = bb.getShort(tOff + 4) & 0xFFFF;
                            if (i0 < numVerts && i1 < numVerts && i2 < numVerts) {
                                boolean kill = anyZapVert && (zappedVerts[i0] || zappedVerts[i1] || zappedVerts[i2]);
                                if (kill) {
                                    bb.putShort(tOff, (short) 0);
                                    bb.putShort(tOff + 2, (short) 0);
                                    bb.putShort(tOff + 4, (short) 0);
                                    if (hasFaces && pns == 0 && localFaceOff + (ti + 1) * 6 <= partEnd) {
                                        int lf = localFaceOff + ti * 6;
                                        bb.putShort(lf, (short) 0);
                                        bb.putShort(lf + 2, (short) 0);
                                        bb.putShort(lf + 4, (short) 0);
                                    }
                                    outcome.shapesZapped++;
                                } else {
                                    triRefs.add(new int[]{i0, i1, i2});
                                    aliveVerts[i0] = true;
                                    aliveVerts[i1] = true;
                                    aliveVerts[i2] = true;
                                }
                            }
                        }
                    } else if (hasFaces && pns == 0 && localFaceOff + pnt * 6 <= partEnd) {
                        for (int ti = 0; ti < pnt; ti++) {
                            int lf = localFaceOff + ti * 6;
                            int l0 = bb.getShort(lf) & 0xFFFF;
                            int l1 = bb.getShort(lf + 2) & 0xFFFF;
                            int l2 = bb.getShort(lf + 4) & 0xFFFF;
                            int i0 = (hasVmap && l0 < pnv) ? (bb.getShort(vmapOff + l0 * 2) & 0xFFFF) : l0;
                            int i1 = (hasVmap && l1 < pnv) ? (bb.getShort(vmapOff + l1 * 2) & 0xFFFF) : l1;
                            int i2 = (hasVmap && l2 < pnv) ? (bb.getShort(vmapOff + l2 * 2) & 0xFFFF) : l2;
                            if (i0 < numVerts && i1 < numVerts && i2 < numVerts) {
                                if (anyZapVert && (zappedVerts[i0] || zappedVerts[i1] || zappedVerts[i2])) {
                                    bb.putShort(lf, (short) 0);
                                    bb.putShort(lf + 2, (short) 0);
                                    bb.putShort(lf + 4, (short) 0);
                                } else {
                                    triRefs.add(new int[]{i0, i1, i2});
                                    aliveVerts[i0] = true;
                                    aliveVerts[i1] = true;
                                    aliveVerts[i2] = true;
                                }
                            }
                        }
                    }
                }

                if (anyMoved || anyZapVert) {
                    updateBoundingSphere(bb, sphereOff, posX, posY, posZ, numVerts, haveTrueTris ? aliveVerts : null);
                }
                if (recalcNormals && anyMoved && !shapeDef.lockNormals && !triRefs.isEmpty()) {
                    recomputeNormalsAndTangents(
                            bb, vBufOff, vertSize, partVdesc, numVerts,
                            posX, posY, posZ, uvU, uvV, triRefs);
                }
                outcome.shapesMorphed++;
            } else {
                /* Unskinned BSTriShape: numTris(u16), numVerts(u16), dataSize(u32) */
                if (afterVdesc + 8 > blockEnd) continue;
                int numTris = bb.getShort(afterVdesc) & 0xFFFF;
                int numVerts = bb.getShort(afterVdesc + 2) & 0xFFFF;
                int dataSize = bb.getInt(afterVdesc + 4);
                int vertSize = (int) (shapeVdesc & 0xF) * 4;
                int vBufOff = afterVdesc + 8;
                if (numVerts <= 0 || vertSize <= 0 || vBufOff + numVerts * vertSize + numTris * 6 > blockEnd) continue;

                boolean anyMoved = false;
                boolean anyZapVert = false;
                boolean[] zappedVerts = new boolean[numVerts];
                boolean fullPos = isFullPosFormat(shapeVdesc);
                float[] posX = new float[numVerts];
                float[] posY = new float[numVerts];
                float[] posZ = new float[numVerts];
                for (int v = 0; v < numVerts; v++) {
                    int vo = vBufOff + v * vertSize;
                    if (fullPos) {
                        posX[v] = bb.getFloat(vo);
                        posY[v] = bb.getFloat(vo + 4);
                        posZ[v] = bb.getFloat(vo + 8);
                    } else {
                        posX[v] = halfToFloat(bb.getShort(vo));
                        posY[v] = halfToFloat(bb.getShort(vo + 2));
                        posZ[v] = halfToFloat(bb.getShort(vo + 4));
                    }
                }

                int uvOff = ((int) (shapeVdesc >>> 8) & 0xF) * 4;
                boolean hasUv = hasAttr(shapeVdesc, VF_UV) && uvOff + 4 <= vertSize;
                float[] uvU = hasUv ? new float[numVerts] : null;
                float[] uvV = hasUv ? new float[numVerts] : null;
                boolean anyUv = false;
                if (hasUv) {
                    for (int v = 0; v < numVerts; v++) {
                        int vo = vBufOff + v * vertSize + uvOff;
                        uvU[v] = halfToFloat(bb.getShort(vo));
                        uvV[v] = halfToFloat(bb.getShort(vo + 2));
                    }
                }

                for (SliderDef sl : ss.sliders) {
                    if (sl.zap) {
                        if (!Boolean.TRUE.equals(zapActiveByLower.get(sl.name.toLowerCase(Locale.ROOT)))) continue;
                        for (SliderDataRef dr : sl.dataRefs) {
                            if (!dr.target.equalsIgnoreCase(targetKey)) continue;
                            OsdDiffBlock blk = loadOsdBlock(scan, ss, shapeDef, dr, osdCache);
                            if (blk == null) continue;
                            for (int k = 0; k < blk.indices.length; k++) {
                                int vi = blk.indices[k] & 0xFFFF;
                                if (vi < numVerts
                                        && (Math.abs(blk.dx[k]) + Math.abs(blk.dy[k]) + Math.abs(blk.dz[k])) > 1e-5f) {
                                    zappedVerts[vi] = true;
                                    anyZapVert = true;
                                }
                            }
                        }
                        continue;
                    }
                    double eff = resolveEffectiveSliderWeight(sl, preset, weightMode);
                    if (Math.abs(eff) < 1e-7) continue;
                    for (SliderDataRef dr : sl.dataRefs) {
                        if (!dr.target.equalsIgnoreCase(targetKey)) continue;
                        OsdDiffBlock blk = loadOsdBlock(scan, ss, shapeDef, dr, osdCache);
                        if (blk == null) continue;
                        if (sl.uv && hasUv) {
                            for (int k = 0; k < blk.indices.length; k++) {
                                int vi = blk.indices[k] & 0xFFFF;
                                if (vi < numVerts) {
                                    uvU[vi] += (float) (blk.dx[k] * eff);
                                    uvV[vi] += (float) (blk.dy[k] * eff);
                                    anyUv = true;
                                }
                            }
                        } else if (!sl.uv) {
                            float fEff = (float) eff;
                            for (int k = 0; k < blk.indices.length; k++) {
                                int vi = blk.indices[k] & 0xFFFF;
                                if (vi < numVerts) {
                                    posX[vi] += blk.dx[k] * fEff;
                                    posY[vi] += blk.dy[k] * fEff;
                                    posZ[vi] += blk.dz[k] * fEff;
                                    anyMoved = true;
                                }
                            }
                        }
                    }
                }
                if (!anyMoved && !anyUv && !anyZapVert) continue;

                for (int v = 0; v < numVerts; v++) {
                    int vo = vBufOff + v * vertSize;
                    if (anyMoved) {
                        if (fullPos) {
                            bb.putFloat(vo, posX[v]);
                            bb.putFloat(vo + 4, posY[v]);
                            bb.putFloat(vo + 8, posZ[v]);
                        } else {
                            bb.putShort(vo, floatToHalf(posX[v]));
                            bb.putShort(vo + 2, floatToHalf(posY[v]));
                            bb.putShort(vo + 4, floatToHalf(posZ[v]));
                        }
                    }
                    if (anyUv) {
                        bb.putShort(vo + uvOff, floatToHalf(uvU[v]));
                        bb.putShort(vo + uvOff + 2, floatToHalf(uvV[v]));
                    }
                }
                int triOff = vBufOff + numVerts * vertSize;
                List<int[]> triRefs = new ArrayList<>(numTris);
                boolean[] alive = new boolean[numVerts];
                for (int ti = 0; ti < numTris; ti++) {
                    int o = triOff + ti * 6;
                    int i0 = bb.getShort(o) & 0xFFFF;
                    int i1 = bb.getShort(o + 2) & 0xFFFF;
                    int i2 = bb.getShort(o + 4) & 0xFFFF;
                    if (i0 < numVerts && i1 < numVerts && i2 < numVerts) {
                        if (anyZapVert && (zappedVerts[i0] || zappedVerts[i1] || zappedVerts[i2])) {
                            bb.putShort(o, (short) 0);
                            bb.putShort(o + 2, (short) 0);
                            bb.putShort(o + 4, (short) 0);
                            outcome.shapesZapped++;
                        } else {
                            triRefs.add(new int[]{i0, i1, i2});
                            alive[i0] = true; alive[i1] = true; alive[i2] = true;
                        }
                    }
                }
                if (anyMoved || anyZapVert) {
                    updateBoundingSphere(bb, sphereOff, posX, posY, posZ, numVerts, alive);
                }
                if (recalcNormals && anyMoved && !shapeDef.lockNormals && !triRefs.isEmpty()) {
                    recomputeNormalsAndTangents(
                            bb, vBufOff, vertSize, shapeVdesc, numVerts,
                            posX, posY, posZ, uvU, uvV, triRefs);
                }
                if (dataSize > 0) outcome.shapesMorphed++;
            }
        }
        return outcome;
    }

    private static void updateBoundingSphere(
            ByteBuffer bb, int sphereOff, float[] px, float[] py, float[] pz, int nv, boolean[] aliveOrNull) {
        float minX = Float.MAX_VALUE, minY = Float.MAX_VALUE, minZ = Float.MAX_VALUE;
        float maxX = -Float.MAX_VALUE, maxY = -Float.MAX_VALUE, maxZ = -Float.MAX_VALUE;
        int cnt = 0;
        for (int i = 0; i < nv; i++) {
            if (aliveOrNull != null && !aliveOrNull[i]) continue;
            if (px[i] < minX) minX = px[i];
            if (px[i] > maxX) maxX = px[i];
            if (py[i] < minY) minY = py[i];
            if (py[i] > maxY) maxY = py[i];
            if (pz[i] < minZ) minZ = pz[i];
            if (pz[i] > maxZ) maxZ = pz[i];
            cnt++;
        }
        if (cnt == 0) {
            bb.putFloat(sphereOff, 0f);
            bb.putFloat(sphereOff + 4, 0f);
            bb.putFloat(sphereOff + 8, 0f);
            bb.putFloat(sphereOff + 12, 0f);
            return;
        }
        float cx = 0.5f * (minX + maxX);
        float cy = 0.5f * (minY + maxY);
        float cz = 0.5f * (minZ + maxZ);
        double maxR2 = 0.0;
        for (int i = 0; i < nv; i++) {
            if (aliveOrNull != null && !aliveOrNull[i]) continue;
            double dx = px[i] - cx, dy = py[i] - cy, dz = pz[i] - cz;
            double d2 = dx * dx + dy * dy + dz * dz;
            if (d2 > maxR2) maxR2 = d2;
        }
        float radius = (float) (Math.sqrt(maxR2) * 1.001);
        bb.putFloat(sphereOff, cx);
        bb.putFloat(sphereOff + 4, cy);
        bb.putFloat(sphereOff + 8, cz);
        bb.putFloat(sphereOff + 12, radius);
    }

    private static void recomputeNormalsAndTangents(
            ByteBuffer bb,
            int vBufOff,
            int vertSize,
            long vdesc,
            int nv,
            float[] px,
            float[] py,
            float[] pz,
            float[] uvU,
            float[] uvV,
            List<int[]> tris) {
        int normOff = ((int) (vdesc >>> 16) & 0xF) * 4;
        int tangOff = ((int) (vdesc >>> 20) & 0xF) * 4;
        boolean hasNorm = hasAttr(vdesc, VF_NORMAL) && normOff + 4 <= vertSize;
        if (!hasNorm) return;
        boolean hasTang = hasAttr(vdesc, VF_TANGENT) && tangOff + 4 <= vertSize && uvU != null && uvV != null;
        boolean fullPos = isFullPosFormat(vdesc);

        double[] nx = new double[nv], ny = new double[nv], nz = new double[nv];
        double[] tx = hasTang ? new double[nv] : null;
        double[] ty = hasTang ? new double[nv] : null;
        double[] tz = hasTang ? new double[nv] : null;
        double[] btx = hasTang ? new double[nv] : null;
        double[] bty = hasTang ? new double[nv] : null;
        double[] btz = hasTang ? new double[nv] : null;

        for (int[] t : tris) {
            int i0 = t[0], i1 = t[1], i2 = t[2];
            double e1x = px[i1] - px[i0], e1y = py[i1] - py[i0], e1z = pz[i1] - pz[i0];
            double e2x = px[i2] - px[i0], e2y = py[i2] - py[i0], e2z = pz[i2] - pz[i0];
            double cx = e1y * e2z - e1z * e2y;
            double cy = e1z * e2x - e1x * e2z;
            double cz = e1x * e2y - e1y * e2x;
            double area2 = Math.sqrt(cx * cx + cy * cy + cz * cz);
            if (area2 < 1e-12) continue;

            nx[i0] += cx; ny[i0] += cy; nz[i0] += cz;
            nx[i1] += cx; ny[i1] += cy; nz[i1] += cz;
            nx[i2] += cx; ny[i2] += cy; nz[i2] += cz;

            if (hasTang) {
                double du1 = uvU[i1] - uvU[i0], dv1 = uvV[i1] - uvV[i0];
                double du2 = uvU[i2] - uvU[i0], dv2 = uvV[i2] - uvV[i0];
                double det = du1 * dv2 - du2 * dv1;
                if (Math.abs(det) > 1e-12) {
                    double invDet = 1.0 / det;
                    double fx = (e1x * dv2 - e2x * dv1) * invDet;
                    double fy = (e1y * dv2 - e2y * dv1) * invDet;
                    double fz = (e1z * dv2 - e2z * dv1) * invDet;
                    double flen = Math.sqrt(fx * fx + fy * fy + fz * fz);
                    if (flen > 1e-12) {
                        double s = area2 / flen;
                        tx[i0] += fx * s; ty[i0] += fy * s; tz[i0] += fz * s;
                        tx[i1] += fx * s; ty[i1] += fy * s; tz[i1] += fz * s;
                        tx[i2] += fx * s; ty[i2] += fy * s; tz[i2] += fz * s;
                    }
                    double gx = (e2x * du1 - e1x * du2) * invDet;
                    double gy = (e2y * du1 - e1y * du2) * invDet;
                    double gz = (e2z * du1 - e1z * du2) * invDet;
                    double glen = Math.sqrt(gx * gx + gy * gy + gz * gz);
                    if (glen > 1e-12) {
                        double s = area2 / glen;
                        btx[i0] += gx * s; bty[i0] += gy * s; btz[i0] += gz * s;
                        btx[i1] += gx * s; bty[i1] += gy * s; btz[i1] += gz * s;
                        btx[i2] += gx * s; bty[i2] += gy * s; btz[i2] += gz * s;
                    }
                }
            }
        }

        for (int v = 0; v < nv; v++) {
            double nLen = Math.sqrt(nx[v] * nx[v] + ny[v] * ny[v] + nz[v] * nz[v]);
            if (nLen < 1e-12) continue;
            double ux = nx[v] / nLen, uy = ny[v] / nLen, uz = nz[v] / nLen;
            int vo = vBufOff + v * vertSize;
            bb.put(vo + normOff, packNormByte(ux));
            bb.put(vo + normOff + 1, packNormByte(uy));
            bb.put(vo + normOff + 2, packNormByte(uz));

            if (hasTang) {
                double dNT = ux * tx[v] + uy * ty[v] + uz * tz[v];
                double ox = tx[v] - ux * dNT;
                double oy = ty[v] - uy * dNT;
                double oz = tz[v] - uz * dNT;
                double tLen = Math.sqrt(ox * ox + oy * oy + oz * oz);
                if (tLen > 1e-12) {
                    ox /= tLen; oy /= tLen; oz /= tLen;
                    bb.put(vo + tangOff, packNormByte(ox));
                    bb.put(vo + tangOff + 1, packNormByte(oy));
                    bb.put(vo + tangOff + 2, packNormByte(oz));

                    double crX = uy * oz - uz * oy;
                    double crY = uz * ox - ux * oz;
                    double crZ = ux * oy - uy * ox;
                    double handed = (crX * btx[v] + crY * bty[v] + crZ * btz[v]) < 0.0 ? -1.0 : 1.0;
                    double bxVal = crX * handed, byVal = crY * handed, bzVal = crZ * handed;
                    if (fullPos) {
                        bb.putFloat(vo + 12, (float) bxVal);
                    } else {
                        bb.putShort(vo + 6, floatToHalf((float) bxVal));
                    }
                    bb.put(vo + normOff + 3, packNormByte(byVal));
                    bb.put(vo + tangOff + 3, packNormByte(bzVal));
                }
            }
        }
    }

    private static byte packNormByte(double c) {
        double scaled = (c + 1.0) * 127.5;
        if (scaled < 0.0) scaled = 0.0;
        if (scaled > 255.0) scaled = 255.0;
        return (byte) Math.round(scaled);
    }

    /* ==================== Structural NIF Validator (for Tests & Diagnostics) ==================== */

    public static NifAuditResult auditNifBytes(byte[] bytes) {
        NifAuditResult rep = new NifAuditResult();
        if (bytes == null) {
            rep.error = "NIF bytes null";
            return rep;
        }
        rep.fileBytes = bytes.length;
        try {
            ParsedNif nif = parseNifHeader(bytes);
            rep.totalBlocks = nif.numBlocks;
            int blocksEnd = nif.blockOffsets[nif.numBlocks - 1] + nif.blockSizes[nif.numBlocks - 1];
            ByteBuffer bb = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN);
            int numRoots = bb.getInt(blocksEnd);
            rep.parsedEndOffset = blocksEnd + 4 + numRoots * 4;
            if (rep.parsedEndOffset != bytes.length) {
                rep.error = "Footer EOF mismatch: " + rep.parsedEndOffset + " != " + bytes.length;
                return rep;
            }

            for (int bi = 0; bi < nif.numBlocks; bi++) {
                String bt = nif.blockTypes[nif.typeIndices[bi]];
                if (!isTriShapeType(bt)) continue;
                NifShapeAudit sa = new NifShapeAudit();
                sa.blockType = bt;
                int base = nif.blockOffsets[bi];
                bb.position(base);
                int nameIdx = bb.getInt();
                sa.name = (nameIdx >= 0 && nameIdx < nif.strings.length) ? nif.strings[nameIdx] : "";
                int ne = bb.getInt();
                bb.position(bb.position() + ne * 4 + 4 + 4 + 52 + 4 + 16);
                int skinRef = bb.getInt();
                bb.getInt(); bb.getInt();
                long vdesc = bb.getLong();
                int afterVdesc = bb.position();

                if (skinRef >= 0) {
                    sa.skinned = true;
                    bb.position(nif.blockOffsets[skinRef] + 4);
                    int partRef = bb.getInt();
                    int partOff = nif.blockOffsets[partRef];
                    bb.position(partOff);
                    int numParts = bb.getInt();
                    int dataSize = bb.getInt();
                    int vertSize = bb.getInt();
                    long pvdesc = bb.getLong();
                    int nv = dataSize / vertSize;
                    sa.vertexCount = nv;
                    auditVertexBuffer(bb, partOff + 20, vertSize, pvdesc, nv, sa);

                    int po = partOff + 20 + dataSize;
                    for (int pi = 0; pi < numParts; pi++) {
                        int pnv = bb.getShort(po) & 0xFFFF;
                        int pnt = bb.getShort(po + 2) & 0xFFFF;
                        int pnb = bb.getShort(po + 4) & 0xFFFF;
                        int pns = bb.getShort(po + 6) & 0xFFFF;
                        int pnw = bb.getShort(po + 8) & 0xFFFF;
                        po += 10 + pnb * 2;
                        if (bb.get(po++) != 0) po += pnv * 2;
                        if (bb.get(po++) != 0) po += pnv * pnw * 4;
                        int stripSum = 0;
                        for (int si = 0; si < pns; si++) { stripSum += bb.getShort(po) & 0xFFFF; po += 2; }
                        if (bb.get(po++) != 0) po += (pns > 0) ? (stripSum * 2) : (pnt * 6);
                        if (bb.get(po++) != 0) po += pnv * pnw;
                        if (po + 10 + pnt * 6 <= partOff + nif.blockSizes[partRef]) {
                            po += 10;
                            for (int ti = 0; ti < pnt; ti++) {
                                int a = bb.getShort(po + ti * 6) & 0xFFFF;
                                int b = bb.getShort(po + ti * 6 + 2) & 0xFFFF;
                                int c = bb.getShort(po + ti * 6 + 4) & 0xFFFF;
                                if (a == 0 && b == 0 && c == 0) sa.zappedTris++;
                                else sa.activeTris++;
                            }
                            sa.triCount += pnt;
                            po += pnt * 6;
                        }
                    }
                } else {
                    int nt = bb.getShort(afterVdesc) & 0xFFFF;
                    int nv = bb.getShort(afterVdesc + 2) & 0xFFFF;
                    int vsize = (int) (vdesc & 0xF) * 4;
                    sa.vertexCount = nv;
                    sa.triCount = nt;
                    auditVertexBuffer(bb, afterVdesc + 8, vsize, vdesc, nv, sa);
                    int triOff = afterVdesc + 8 + nv * vsize;
                    if (triOff + nt * 6 <= base + nif.blockSizes[bi]) {
                        for (int ti = 0; ti < nt; ti++) {
                            int a = bb.getShort(triOff + ti * 6) & 0xFFFF;
                            int b = bb.getShort(triOff + ti * 6 + 2) & 0xFFFF;
                            int c = bb.getShort(triOff + ti * 6 + 4) & 0xFFFF;
                            if (a == 0 && b == 0 && c == 0) sa.zappedTris++;
                            else sa.activeTris++;
                        }
                    }
                }
                rep.shapes.add(sa);
            }
            rep.valid = true;
        } catch (Exception e) {
            rep.error = e.getMessage() == null ? e.getClass().getSimpleName() : e.getMessage();
        }
        return rep;
    }

    private static void auditVertexBuffer(
            ByteBuffer bb, int vBufOff, int vertSize, long vdesc, int nv, NifShapeAudit sa) {
        boolean fullPos = isFullPosFormat(vdesc);
        int normOff = ((int) (vdesc >>> 16) & 0xF) * 4;
        int tangOff = ((int) (vdesc >>> 20) & 0xF) * 4;
        boolean hasNorm = hasAttr(vdesc, VF_NORMAL) && normOff + 4 <= vertSize;
        boolean hasTang = hasAttr(vdesc, VF_TANGENT) && tangOff + 4 <= vertSize;

        for (int v = 0; v < nv; v++) {
            int vo = vBufOff + v * vertSize;
            float x = fullPos ? bb.getFloat(vo) : halfToFloat(bb.getShort(vo));
            float y = fullPos ? bb.getFloat(vo + 4) : halfToFloat(bb.getShort(vo + 2));
            float z = fullPos ? bb.getFloat(vo + 8) : halfToFloat(bb.getShort(vo + 4));
            if (Float.isNaN(x) || Float.isInfinite(x)
                    || Float.isNaN(y) || Float.isInfinite(y)
                    || Float.isNaN(z) || Float.isInfinite(z)) {
                sa.allFinite = false;
            }
            if (hasNorm) {
                double nx = ((bb.get(vo + normOff) & 0xFF) / 255.0) * 2.0 - 1.0;
                double ny = ((bb.get(vo + normOff + 1) & 0xFF) / 255.0) * 2.0 - 1.0;
                double nz = ((bb.get(vo + normOff + 2) & 0xFF) / 255.0) * 2.0 - 1.0;
                double nLen = Math.sqrt(nx * nx + ny * ny + nz * nz);
                if (nLen < sa.minNormalLen) sa.minNormalLen = nLen;
                if (nLen > sa.maxNormalLen) sa.maxNormalLen = nLen;
                sa.checkedNormals++;
                if (hasTang) {
                    double tx = ((bb.get(vo + tangOff) & 0xFF) / 255.0) * 2.0 - 1.0;
                    double ty = ((bb.get(vo + tangOff + 1) & 0xFF) / 255.0) * 2.0 - 1.0;
                    double tz = ((bb.get(vo + tangOff + 2) & 0xFF) / 255.0) * 2.0 - 1.0;
                    double dot = Math.abs(nx * tx + ny * ty + nz * tz);
                    if (dot > sa.maxNormalTangentDot) sa.maxNormalTangentDot = dot;
                    sa.checkedTangents++;
                }
            }
        }
    }

    /* ==================== Lookup, Math & File Helpers ==================== */

    private static double resolveSliderWeight(SliderDef sl, SliderPreset preset, int weightMode) {
        String key = sl.name.toLowerCase(Locale.ROOT);
        if (weightMode == 0) {
            Double pv = preset != null ? preset.smallValues.get(key) : null;
            return pv != null ? pv : sl.smallDefault;
        }
        Double pv = preset != null ? preset.bigValues.get(key) : null;
        return pv != null ? pv : sl.bigDefault;
    }

    private static double resolveEffectiveSliderWeight(SliderDef sl, SliderPreset preset, int weightMode) {
        double raw = resolveSliderWeight(sl, preset, weightMode) / 100.0;
        return sl.invert ? (1.0 - raw) : raw;
    }

    private static File resolveSourceNif(WorkspaceScan scan, SliderSetDef ss) {
        String df = normalizeDataRel(ss.dataFolder);
        String sf = normalizeDataRel(ss.sourceFile);
        if (!df.isEmpty() && !sf.isEmpty()) {
            File hit = scan.shapeDataIndexLower.get((df + "/" + sf).toLowerCase(Locale.ROOT));
            if (hit != null && hit.isFile()) return hit;
        }
        if (!sf.isEmpty()) {
            File hit = scan.shapeDataIndexLower.get(sf.toLowerCase(Locale.ROOT));
            if (hit != null && hit.isFile()) return hit;
            hit = scan.shapeDataLeafLower.get(new File(sf).getName().toLowerCase(Locale.ROOT));
            if (hit != null && hit.isFile()) return hit;
        }
        return null;
    }

    private static OsdDiffBlock loadOsdBlock(
            WorkspaceScan scan,
            SliderSetDef ss,
            ShapeDef shapeDef,
            SliderDataRef dr,
            Map<File, Map<String, OsdDiffBlock>> osdCache) throws IOException {
        if (dr.osdFile.isEmpty() || dr.osdBlock.isEmpty()) return null;
        File osdFile = null;
        String fileNorm = normalizeDataRel(dr.osdFile).toLowerCase(Locale.ROOT);
        String setDf = normalizeDataRel(ss.dataFolder).toLowerCase(Locale.ROOT);
        String shapeDf = normalizeDataRel(shapeDef.dataFolder).toLowerCase(Locale.ROOT);

        if (dr.local && !setDf.isEmpty()) {
            osdFile = scan.shapeDataIndexLower.get(setDf + "/" + fileNorm);
        }
        if (osdFile == null && !dr.local && !shapeDf.isEmpty()) {
            osdFile = scan.shapeDataIndexLower.get(shapeDf + "/" + fileNorm);
        }
        if (osdFile == null && !setDf.isEmpty()) {
            osdFile = scan.shapeDataIndexLower.get(setDf + "/" + fileNorm);
        }
        if (osdFile == null) {
            osdFile = scan.shapeDataIndexLower.get(fileNorm);
        }
        if (osdFile == null) {
            osdFile = scan.shapeDataLeafLower.get(new File(fileNorm).getName().toLowerCase(Locale.ROOT));
        }
        if (osdFile == null || !osdFile.isFile()) return null;

        Map<String, OsdDiffBlock> map = osdCache.get(osdFile);
        if (map == null) {
            map = parseOsdFile(osdFile);
            osdCache.put(osdFile, map);
        }
        return map.get(dr.osdBlock);
    }

    private static boolean isTriShapeType(String bt) {
        return "BSTriShape".equals(bt)
                || "BSDynamicTriShape".equals(bt)
                || "BSSubIndexTriShape".equals(bt);
    }

    private static boolean hasAttr(long vdesc, int flag) {
        return (((vdesc >>> 44) & 0x3FFL) & flag) != 0;
    }

    private static boolean isFullPosFormat(long vdesc) {
        int uvOff = ((int) (vdesc >>> 8) & 0xF) * 4;
        return uvOff >= 16 || hasAttr(vdesc, VF_SKINNED) || hasAttr(vdesc, VF_FULLPREC);
    }

    public static float halfToFloat(short hbits) {
        int h = hbits & 0xFFFF;
        int mant = h & 0x03FF;
        int exp = h & 0x7C00;
        if (exp == 0x7C00) {
            exp = 0x3FC00;
        } else if (exp != 0) {
            exp += 0x1C000;
            if (mant == 0 && exp > 0x1C400) {
                return Float.intBitsToFloat(((h & 0x8000) << 16) | (exp << 13));
            }
        } else if (mant != 0) {
            exp = 0x1C400;
            do {
                mant <<= 1;
                exp -= 0x400;
            } while ((mant & 0x400) == 0);
            mant &= 0x3FF;
        }
        return Float.intBitsToFloat(((h & 0x8000) << 16) | ((exp | mant) << 13));
    }

    public static short floatToHalf(float fval) {
        int fbits = Float.floatToIntBits(fval);
        int sign = (fbits >>> 16) & 0x8000;
        int val = (fbits & 0x7FFFFFFF) + 0x1000;
        if (val >= 0x47800000) {
            if ((fbits & 0x7FFFFFFF) >= 0x47800000) {
                if (val < 0x7F800000) return (short) (sign | 0x7C00);
                return (short) (sign | 0x7C00 | ((fbits & 0x007FFFFF) >>> 13));
            }
            return (short) (sign | 0x7BFF);
        }
        if (val >= 0x38800000) return (short) (sign | ((val - 0x38000000) >>> 13));
        if (val < 0x33000000) return (short) sign;
        val = (fbits & 0x7FFFFFFF) >>> 23;
        return (short) (sign | ((((fbits & 0x7FFFFF) | 0x800000) + (0x800000 >>> (val - 102))) >>> (126 - val)));
    }

    private static void findBodySlideRoots(File dir, List<File> out) {
        File[] kids = dir.listFiles();
        if (kids == null) return;
        Arrays.sort(kids);
        for (File k : kids) {
            if (!k.isDirectory()) continue;
            if ("calientetools".equalsIgnoreCase(k.getName())) {
                out.addAll(findAllChildrenCI(k, "BodySlide"));
            } else if ("bodyslide".equalsIgnoreCase(k.getName())) {
                out.add(k);
            } else {
                findBodySlideRoots(k, out);
            }
        }
    }

    private static List<File> findAllChildrenCI(File dir, String targetName) {
        List<File> out = new ArrayList<>();
        if (dir == null || !dir.isDirectory()) return out;
        File[] list = dir.listFiles();
        if (list == null) return out;
        Arrays.sort(list);
        for (File f : list) {
            if (f.isDirectory() && f.getName().equalsIgnoreCase(targetName)) {
                out.add(f);
            }
        }
        return out;
    }

    private static File findChildCI(File dir, String targetName) {
        File direct = new File(dir, targetName);
        if (direct.exists()) return direct;
        File[] list = dir.listFiles();
        if (list == null) return null;
        for (File f : list) {
            if (f.getName().equalsIgnoreCase(targetName)) return f;
        }
        return null;
    }

    private static void indexShapeDataRecursive(
            File dir, String prefix, Map<String, File> relMap, Map<String, File> leafMap) {
        File[] list = dir.listFiles();
        if (list == null) return;
        Arrays.sort(list);
        for (File f : list) {
            if (f.isDirectory()) {
                String next = prefix.isEmpty() ? f.getName() : (prefix + "/" + f.getName());
                indexShapeDataRecursive(f, next, relMap, leafMap);
            } else {
                String low = f.getName().toLowerCase(Locale.ROOT);
                if (low.endsWith(".nif") || low.endsWith(".osd")) {
                    String rel = (prefix.isEmpty() ? f.getName() : (prefix + "/" + f.getName())).toLowerCase(Locale.ROOT);
                    relMap.put(rel, f);
                    if (!leafMap.containsKey(low)) leafMap.put(low, f);
                }
            }
        }
    }

    private static void collectFilesByExt(File dir, String extLower, List<File> out) {
        File[] list = dir.listFiles();
        if (list == null) return;
        Arrays.sort(list);
        for (File f : list) {
            if (f.isDirectory()) collectFilesByExt(f, extLower, out);
            else if (f.getName().toLowerCase(Locale.ROOT).endsWith(extLower)) out.add(f);
        }
    }

    private static String normalizeDataRel(String raw) {
        if (raw == null) return "";
        String s = raw.trim().replace('\\', '/');
        while (s.startsWith("/")) s = s.substring(1);
        while (s.endsWith("/")) s = s.substring(0, s.length() - 1);
        return s;
    }

    private static String normalizeSafeDataSubdir(String raw) throws IOException {
        String s = normalizeDataRel(raw);
        if (s.isEmpty()) return "";
        if (s.indexOf(':') >= 0) throw new IOException("Ungueltiger Pfad: " + raw);
        String[] parts = s.split("/", -1);
        StringBuilder sb = new StringBuilder();
        for (String p : parts) {
            if (p.isEmpty() || ".".equals(p)) continue;
            if ("..".equals(p)) throw new IOException("Pfad traversal nicht erlaubt: " + raw);
            if (sb.length() > 0) sb.append('/');
            sb.append(p);
        }
        return sb.toString();
    }

    private static File safeJoinRel(File root, String rel) throws IOException {
        File canonRoot = root.getCanonicalFile();
        File dst = new File(canonRoot, rel).getCanonicalFile();
        String prefix = canonRoot.getPath() + File.separator;
        if (!dst.getPath().startsWith(prefix)) {
            throw new IOException("Zielpfad ausserhalb Output-Ordner: " + rel);
        }
        return dst;
    }

    private static void writeBytesAtomic(File dst, byte[] data) throws IOException {
        File parent = dst.getParentFile();
        if (parent != null && !parent.isDirectory() && !parent.mkdirs()) {
            throw new IOException("Kann Verzeichnis nicht erstellen: " + parent);
        }
        Se64ConfigStore.atomicWrite(dst, data);
    }

    private static byte[] readFileBounded(File f, int maxBytes) throws IOException {
        long sz = f.length();
        if (sz <= 0 || sz > maxBytes) {
            throw new IOException("Datei zu gross oder leer (" + sz + " B): " + f.getName());
        }
        byte[] out = new byte[(int) sz];
        try (FileInputStream fis = new FileInputStream(f)) {
            int got = 0;
            while (got < out.length) {
                int r = fis.read(out, got, out.length - got);
                if (r < 0) break;
                got += r;
            }
            if (got != out.length) throw new IOException("Unerwartetes EOF bei " + f.getName());
        }
        return out;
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

    private static Document parseXmlDom(byte[] xmlBytes) throws Exception {
        String xml = Se64FomodParser.decodeXmlBytes(xmlBytes);
        DocumentBuilderFactory dbf = DocumentBuilderFactory.newInstance();
        dbf.setNamespaceAware(false);
        try { dbf.setFeature("http://apache.org/xml/features/disallow-doctype-decl", true); } catch (Throwable ignore) {}
        try { dbf.setFeature("http://xml.org/sax/features/external-general-entities", false); } catch (Throwable ignore) {}
        try { dbf.setFeature("http://xml.org/sax/features/external-parameter-entities", false); } catch (Throwable ignore) {}
        try { dbf.setExpandEntityReferences(false); } catch (Throwable ignore) {}
        DocumentBuilder db = dbf.newDocumentBuilder();
        return db.parse(new InputSource(new StringReader(xml)));
    }

    private static List<Element> childElems(Element parent, String localLower) {
        List<Element> list = new ArrayList<>();
        NodeList nl = parent.getChildNodes();
        for (int i = 0; i < nl.getLength(); i++) {
            Node n = nl.item(i);
            if (n instanceof Element) {
                String tag = n.getNodeName().toLowerCase(Locale.ROOT);
                int colon = tag.indexOf(':');
                if (colon >= 0) tag = tag.substring(colon + 1);
                if (localLower.equals(tag)) list.add((Element) n);
            }
        }
        return list;
    }

    private static Element firstChildElem(Element parent, String localLower) {
        List<Element> list = childElems(parent, localLower);
        return list.isEmpty() ? null : list.get(0);
    }

    private static String firstChildText(Element parent, String localLower) {
        Element el = firstChildElem(parent, localLower);
        return el == null ? "" : textOf(el);
    }

    private static String textOf(Element el) {
        String t = el.getTextContent();
        return t == null ? "" : t.trim();
    }

    private static String attr(Element el, String attrName) {
        if (el == null) return "";
        if (el.hasAttribute(attrName)) return el.getAttribute(attrName).trim();
        if (el.hasAttributes()) {
            for (int i = 0; i < el.getAttributes().getLength(); i++) {
                Node a = el.getAttributes().item(i);
                if (a.getNodeName().equalsIgnoreCase(attrName)) {
                    String v = a.getNodeValue();
                    return v == null ? "" : v.trim();
                }
            }
        }
        return "";
    }

    private static double parseDoubleSafe(String s, double def) {
        if (s == null || s.trim().isEmpty()) return def;
        try { return Double.parseDouble(s.trim()); } catch (NumberFormatException e) { return def; }
    }
}

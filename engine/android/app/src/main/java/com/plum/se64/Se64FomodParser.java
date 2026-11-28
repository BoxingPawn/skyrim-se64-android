package com.plum.se64;

import org.w3c.dom.Document;
import org.w3c.dom.Element;
import org.w3c.dom.Node;
import org.w3c.dom.NodeList;
import org.xml.sax.InputSource;

import java.io.StringReader;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Collections;
import java.util.Comparator;
import java.util.LinkedHashMap;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

import javax.xml.parsers.DocumentBuilder;
import javax.xml.parsers.DocumentBuilderFactory;

/**
 * Pure-Java FOMOD ({@code fomod/ModuleConfig.xml} + {@code fomod/info.xml}) and BAIN package
 * parser, condition evaluator, and install-plan builder (zero {@code android.*} dependencies).
 */
public final class Se64FomodParser {
    private static final String GAME_VERSION = "1.6.1179";
    private static final Pattern NEXUS_URL_ID_RE =
            Pattern.compile("nexusmods\\.com/[^/]+/mods/(\\d+)", Pattern.CASE_INSENSITIVE);
    private static final Pattern BAIN_DIR_RE =
            Pattern.compile("^(\\d{2,3})[\\s._-]+(.+)$");

    private Se64FomodParser() {}

    public enum GroupType {
        SELECT_EXACTLY_ONE("Genau 1 Option w\u00E4hlen", "Select exactly 1 option"),
        SELECT_AT_MOST_ONE("Maximal 1 Option w\u00E4hlen", "Select at most 1 option"),
        SELECT_AT_LEAST_ONE("Mindestens 1 Option w\u00E4hlen", "Select at least 1 option"),
        SELECT_ANY("Beliebig viele Optionen", "Select any number of options"),
        SELECT_ALL("Alle Optionen erforderlich", "All options required");

        public final String labelDe;
        public final String labelEn;

        GroupType(String labelDe, String labelEn) {
            this.labelDe = labelDe;
            this.labelEn = labelEn;
        }

        public String label(boolean de) {
            return de ? labelDe : labelEn;
        }

        public static GroupType parse(String raw) {
            if (raw == null) return SELECT_ANY;
            String s = raw.trim().toLowerCase(Locale.ROOT);
            if ("selectexactlyone".equals(s)) return SELECT_EXACTLY_ONE;
            if ("selectatmostone".equals(s)) return SELECT_AT_MOST_ONE;
            if ("selectatleastone".equals(s)) return SELECT_AT_LEAST_ONE;
            if ("selectall".equals(s)) return SELECT_ALL;
            return SELECT_ANY;
        }
    }

    public enum PluginType {
        REQUIRED("Erforderlich", "Required"),
        RECOMMENDED("Empfohlen", "Recommended"),
        OPTIONAL("Optional", "Optional"),
        COULD_BE_USABLE("Bedingt nutzbar", "Could be usable"),
        NOT_USABLE("Nicht nutzbar", "Not usable");

        public final String labelDe;
        public final String labelEn;

        PluginType(String labelDe, String labelEn) {
            this.labelDe = labelDe;
            this.labelEn = labelEn;
        }

        public String label(boolean de) {
            return de ? labelDe : labelEn;
        }

        public static PluginType parse(String raw) {
            if (raw == null) return OPTIONAL;
            String s = raw.trim().toLowerCase(Locale.ROOT);
            if ("required".equals(s)) return REQUIRED;
            if ("recommended".equals(s)) return RECOMMENDED;
            if ("notusable".equals(s)) return NOT_USABLE;
            if ("couldbeusable".equals(s)) return COULD_BE_USABLE;
            return OPTIONAL;
        }
    }

    public static final class FomodInfo {
        public String name = "";
        public String author = "";
        public String version = "";
        public String website = "";
        public String description = "";
        public String nexusId = "";
    }

    public static final class FileSpec {
        public String source = "";
        public String destination = "";
        public boolean hasDestinationAttr;
        public boolean isFolder;
        public int priority;
        public boolean alwaysInstall;
        public boolean installIfUsable;
    }

    public interface Dependency {
    }

    public static final class CompositeDependency implements Dependency {
        public boolean operatorAnd = true;
        public final List<Dependency> children = new ArrayList<>();
    }

    public static final class FlagDependency implements Dependency {
        public String flag = "";
        public String value = "";
    }

    public static final class FileDependency implements Dependency {
        public String file = "";
        public String state = "Active";
    }

    public static final class GameDependency implements Dependency {
        public String version = "";
    }

    public static final class TypePattern {
        public Dependency dependency;
        public PluginType type = PluginType.OPTIONAL;
    }

    public static final class PluginOption {
        public String name = "";
        public String description = "";
        public String imagePath = "";
        public final List<FileSpec> files = new ArrayList<>();
        public final Map<String, String> conditionFlags = new LinkedHashMap<>();
        public PluginType defaultType = PluginType.OPTIONAL;
        public final List<TypePattern> typePatterns = new ArrayList<>();
    }

    public static final class OptionGroup {
        public String name = "";
        public GroupType type = GroupType.SELECT_ANY;
        public final List<PluginOption> plugins = new ArrayList<>();
    }

    public static final class InstallStep {
        public String name = "";
        public Dependency visible;
        public final List<OptionGroup> groups = new ArrayList<>();
    }

    public static final class CondInstallPattern {
        public Dependency dependency;
        public final List<FileSpec> files = new ArrayList<>();
    }

    public static final class FomodConfig {
        public String moduleName = "";
        public FomodInfo info = new FomodInfo();
        public Dependency moduleDependencies;
        public final List<FileSpec> requiredInstallFiles = new ArrayList<>();
        public final List<InstallStep> steps = new ArrayList<>();
        public final List<CondInstallPattern> conditionalFileInstalls = new ArrayList<>();
        public boolean isBainSynthetic;
        public String sourcePrefix = "";
    }

    public interface FileStateLookup {
        /** Must return "Active", "Inactive", or "Missing". */
        String getFileState(String filename);
    }

    public static final class CopyOp {
        public final String sourceArchivePath;
        public final String destDataRelPath;
        public final int priority;
        public final int seq;

        public CopyOp(String sourceArchivePath, String destDataRelPath, int priority, int seq) {
            this.sourceArchivePath = sourceArchivePath;
            this.destDataRelPath = destDataRelPath;
            this.priority = priority;
            this.seq = seq;
        }
    }

    /* ==================== XML Decoding & Parsing ==================== */

    public static String decodeXmlBytes(byte[] raw) {
        if (raw == null || raw.length == 0) return "";
        String s;
        if (raw.length >= 2 && (raw[0] & 0xFF) == 0xFF && (raw[1] & 0xFF) == 0xFE) {
            s = new String(raw, 2, raw.length - 2, StandardCharsets.UTF_16LE);
        } else if (raw.length >= 2 && (raw[0] & 0xFF) == 0xFE && (raw[1] & 0xFF) == 0xFF) {
            s = new String(raw, 2, raw.length - 2, StandardCharsets.UTF_16BE);
        } else if (raw.length >= 3 && (raw[0] & 0xFF) == 0xEF
                && (raw[1] & 0xFF) == 0xBB && (raw[2] & 0xFF) == 0xBF) {
            s = new String(raw, 3, raw.length - 3, StandardCharsets.UTF_8);
        } else if (raw.length >= 4 && raw[0] != 0 && raw[1] == 0 && raw[2] != 0 && raw[3] == 0) {
            s = new String(raw, StandardCharsets.UTF_16LE);
        } else if (raw.length >= 4 && raw[0] == 0 && raw[1] != 0 && raw[2] == 0 && raw[3] != 0) {
            s = new String(raw, StandardCharsets.UTF_16BE);
        } else {
            s = new String(raw, StandardCharsets.UTF_8);
        }
        if (!s.isEmpty() && s.charAt(0) == '\uFEFF') s = s.substring(1);
        int lt = s.indexOf('<');
        if (lt > 0) s = s.substring(lt);
        return s;
    }

    private static Document parseXmlDom(byte[] xmlBytes) throws Exception {
        String xml = decodeXmlBytes(xmlBytes);
        DocumentBuilderFactory dbf = DocumentBuilderFactory.newInstance();
        dbf.setNamespaceAware(false);
        try { dbf.setFeature("http://apache.org/xml/features/disallow-doctype-decl", true); } catch (Throwable ignore) {}
        try { dbf.setFeature("http://xml.org/sax/features/external-general-entities", false); } catch (Throwable ignore) {}
        try { dbf.setFeature("http://xml.org/sax/features/external-parameter-entities", false); } catch (Throwable ignore) {}
        try { dbf.setExpandEntityReferences(false); } catch (Throwable ignore) {}
        DocumentBuilder db = dbf.newDocumentBuilder();
        return db.parse(new InputSource(new StringReader(xml)));
    }

    public static FomodInfo parseInfoXml(byte[] xmlBytes) {
        FomodInfo info = new FomodInfo();
        if (xmlBytes == null || xmlBytes.length == 0) return info;
        try {
            Document doc = parseXmlDom(xmlBytes);
            Element root = doc.getDocumentElement();
            if (root == null) return info;
            info.name = firstChildText(root, "Name");
            info.author = firstChildText(root, "Author");
            info.version = firstChildText(root, "Version");
            info.website = firstChildText(root, "Website");
            info.description = firstChildText(root, "Description");
            if (!info.website.isEmpty()) {
                Matcher m = NEXUS_URL_ID_RE.matcher(info.website);
                if (m.find()) info.nexusId = m.group(1);
            }
        } catch (Exception ignore) {
            /* Graceful fallback: info.xml is purely descriptive metadata. */
        }
        return info;
    }

    public static FomodConfig parseModuleConfig(byte[] xmlBytes, FomodInfo info, String sourcePrefix) throws Exception {
        FomodConfig cfg = new FomodConfig();
        cfg.info = info != null ? info : new FomodInfo();
        cfg.sourcePrefix = normalizeArchivePrefix(sourcePrefix);

        Document doc = parseXmlDom(xmlBytes);
        Element root = doc.getDocumentElement();
        if (root == null) throw new IllegalArgumentException("Leeres FOMOD ModuleConfig.xml");

        cfg.moduleName = firstChildText(root, "moduleName");
        if (cfg.moduleName.isEmpty() && !cfg.info.name.isEmpty()) {
            cfg.moduleName = cfg.info.name;
        }
        Element modDeps = firstChildElem(root, "moduleDependencies");
        if (modDeps != null) {
            cfg.moduleDependencies = parseCompositeDep(modDeps);
        }

        Element reqFiles = firstChildElem(root, "requiredInstallFiles");
        if (reqFiles != null) {
            parseFilesList(reqFiles, cfg.requiredInstallFiles);
        }

        Element stepsElem = firstChildElem(root, "installSteps");
        if (stepsElem != null) {
            for (Element stepEl : childElems(stepsElem, "installStep")) {
                cfg.steps.add(parseInstallStep(stepEl));
            }
            applyOrderAttribute(stepsElem, cfg.steps, new NameGetter<InstallStep>() {
                @Override public String name(InstallStep s) { return s.name; }
            });
        }

        Element condElem = firstChildElem(root, "conditionalFileInstalls");
        if (condElem != null) {
            Element patternsEl = firstChildElem(condElem, "patterns");
            List<Element> patternEls = patternsEl != null
                    ? childElems(patternsEl, "pattern")
                    : childElems(condElem, "pattern");
            for (Element patEl : patternEls) {
                CondInstallPattern cp = new CondInstallPattern();
                Element depsEl = firstChildElem(patEl, "dependencies");
                if (depsEl != null) cp.dependency = parseCompositeDep(depsEl);
                Element filesEl = firstChildElem(patEl, "files");
                if (filesEl != null) parseFilesList(filesEl, cp.files);
                cfg.conditionalFileInstalls.add(cp);
            }
        }
        return cfg;
    }

    /**
     * Detects BAIN-structured packages (e.g. {@code 00 Core/...}, {@code 01 Dark/...}) when no
     * {@code fomod/ModuleConfig.xml} is present. Returns null if fewer than 2 numbered folders match.
     */
    public static FomodConfig detectBainOptions(List<String> archiveEntries, String fallbackName) {
        if (archiveEntries == null || archiveEntries.isEmpty()) return null;
        String stripPrefix = "";
        /* Detect a single non-BAIN wrapper directory containing numbered BAIN directories. */
        Set<String> topDirs = new LinkedHashSet<>();
        boolean topFiles = false;
        for (String raw : archiveEntries) {
            String p = normalizeArchiveRel(raw);
            if (p == null || isIgnoredBainTop(p)) continue;
            int slash = p.indexOf('/');
            if (slash < 0) {
                topFiles = true;
            } else {
                topDirs.add(p.substring(0, slash));
            }
        }
        if (!topFiles && topDirs.size() == 1) {
            String only = topDirs.iterator().next();
            if (!BAIN_DIR_RE.matcher(only).matches()
                    && !"data".equalsIgnoreCase(only)
                    && !"meshes".equalsIgnoreCase(only)
                    && !"textures".equalsIgnoreCase(only)) {
                stripPrefix = only + "/";
            }
        }

        Map<String, String> numberedFolders = new LinkedHashMap<>();
        for (String raw : archiveEntries) {
            String p = normalizeArchiveRel(raw);
            if (p == null) continue;
            if (!stripPrefix.isEmpty()) {
                if (!p.startsWith(stripPrefix)) continue;
                p = p.substring(stripPrefix.length());
            }
            if (isIgnoredBainTop(p)) continue;
            int slash = p.indexOf('/');
            if (slash <= 0) continue;
            String top = p.substring(0, slash);
            if (BAIN_DIR_RE.matcher(top).matches()) {
                numberedFolders.put(top.toLowerCase(Locale.ROOT), top);
            }
        }
        if (numberedFolders.size() < 2) return null;

        List<String> sortedDirs = new ArrayList<>(numberedFolders.values());
        Collections.sort(sortedDirs, new Comparator<String>() {
            @Override public int compare(String a, String b) {
                return a.compareToIgnoreCase(b);
            }
        });

        FomodConfig cfg = new FomodConfig();
        cfg.moduleName = fallbackName == null ? "BAIN-Paket" : fallbackName;
        cfg.isBainSynthetic = true;
        cfg.sourcePrefix = stripPrefix;

        InstallStep step = new InstallStep();
        step.name = "BAIN-Pakete ausw\u00E4hlen";
        OptionGroup group = new OptionGroup();
        group.name = "Verf\u00FCgbare Komponenten (" + sortedDirs.size() + ")";
        group.type = GroupType.SELECT_AT_LEAST_ONE;

        for (int i = 0; i < sortedDirs.size(); i++) {
            String dir = sortedDirs.get(i);
            Matcher m = BAIN_DIR_RE.matcher(dir);
            String nice = m.matches() ? (m.group(1) + " \u2014 " + m.group(2).trim()) : dir;
            PluginOption opt = new PluginOption();
            opt.name = nice;
            opt.description = "BAIN-Ordner: " + dir + "/";
            opt.defaultType = (i == 0 || dir.startsWith("00"))
                    ? PluginType.RECOMMENDED : PluginType.OPTIONAL;
            FileSpec fs = new FileSpec();
            fs.isFolder = true;
            fs.source = dir;
            fs.destination = "";
            fs.hasDestinationAttr = true;
            fs.priority = i;
            opt.files.add(fs);
            group.plugins.add(opt);
        }
        step.groups.add(group);
        cfg.steps.add(step);
        return cfg;
    }

    private static boolean isIgnoredBainTop(String rel) {
        String low = rel.toLowerCase(Locale.ROOT);
        return low.startsWith("__macosx/") || low.startsWith("fomod/")
                || low.equals("readme.txt") || low.equals("license.txt");
    }

    private static InstallStep parseInstallStep(Element stepEl) {
        InstallStep step = new InstallStep();
        step.name = attr(stepEl, "name");
        Element visEl = firstChildElem(stepEl, "visible");
        if (visEl != null) {
            step.visible = parseCompositeDep(visEl);
        }
        Element groupsEl = firstChildElem(stepEl, "optionalFileGroups");
        if (groupsEl != null) {
            for (Element gEl : childElems(groupsEl, "group")) {
                OptionGroup grp = new OptionGroup();
                grp.name = attr(gEl, "name");
                grp.type = GroupType.parse(attr(gEl, "type"));
                Element pluginsEl = firstChildElem(gEl, "plugins");
                if (pluginsEl != null) {
                    for (Element pEl : childElems(pluginsEl, "plugin")) {
                        grp.plugins.add(parsePluginOption(pEl));
                    }
                    applyOrderAttribute(pluginsEl, grp.plugins, new NameGetter<PluginOption>() {
                        @Override public String name(PluginOption o) { return o.name; }
                    });
                }
                step.groups.add(grp);
            }
            applyOrderAttribute(groupsEl, step.groups, new NameGetter<OptionGroup>() {
                @Override public String name(OptionGroup g) { return g.name; }
            });
        }
        return step;
    }

    private static PluginOption parsePluginOption(Element pEl) {
        PluginOption opt = new PluginOption();
        opt.name = attr(pEl, "name");
        opt.description = firstChildText(pEl, "description");
        Element imgEl = firstChildElem(pEl, "image");
        if (imgEl != null) opt.imagePath = normalizeArchiveRel(attr(imgEl, "path"));

        Element filesEl = firstChildElem(pEl, "files");
        if (filesEl != null) parseFilesList(filesEl, opt.files);

        Element flagsEl = firstChildElem(pEl, "conditionFlags");
        if (flagsEl != null) {
            for (Element fEl : childElems(flagsEl, "flag")) {
                String fname = attr(fEl, "name");
                String fval = textOf(fEl);
                if (!fname.isEmpty()) opt.conditionFlags.put(fname, fval);
            }
        }

        Element tdEl = firstChildElem(pEl, "typeDescriptor");
        if (tdEl != null) {
            Element typeEl = firstChildElem(tdEl, "type");
            if (typeEl != null) {
                opt.defaultType = PluginType.parse(attr(typeEl, "name"));
            } else {
                Element depTypeEl = firstChildElem(tdEl, "dependencyType");
                if (depTypeEl != null) {
                    Element defEl = firstChildElem(depTypeEl, "defaultType");
                    if (defEl != null) opt.defaultType = PluginType.parse(attr(defEl, "name"));
                    Element patsEl = firstChildElem(depTypeEl, "patterns");
                    List<Element> patList = patsEl != null
                            ? childElems(patsEl, "pattern")
                            : childElems(depTypeEl, "pattern");
                    for (Element patEl : patList) {
                        TypePattern tp = new TypePattern();
                        Element depsEl = firstChildElem(patEl, "dependencies");
                        if (depsEl != null) tp.dependency = parseCompositeDep(depsEl);
                        Element tEl = firstChildElem(patEl, "type");
                        if (tEl != null) tp.type = PluginType.parse(attr(tEl, "name"));
                        opt.typePatterns.add(tp);
                    }
                }
            }
        }
        return opt;
    }

    private static void parseFilesList(Element filesParent, List<FileSpec> out) {
        NodeList children = filesParent.getChildNodes();
        for (int i = 0; i < children.getLength(); i++) {
            Node n = children.item(i);
            if (!(n instanceof Element)) continue;
            Element el = (Element) n;
            String tag = tagName(el);
            boolean isFolder;
            if ("folder".equals(tag)) isFolder = true;
            else if ("file".equals(tag)) isFolder = false;
            else continue;

            String src = normalizeArchiveRel(attr(el, "source"));
            if (src == null) continue;
            boolean hasDestAttr = el.hasAttribute("destination");
            String dstRaw = hasDestAttr ? attr(el, "destination") : "";
            String dst = dstRaw.trim().replace('\\', '/');
            while (dst.startsWith("/")) dst = dst.substring(1);
            while (dst.endsWith("/")) dst = dst.substring(0, dst.length() - 1);

            FileSpec fs = new FileSpec();
            fs.isFolder = isFolder;
            fs.source = src;
            fs.hasDestinationAttr = hasDestAttr;
            fs.destination = hasDestAttr ? dst : src;
            String prioRaw = attr(el, "priority");
            if (!prioRaw.isEmpty()) {
                try { fs.priority = Integer.parseInt(prioRaw.trim()); } catch (NumberFormatException ignore) {}
            }
            fs.alwaysInstall = "true".equalsIgnoreCase(attr(el, "alwaysInstall"));
            fs.installIfUsable = "true".equalsIgnoreCase(attr(el, "installIfUsable"));
            out.add(fs);
        }
    }

    private static CompositeDependency parseCompositeDep(Element el) {
        CompositeDependency cd = new CompositeDependency();
        String op = attr(el, "operator");
        cd.operatorAnd = !"or".equalsIgnoreCase(op);
        NodeList nl = el.getChildNodes();
        for (int i = 0; i < nl.getLength(); i++) {
            Node n = nl.item(i);
            if (!(n instanceof Element)) continue;
            Element ch = (Element) n;
            String tag = tagName(ch);
            if ("dependencies".equals(tag) || "compositedependency".equals(tag)) {
                cd.children.add(parseCompositeDep(ch));
            } else if ("flagdependency".equals(tag)) {
                FlagDependency fd = new FlagDependency();
                fd.flag = attr(ch, "flag");
                fd.value = attr(ch, "value");
                cd.children.add(fd);
            } else if ("filedependency".equals(tag)) {
                FileDependency fd = new FileDependency();
                fd.file = attr(ch, "file");
                String st = attr(ch, "state");
                fd.state = st.isEmpty() ? "Active" : st;
                cd.children.add(fd);
            } else if ("gamedependency".equals(tag)) {
                GameDependency gd = new GameDependency();
                gd.version = attr(ch, "version");
                cd.children.add(gd);
            }
        }
        return cd;
    }

    /* ==================== Condition Evaluation & Wizard Helpers ==================== */

    public static boolean evaluateDependency(Dependency dep, Map<String, String> flags, FileStateLookup lookup) {
        if (dep == null) return true;
        if (dep instanceof CompositeDependency) {
            CompositeDependency cd = (CompositeDependency) dep;
            if (cd.children.isEmpty()) return true;
            if (cd.operatorAnd) {
                for (Dependency child : cd.children) {
                    if (!evaluateDependency(child, flags, lookup)) return false;
                }
                return true;
            } else {
                for (Dependency child : cd.children) {
                    if (evaluateDependency(child, flags, lookup)) return true;
                }
                return false;
            }
        }
        if (dep instanceof FlagDependency) {
            FlagDependency fd = (FlagDependency) dep;
            String cur = flags != null ? flags.get(fd.flag) : null;
            if (cur == null) cur = "";
            String want = fd.value == null ? "" : fd.value;
            return cur.equals(want);
        }
        if (dep instanceof FileDependency) {
            FileDependency fd = (FileDependency) dep;
            String actual = lookup != null ? lookup.getFileState(fd.file) : "Missing";
            if (actual == null) actual = "Missing";
            return actual.equalsIgnoreCase(fd.state);
        }
        if (dep instanceof GameDependency) {
            GameDependency gd = (GameDependency) dep;
            return compareVersionStrings(GAME_VERSION, gd.version) >= 0;
        }
        return true;
    }

    public static boolean isStepVisible(InstallStep step, Map<String, String> flags, FileStateLookup lookup) {
        if (step == null) return false;
        return step.visible == null || evaluateDependency(step.visible, flags, lookup);
    }

    public static PluginType resolvePluginType(PluginOption opt, Map<String, String> flags, FileStateLookup lookup) {
        if (opt == null) return PluginType.OPTIONAL;
        for (TypePattern tp : opt.typePatterns) {
            if (evaluateDependency(tp.dependency, flags, lookup)) {
                return tp.type;
            }
        }
        return opt.defaultType != null ? opt.defaultType : PluginType.OPTIONAL;
    }

    public static List<Set<Integer>> defaultSelectionsForStep(
            InstallStep step, Map<String, String> flags, FileStateLookup lookup) {
        List<Set<Integer>> result = new ArrayList<>();
        if (step == null) return result;
        for (OptionGroup grp : step.groups) {
            Set<Integer> sel = new LinkedHashSet<>();
            List<PluginType> types = new ArrayList<>(grp.plugins.size());
            for (PluginOption po : grp.plugins) {
                types.add(resolvePluginType(po, flags, lookup));
            }
            switch (grp.type) {
                case SELECT_ALL:
                    for (int i = 0; i < types.size(); i++) {
                        if (types.get(i) != PluginType.NOT_USABLE) sel.add(i);
                    }
                    break;
                case SELECT_EXACTLY_ONE:
                case SELECT_AT_MOST_ONE: {
                    int pick = pickSmartSingleOption(grp, types, lookup);
                    if (pick >= 0) sel.add(pick);
                    break;
                }
                case SELECT_AT_LEAST_ONE:
                case SELECT_ANY:
                default:
                    for (int i = 0; i < types.size(); i++) {
                        PluginType pt = types.get(i);
                        PluginOption po = grp.plugins.get(i);
                        if (pt == PluginType.REQUIRED || pt == PluginType.RECOMMENDED
                                || maybeEnableKnownCompatPatch(grp, po, pt, lookup)) {
                            sel.add(i);
                        }
                    }
                    if (grp.type == GroupType.SELECT_AT_LEAST_ONE && sel.isEmpty() && !types.isEmpty()) {
                        for (int i = 0; i < types.size(); i++) {
                            if (types.get(i) != PluginType.NOT_USABLE) { sel.add(i); break; }
                        }
                    }
                    break;
            }
            result.add(sel);
        }
        return result;
    }

    private static boolean isFileActive(FileStateLookup lookup, String... filenames) {
        if (lookup == null) return false;
        for (String fn : filenames) {
            if ("Active".equalsIgnoreCase(lookup.getFileState(fn))) return true;
        }
        return false;
    }

    private static boolean isRuntimeVersionSelector(OptionGroup grp) {
        String gn = grp.name.toLowerCase(Locale.ROOT);
        boolean grpHint = gn.contains("dll") || gn.contains("select game") || gn.contains("sse version")
                || gn.contains("gog version") || "game".equals(gn) || "version".equals(gn);
        int runtimeOpts = 0;
        for (PluginOption po : grp.plugins) {
            String ol = po.name.toLowerCase(Locale.ROOT);
            if (ol.contains("1.5.97") || ol.contains("1.6.1170") || ol.contains("1.6.1179")
                    || ol.contains("special edition gog") || ol.contains("skyrim vr")) {
                runtimeOpts++;
            }
        }
        return runtimeOpts >= 2 || (grpHint && runtimeOpts >= 1);
    }

    private static int scoreRuntimeOption(PluginOption po) {
        String ol = po.name.toLowerCase(Locale.ROOT);
        if (ol.contains("1.6.1179") || (ol.contains("gog") && !ol.contains("1.6.659") && !ol.contains("vr"))) {
            return 100;
        }
        if ((ol.contains("1.6.1170") || (ol.contains("anniversary") && !ol.contains("1.7.")))
                && !ol.contains("1.5.97") && !ol.contains("vr")) {
            return 80;
        }
        if (ol.contains("special edition") && !ol.contains("vr") && !ol.contains("1.5.97")) {
            return 50;
        }
        if (ol.contains("1.7.")) return 20;
        if (ol.contains("1.6.659")) return 10;
        if (ol.contains("1.5.97")) return -50;
        if (ol.contains("vr")) return -100;
        return 0;
    }

    private static int pickSmartSingleOption(
            OptionGroup grp, List<PluginType> types, FileStateLookup lookup) {
        for (int i = 0; i < types.size(); i++) {
            if (types.get(i) == PluginType.REQUIRED) return i;
        }

        int recIdx = -1;
        for (int i = 0; i < types.size(); i++) {
            if (types.get(i) == PluginType.RECOMMENDED) { recIdx = i; break; }
        }

        if (isRuntimeVersionSelector(grp)) {
            boolean recIs1597 = recIdx >= 0
                    && grp.plugins.get(recIdx).name.toLowerCase(Locale.ROOT).contains("1.5.97");
            if (recIdx < 0 || recIs1597) {
                int bestIdx = -1;
                int bestScore = Integer.MIN_VALUE;
                for (int i = 0; i < types.size(); i++) {
                    if (types.get(i) == PluginType.NOT_USABLE) continue;
                    int sc = scoreRuntimeOption(grp.plugins.get(i));
                    if (sc > bestScore) {
                        bestScore = sc;
                        bestIdx = i;
                    }
                }
                if (bestIdx >= 0 && bestScore > 0) return bestIdx;
            }
        }

        if (recIdx >= 0) return recIdx;
        if (grp.type != GroupType.SELECT_EXACTLY_ONE) return -1;

        /* Smart optional disambiguation when all usable options are static OPTIONAL. */
        boolean hasCbbe = false, hasUnp = false;
        boolean hasNoSos = false, hasSos = false;
        boolean hasVanillaOpt = false, hasHeelsOpt = false;
        boolean hasNormalOpt = false, hasSpidOpt = false;
        for (int i = 0; i < types.size(); i++) {
            if (types.get(i) == PluginType.NOT_USABLE) continue;
            String ol = grp.plugins.get(i).name.toLowerCase(Locale.ROOT);
            if (ol.contains("cbbe")) hasCbbe = true;
            if (ol.contains("unp")) hasUnp = true;
            if (ol.contains("no sos")) hasNoSos = true;
            else if (ol.contains("sos")) hasSos = true;
            if (ol.contains("heelssound")) hasHeelsOpt = true;
            else if (ol.contains("vanilla")) hasVanillaOpt = true;
            if (ol.contains("spid")) hasSpidOpt = true;
            else if (ol.contains("normal") || ol.contains("default")) hasNormalOpt = true;
        }
        if (hasCbbe && hasUnp && isFileActive(lookup, "CBBE.esp", "3BBB.esp")) {
            for (int i = 0; i < types.size(); i++) {
                if (types.get(i) != PluginType.NOT_USABLE
                        && grp.plugins.get(i).name.toLowerCase(Locale.ROOT).contains("cbbe")) {
                    return i;
                }
            }
        }
        if (hasNoSos && hasSos && !isFileActive(lookup,
                "Schlongs of Skyrim.esp", "Schlongs of Skyrim - Core.esm")) {
            for (int i = 0; i < types.size(); i++) {
                if (types.get(i) != PluginType.NOT_USABLE
                        && grp.plugins.get(i).name.toLowerCase(Locale.ROOT).contains("no sos")) {
                    return i;
                }
            }
        }
        if (hasVanillaOpt && hasHeelsOpt && !isFileActive(lookup, "HeelsSound.esm")) {
            for (int i = 0; i < types.size(); i++) {
                String ol = grp.plugins.get(i).name.toLowerCase(Locale.ROOT);
                if (types.get(i) != PluginType.NOT_USABLE && ol.contains("vanilla") && !ol.contains("heelssound")) {
                    return i;
                }
            }
        }
        if (hasNormalOpt && hasSpidOpt && !isFileActive(lookup, "po3_SpellPerkItemDistributor.dll")) {
            for (int i = 0; i < types.size(); i++) {
                String ol = grp.plugins.get(i).name.toLowerCase(Locale.ROOT);
                if (types.get(i) != PluginType.NOT_USABLE
                        && !ol.contains("spid") && (ol.contains("normal") || ol.contains("default"))) {
                    return i;
                }
            }
        }

        for (int i = 0; i < types.size(); i++) {
            if (types.get(i) != PluginType.NOT_USABLE) return i;
        }
        return types.isEmpty() ? -1 : 0;
    }

    private static boolean maybeEnableKnownCompatPatch(
            OptionGroup grp, PluginOption po, PluginType pt, FileStateLookup lookup) {
        if (pt != PluginType.OPTIONAL || !po.typePatterns.isEmpty() || lookup == null) return false;
        String gn = grp.name.toLowerCase(Locale.ROOT);
        if (!(gn.contains("patch") || gn.contains("compat") || gn.contains("ussep") || gn.contains("addon"))) {
            return false;
        }
        String on = po.name.trim().toLowerCase(Locale.ROOT);
        if (("ussep".equals(on) || "ussep patch".equals(on)
                || "unofficial skyrim special edition patch".equals(on))
                && isFileActive(lookup, "Unofficial Skyrim Special Edition Patch.esp")) {
            return true;
        }
        if (on.contains("rs children") && !on.contains("bruma")
                && isFileActive(lookup, "RSkyrimChildren.esm", "RSChildren.esp")) {
            return true;
        }
        if (("the joy of perspective".equals(on) || "joy of perspective".equals(on))
                && isFileActive(lookup, "Joy of Perspective.esp")) {
            return true;
        }
        if ((on.contains("gray cowl returns") || on.contains("grey cowl returns"))
                && isFileActive(lookup, "ccbgssse020-graycowl.esl", "ccBGSSSE020-GrayCowl.esl")) {
            return true;
        }
        if (on.contains("bittercup")
                && isFileActive(lookup, "cckrtsse001_altar.esl")) {
            return true;
        }
        if (on.contains("dawnfang")
                && isFileActive(lookup, "ccbgssse013-dawnfang.esl", "ccBGSSSE013-Dawnfang.esl")) {
            return true;
        }
        if (on.contains("skyrim sewers")
                && isFileActive(lookup, "SkyrimSewers.esp")) {
            return true;
        }
        if (on.contains("drinking fountains of skyrim")
                && isFileActive(lookup, "Drinking Fountains of Skyrim for SSE.esp")) {
            return true;
        }
        if ((on.contains("open cities skyrim") || "open cities".equals(on) || "ocs".equals(on))
                && isFileActive(lookup, "open cities skyrim.esp", "Open Cities Skyrim.esp")) {
            return true;
        }
        return ("aio fishing".equals(on) || "fishing patch".equals(on))
                && isFileActive(lookup, "ccBGSSSE001-Fish.esm");
    }

    public static String validateStepSelections(
            InstallStep step, List<Set<Integer>> groupSelections,
            Map<String, String> flags, FileStateLookup lookup) {
        if (step == null) return null;
        for (int g = 0; g < step.groups.size(); g++) {
            OptionGroup grp = step.groups.get(g);
            Set<Integer> sel = (groupSelections != null && g < groupSelections.size())
                    ? groupSelections.get(g) : Collections.<Integer>emptySet();
            int count = sel.size();
            boolean anyUsable = false;
            for (int p = 0; p < grp.plugins.size(); p++) {
                if (resolvePluginType(grp.plugins.get(p), flags, lookup) != PluginType.NOT_USABLE) {
                    anyUsable = true;
                    break;
                }
            }
            if (grp.type == GroupType.SELECT_EXACTLY_ONE && count != 1 && !grp.plugins.isEmpty()) {
                return "Gruppe \"" + grp.name + "\": Genau 1 Option muss gew\u00E4hlt sein.";
            }
            if (grp.type == GroupType.SELECT_AT_MOST_ONE && count > 1) {
                return "Gruppe \"" + grp.name + "\": Maximal 1 Option erlaubt.";
            }
            if (grp.type == GroupType.SELECT_AT_LEAST_ONE && count < 1 && anyUsable) {
                return "Gruppe \"" + grp.name + "\": Mindestens 1 Option ausw\u00E4hlen.";
            }
            for (int p = 0; p < grp.plugins.size(); p++) {
                if (resolvePluginType(grp.plugins.get(p), flags, lookup) == PluginType.REQUIRED && !sel.contains(p)) {
                    return "Gruppe \"" + grp.name + "\": Pflichtoption \"" + grp.plugins.get(p).name + "\" ist erforderlich.";
                }
            }
        }
        return null;
    }

    public static Map<String, String> collectFlagsUpToStep(
            FomodConfig cfg, int exclusiveStepIndex,
            List<List<Set<Integer>>> allSelections, FileStateLookup lookup) {
        Map<String, String> flags = new LinkedHashMap<>();
        if (cfg == null) return flags;
        int limit = Math.min(exclusiveStepIndex, cfg.steps.size());
        for (int s = 0; s < limit; s++) {
            InstallStep step = cfg.steps.get(s);
            if (!isStepVisible(step, flags, lookup)) continue;
            List<Set<Integer>> stepSel = (allSelections != null && s < allSelections.size())
                    ? allSelections.get(s) : defaultSelectionsForStep(step, flags, lookup);
            for (int g = 0; g < step.groups.size(); g++) {
                OptionGroup grp = step.groups.get(g);
                Set<Integer> chosen = g < stepSel.size() ? stepSel.get(g) : Collections.<Integer>emptySet();
                for (int pIdx : chosen) {
                    if (pIdx >= 0 && pIdx < grp.plugins.size()) {
                        flags.putAll(grp.plugins.get(pIdx).conditionFlags);
                    }
                }
            }
        }
        return flags;
    }

    /**
     * Expands {@code requiredInstallFiles}, selected step options, and matching
     * {@code conditionalFileInstalls} against {@code allArchiveEntries} in exact FOMOD priority order.
     */
    public static List<CopyOp> buildInstallPlan(
            FomodConfig cfg,
            List<List<Set<Integer>>> allSelections,
            List<String> allArchiveEntries,
            FileStateLookup lookup) {
        List<CopyOp> rawOps = new ArrayList<>();
        if (cfg == null || allArchiveEntries == null) return rawOps;

        Map<String, String> lowerToActualEntry = new LinkedHashMap<>();
        for (String raw : allArchiveEntries) {
            String norm = normalizeArchiveRel(raw);
            if (norm != null) {
                lowerToActualEntry.put(norm.toLowerCase(Locale.ROOT), norm);
            }
        }

        int[] seqCounter = {0};
        for (FileSpec fs : cfg.requiredInstallFiles) {
            expandFileSpec(fs, cfg.sourcePrefix, lowerToActualEntry, rawOps, seqCounter);
        }

        Map<String, String> flags = new LinkedHashMap<>();
        for (int s = 0; s < cfg.steps.size(); s++) {
            InstallStep step = cfg.steps.get(s);
            if (!isStepVisible(step, flags, lookup)) continue;
            List<Set<Integer>> stepSel = (allSelections != null && s < allSelections.size())
                    ? allSelections.get(s) : defaultSelectionsForStep(step, flags, lookup);
            for (int g = 0; g < step.groups.size(); g++) {
                OptionGroup grp = step.groups.get(g);
                Set<Integer> chosen = (stepSel != null && g < stepSel.size())
                        ? stepSel.get(g) : Collections.<Integer>emptySet();
                for (int p = 0; p < grp.plugins.size(); p++) {
                    if (!chosen.contains(p)) continue;
                    PluginOption opt = grp.plugins.get(p);
                    flags.putAll(opt.conditionFlags);
                    for (FileSpec fs : opt.files) {
                        expandFileSpec(fs, cfg.sourcePrefix, lowerToActualEntry, rawOps, seqCounter);
                    }
                }
            }
        }

        for (CondInstallPattern pat : cfg.conditionalFileInstalls) {
            if (evaluateDependency(pat.dependency, flags, lookup)) {
                for (FileSpec fs : pat.files) {
                    expandFileSpec(fs, cfg.sourcePrefix, lowerToActualEntry, rawOps, seqCounter);
                }
            }
        }

        Collections.sort(rawOps, new Comparator<CopyOp>() {
            @Override public int compare(CopyOp a, CopyOp b) {
                int p = Integer.compare(a.priority, b.priority);
                return p != 0 ? p : Integer.compare(a.seq, b.seq);
            }
        });

        /* Resolve destination collisions deterministically: highest priority (later seq) wins. */
        Map<String, CopyOp> winnerByDest = new LinkedHashMap<>();
        for (CopyOp op : rawOps) {
            if (op.destDataRelPath == null || op.destDataRelPath.isEmpty()) continue;
            winnerByDest.put(op.destDataRelPath.toLowerCase(Locale.ROOT), op);
        }
        return new ArrayList<>(winnerByDest.values());
    }

    /**
     * Computes default FOMOD selections and builds an install plan, falling back to the first usable
     * primary option if all options in a step/group were marked {@code Optional} and produced 0 files.
     */
    public static List<CopyOp> buildAutoDefaultInstallPlan(
            FomodConfig cfg,
            List<String> allArchiveEntries,
            FileStateLookup lookup) {
        if (cfg == null || allArchiveEntries == null) return new ArrayList<>();
        List<List<Set<Integer>>> allSelections = new ArrayList<>();
        for (int s = 0; s < cfg.steps.size(); s++) {
            Map<String, String> flags = collectFlagsUpToStep(cfg, s, allSelections, lookup);
            allSelections.add(defaultSelectionsForStep(cfg.steps.get(s), flags, lookup));
        }
        List<CopyOp> plan = buildInstallPlan(cfg, allSelections, allArchiveEntries, lookup);
        if (!plan.isEmpty() || cfg.steps.isEmpty()) return plan;

        for (int s = 0; s < cfg.steps.size(); s++) {
            InstallStep step = cfg.steps.get(s);
            Map<String, String> flags = collectFlagsUpToStep(cfg, s, allSelections, lookup);
            if (!isStepVisible(step, flags, lookup)) continue;
            for (int g = 0; g < step.groups.size(); g++) {
                if (!allSelections.get(s).get(g).isEmpty()) continue;
                OptionGroup grp = step.groups.get(g);
                int pick = -1;
                int flagFallback = -1;
                for (int p = 0; p < grp.plugins.size(); p++) {
                    PluginOption po = grp.plugins.get(p);
                    if (resolvePluginType(po, flags, lookup) == PluginType.NOT_USABLE) continue;
                    if (!po.files.isEmpty()) {
                        pick = p;
                        break;
                    }
                    if (flagFallback < 0 && !po.conditionFlags.isEmpty()) {
                        flagFallback = p;
                    }
                }
                if (pick < 0) pick = flagFallback;
                if (pick < 0) continue;

                allSelections.get(s).get(g).add(pick);
                while (allSelections.size() > s + 1) {
                    allSelections.remove(allSelections.size() - 1);
                }
                for (int s2 = s + 1; s2 < cfg.steps.size(); s2++) {
                    Map<String, String> flags2 = collectFlagsUpToStep(cfg, s2, allSelections, lookup);
                    allSelections.add(defaultSelectionsForStep(cfg.steps.get(s2), flags2, lookup));
                }
                plan = buildInstallPlan(cfg, allSelections, allArchiveEntries, lookup);
                if (!plan.isEmpty()) return plan;
            }
        }
        return plan;
    }

    private static void expandFileSpec(
            FileSpec fs,
            String sourcePrefix,
            Map<String, String> lowerToActualEntry,
            List<CopyOp> out,
            int[] seqCounter) {
        if (fs == null || fs.source == null) return;
        String srcNorm = normalizeArchiveRel(fs.source);
        if (srcNorm == null) return;
        String prefixed = sourcePrefix.isEmpty() ? srcNorm : (sourcePrefix + srcNorm);

        if (fs.isFolder) {
            String baseLower = prefixed.toLowerCase(Locale.ROOT) + "/";
            String altLower = srcNorm.toLowerCase(Locale.ROOT) + "/";
            String dstBase = normalizeDataDestDir(fs.hasDestinationAttr ? fs.destination : srcNorm);
            boolean matched = false;
            for (Map.Entry<String, String> kv : lowerToActualEntry.entrySet()) {
                String matchPrefix = null;
                if (kv.getKey().startsWith(baseLower)) matchPrefix = baseLower;
                else if (!sourcePrefix.isEmpty() && kv.getKey().startsWith(altLower)) matchPrefix = altLower;
                if (matchPrefix == null) continue;
                matched = true;
                String tail = kv.getValue().substring(matchPrefix.length());
                if (tail.isEmpty()) continue;
                String destRel = dstBase.isEmpty() ? tail : (dstBase + "/" + tail);
                destRel = normalizeArchiveRel(destRel);
                if (destRel != null && !isFomodMetaPath(destRel)) {
                    out.add(new CopyOp(kv.getValue(), destRel, fs.priority, seqCounter[0]++));
                }
            }
            /* Fallback: some FOMODs accidentally declare <file> as <folder>. */
            if (!matched) {
                String exact = lowerToActualEntry.get(prefixed.toLowerCase(Locale.ROOT));
                if (exact == null && !sourcePrefix.isEmpty()) {
                    exact = lowerToActualEntry.get(srcNorm.toLowerCase(Locale.ROOT));
                }
                if (exact != null) {
                    String leaf = leafName(exact);
                    String destRel = dstBase.isEmpty() ? leaf : (dstBase + "/" + leaf);
                    destRel = normalizeArchiveRel(destRel);
                    if (destRel != null) out.add(new CopyOp(exact, destRel, fs.priority, seqCounter[0]++));
                }
            }
        } else {
            String exact = lowerToActualEntry.get(prefixed.toLowerCase(Locale.ROOT));
            if (exact == null && !sourcePrefix.isEmpty()) {
                exact = lowerToActualEntry.get(srcNorm.toLowerCase(Locale.ROOT));
            }
            if (exact == null) return;
            String destRel;
            if (!fs.hasDestinationAttr) {
                destRel = srcNorm;
            } else {
                String dst = normalizeDataDestDir(fs.destination);
                destRel = dst.isEmpty() ? leafName(exact) : dst;
            }
            destRel = normalizeArchiveRel(destRel);
            if (destRel != null && !isFomodMetaPath(destRel)) {
                out.add(new CopyOp(exact, destRel, fs.priority, seqCounter[0]++));
            }
        }
    }

    private static boolean isFomodMetaPath(String rel) {
        String l = rel.toLowerCase(Locale.ROOT);
        return l.startsWith("fomod/") || l.contains("/fomod/");
    }

    public static String normalizeArchiveRel(String raw) {
        if (raw == null) return null;
        String s = raw.replace('\\', '/').trim();
        while (s.startsWith("/")) s = s.substring(1);
        if (s.isEmpty() || s.indexOf(':') >= 0) return null;
        String[] parts = s.split("/", -1);
        StringBuilder out = new StringBuilder();
        for (String p : parts) {
            if (p.isEmpty() || ".".equals(p)) continue;
            if ("..".equals(p)) return null;
            if (out.length() > 0) out.append('/');
            out.append(p);
        }
        return out.length() == 0 ? null : out.toString();
    }

    private static String normalizeArchivePrefix(String prefix) {
        if (prefix == null || prefix.trim().isEmpty()) return "";
        String norm = normalizeArchiveRel(prefix);
        return norm == null ? "" : (norm + "/");
    }

    private static String normalizeDataDestDir(String raw) {
        String norm = normalizeArchiveRel(raw);
        if (norm == null) return "";
        if (norm.equalsIgnoreCase("Data")) return "";
        if (norm.toLowerCase(Locale.ROOT).startsWith("data/")) {
            return norm.substring(5);
        }
        return norm;
    }

    private static String leafName(String rel) {
        int idx = rel.lastIndexOf('/');
        return idx >= 0 ? rel.substring(idx + 1) : rel;
    }

    private static int compareVersionStrings(String a, String b) {
        if (b == null || b.trim().isEmpty()) return 1;
        String[] ap = a.trim().split("\\.");
        String[] bp = b.trim().split("\\.");
        int n = Math.max(ap.length, bp.length);
        for (int i = 0; i < n; i++) {
            int ai = i < ap.length ? parseIntSafe(ap[i]) : 0;
            int bi = i < bp.length ? parseIntSafe(bp[i]) : 0;
            if (ai != bi) return Integer.compare(ai, bi);
        }
        return 0;
    }

    private static int parseIntSafe(String s) {
        try {
            return Integer.parseInt(s.replaceAll("[^0-9]", ""));
        } catch (Exception e) {
            return 0;
        }
    }

    /* ==================== DOM Helpers ==================== */

    private interface NameGetter<T> {
        String name(T item);
    }

    private static <T> void applyOrderAttribute(Element container, List<T> list, final NameGetter<T> getter) {
        String order = attr(container, "order");
        if ("Ascending".equalsIgnoreCase(order)) {
            Collections.sort(list, new Comparator<T>() {
                @Override public int compare(T a, T b) {
                    return getter.name(a).compareToIgnoreCase(getter.name(b));
                }
            });
        } else if ("Descending".equalsIgnoreCase(order)) {
            Collections.sort(list, new Comparator<T>() {
                @Override public int compare(T a, T b) {
                    return getter.name(b).compareToIgnoreCase(getter.name(a));
                }
            });
        }
    }

    private static String tagName(Element el) {
        String t = el.getNodeName();
        int colon = t.indexOf(':');
        if (colon >= 0) t = t.substring(colon + 1);
        return t.toLowerCase(Locale.ROOT);
    }

    private static Element firstChildElem(Element parent, String localTag) {
        String want = localTag.toLowerCase(Locale.ROOT);
        NodeList nl = parent.getChildNodes();
        for (int i = 0; i < nl.getLength(); i++) {
            Node n = nl.item(i);
            if (n instanceof Element && want.equals(tagName((Element) n))) {
                return (Element) n;
            }
        }
        return null;
    }

    private static List<Element> childElems(Element parent, String localTag) {
        String want = localTag.toLowerCase(Locale.ROOT);
        List<Element> out = new ArrayList<>();
        NodeList nl = parent.getChildNodes();
        for (int i = 0; i < nl.getLength(); i++) {
            Node n = nl.item(i);
            if (n instanceof Element && want.equals(tagName((Element) n))) {
                out.add((Element) n);
            }
        }
        return out;
    }

    private static String firstChildText(Element parent, String localTag) {
        Element ch = firstChildElem(parent, localTag);
        return ch == null ? "" : textOf(ch);
    }

    private static String textOf(Element el) {
        String t = el.getTextContent();
        return t == null ? "" : t.trim();
    }

    private static String attr(Element el, String attrName) {
        if (el == null) return "";
        if (el.hasAttribute(attrName)) return el.getAttribute(attrName).trim();
        /* Case-insensitive attribute fallback for hand-edited FOMOD XMLs. */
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
}

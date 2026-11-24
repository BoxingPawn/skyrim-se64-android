package com.plum.se64;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.ArrayList;
import java.util.Collections;
import java.util.Comparator;
import java.util.LinkedHashMap;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.zip.ZipEntry;
import java.util.zip.ZipFile;

/**
 * Pure-Java Skyrim SE64 Mod Manager (zero {@code android.*} dependencies).
 *
 * <p>Mirrors {@code mods_overlay64.h} exactly for TES4 header parsing, master dependency checks,
 * deterministic load-order hashing, safe SAF/ZIP import with Zip-Slip protection, and atomic writes
 * to {@code <runDir>/se64.plugins} and {@code <runDir>/se64.mods}.
 */
public final class Se64ModManager {
    public static final int MAX_PLUGINS = 1024;
    public static final int MAX_FULL_PLUGINS = 254;
    public static final int MAX_MASTERS = 64;
    private static final int MAX_ZIP_ENTRIES = 65536;
    private static final long MAX_ZIP_BYTES = 16L * 1024L * 1024L * 1024L;

    private static final String[] VANILLA_MASTERS = {
            "Skyrim.esm", "Update.esm", "Dawnguard.esm", "HearthFires.esm", "Dragonborn.esm"
    };

    private Se64ModManager() {}

    public static final class PluginHeader {
        public boolean valid;
        public String errorReason = "";
        public boolean isEsm;
        public boolean isEsl;
        public boolean isCompressed;
        public final List<String> masters = new ArrayList<>();

        public String typeTag() {
            if (!valid) return "ERR";
            if (isEsm) return "ESM";
            if (isEsl) return "ESL";
            return "ESP";
        }
    }

    public static final class ModEntry {
        public String filename;
        public long fileBytes;
        public boolean enabled;
        public PluginHeader header;
        public String missingMaster = "";
    }

    public static final class ModInventory {
        public final List<ModEntry> entries = new ArrayList<>();
        public final List<String> bsaFiles = new ArrayList<>();
        public final List<String> assetDirs = new ArrayList<>();
        public boolean coopEspPresent;
        public boolean coopEspEnabled;
        public String compatHash = "";
        public int enabledCount;
        public int warningCount;
    }

    public static final class ImportResult {
        public int filesImported;
        public int skippedEntries;
        public final List<String> importedPlugins = new ArrayList<>();
        public String error = "";
    }

    public static boolean isPluginFilename(String name) {
        if (name == null) return false;
        String lower = name.toLowerCase(Locale.ROOT);
        return lower.endsWith(".esp") || lower.endsWith(".esm") || lower.endsWith(".esl");
    }

    public static boolean isSafeModLeafName(String name) {
        if (name == null || name.isEmpty() || name.length() >= 260) return false;
        if (".".equals(name) || "..".equals(name)) return false;
        for (int i = 0; i < name.length(); i++) {
            char c = name.charAt(i);
            if (c < 32 || c > 126) return false;
            if ("\\/:*?\"<>|".indexOf(c) >= 0) return false;
        }
        return true;
    }

    public static boolean isVanillaOrCcc(String name, Set<String> cccLower) {
        String lower = name.toLowerCase(Locale.ROOT);
        for (String v : VANILLA_MASTERS) {
            if (v.toLowerCase(Locale.ROOT).equals(lower)) return true;
        }
        return cccLower != null && cccLower.contains(lower);
    }

    public static Set<String> readSkyrimCcc(File runDir) {
        Set<String> set = new LinkedHashSet<>();
        if (runDir == null) return set;
        File ccc = new File(new File(runDir, "Game"), "Skyrim.ccc");
        if (!ccc.isFile()) return set;
        try {
            byte[] raw = Se64ConfigStore.readBounded(ccc, 128 * 1024);
            String txt = new String(raw, StandardCharsets.UTF_8);
            for (String line : txt.split("\\r?\\n")) {
                String t = line.trim();
                if (!t.isEmpty() && !t.startsWith("#")) {
                    set.add(t.toLowerCase(Locale.ROOT));
                }
            }
        } catch (IOException ignore) {}
        return set;
    }

    public static List<String> readSe64PluginsList(File runDir) {
        List<String> list = new ArrayList<>();
        if (runDir == null) return list;
        File f = new File(runDir, "se64.plugins");
        if (!f.isFile()) return list;
        try {
            byte[] raw = Se64ConfigStore.readBounded(f, 256 * 1024);
            String txt = new String(raw, StandardCharsets.UTF_8);
            boolean first = true;
            for (String rawLine : txt.split("\\r?\\n")) {
                if (first) {
                    first = false;
                    if (!rawLine.isEmpty() && rawLine.charAt(0) == '\uFEFF') {
                        rawLine = rawLine.substring(1);
                    }
                }
                String s = rawLine.trim();
                while (!s.isEmpty() && (s.charAt(0) == '*' || s.charAt(0) == ' ' || s.charAt(0) == '\t')) {
                    s = s.substring(1);
                }
                s = s.trim();
                if (!s.isEmpty() && !s.startsWith("#")) {
                    list.add(s);
                }
            }
        } catch (IOException ignore) {}
        return list;
    }

    /** Parses a TES4 record header using the same rules as {@code mods_overlay64.h:se_mods64_masters}. */
    public static PluginHeader parseTes4Header(File pluginFile) {
        PluginHeader out = new PluginHeader();
        if (pluginFile == null || !pluginFile.isFile()) {
            out.errorReason = "missing_file";
            return out;
        }
        try (FileInputStream in = new FileInputStream(pluginFile)) {
            byte[] h = readExact(in, 24);
            if (h == null || h[0] != 'T' || h[1] != 'E' || h[2] != 'S' || h[3] != '4') {
                out.errorReason = "not_a_plugin";
                return out;
            }
            long size = u32le(h, 4);
            long flags = u32le(h, 8);
            out.isEsm = (flags & 0x1L) != 0;
            out.isEsl = (flags & 0x200L) != 0;
            out.isCompressed = (flags & 0x40000L) != 0;
            if (out.isCompressed) {
                out.errorReason = "compressed_header";
                return out;
            }
            if (size > (1L << 20)) {
                out.errorReason = "header_too_large";
                return out;
            }
            byte[] b = readExact(in, (int) size);
            if (b == null) {
                out.errorReason = "truncated_header";
                return out;
            }
            long big = 0;
            int o = 0;
            while (o + 6 <= b.length) {
                long len = u16le(b, o + 4);
                if (big != 0) {
                    len = big;
                    big = 0;
                }
                if (b[o] == 'X' && b[o + 1] == 'X' && b[o + 2] == 'X' && b[o + 3] == 'X'
                        && len == 4 && o + 10 <= b.length) {
                    big = u32le(b, o + 6);
                    o += 10;
                    continue;
                }
                if (len > (long) (b.length - o - 6)) {
                    out.errorReason = "malformed_subrecord";
                    return out;
                }
                if (b[o] == 'M' && b[o + 1] == 'A' && b[o + 2] == 'S' && b[o + 3] == 'T') {
                    if (out.masters.size() >= MAX_MASTERS || len == 0 || len >= 260
                            || b[o + 6 + (int) len - 1] != 0 || b[o + 6] == 0) {
                        out.errorReason = "malformed_mast";
                        return out;
                    }
                    out.masters.add(new String(b, o + 6, (int) len - 1, StandardCharsets.US_ASCII));
                }
                o += 6 + (int) len;
            }
            if (o != b.length) {
                out.errorReason = "trailing_bytes";
                return out;
            }
            out.valid = true;
            return out;
        } catch (IOException e) {
            out.errorReason = "io_error";
            return out;
        }
    }

    public static ModInventory scanMods(File runDir) {
        ModInventory inv = new ModInventory();
        if (runDir == null) return inv;

        Set<String> ccc = readSkyrimCcc(runDir);
        File modsDir = new File(runDir, "Mods");
        File dataDir = new File(new File(runDir, "Game"), "Data");

        Map<String, File> diskPlugins = new LinkedHashMap<>();
        Set<String> diskAllLower = new LinkedHashSet<>();
        if (dataDir.isDirectory()) {
            File[] df = dataDir.listFiles();
            if (df != null) {
                for (File f : df) {
                    if (f.isFile()) diskAllLower.add(f.getName().toLowerCase(Locale.ROOT));
                }
            }
        }
        if (modsDir.isDirectory()) {
            File[] mf = modsDir.listFiles();
            if (mf != null) {
                List<File> sorted = new ArrayList<>();
                Collections.addAll(sorted, mf);
                Collections.sort(sorted, new Comparator<File>() {
                    @Override public int compare(File a, File b) {
                        return a.getName().compareToIgnoreCase(b.getName());
                    }
                });
                for (File f : sorted) {
                    String n = f.getName();
                    if (f.isDirectory()) {
                        inv.assetDirs.add(n);
                    } else if (f.isFile()) {
                        diskAllLower.add(n.toLowerCase(Locale.ROOT));
                        if (isPluginFilename(n)) {
                            diskPlugins.put(n.toLowerCase(Locale.ROOT), f);
                        } else if (n.toLowerCase(Locale.ROOT).endsWith(".bsa")) {
                            inv.bsaFiles.add(n);
                        }
                    }
                }
            }
        }

        List<String> enabledList = readSe64PluginsList(runDir);
        Set<String> seenLower = new LinkedHashSet<>();

        for (String name : enabledList) {
            String low = name.toLowerCase(Locale.ROOT);
            if (!isSafeModLeafName(name) || !isPluginFilename(name)) continue;
            if (isVanillaOrCcc(name, ccc) || seenLower.contains(low)) continue;
            File disk = diskPlugins.get(low);
            if (disk == null && dataDir.isDirectory()) {
                disk = findCaseInsensitive(dataDir, name);
            }
            if (disk == null) continue;
            seenLower.add(low);
            ModEntry e = new ModEntry();
            e.filename = disk.getName();
            e.fileBytes = disk.length();
            e.enabled = true;
            e.header = parseTes4Header(disk);
            inv.entries.add(e);
        }

        for (Map.Entry<String, File> kv : diskPlugins.entrySet()) {
            if (seenLower.contains(kv.getKey())) continue;
            File disk = kv.getValue();
            ModEntry e = new ModEntry();
            e.filename = disk.getName();
            e.fileBytes = disk.length();
            e.enabled = false;
            e.header = parseTes4Header(disk);
            inv.entries.add(e);
        }

        validateAndSummarize(inv, ccc, diskAllLower);
        return inv;
    }

    public static void revalidate(ModInventory inv, File runDir) {
        Set<String> ccc = readSkyrimCcc(runDir);
        Set<String> diskAllLower = new LinkedHashSet<>();
        if (runDir != null) {
            addDirNamesLower(new File(new File(runDir, "Game"), "Data"), diskAllLower);
            addDirNamesLower(new File(runDir, "Mods"), diskAllLower);
        }
        validateAndSummarize(inv, ccc, diskAllLower);
    }

    private static void addDirNamesLower(File dir, Set<String> out) {
        if (!dir.isDirectory()) return;
        File[] files = dir.listFiles();
        if (files == null) return;
        for (File f : files) {
            if (f.isFile()) out.add(f.getName().toLowerCase(Locale.ROOT));
        }
    }

    private static void validateAndSummarize(ModInventory inv, Set<String> ccc, Set<String> diskAllLower) {
        Set<String> loadedLower = new LinkedHashSet<>();
        inv.enabledCount = 0;
        inv.warningCount = 0;
        inv.coopEspPresent = false;
        inv.coopEspEnabled = false;

        for (ModEntry e : inv.entries) {
            String low = e.filename.toLowerCase(Locale.ROOT);
            if ("se64coop.esp".equals(low)) {
                inv.coopEspPresent = true;
                if (e.enabled) inv.coopEspEnabled = true;
            }
            e.missingMaster = "";
            if (!e.header.valid) {
                if (e.enabled) {
                    e.missingMaster = "Ung\u00FCltiger TES4-Header (" + e.header.errorReason + ")";
                    inv.warningCount++;
                }
                continue;
            }
            if (e.enabled) {
                for (String mast : e.header.masters) {
                    String ml = mast.toLowerCase(Locale.ROOT);
                    boolean known = isVanillaOrCcc(mast, ccc) || loadedLower.contains(ml);
                    boolean onDisk = diskAllLower.contains(ml);
                    if (!known || !onDisk) {
                        e.missingMaster = mast;
                        inv.warningCount++;
                        break;
                    }
                }
                loadedLower.add(low);
                inv.enabledCount++;
            }
        }
        inv.compatHash = computePluginOrderHash(inv.entries);
    }

    /** Deterministic SHA-256 over the active non-vanilla plugins in load order. */
    public static String computePluginOrderHash(List<ModEntry> entries) {
        try {
            MessageDigest md = MessageDigest.getInstance("SHA-256");
            int count = 0;
            if (entries != null) {
                for (ModEntry e : entries) {
                    if (!e.enabled) continue;
                    md.update(e.filename.toLowerCase(Locale.ROOT).getBytes(StandardCharsets.UTF_8));
                    md.update((byte) '\n');
                    count++;
                }
            }
            if (count == 0) return "vanilla";
            byte[] dig = md.digest();
            StringBuilder sb = new StringBuilder(64);
            for (byte b : dig) {
                sb.append(Character.forDigit((b >> 4) & 0xF, 16))
                        .append(Character.forDigit(b & 0xF, 16));
            }
            return sb.toString();
        } catch (NoSuchAlgorithmException e) {
            return "";
        }
    }

    public static void saveModList(File runDir, List<ModEntry> entries) throws IOException {
        if (runDir == null) throw new IOException("runDir null");
        File modsDir = new File(runDir, "Mods");
        if (!modsDir.isDirectory() && !modsDir.mkdirs()) {
            throw new IOException("Kann Mods/-Ordner nicht anlegen: " + modsDir);
        }
        StringBuilder sb = new StringBuilder();
        sb.append("# Managed by SE64 Launcher\n");
        int enabled = 0;
        if (entries != null) {
            for (ModEntry e : entries) {
                if (e.enabled && isSafeModLeafName(e.filename) && isPluginFilename(e.filename)) {
                    sb.append('*').append(e.filename).append('\n');
                    enabled++;
                }
            }
        }
        Se64ConfigStore.atomicWrite(new File(runDir, "se64.plugins"), sb.toString().getBytes(StandardCharsets.UTF_8));

        boolean hasLooseOrBsa = false;
        File[] mf = modsDir.listFiles();
        if (mf != null) {
            for (File f : mf) {
                if (f.isDirectory() || (f.isFile() && !isPluginFilename(f.getName()))) {
                    hasLooseOrBsa = true;
                    break;
                }
            }
        }
        /* Keep se64.mods armed whenever plugins or assets exist (or to sync empty Plugins.txt). */
        if (enabled > 0 || hasLooseOrBsa || new File(runDir, "se64.mods").isFile()) {
            Se64ConfigStore.atomicWrite(new File(runDir, "se64.mods"), "1\n".getBytes(StandardCharsets.US_ASCII));
        }
    }

    /** Installs/updates {@code Mods/SE64Coop.esp} from an InputStream and optionally enables it. */
    public static boolean ensureCoopEspInstalled(InputStream espStream, File runDir, boolean enableInPlugins)
            throws IOException {
        if (espStream == null || runDir == null) return false;
        byte[] desired = readAllBounded(espStream, 4 * 1024 * 1024);
        if (desired.length < 24 || desired[0] != 'T' || desired[1] != 'E' || desired[2] != 'S' || desired[3] != '4') {
            throw new IOException("Ung\u00FCltige SE64Coop.esp Ressource");
        }
        File modsDir = new File(runDir, "Mods");
        if (!modsDir.isDirectory() && !modsDir.mkdirs()) {
            throw new IOException("Kann Mods/ nicht anlegen");
        }
        File dest = new File(modsDir, "SE64Coop.esp");
        boolean needsWrite = !dest.isFile() || dest.length() != desired.length;
        if (!needsWrite) {
            needsWrite = !sha256Hex(desired).equals(sha256Hex(Se64ConfigStore.readBounded(dest, 4 * 1024 * 1024)));
        }
        if (needsWrite) {
            Se64ConfigStore.atomicWrite(dest, desired);
        }
        if (enableInPlugins) {
            ModInventory inv = scanMods(runDir);
            boolean changed = false;
            for (ModEntry e : inv.entries) {
                if ("se64coop.esp".equals(e.filename.toLowerCase(Locale.ROOT))) {
                    if (!e.enabled) {
                        e.enabled = true;
                        changed = true;
                    }
                    break;
                }
            }
            if (changed || !new File(runDir, "se64.plugins").isFile() || !new File(runDir, "se64.mods").isFile()) {
                saveModList(runDir, inv.entries);
            }
        }
        return needsWrite;
    }

    public static void moveEntry(List<ModEntry> entries, int index, int delta) {
        if (entries == null) return;
        int next = index + delta;
        if (index < 0 || index >= entries.size() || next < 0 || next >= entries.size()) return;
        ModEntry a = entries.get(index);
        entries.set(index, entries.get(next));
        entries.set(next, a);
    }

    public static boolean deleteModFile(File runDir, String filename) throws IOException {
        if (runDir == null || !isSafeModLeafName(filename)) return false;
        File modsDir = new File(runDir, "Mods").getCanonicalFile();
        File target = new File(modsDir, filename).getCanonicalFile();
        if (!target.getParentFile().equals(modsDir) || !target.isFile()) return false;
        boolean ok = target.delete();
        if (ok) {
            ModInventory inv = scanMods(runDir);
            saveModList(runDir, inv.entries);
        }
        return ok;
    }

    public static ImportResult importStream(InputStream in, String displayName, File modsDir) throws IOException {
        ImportResult res = new ImportResult();
        if (in == null || displayName == null || modsDir == null) {
            res.error = "Ung\u00FCltige Import-Parameter";
            return res;
        }
        String cleanName = new File(displayName.replace('\\', '/')).getName().trim();
        if (cleanName.toLowerCase(Locale.ROOT).endsWith(".zip")) {
            return importZipArchive(in, modsDir);
        }
        String lower = cleanName.toLowerCase(Locale.ROOT);
        if (!isSafeModLeafName(cleanName)
                || !(lower.endsWith(".esp") || lower.endsWith(".esm") || lower.endsWith(".esl") || lower.endsWith(".bsa"))) {
            res.error = "Nicht unterst\u00FCtzte Datei: " + cleanName + " (erlaubt: .esp/.esm/.esl/.bsa/.zip)";
            return res;
        }
        if (!modsDir.isDirectory() && !modsDir.mkdirs()) {
            throw new IOException("Kann Mods/-Ordner nicht erstellen");
        }
        File dest = new File(modsDir, cleanName);
        streamCopyAtomic(in, dest);
        res.filesImported = 1;
        if (isPluginFilename(cleanName)) {
            res.importedPlugins.add(cleanName);
        }
        return res;
    }

    /** Extracts a mod ZIP safely by streaming to disk (zero heap buffering of payloads). */
    public static ImportResult importZipArchive(InputStream in, File modsDir) throws IOException {
        ImportResult res = new ImportResult();
        if (!modsDir.isDirectory() && !modsDir.mkdirs()) {
            throw new IOException("Kann Mods/-Ordner nicht erstellen");
        }
        File canonicalMods = modsDir.getCanonicalFile();
        String modsPrefix = canonicalMods.getPath() + File.separator;

        File tmpZip = File.createTempFile("se64mod-", ".zip", canonicalMods);
        try {
            long zipBytes = 0;
            try (FileOutputStream out = new FileOutputStream(tmpZip)) {
                byte[] buf = new byte[65536];
                int n;
                while ((n = in.read(buf)) > 0) {
                    zipBytes += n;
                    if (zipBytes > MAX_ZIP_BYTES) {
                        res.error = "ZIP ueberschreitet Groessenlimit (2 GiB)";
                        return res;
                    }
                    out.write(buf, 0, n);
                }
            }

            List<String> rawNames = new ArrayList<>();
            Map<String, ZipEntry> entryByRaw = new LinkedHashMap<>();
            try (ZipFile zf = new ZipFile(tmpZip)) {
                java.util.Enumeration<? extends ZipEntry> en = zf.entries();
                while (en.hasMoreElements()) {
                    ZipEntry ze = en.nextElement();
                    if (rawNames.size() >= MAX_ZIP_ENTRIES) {
                        res.error = "ZIP enthaelt zu viele Dateien (> " + MAX_ZIP_ENTRIES + ")";
                        return res;
                    }
                    if (ze.isDirectory()) continue;
                    String norm = normalizeZipRelPath(ze.getName());
                    if (norm == null) {
                        res.skippedEntries++;
                        continue;
                    }
                    rawNames.add(norm);
                    entryByRaw.put(norm, ze);
                }
                if (rawNames.isEmpty()) {
                    res.error = "Keine g\u00FCltigen Mod-Dateien im ZIP gefunden";
                    return res;
                }

                String stripPrefix = detectCommonDataPrefix(rawNames);
                long extractedBytes = 0;
                for (String raw : rawNames) {
                    String rel = raw;
                    if (!stripPrefix.isEmpty() && rel.startsWith(stripPrefix)) {
                        rel = rel.substring(stripPrefix.length());
                    }
                    if (rel.isEmpty() || rel.endsWith("/") || isIgnoredMetaEntry(rel)) {
                        res.skippedEntries++;
                        continue;
                    }
                    File target = new File(canonicalMods, rel);
                    File canonTarget = target.getCanonicalFile();
                    if (!canonTarget.getPath().startsWith(modsPrefix)) {
                        res.error = "Unsicherer ZIP-Pfad abgelehnt: " + rel;
                        return res;
                    }
                    ZipEntry ze = entryByRaw.get(raw);
                    if (ze.getSize() > 0 && extractedBytes + ze.getSize() > MAX_ZIP_BYTES) {
                        res.error = "ZIP ueberschreitet Groessenlimit (2 GiB)";
                        return res;
                    }
                    try (InputStream zin = zf.getInputStream(ze)) {
                        streamCopyAtomic(zin, canonTarget);
                    }
                    extractedBytes += canonTarget.length();
                    res.filesImported++;
                    if (rel.indexOf('/') < 0 && isPluginFilename(rel)) {
                        res.importedPlugins.add(canonTarget.getName());
                    }
                }
            }
            return res;
        } finally {
            tmpZip.delete();
        }
    }

    static String normalizeZipRelPath(String raw) {
        if (raw == null) return null;
        String s = raw.replace('\\', '/').trim();
        while (s.startsWith("/")) s = s.substring(1);
        if (s.isEmpty() || s.indexOf(':') >= 0) return null;
        String[] parts = s.split("/", -1);
        StringBuilder out = new StringBuilder();
        for (String p : parts) {
            if (p.isEmpty() || ".".equals(p)) continue;
            if ("..".equals(p)) return null;
            for (int i = 0; i < p.length(); i++) {
                char c = p.charAt(i);
                if (c < 32 || c > 126) return null;
            }
            if (out.length() > 0) out.append('/');
            out.append(p);
        }
        return out.length() == 0 ? null : out.toString();
    }

    private static String detectCommonDataPrefix(List<String> paths) {
        String dataPrefix = null;
        for (String p : paths) {
            if (isIgnoredMetaEntry(p)) continue;
            String low = p.toLowerCase(Locale.ROOT);
            int idx = low.indexOf("/data/");
            if (low.startsWith("data/")) {
                if (dataPrefix == null) dataPrefix = p.substring(0, 5);
                else if (!dataPrefix.equalsIgnoreCase(p.substring(0, 5))) return "";
            } else if (idx > 0 && p.indexOf('/') == idx) {
                String cand = p.substring(0, idx + 6);
                if (dataPrefix == null) dataPrefix = cand;
                else if (!dataPrefix.equalsIgnoreCase(cand)) return "";
            } else {
                return "";
            }
        }
        return dataPrefix == null ? "" : dataPrefix;
    }

    private static boolean isIgnoredMetaEntry(String rel) {
        String low = rel.toLowerCase(Locale.ROOT);
        return low.startsWith("fomod/") || low.contains("/fomod/") || low.startsWith("__macosx/");
    }

    private static void streamCopyAtomic(InputStream in, File dest) throws IOException {
        File parent = dest.getParentFile();
        if (parent != null && !parent.isDirectory() && !parent.mkdirs()) {
            throw new IOException("Cannot create parent: " + parent);
        }
        File part = new File(parent, dest.getName() + ".part");
        long total = 0;
        try (FileOutputStream out = new FileOutputStream(part)) {
            byte[] buf = new byte[65536];
            int n;
            while ((n = in.read(buf)) > 0) {
                out.write(buf, 0, n);
                total += n;
            }
            out.getFD().sync();
        } catch (IOException e) {
            part.delete();
            throw e;
        }
        if (part.length() != total) {
            part.delete();
            throw new IOException("Length mismatch writing " + dest);
        }
        if (!part.renameTo(dest)) {
            if (dest.exists()) dest.delete();
            if (!part.renameTo(dest)) {
                part.delete();
                throw new IOException("Atomic rename failed for " + dest);
            }
        }
    }

    private static byte[] readAllBounded(InputStream in, int maxBytes) throws IOException {
        ByteArrayOutputStream baos = new ByteArrayOutputStream();
        byte[] buf = new byte[16384];
        int n;
        while ((n = in.read(buf)) > 0) {
            if (baos.size() + n > maxBytes) throw new IOException("Asset too large");
            baos.write(buf, 0, n);
        }
        return baos.toByteArray();
    }

    private static String sha256Hex(byte[] data) throws IOException {
        try {
            MessageDigest md = MessageDigest.getInstance("SHA-256");
            byte[] dig = md.digest(data);
            StringBuilder sb = new StringBuilder(64);
            for (byte b : dig) {
                sb.append(Character.forDigit((b >> 4) & 0xF, 16))
                        .append(Character.forDigit(b & 0xF, 16));
            }
            return sb.toString();
        } catch (NoSuchAlgorithmException e) {
            throw new IOException(e);
        }
    }

    private static File findCaseInsensitive(File dir, String targetName) {
        File[] files = dir.listFiles();
        if (files == null) return null;
        for (File f : files) {
            if (f.isFile() && f.getName().equalsIgnoreCase(targetName)) return f;
        }
        return null;
    }

    private static byte[] readExact(InputStream in, int len) throws IOException {
        byte[] out = new byte[len];
        int off = 0;
        while (off < len) {
            int n = in.read(out, off, len - off);
            if (n <= 0) return null;
            off += n;
        }
        return out;
    }

    private static long u32le(byte[] b, int o) {
        return (b[o] & 0xFFL)
                | ((b[o + 1] & 0xFFL) << 8)
                | ((b[o + 2] & 0xFFL) << 16)
                | ((b[o + 3] & 0xFFL) << 24);
    }

    private static long u16le(byte[] b, int o) {
        return (b[o] & 0xFFL) | ((b[o + 1] & 0xFFL) << 8);
    }
}

package com.plum.se64;

import android.content.Context;
import android.database.Cursor;
import android.net.Uri;
import android.provider.OpenableColumns;

import org.json.JSONObject;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Comparator;
import java.util.List;
import java.util.Locale;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

/**
 * Manages Custom Vulkan Driver imports (standard Adrenotools .zip with meta.json + .so,
 * or raw ARM64 .so) inside app-private {@code <filesDir>/drivers/}, persisted selection
 * in {@code <runDir>/se64.vk.conf}, and runtime diagnostic status reporting.
 */
final class Se64VulkanDriverStore {
    static final String MODE_AUTO   = "auto";
    static final String MODE_TURNIP = "turnip";
    static final String MODE_SYSTEM = "system";
    static final String MODE_CUSTOM = "custom";

    private static final String CONF_FILE = "se64.vk.conf";
    private static final String META_FILE = "se64_meta.json";
    private static final String ACTIVE_STATUS_REL = "logs/vk_driver_active.txt";
    private static final int MAX_DRIVER_BYTES = 128 * 1024 * 1024; /* 128 MB safety bound */

    static final class DriverEntry {
        final String id;
        final String name;
        final String libraryName;
        final String version;
        final File dir;

        DriverEntry(String id, String name, String libraryName, String version, File dir) {
            this.id = id;
            this.name = name;
            this.libraryName = libraryName;
            this.version = version;
            this.dir = dir;
        }

        String displayLabel() {
            if (version != null && !version.isEmpty() && !name.contains(version)) {
                return name + " (" + version + ")";
            }
            return name;
        }

        File soFile() {
            return new File(dir, libraryName);
        }
    }

    static final class Selection {
        String mode = MODE_AUTO;
        String customId = "";
    }

    static final class ResolvedDriver {
        final String mode;
        final String driverDir;  /* trailing '/' when non-empty */
        final String libraryName;
        final String displayName;

        ResolvedDriver(String mode, String driverDir, String libraryName, String displayName) {
            this.mode = mode;
            this.driverDir = driverDir;
            this.libraryName = libraryName;
            this.displayName = displayName;
        }
    }

    static final class ImportException extends Exception {
        final int stringResId;
        final String detail;
        ImportException(int stringResId, String detail) {
            super(detail);
            this.stringResId = stringResId;
            this.detail = detail;
        }
    }

    private Se64VulkanDriverStore() {}

    static File driversRoot(Context ctx) {
        return new File(ctx.getFilesDir(), "drivers");
    }

    static boolean hasBundledTurnip(Context ctx) {
        if (ctx == null) return false;
        String libDir = ctx.getApplicationInfo().nativeLibraryDir;
        return libDir != null && new File(libDir, "libvulkan_turnip.so").isFile();
    }

    static Selection readSelection(File runDir) {
        Selection sel = new Selection();
        if (runDir == null) return sel;
        File f = new File(runDir, CONF_FILE);
        if (!f.isFile()) return sel;
        try {
            String raw = readUtf8File(f, 8192);
            for (String line : raw.split("\\r?\\n")) {
                int eq = line.indexOf('=');
                if (eq <= 0) continue;
                String k = line.substring(0, eq).trim();
                String v = line.substring(eq + 1).trim();
                if ("mode".equals(k)) {
                    if (MODE_AUTO.equals(v) || MODE_TURNIP.equals(v)
                            || MODE_SYSTEM.equals(v) || MODE_CUSTOM.equals(v)) {
                        sel.mode = v;
                    }
                } else if ("custom_id".equals(k)) {
                    sel.customId = v;
                }
            }
        } catch (IOException ignore) {}
        return sel;
    }

    static void writeSelection(File runDir, Selection sel) throws IOException {
        if (runDir == null || sel == null) return;
        if (!runDir.isDirectory() && !runDir.mkdirs()) {
            throw new IOException("Cannot create runDir: " + runDir);
        }
        String mode = sel.mode != null ? sel.mode : MODE_AUTO;
        String cid = sel.customId != null ? sel.customId.trim() : "";
        String txt = "mode=" + mode + "\ncustom_id=" + cid + "\n";
        atomicWrite(new File(runDir, CONF_FILE), txt.getBytes(StandardCharsets.UTF_8));
    }

    static List<DriverEntry> listInstalled(Context ctx) {
        List<DriverEntry> out = new ArrayList<>();
        if (ctx == null) return out;
        File root = driversRoot(ctx);
        File[] dirs = root.listFiles();
        if (dirs == null) return out;
        Arrays.sort(dirs, Comparator.comparing(File::getName));
        for (File d : dirs) {
            if (!d.isDirectory()) continue;
            DriverEntry e = readEntry(d);
            if (e != null && e.soFile().isFile()) {
                out.add(e);
            }
        }
        return out;
    }

    static DriverEntry findInstalled(Context ctx, String id) {
        if (ctx == null || id == null || id.isEmpty()) return null;
        if (id.contains("/") || id.contains("..")) return null;
        File d = new File(driversRoot(ctx), id);
        if (!d.isDirectory()) return null;
        DriverEntry e = readEntry(d);
        return (e != null && e.soFile().isFile()) ? e : null;
    }

    static ResolvedDriver resolveActive(Context ctx, File runDir) {
        Selection sel = readSelection(runDir);
        if (MODE_SYSTEM.equals(sel.mode)) {
            return new ResolvedDriver(MODE_SYSTEM, "", "", "System");
        }
        if (MODE_TURNIP.equals(sel.mode)) {
            if (hasBundledTurnip(ctx)) {
                return new ResolvedDriver(MODE_TURNIP, "", "libvulkan_turnip.so", "Bundled Turnip");
            }
            return new ResolvedDriver(MODE_AUTO, "", "", "Auto (System)");
        }
        if (MODE_CUSTOM.equals(sel.mode)) {
            DriverEntry e = findInstalled(ctx, sel.customId);
            if (e == null) {
                List<DriverEntry> all = listInstalled(ctx);
                if (!all.isEmpty()) e = all.get(0);
            }
            if (e != null && e.soFile().isFile()) {
                String dir = e.dir.getAbsolutePath();
                if (!dir.endsWith("/")) dir += "/";
                return new ResolvedDriver(MODE_CUSTOM, dir, e.libraryName, e.displayLabel());
            }
            return new ResolvedDriver(MODE_AUTO, "", "", "Auto (System)");
        }
        return new ResolvedDriver(MODE_AUTO, "", "", "Auto");
    }

    static String readActiveRuntimeStatus(File runDir) {
        if (runDir == null) return "";
        File f = new File(runDir, ACTIVE_STATUS_REL);
        if (!f.isFile()) return "";
        try {
            return readUtf8File(f, 1024).trim();
        } catch (IOException e) {
            return "";
        }
    }

    static boolean removeDriver(Context ctx, File runDir, String id) {
        boolean removed = false;
        if (ctx != null && id != null && !id.isEmpty() && !id.contains("/") && !id.contains("..")) {
            File target = new File(driversRoot(ctx), id);
            if (target.isDirectory()) {
                deleteRecursive(target);
                removed = !target.exists();
            }
        }
        Selection sel = readSelection(runDir);
        if (id == null || id.isEmpty() || id.equals(sel.customId)) {
            List<DriverEntry> remaining = listInstalled(ctx);
            if (!remaining.isEmpty() && id != null && !id.isEmpty()) {
                sel.customId = remaining.get(0).id;
                sel.mode = MODE_AUTO;
            } else {
                sel.customId = "";
                sel.mode = MODE_AUTO;
            }
            try { writeSelection(runDir, sel); } catch (IOException ignore) {}
        }
        return removed;
    }

    /**
     * Imports a standard Adrenotools .zip (meta.json + .so) or raw ARM64 .so from a SAF Uri
     * into app-private {@code <filesDir>/drivers/<id>/}.
     */
    static DriverEntry importFromUri(Context ctx, File runDir, Uri uri) throws ImportException {
        if (ctx == null || uri == null) {
            throw new ImportException(R.string.se64_vk_import_err_read, "null uri");
        }
        String origName = queryDisplayName(ctx, uri);
        if (origName == null || origName.trim().isEmpty()) origName = "custom_driver.zip";

        File root = driversRoot(ctx);
        if (!root.isDirectory() && !root.mkdirs()) {
            throw new ImportException(R.string.se64_vk_import_err_read, "cannot create drivers/");
        }
        File staging = new File(root, ".staging_" + System.currentTimeMillis());
        if (!staging.mkdirs()) {
            throw new ImportException(R.string.se64_vk_import_err_read, "cannot create staging dir");
        }

        try {
            byte[] header = new byte[4];
            int hRead;
            try (InputStream in = ctx.getContentResolver().openInputStream(uri)) {
                if (in == null) throw new ImportException(R.string.se64_vk_import_err_read, "openInputStream=null");
                hRead = readFully(in, header, 0, 4);
            } catch (IOException io) {
                throw new ImportException(R.string.se64_vk_import_err_read, io.getMessage());
            }

            boolean isZip = hRead >= 4 && header[0] == 'P' && header[1] == 'K'
                    && (header[2] == 3 || header[2] == 5 || header[2] == 7);
            boolean isElf = hRead >= 4 && header[0] == 0x7F && header[1] == 'E'
                    && header[2] == 'L' && header[3] == 'F';

            String drvName = stripExt(origName);
            String drvVer = "";
            String libName = "";

            if (isZip) {
                String metaRaw = null;
                List<String> extractedSos = new ArrayList<>();
                long totalBytes = 0L;
                String stagingCanon = staging.getCanonicalPath() + File.separator;
                try (InputStream rawIn = ctx.getContentResolver().openInputStream(uri);
                     ZipInputStream zin = new ZipInputStream(rawIn)) {
                    ZipEntry ze;
                    byte[] buf = new byte[32768];
                    while ((ze = zin.getNextEntry()) != null) {
                        if (ze.isDirectory()) continue;
                        String rawEntryName = ze.getName().replace('\\', '/');
                        if (rawEntryName.startsWith("/") || rawEntryName.contains("..")) {
                            throw new ImportException(R.string.se64_vk_import_err_zipslip, rawEntryName);
                        }
                        String baseName = new File(rawEntryName).getName();
                        if (baseName.isEmpty() || baseName.startsWith(".")) continue;
                        String lower = baseName.toLowerCase(Locale.ROOT);
                        if ("meta.json".equals(lower)) {
                            ByteArrayOutputStream baos = new ByteArrayOutputStream();
                            int r;
                            while ((r = zin.read(buf)) > 0) {
                                baos.write(buf, 0, r);
                                if (baos.size() > 65536) break;
                            }
                            metaRaw = new String(baos.toByteArray(), StandardCharsets.UTF_8);
                        } else if (lower.endsWith(".so") || lower.contains(".so.")) {
                            File outF = new File(staging, baseName);
                            if (!outF.getCanonicalPath().startsWith(stagingCanon)) {
                                throw new ImportException(R.string.se64_vk_import_err_zipslip, baseName);
                            }
                            try (FileOutputStream fos = new FileOutputStream(outF)) {
                                int r;
                                while ((r = zin.read(buf)) > 0) {
                                    totalBytes += r;
                                    if (totalBytes > MAX_DRIVER_BYTES) {
                                        throw new ImportException(R.string.se64_vk_import_err_read, "archive > 128 MB");
                                    }
                                    fos.write(buf, 0, r);
                                }
                            }
                            extractedSos.add(baseName);
                        }
                    }
                } catch (ImportException ie) {
                    throw ie;
                } catch (IOException io) {
                    throw new ImportException(R.string.se64_vk_import_err_read, io.getMessage());
                }

                if (metaRaw != null) {
                    try {
                        JSONObject j = new JSONObject(metaRaw);
                        String jName = j.optString("name", "").trim();
                        String jLib  = j.optString("libraryName", "").trim();
                        String jVer  = j.optString("driverVersion", "").trim();
                        if (!jName.isEmpty()) drvName = jName;
                        if (!jLib.isEmpty())  libName = new File(jLib).getName();
                        if (!jVer.isEmpty())  drvVer = jVer;
                    } catch (Exception ignore) {}
                }
                if (libName.isEmpty() || !new File(staging, libName).isFile()) {
                    for (String cand : extractedSos) {
                        if (isArm64Elf(new File(staging, cand))) {
                            libName = cand;
                            break;
                        }
                    }
                }
                if (libName.isEmpty() || !new File(staging, libName).isFile()) {
                    throw new ImportException(R.string.se64_vk_import_err_no_so, "no .so in zip");
                }
                if (!isArm64Elf(new File(staging, libName))) {
                    throw new ImportException(R.string.se64_vk_import_err_not_arm64, libName);
                }
            } else if (isElf) {
                String baseName = sanitizeFileName(origName);
                if (!baseName.toLowerCase(Locale.ROOT).endsWith(".so")) baseName += ".so";
                File outF = new File(staging, baseName);
                long totalBytes = 0L;
                try (InputStream in = ctx.getContentResolver().openInputStream(uri);
                     FileOutputStream fos = new FileOutputStream(outF)) {
                    byte[] buf = new byte[32768];
                    int r;
                    while ((r = in.read(buf)) > 0) {
                        totalBytes += r;
                        if (totalBytes > MAX_DRIVER_BYTES) {
                            throw new ImportException(R.string.se64_vk_import_err_read, "file > 128 MB");
                        }
                        fos.write(buf, 0, r);
                    }
                } catch (IOException io) {
                    throw new ImportException(R.string.se64_vk_import_err_read, io.getMessage());
                }
                if (!isArm64Elf(outF)) {
                    throw new ImportException(R.string.se64_vk_import_err_not_arm64, baseName);
                }
                libName = baseName;
            } else {
                throw new ImportException(R.string.se64_vk_import_err_no_so, origName);
            }

            String id = sanitizeId(drvName);
            File dest = new File(root, id);
            if (dest.exists()) deleteRecursive(dest);
            if (!staging.renameTo(dest)) {
                throw new ImportException(R.string.se64_vk_import_err_read, "cannot commit driver dir");
            }
            staging = null; /* ownership transferred */

            /* Ensure executable/readable bits for Android linker namespace & adrenotools. */
            dest.setReadable(true, false);
            dest.setExecutable(true, false);
            File[] files = dest.listFiles();
            if (files != null) {
                for (File f : files) {
                    f.setReadable(true, false);
                    if (f.getName().endsWith(".so") || f.getName().contains(".so.")) {
                        f.setExecutable(true, false);
                    }
                }
            }

            JSONObject meta = new JSONObject();
            try {
                meta.put("id", id);
                meta.put("name", drvName);
                meta.put("libraryName", libName);
                meta.put("driverVersion", drvVer);
                atomicWrite(new File(dest, META_FILE), meta.toString(2).getBytes(StandardCharsets.UTF_8));
            } catch (Exception e) {
                throw new ImportException(R.string.se64_vk_import_err_read, e.getMessage());
            }

            Selection sel = readSelection(runDir);
            sel.mode = MODE_CUSTOM;
            sel.customId = id;
            try { writeSelection(runDir, sel); } catch (IOException ignore) {}

            return new DriverEntry(id, drvName, libName, drvVer, dest);
        } catch (IOException io) {
            throw new ImportException(R.string.se64_vk_import_err_read, io.getMessage());
        } finally {
            if (staging != null && staging.exists()) deleteRecursive(staging);
        }
    }

    private static DriverEntry readEntry(File dir) {
        File mf = new File(dir, META_FILE);
        if (!mf.isFile()) return null;
        try {
            JSONObject j = new JSONObject(readUtf8File(mf, 8192));
            String id   = j.optString("id", dir.getName()).trim();
            String name = j.optString("name", id).trim();
            String lib  = j.optString("libraryName", "").trim();
            String ver  = j.optString("driverVersion", "").trim();
            if (lib.isEmpty()) return null;
            return new DriverEntry(id, name, lib, ver, dir);
        } catch (Exception e) {
            return null;
        }
    }

    static boolean isArm64Elf(File f) {
        if (f == null || !f.isFile() || f.length() < 20L) return false;
        byte[] h = new byte[20];
        try (FileInputStream fis = new FileInputStream(f)) {
            if (readFully(fis, h, 0, 20) < 20) return false;
        } catch (IOException e) {
            return false;
        }
        if (h[0] != 0x7F || h[1] != 'E' || h[2] != 'L' || h[3] != 'F') return false;
        if (h[4] != 2) return false; /* ELFCLASS64 */
        if (h[5] != 1) return false; /* ELFDATA2LSB */
        int eMachine = (h[18] & 0xFF) | ((h[19] & 0xFF) << 8);
        return eMachine == 183; /* EM_AARCH64 */
    }

    private static int readFully(InputStream in, byte[] dst, int off, int len) throws IOException {
        int tot = 0;
        while (tot < len) {
            int r = in.read(dst, off + tot, len - tot);
            if (r < 0) break;
            tot += r;
        }
        return tot;
    }

    private static String queryDisplayName(Context ctx, Uri uri) {
        try (Cursor c = ctx.getContentResolver().query(uri, new String[]{OpenableColumns.DISPLAY_NAME}, null, null, null)) {
            if (c != null && c.moveToFirst()) {
                return c.getString(0);
            }
        } catch (Exception ignore) {}
        String seg = uri.getLastPathSegment();
        return seg != null ? new File(seg).getName() : null;
    }

    private static String stripExt(String s) {
        int dot = s.lastIndexOf('.');
        return dot > 0 ? s.substring(0, dot) : s;
    }

    private static String sanitizeFileName(String s) {
        String clean = s.replaceAll("[^a-zA-Z0-9._-]", "_");
        while (clean.startsWith(".")) clean = clean.substring(1);
        return clean.isEmpty() ? "libvulkan_custom.so" : clean;
    }

    private static String sanitizeId(String s) {
        String clean = s.toLowerCase(Locale.ROOT).replaceAll("[^a-z0-9_-]+", "-");
        clean = clean.replaceAll("^-+|-+$", "");
        if (clean.isEmpty()) clean = "custom-" + (System.currentTimeMillis() % 100000L);
        if (clean.length() > 48) clean = clean.substring(0, 48);
        return clean;
    }

    private static String readUtf8File(File f, int maxBytes) throws IOException {
        int n = (int) Math.min(f.length(), maxBytes);
        byte[] buf = new byte[n];
        try (FileInputStream fis = new FileInputStream(f)) {
            int got = readFully(fis, buf, 0, n);
            return new String(buf, 0, got, StandardCharsets.UTF_8);
        }
    }

    private static void atomicWrite(File target, byte[] data) throws IOException {
        File tmp = new File(target.getParentFile(), target.getName() + ".tmp");
        try (FileOutputStream fos = new FileOutputStream(tmp)) {
            fos.write(data);
            fos.getFD().sync();
        }
        if (!tmp.renameTo(target)) {
            try (FileOutputStream fos = new FileOutputStream(target)) {
                fos.write(data);
            }
            tmp.delete();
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
}

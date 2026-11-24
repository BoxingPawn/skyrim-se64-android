package com.plum.se64;

import android.content.Context;
import android.database.Cursor;
import android.net.Uri;
import android.os.PowerManager;
import android.provider.DocumentsContract;
import android.util.Log;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.concurrent.atomic.AtomicBoolean;

/**
 * Android Storage Access Framework (SAF) orchestrator over {@link Se64GameBuilder}.
 * Pure {@code android.* + java.*} (zero AndroidX).
 */
public final class Se64SafGameBuilder {
    private static final String TAG = "se64-builder";
    private static final String[] PROJECTION = {
        DocumentsContract.Document.COLUMN_DOCUMENT_ID,
        DocumentsContract.Document.COLUMN_DISPLAY_NAME,
        DocumentsContract.Document.COLUMN_MIME_TYPE,
        DocumentsContract.Document.COLUMN_SIZE,
    };

    private Se64SafGameBuilder() {}

    public static final class SafEntry {
        public final String docId;
        public final String name;
        public final boolean isDir;
        public final long size;

        SafEntry(String docId, String name, boolean isDir, long size) {
            this.docId = docId;
            this.name = name;
            this.isDir = isDir;
            this.size = size;
        }
    }

    public static final class FolderInspection {
        public boolean readable;
        public boolean hasSkyrimExe;
        public long exeSize;
        public boolean isGogExeSize;
        public boolean hasSkyrimCcc;
        public boolean hasDefaultIni;
        public boolean hasD3dxSource;
        public boolean hasX3dSource;
        public boolean hasDataDir;
        public int aePluginCount;
        public int aeBsaCount;
        public boolean hasGermanVoices;
        public String summary = "";
    }

    public static FolderInspection inspectSafFolder(Context ctx, Uri treeUri) {
        FolderInspection info = new FolderInspection();
        if (ctx == null || treeUri == null) {
            info.summary = "Kein Ordner ausgewaehlt.";
            return info;
        }
        try {
            String rootId = DocumentsContract.getTreeDocumentId(treeUri);
            List<SafEntry> top = listChildren(ctx, treeUri, rootId);
            info.readable = true;

            SafEntry dataDir = null;
            SafEntry redistDir = null;
            SafEntry directxDir = null;
            for (SafEntry e : top) {
                String l = e.name.toLowerCase(Locale.ROOT);
                if (!e.isDir) {
                    if (l.equals("skyrimse.exe")) {
                        info.hasSkyrimExe = true;
                        info.exeSize = e.size;
                        info.isGogExeSize = (e.size == Se64GameBuilder.GOG_EXE_BYTES);
                    } else if (l.equals("skyrim.ccc")) {
                        info.hasSkyrimCcc = true;
                    } else if (l.equals("skyrim_default.ini")) {
                        info.hasDefaultIni = true;
                    } else if (l.equals("d3dx9_42.dll") || l.equals(Se64GameBuilder.D3DX9_42_CAB_NAME.toLowerCase(Locale.ROOT))) {
                        info.hasD3dxSource = true;
                    } else if (l.equals("x3daudio1_7.dll") || l.equals(Se64GameBuilder.X3DAUDIO_CAB_NAME.toLowerCase(Locale.ROOT))) {
                        info.hasX3dSource = true;
                    }
                } else {
                    if (l.equals("data")) dataDir = e;
                    else if (l.equals("__redist")) redistDir = e;
                    else if (l.equals("directx")) directxDir = e;
                }
            }

            /* Also allow picking Data/ directly (Steam AE Data folder) */
            if (dataDir == null && countAeEntries(top, info) > 0) {
                info.hasDataDir = true;
            } else if (dataDir != null) {
                info.hasDataDir = true;
                countAeEntries(listChildren(ctx, treeUri, dataDir.docId), info);
            }

            if (redistDir != null) {
                for (SafEntry e : listChildren(ctx, treeUri, redistDir.docId)) {
                    if (e.isDir && e.name.equalsIgnoreCase("DirectX")) {
                        directxDir = e;
                        break;
                    }
                }
            }
            if (directxDir != null) {
                for (SafEntry e : listChildren(ctx, treeUri, directxDir.docId)) {
                    if (e.isDir) continue;
                    String l = e.name.toLowerCase(Locale.ROOT);
                    if (l.equals("d3dx9_42.dll") || l.equals(Se64GameBuilder.D3DX9_42_CAB_NAME.toLowerCase(Locale.ROOT))) {
                        info.hasD3dxSource = true;
                    } else if (l.equals("x3daudio1_7.dll") || l.equals(Se64GameBuilder.X3DAUDIO_CAB_NAME.toLowerCase(Locale.ROOT))) {
                        info.hasX3dSource = true;
                    }
                }
            }

            StringBuilder sb = new StringBuilder();
            if (info.hasSkyrimExe && info.isGogExeSize) {
                sb.append("GOG 1.6.1179 erkannt");
            } else if (info.hasSkyrimExe) {
                sb.append("Steam/Andere EXE (").append(info.exeSize / (1024 * 1024)).append(" MB, AE nutzbar)");
            } else {
                sb.append("Ordner lesbar");
            }
            if (info.hasD3dxSource && info.hasX3dSource) sb.append(" · DirectX OK");
            if (info.aePluginCount > 0) {
                sb.append(" · AE ").append(info.aePluginCount).append("/70 (")
                        .append(info.aeBsaCount).append(" BSA)");
            }
            if (info.hasGermanVoices) sb.append(" · Voices DE");
            info.summary = sb.toString();
        } catch (Exception e) {
            Log.w(TAG, "inspectSafFolder failed: " + e);
            info.readable = false;
            info.summary = "Zugriff fehlgeschlagen: " + e.getMessage();
        }
        return info;
    }

    private static int countAeEntries(List<SafEntry> entries, FolderInspection info) {
        int found = 0;
        for (SafEntry e : entries) {
            if (e.isDir) continue;
            if (Se64GameBuilder.isAeUpgradePlugin(e.name)) {
                info.aePluginCount++;
                found++;
            } else if (Se64GameBuilder.isAeUpgradeBsa(e.name)) {
                info.aeBsaCount++;
                found++;
            } else if (e.name.equalsIgnoreCase("Skyrim - Voices_de0.bsa")) {
                info.hasGermanVoices = true;
            }
        }
        return found;
    }

    public static Se64GameBuilder.BuildSummary buildFromSaf(
            Context ctx,
            Uri gogTreeUri,
            Uri steamAeTreeUri,
            File runDir,
            boolean enableAe,
            AtomicBoolean cancelFlag,
            Se64GameBuilder.ProgressListener cb) throws IOException {

        PowerManager.WakeLock wake = null;
        try {
            PowerManager pm = (PowerManager) ctx.getSystemService(Context.POWER_SERVICE);
            if (pm != null) {
                wake = pm.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "se64:builder");
                wake.acquire(2 * 60 * 60 * 1000L);
            }
        } catch (Exception ignore) {}

        try {
            Se64GameBuilder.ensureRunDirs(runDir);
            Se64GameBuilder.BuildSummary sum = new Se64GameBuilder.BuildSummary();
            checkCancelled(cancelFlag);

            SafLayout gog = gogTreeUri != null ? scanSafLayout(ctx, gogTreeUri, cb, "Scanne GOG-Ordner...") : null;
            checkCancelled(cancelFlag);
            SafLayout steam = steamAeTreeUri != null ? scanSafLayout(ctx, steamAeTreeUri, cb, "Scanne Steam AE-Ordner...") : null;
            checkCancelled(cancelFlag);

            /* 1. Game-image.bin */
            File outImg = new File(runDir, "Game-image.bin");
            if (!outImg.isFile() || outImg.length() != Se64GameBuilder.EXPECTED_GAME_IMAGE_BYTES) {
                SafEntry exeEntry = gog != null ? gog.files.get("skyrimse.exe") : null;
                if (exeEntry == null) {
                    if (steam != null && steam.files.containsKey("skyrimse.exe")) {
                        throw new IOException("Im ausgewaehlten Steam-Ordner liegt Steam SkyrimSE.exe. "
                                + "Fuer Game-image.bin wird zwingend der GOG-1.6.1179-Ordner benoetigt.");
                    }
                    throw new IOException("Kein GOG-Ordner mit SkyrimSE.exe ausgewaehlt.");
                }
                if (cb != null) cb.onProgress(8, "Lese GOG SkyrimSE.exe...");
                byte[] exeBytes = readSafBytes(ctx, gog.treeUri, exeEntry.docId, 48 * 1024 * 1024);
                checkCancelled(cancelFlag);
                if (cb != null) cb.onProgress(16, "Baue Game-image.bin (PE64 + IAT + TLS)...");
                byte[] img = Se64GameBuilder.buildGameImageBytes(exeBytes);
                Se64ConfigStore.atomicWrite(outImg, img);
                sum.builtGameImage = true;
            }

            /* 2. Game-input.bin */
            File outInp = new File(runDir, "Game-input.bin");
            if (!outInp.isFile() || outInp.length() != Se64GameBuilder.EXPECTED_GAME_INPUT_BYTES) {
                Se64GameBuilder.writeGameInputBin(outInp);
                sum.builtGameInput = true;
            }

            /* 3. DirectX redist images */
            File outD3d = new File(runDir, Se64GameBuilder.RedistKind.D3DX9_42.outputFileName);
            if (!outD3d.isFile() || outD3d.length() != Se64GameBuilder.RedistKind.D3DX9_42.sizeOfImage) {
                checkCancelled(cancelFlag);
                if (cb != null) cb.onProgress(22, "Extrahiere & baue redist-d3dx9_42.image (LZX CAB)...");
                SafEntry e = gog != null ? gog.findRedist("d3dx9_42.dll", Se64GameBuilder.D3DX9_42_CAB_NAME) : null;
                if (e == null) {
                    throw new IOException(Se64GameBuilder.D3DX9_42_CAB_NAME + " / d3dx9_42.dll fehlt im GOG-Ordner.");
                }
                byte[] raw = readSafBytes(ctx, gog.treeUri, e.docId, 16 * 1024 * 1024);
                byte[] dll = (raw.length >= 4 && raw[0] == 'M' && raw[1] == 'S' && raw[2] == 'C' && raw[3] == 'F')
                        ? Se64CabExtractor.extractEntry(raw, Se64GameBuilder.RedistKind.D3DX9_42.dllName)
                        : raw;
                Se64ConfigStore.atomicWrite(outD3d,
                        Se64GameBuilder.buildRedistImageBytes(dll, Se64GameBuilder.RedistKind.D3DX9_42));
                sum.builtRedistD3dx = true;
            }

            File outX3d = new File(runDir, Se64GameBuilder.RedistKind.X3DAUDIO1_7.outputFileName);
            if (!outX3d.isFile() || outX3d.length() != Se64GameBuilder.RedistKind.X3DAUDIO1_7.sizeOfImage) {
                checkCancelled(cancelFlag);
                if (cb != null) cb.onProgress(28, "Extrahiere & baue redist-x3daudio1_7.image (LZX CAB)...");
                SafEntry e = gog != null ? gog.findRedist("x3daudio1_7.dll", Se64GameBuilder.X3DAUDIO_CAB_NAME) : null;
                if (e == null) {
                    throw new IOException(Se64GameBuilder.X3DAUDIO_CAB_NAME + " / X3DAudio1_7.dll fehlt im GOG-Ordner.");
                }
                byte[] raw = readSafBytes(ctx, gog.treeUri, e.docId, 16 * 1024 * 1024);
                byte[] dll = (raw.length >= 4 && raw[0] == 'M' && raw[1] == 'S' && raw[2] == 'C' && raw[3] == 'F')
                        ? Se64CabExtractor.extractEntry(raw, Se64GameBuilder.RedistKind.X3DAUDIO1_7.dllName)
                        : raw;
                Se64ConfigStore.atomicWrite(outX3d,
                        Se64GameBuilder.buildRedistImageBytes(dll, Se64GameBuilder.RedistKind.X3DAUDIO1_7));
                sum.builtRedistX3d = true;
            }

            /* 4. Skyrim.ccc */
            SafEntry cccEntry = (gog != null && gog.files.containsKey("skyrim.ccc"))
                    ? gog.files.get("skyrim.ccc")
                    : (steam != null ? steam.files.get("skyrim.ccc") : null);
            Uri cccTree = (gog != null && gog.files.containsKey("skyrim.ccc"))
                    ? gog.treeUri : (steam != null ? steam.treeUri : null);
            File dstCcc = new File(runDir, "Game/Skyrim.ccc");
            if (!dstCcc.isFile() || dstCcc.length() != Se64GameBuilder.SKYRIM_CCC_BYTES) {
                if (cccEntry == null || cccTree == null) {
                    throw new IOException("Skyrim.ccc nicht in GOG- oder Steam-Ordner gefunden.");
                }
                Se64GameBuilder.validateAndWriteSkyrimCcc(readSafBytes(ctx, cccTree, cccEntry.docId, 8192), dstCcc);
                sum.copiedSkyrimCcc = true;
            }

            /* 5. source-file.bin */
            SafEntry iniEntry = (gog != null && gog.files.containsKey("skyrim_default.ini"))
                    ? gog.files.get("skyrim_default.ini")
                    : (steam != null ? steam.files.get("skyrim_default.ini") : null);
            Uri iniTree = (gog != null && gog.files.containsKey("skyrim_default.ini"))
                    ? gog.treeUri : (steam != null ? steam.treeUri : null);
            File dstIni = new File(runDir, "source-file.bin");
            if (!dstIni.isFile() || dstIni.length() != Se64ConfigStore.SOURCE_FILE_BYTES) {
                if (iniEntry == null || iniTree == null) {
                    throw new IOException("Skyrim_Default.ini nicht in GOG- oder Steam-Ordner gefunden.");
                }
                Se64GameBuilder.provisionSourceIni(readSafBytes(ctx, iniTree, iniEntry.docId, 16384), runDir, true);
                sum.builtSourceIni = true;
            }

            /* 6. Data/ & AE */
            File activeData = new File(runDir, "Game/Data");
            File disabledAe = new File(runDir, "Game/AE-Disabled");
            File aeDestDir = enableAe ? activeData : disabledAe;

            boolean hasExistingCoreData = new File(activeData, "Skyrim.esm").isFile()
                    && new File(activeData, "Update.esm").isFile();
            SafLayout primaryDataLayout = (gog != null && gog.dataDirDocId != null) ? gog : null;
            if (primaryDataLayout == null && !hasExistingCoreData && steam != null && steam.dataDirDocId != null) {
                primaryDataLayout = steam;
                sum.usedSteamDataFallback = true;
            }

            if (primaryDataLayout != null && primaryDataLayout.dataDirDocId != null) {
                List<SafEntry> dataItems = listChildren(ctx, primaryDataLayout.treeUri, primaryDataLayout.dataDirDocId);
                for (int i = 0; i < dataItems.size(); i++) {
                    checkCancelled(cancelFlag);
                    SafEntry item = dataItems.get(i);
                    if (item.isDir) {
                        copySafSubdir(ctx, primaryDataLayout.treeUri, item.docId,
                                new File(activeData, item.name), cancelFlag, sum);
                        continue;
                    }
                    String name = item.name;
                    int pct = 32 + (int) (33.0 * (i + 1) / Math.max(1, dataItems.size()));
                    if (Se64GameBuilder.isAeUpgradeFile(name)) {
                        String canon = Se64GameBuilder.canonicalAeFilename(name);
                        if (copySafIfMissing(ctx, primaryDataLayout.treeUri, item,
                                new File(aeDestDir, canon), activeData, disabledAe)) {
                            sum.aeFilesImported++;
                        } else {
                            sum.aeFilesSkipped++;
                        }
                    } else {
                        String canon = Se64GameBuilder.canonicalCoreOrVoiceName(name);
                        if (copySafIfMissing(ctx, primaryDataLayout.treeUri, item,
                                new File(activeData, canon), null, null)) {
                            sum.dataFilesCopied++;
                        } else {
                            sum.dataFilesSkipped++;
                        }
                    }
                    if (cb != null && ((i & 3) == 0 || i + 1 == dataItems.size())) {
                        cb.onProgress(pct, "Basis-Daten: " + name);
                    }
                }
            }

            /* 7. Steam AE Overlay (70 AE plugins+BSAs + Voices_de0.bsa) */
            if (steam != null && steam.dataDirDocId != null && steam != primaryDataLayout) {
                List<SafEntry> steamItems = listChildren(ctx, steam.treeUri, steam.dataDirDocId);
                for (int i = 0; i < steamItems.size(); i++) {
                    checkCancelled(cancelFlag);
                    SafEntry item = steamItems.get(i);
                    if (item.isDir) continue;
                    String name = item.name;
                    String lower = name.toLowerCase(Locale.ROOT);
                    int pct = 65 + (int) (35.0 * (i + 1) / Math.max(1, steamItems.size()));
                    if (Se64GameBuilder.isAeUpgradeFile(name)) {
                        String canon = Se64GameBuilder.canonicalAeFilename(name);
                        if (copySafIfMissing(ctx, steam.treeUri, item,
                                new File(aeDestDir, canon), activeData, disabledAe)) {
                            sum.aeFilesImported++;
                        } else {
                            sum.aeFilesSkipped++;
                        }
                        if (cb != null) cb.onProgress(pct, "AE-Inhalt: " + canon);
                    } else if (lower.startsWith("skyrim - voices_") && lower.endsWith(".bsa")) {
                        String canon = Se64GameBuilder.canonicalCoreOrVoiceName(name);
                        if (copySafIfMissing(ctx, steam.treeUri, item,
                                new File(activeData, canon), null, null)) {
                            sum.dataFilesCopied++;
                            if (cb != null) cb.onProgress(pct, "Stimmen: " + canon);
                        } else {
                            sum.dataFilesSkipped++;
                        }
                    }
                }
            }

            if (cb != null) cb.onProgress(100, "Build abgeschlossen.");
            return sum;
        } finally {
            if (wake != null) {
                try { wake.release(); } catch (Exception ignore) {}
            }
        }
    }

    private static final class SafLayout {
        final Uri treeUri;
        final Map<String, SafEntry> files = new LinkedHashMap<>();
        final Map<String, SafEntry> directxFiles = new LinkedHashMap<>();
        String dataDirDocId;

        SafLayout(Uri treeUri) {
            this.treeUri = treeUri;
        }

        SafEntry findRedist(String dllLower, String cabName) {
            String cabLower = cabName.toLowerCase(Locale.ROOT);
            SafEntry e = files.get(dllLower);
            if (e == null) e = directxFiles.get(dllLower);
            if (e == null) e = directxFiles.get(cabLower);
            if (e == null) e = files.get(cabLower);
            return e;
        }
    }

    private static SafLayout scanSafLayout(Context ctx, Uri treeUri, Se64GameBuilder.ProgressListener cb, String msg)
            throws IOException {
        if (cb != null) cb.onProgress(3, msg);
        SafLayout layout = new SafLayout(treeUri);
        String rootId = DocumentsContract.getTreeDocumentId(treeUri);
        List<SafEntry> top = listChildren(ctx, treeUri, rootId);
        boolean rootLooksLikeData = false;
        SafEntry redist = null;
        SafEntry directx = null;
        for (SafEntry e : top) {
            String l = e.name.toLowerCase(Locale.ROOT);
            if (!e.isDir) {
                layout.files.put(l, e);
                if (Se64GameBuilder.isAeUpgradePlugin(e.name) || l.equals("skyrim.esm")) {
                    rootLooksLikeData = true;
                }
            } else {
                if (l.equals("data")) layout.dataDirDocId = e.docId;
                else if (l.equals("__redist")) redist = e;
                else if (l.equals("directx")) directx = e;
            }
        }
        if (layout.dataDirDocId == null && rootLooksLikeData) {
            layout.dataDirDocId = rootId;
        }
        if (redist != null) {
            for (SafEntry e : listChildren(ctx, treeUri, redist.docId)) {
                if (!e.isDir) layout.directxFiles.put(e.name.toLowerCase(Locale.ROOT), e);
                else if (e.name.equalsIgnoreCase("DirectX")) directx = e;
            }
        }
        if (directx != null) {
            for (SafEntry e : listChildren(ctx, treeUri, directx.docId)) {
                if (!e.isDir) layout.directxFiles.put(e.name.toLowerCase(Locale.ROOT), e);
            }
        }
        return layout;
    }

    private static void copySafSubdir(Context ctx, Uri treeUri, String docId, File dstDir,
                                      AtomicBoolean cancelFlag, Se64GameBuilder.BuildSummary sum) throws IOException {
        if (!dstDir.isDirectory() && !dstDir.mkdirs()) {
            throw new IOException("Kann Ordner nicht anlegen: " + dstDir);
        }
        for (SafEntry e : listChildren(ctx, treeUri, docId)) {
            checkCancelled(cancelFlag);
            if (e.name.contains("..") || e.name.startsWith("/")) continue;
            File dst = new File(dstDir, e.name);
            if (e.isDir) {
                copySafSubdir(ctx, treeUri, e.docId, dst, cancelFlag, sum);
            } else if (copySafIfMissing(ctx, treeUri, e, dst, null, null)) {
                sum.dataFilesCopied++;
            } else {
                sum.dataFilesSkipped++;
            }
        }
    }

    private static boolean copySafIfMissing(Context ctx, Uri treeUri, SafEntry item,
                                            File dst, File altDirA, File altDirB) throws IOException {
        if (item.size >= 0) {
            if (dst.isFile() && dst.length() == item.size) return false;
            if (existsSizeInDir(altDirA, dst.getName(), item.size)) return false;
            if (existsSizeInDir(altDirB, dst.getName(), item.size)) return false;
        } else if (dst.isFile()) {
            return false;
        }
        File parent = dst.getParentFile();
        if (parent != null && !parent.isDirectory() && !parent.mkdirs()) {
            throw new IOException("Kann Ordner nicht anlegen: " + parent);
        }
        File part = new File(parent, dst.getName() + ".part");
        Uri docUri = DocumentsContract.buildDocumentUriUsingTree(treeUri, item.docId);
        try (InputStream in = ctx.getContentResolver().openInputStream(docUri);
             OutputStream out = new FileOutputStream(part)) {
            if (in == null) throw new IOException("Kann SAF-Datei nicht oeffnen: " + item.name);
            byte[] buf = new byte[1 << 16];
            int n;
            while ((n = in.read(buf)) > 0) out.write(buf, 0, n);
        } catch (IOException e) {
            part.delete();
            throw e;
        }
        if (!part.renameTo(dst)) {
            if (dst.exists()) dst.delete();
            if (!part.renameTo(dst)) {
                part.delete();
                throw new IOException("Umbenennen fehlgeschlagen: " + dst);
            }
        }
        return true;
    }

    private static boolean existsSizeInDir(File dir, String canonName, long size) {
        if (dir == null || !dir.isDirectory()) return false;
        File f = new File(dir, canonName);
        if (f.isFile() && f.length() == size) return true;
        File[] list = dir.listFiles();
        if (list == null) return false;
        for (File c : list) {
            if (c.isFile() && c.getName().equalsIgnoreCase(canonName) && c.length() == size) return true;
        }
        return false;
    }

    private static byte[] readSafBytes(Context ctx, Uri treeUri, String docId, int maxBytes) throws IOException {
        Uri docUri = DocumentsContract.buildDocumentUriUsingTree(treeUri, docId);
        try (InputStream in = ctx.getContentResolver().openInputStream(docUri)) {
            if (in == null) throw new IOException("Kann SAF-Datei nicht lesen: " + docId);
            ByteArrayOutputStream out = new ByteArrayOutputStream(65536);
            byte[] buf = new byte[1 << 16];
            int total = 0;
            int n;
            while ((n = in.read(buf)) > 0) {
                total += n;
                if (total > maxBytes) throw new IOException("Datei zu gross (> " + maxBytes + " B)");
                out.write(buf, 0, n);
            }
            return out.toByteArray();
        }
    }

    private static List<SafEntry> listChildren(Context ctx, Uri treeUri, String docId) throws IOException {
        Uri childrenUri = DocumentsContract.buildChildDocumentsUriUsingTree(treeUri, docId);
        List<SafEntry> out = new ArrayList<>();
        try (Cursor c = ctx.getContentResolver().query(childrenUri, PROJECTION, null, null, null)) {
            if (c == null) throw new IOException("SAF-Ordnerabfrage lieferte null.");
            while (c.moveToNext()) {
                String id = c.getString(0);
                String name = c.getString(1);
                String mime = c.getString(2);
                long size = c.getLong(3);
                if (id == null || name == null) continue;
                boolean isDir = DocumentsContract.Document.MIME_TYPE_DIR.equals(mime);
                out.add(new SafEntry(id, name, isDir, size));
            }
        }
        return out;
    }

    private static void checkCancelled(AtomicBoolean cancelFlag) throws IOException {
        if (cancelFlag != null && cancelFlag.get()) {
            throw new IOException("Abgebrochen durch Benutzer.");
        }
    }
}

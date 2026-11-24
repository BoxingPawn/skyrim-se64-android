package com.plum.se64;

import android.content.Context;
import android.database.Cursor;
import android.net.Uri;
import android.os.ParcelFileDescriptor;
import android.provider.DocumentsContract;
import android.provider.OpenableColumns;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.util.ArrayList;
import java.util.Collections;
import java.util.Comparator;
import java.util.List;
import java.util.Locale;
import java.util.concurrent.atomic.AtomicBoolean;

/**
 * Android Storage Access Framework (SAF) helper for copying picked mod archives, single files,
 * extracted mod directories, and zero-copy header peeking over {@link android.os.ParcelFileDescriptor}
 * for Modpack pre-flight audits. Zero AndroidX dependencies.
 */
public final class Se64SafModImporter {
    private static final String[] PROJECTION = {
        DocumentsContract.Document.COLUMN_DOCUMENT_ID,
        DocumentsContract.Document.COLUMN_DISPLAY_NAME,
        DocumentsContract.Document.COLUMN_MIME_TYPE,
        DocumentsContract.Document.COLUMN_SIZE,
    };

    private Se64SafModImporter() {}

    public static final class TreeCopyResult {
        public String rootName = "ModOrdner";
        public int filesCopied;
    }

    public static final class SafArchiveRef {
        public final Uri fileUri;
        public final String name;
        public final long size;

        SafArchiveRef(Uri fileUri, String name, long size) {
            this.fileUri = fileUri;
            this.name = name;
            this.size = size;
        }
    }

    public static String queryDocumentDisplayName(Context ctx, Uri uri) {
        if (ctx == null || uri == null) return "mod.zip";
        String result = null;
        try (Cursor c = ctx.getContentResolver().query(
                uri, new String[]{OpenableColumns.DISPLAY_NAME}, null, null, null)) {
            if (c != null && c.moveToFirst()) result = c.getString(0);
        } catch (Throwable ignore) {}
        if (result == null || result.trim().isEmpty()) {
            String last = uri.getLastPathSegment();
            result = last != null ? last : "mod.zip";
        }
        return result.trim();
    }

    public static String queryTreeRootName(Context ctx, Uri treeUri) {
        if (ctx == null || treeUri == null) return "ModOrdner";
        try {
            String docId = DocumentsContract.getTreeDocumentId(treeUri);
            Uri docUri = DocumentsContract.buildDocumentUriUsingTree(treeUri, docId);
            try (Cursor c = ctx.getContentResolver().query(
                    docUri, new String[]{DocumentsContract.Document.COLUMN_DISPLAY_NAME}, null, null, null)) {
                if (c != null && c.moveToFirst()) {
                    String n = c.getString(0);
                    if (n != null && !n.trim().isEmpty()) return n.trim();
                }
            }
        } catch (Throwable ignore) {}
        return "ModOrdner";
    }

    public static List<SafArchiveRef> listArchiveFilesInSafTree(Context ctx, Uri treeUri) throws IOException {
        List<SafArchiveRef> out = new ArrayList<>();
        if (ctx == null || treeUri == null) return out;
        String rootDocId = DocumentsContract.getTreeDocumentId(treeUri);
        for (DocRow r : listSafChildren(ctx, treeUri, rootDocId)) {
            if (r.isDir) continue;
            String low = r.name.toLowerCase(Locale.ROOT);
            if (low.endsWith(".zip") || low.endsWith(".7z") || low.endsWith(".rar")) {
                Uri fileUri = DocumentsContract.buildDocumentUriUsingTree(treeUri, r.docId);
                out.add(new SafArchiveRef(fileUri, r.name, r.size));
            }
        }
        Collections.sort(out, new Comparator<SafArchiveRef>() {
            @Override public int compare(SafArchiveRef a, SafArchiveRef b) {
                return a.name.compareToIgnoreCase(b.name);
            }
        });
        return out;
    }

    /** Opens a zero-copy seekable {@link Se64SevenZipExtractor.ByteSource} via ParcelFileDescriptor when supported. */
    public static Se64SevenZipExtractor.ByteSource openSeekableByteSource(Context ctx, Uri uri)
            throws IOException {
        final ParcelFileDescriptor pfd = ctx.getContentResolver().openFileDescriptor(uri, "r");
        if (pfd == null) throw new IOException("Kann SAF-Deskriptor nicht oeffnen: " + uri);
        final FileInputStream fis = new FileInputStream(pfd.getFileDescriptor());
        return new Se64SevenZipExtractor.ChannelByteSource(fis.getChannel(), () -> {
            try { fis.close(); } finally { pfd.close(); }
        });
    }

    public static void copySafUriToFile(
            Context ctx,
            Uri uri,
            File destFile,
            AtomicBoolean cancelFlag,
            Se64VortexCatalog.ProgressCb cb) throws IOException {
        File parent = destFile.getParentFile();
        if (parent != null && !parent.isDirectory() && !parent.mkdirs()) {
            throw new IOException("Kann Temp-Verzeichnis nicht anlegen: " + parent);
        }
        try (InputStream in = ctx.getContentResolver().openInputStream(uri);
             FileOutputStream out = new FileOutputStream(destFile)) {
            if (in == null) throw new IOException("Kann ausgewaehlte Datei nicht oeffnen");
            byte[] buf = new byte[65536];
            int n;
            long total = 0;
            while ((n = in.read(buf)) > 0) {
                if (cancelFlag != null && cancelFlag.get()) {
                    throw new IOException("Import abgebrochen.");
                }
                out.write(buf, 0, n);
                total += n;
                if (cb != null && (total & 0xFFFFFL) == 0) {
                    cb.onProgress(0, 0, (total / (1024 * 1024)) + " MB gelesen...");
                }
            }
        }
    }

    public static TreeCopyResult copySafTreeToTempDir(
            Context ctx,
            Uri treeUri,
            File destRoot,
            AtomicBoolean cancelFlag,
            Se64VortexCatalog.ProgressCb cb) throws IOException {
        TreeCopyResult res = new TreeCopyResult();
        res.rootName = queryTreeRootName(ctx, treeUri);
        String rootDocId = DocumentsContract.getTreeDocumentId(treeUri);
        byte[] buf = new byte[65536];
        copyDirRecursive(ctx, treeUri, rootDocId, destRoot, cancelFlag, cb, res, buf);
        return res;
    }

    private static void copyDirRecursive(
            Context ctx,
            Uri treeUri,
            String docId,
            File dstDir,
            AtomicBoolean cancelFlag,
            Se64VortexCatalog.ProgressCb cb,
            TreeCopyResult res,
            byte[] buf) throws IOException {
        if (!dstDir.isDirectory() && !dstDir.mkdirs()) {
            throw new IOException("Kann Ordner nicht anlegen: " + dstDir);
        }
        for (DocRow row : listSafChildren(ctx, treeUri, docId)) {
            if (cancelFlag != null && cancelFlag.get()) {
                throw new IOException("Import abgebrochen.");
            }
            String name = row.name;
            if (name == null || name.isEmpty() || ".".equals(name) || "..".equals(name)
                    || name.indexOf('/') >= 0 || name.indexOf('\\') >= 0) {
                continue;
            }
            File target = new File(dstDir, name);
            if (row.isDir) {
                copyDirRecursive(ctx, treeUri, row.docId, target, cancelFlag, cb, res, buf);
            } else {
                Uri fileUri = DocumentsContract.buildDocumentUriUsingTree(treeUri, row.docId);
                try (InputStream in = ctx.getContentResolver().openInputStream(fileUri);
                     FileOutputStream out = new FileOutputStream(target)) {
                    if (in == null) throw new IOException("Kann Datei nicht lesen: " + name);
                    int n;
                    while ((n = in.read(buf)) > 0) {
                        out.write(buf, 0, n);
                    }
                }
                res.filesCopied++;
                if (cb != null) cb.onProgress(res.filesCopied, 0, name);
            }
        }
    }

    private static final class DocRow {
        final String docId;
        final String name;
        final boolean isDir;
        final long size;

        DocRow(String docId, String name, boolean isDir, long size) {
            this.docId = docId;
            this.name = name;
            this.isDir = isDir;
            this.size = size;
        }
    }

    private static List<DocRow> listSafChildren(Context ctx, Uri treeUri, String docId) throws IOException {
        Uri childrenUri = DocumentsContract.buildChildDocumentsUriUsingTree(treeUri, docId);
        List<DocRow> out = new ArrayList<>();
        try (Cursor c = ctx.getContentResolver().query(childrenUri, PROJECTION, null, null, null)) {
            if (c == null) throw new IOException("SAF-Ordnerabfrage fehlgeschlagen.");
            while (c.moveToNext()) {
                String id = c.getString(0);
                String name = c.getString(1);
                String mime = c.getString(2);
                long size = c.getLong(3);
                if (id == null || name == null) continue;
                boolean isDir = DocumentsContract.Document.MIME_TYPE_DIR.equals(mime);
                out.add(new DocRow(id, name, isDir, size));
            }
        }
        return out;
    }
}

/* SAF import of the user-selected Skyrim Data folder into app-specific storage.
 * Self-contained (java.* + android.* only, no AndroidX): walks the picked
 * document tree with DocumentsContract, streams every file through SHA-256 and
 * writes/keeps a manifest so a re-import resumes and re-verifies instead of
 * duplicating work. Game bytes never leave app-private storage. */
package com.plum.se64;

import android.content.Context;
import android.net.Uri;
import android.provider.DocumentsContract;
import android.util.Log;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.HashMap;
import java.util.Map;

public final class Se64SafImport {
    private static final String TAG = "se64";
    private static final int BUF = 1 << 16;

    public static final class Result {
        public int filesCopied, filesVerifiedSkipped, filesFailed;
        public long bytesCopied;
        public long msElapsed;
        public int manifestEntries;
    }

    private Se64SafImport() {}

    /* Manifest line format shared with the native side and diagnostics:
     * "<64 hex sha256>  <size>  <relative path>\n" */
    public static String manifestLine(String sha256Hex, long size, String rel) {
        return sha256Hex + "  " + size + "  " + rel.replace('\n', ' ') + "\n";
    }

    /** Load an existing manifest into sha/size lookup by relative path (resume support). */
    public static Map<String, String[]> readManifest(File manifestFile) {
        Map<String, String[]> done = new HashMap<>();
        if (!manifestFile.isFile()) return done;
        try (java.io.BufferedReader r = new java.io.BufferedReader(new java.io.FileReader(manifestFile))) {
            String line;
            while ((line = r.readLine()) != null) {
                if (line.length() < 70) continue;
                try {
                    String sha = line.substring(0, 64);
                    int a = line.indexOf("  ", 64);
                    int b = line.indexOf("  ", a + 2);
                    long size = Long.parseLong(line.substring(a + 2, b).trim());
                    String rel = line.substring(b + 2);
                    if (!done.containsKey(rel)) done.put(rel, new String[]{sha, Long.toString(size)});
                } catch (Exception ignore) { /* keep parsing; a torn last line is tolerated */ }
            }
        } catch (IOException e) {
            Log.w(TAG, "manifest read failed: " + e);
        }
        return done;
    }

    private static String shaHex(MessageDigest d) {
        StringBuilder s = new StringBuilder(32);
        for (byte b : d.digest()) s.append(Character.forDigit((b >> 4) & 0xf, 16)).append(Character.forDigit(b & 0xf, 16));
        return s.toString();
    }

    /** Hash a local file (verification/resume path). Returns null on IO error. */
    public static String hashLocalFile(File f) {
        try (InputStream in = new FileInputStream(f)) {
            MessageDigest d = MessageDigest.getInstance("SHA-256");
            byte[] buf = new byte[BUF];
            int n;
            while ((n = in.read(buf)) > 0) d.update(buf, 0, n);
            return shaHex(d);
        } catch (IOException | NoSuchAlgorithmException e) {
            return null;
        }
    }

    /* One file: stream copy + digest; returns sha or null. */
    private static String copyDocument(Context ctx, Uri doc, File dst) throws IOException {
        MessageDigest d;
        try { d = MessageDigest.getInstance("SHA-256"); } catch (NoSuchAlgorithmException e) { throw new IOException(e); }
        File part = new File(dst.getParentFile(), dst.getName() + ".part");
        try (InputStream in = ctx.getContentResolver().openInputStream(doc);
             OutputStream out = new FileOutputStream(part)) {
            if (in == null) throw new IOException("openInputStream null for " + doc);
            byte[] buf = new byte[BUF];
            int n;
            while ((n = in.read(buf)) > 0) { d.update(buf, 0, n); out.write(buf, 0, n); }
        }
        if (!part.renameTo(dst)) throw new IOException("rename failed: " + dst);
        return shaHex(d);
    }

    private static final String[] PROJECTION = {
        DocumentsContract.Document.COLUMN_DOCUMENT_ID,
        DocumentsContract.Document.COLUMN_DISPLAY_NAME,
        DocumentsContract.Document.COLUMN_MIME_TYPE,
        DocumentsContract.Document.COLUMN_SIZE,
    };

    /** Import the whole picked tree into destRoot, appending to manifestFile. Returns stats. */
    public static Result importTree(Context ctx, Uri treeUri, File destRoot, File manifestFile) {
        long t0 = System.currentTimeMillis();
        Result r = new Result();
        Map<String, String[]> done = readManifest(manifestFile);
        try (OutputStream manifest = new FileOutputStream(manifestFile, true)) {
            String rootId = DocumentsContract.getTreeDocumentId(treeUri);
            walk(ctx, treeUri, rootId, destRoot, "", done, manifest, r);
            Log.i(TAG, "import complete: copied=" + r.filesCopied + " verified=" + r.filesVerifiedSkipped
                    + " failed=" + r.filesFailed + " bytes=" + r.bytesCopied);
        } catch (Exception e) {
            Log.e(TAG, "import aborted: " + e);
        }
        r.msElapsed = System.currentTimeMillis() - t0;
        r.manifestEntries = readManifest(manifestFile).size();
        return r;
    }

    private static void walk(Context ctx, Uri treeUri, String docId, File destDir, String relPrefix,
                             Map<String, String[]> done, OutputStream manifest, Result r) throws Exception {
        Uri children = DocumentsContract.buildChildDocumentsUriUsingTree(treeUri, docId);
        int walked = 0;
        try (android.database.Cursor c = ctx.getContentResolver().query(children, PROJECTION, null, null, null)) {
            if (c == null) { Log.w(TAG, "query returned null cursor for " + relPrefix); return; }
            while (c.moveToNext()) {
                if (++walked > 100000) { Log.e(TAG, "entry bound exceeded at " + relPrefix); return; }
                String id = c.getString(0);
                String name = c.getString(1);
                String mime = c.getString(2);
                long size = c.getLong(3);
                if (name == null || name.contains("..") || name.startsWith("/")) { Log.w(TAG, "skip unsafe name " + name); continue; }
                String rel = relPrefix.isEmpty() ? name : relPrefix + "/" + name;
                File target = new File(destDir, rel);
                if (DocumentsContract.Document.MIME_TYPE_DIR.equals(mime)) {
                    if (!target.isDirectory() && !target.mkdirs())
                        throw new IOException("mkdir failed: " + target);
                    walk(ctx, treeUri, id, target, rel, done, manifest, r);
                    continue;
                }
                if (target.isFile() && target.length() == size) {
                    String[] prev = done.get(rel);
                    if (prev != null && prev[1].equals(Long.toString(size))) {
                        String local = hashLocalFile(target); /* re-verify before skipping */
                        if (local != null && local.equals(prev[0])) { r.filesVerifiedSkipped++; continue; }
                        Log.w(TAG, "verify mismatch on " + rel + " (re-copying)");
                    }
                }
                if (!target.getParentFile().isDirectory() && !target.getParentFile().mkdirs())
                    throw new IOException("mkdir failed: " + target.getParentFile());
                String sha = null;
                try {
                    sha = copyDocument(ctx, DocumentsContract.buildDocumentUriUsingTree(treeUri, id), target);
                    r.filesCopied++;
                    r.bytesCopied += size;
                } catch (Exception e) {
                    r.filesFailed++;
                    Log.e(TAG, "copy failed " + rel + ": " + e);
                }
                if (sha != null) {
                    manifest.write(manifestLine(sha, size, rel).getBytes("UTF-8"));
                    manifest.flush();
                    if ((r.filesCopied & 0x3f) == 1)
                        Log.i(TAG, "imported " + r.filesCopied + " files, " + r.bytesCopied + " bytes, last=" + rel);
                }
            }
        }
    }
}

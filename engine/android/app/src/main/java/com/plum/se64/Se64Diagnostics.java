/* SE64 M3 shell diagnostics: bounded logcat lines only (no UI dependencies). */
package com.plum.se64;

import android.content.Context;
import android.content.pm.ApplicationInfo;
import android.os.Build;
import android.os.Environment;
import android.os.StatFs;
import android.util.Log;

import java.io.File;
import java.util.Arrays;

public final class Se64Diagnostics {
    private static final String TAG = "se64";

    private Se64Diagnostics() {}

    public static void logFingerprint() {
        Log.i(TAG, "device=" + Build.FINGERPRINT + " model=" + Build.MODEL
                + " sdk=" + Build.VERSION.SDK_INT + " abis=" + Arrays.toString(Build.SUPPORTED_ABIS));
    }

    public static void logDir(String what, File dir) {
        if (dir == null) { Log.i(TAG, what + "=null"); return; }
        String abs;
        try { abs = dir.getCanonicalPath(); } catch (Exception e) { abs = dir.getAbsolutePath(); }
        String state;
        try {
            state = dir.isDirectory() ? "dir-exists" : (dir.mkdirs() ? "dir-created" : "dir-missing");
        } catch (Exception e) { state = "dir-error:" + e; }
        Log.i(TAG, what + "=" + abs + " (" + state + ", free=" + usableGib(dir) + " GiB)");
    }

    public static String usableGib(File f) {
        try {
            StatFs s = new StatFs(f.getAbsolutePath());
            return String.format("%.1f", s.getAvailableBytes() / (1024.0 * 1024.0 * 1024.0));
        } catch (Exception e) {
            return "?";
        }
    }

    /** Bounded listing of the packaged native libraries (first 24 entries). */
    public static void logNativeLibs(Context ctx) {
        ApplicationInfo ai = ctx.getApplicationInfo();
        File libDir = new File(ai.nativeLibraryDir);
        File[] libs = libDir.listFiles();
        Log.i(TAG, "nativeLibraryDir=" + ai.nativeLibraryDir
                + (libs == null ? " (unreadable)" : " (" + libs.length + " files)"));
        if (libs == null) return;
        Arrays.sort(libs);
        int shown = 0;
        for (File lib : libs) {
            if (shown++ >= 24) { Log.i(TAG, "nativeLibraryDir: ... " + (libs.length - shown + 1) + " more"); break; }
            Log.i(TAG, "  " + lib.getName() + " " + lib.length() + " bytes");
        }
    }

    public static void logExternalState() {
        Log.i(TAG, "externalStorageState=" + Environment.getExternalStorageState());
    }
}

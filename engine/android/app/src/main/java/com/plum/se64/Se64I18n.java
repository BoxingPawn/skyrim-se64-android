package com.plum.se64;

import android.content.Context;
import android.content.res.Configuration;
import android.os.Build;
import java.util.Locale;

/**
 * Lightweight system-locale helper for all Android UI menus (Launcher, Mod Manager,
 * In-Game Side-Drawer, Touch Controls / Layout Editor, SKSE & Keyboard overlays).
 *
 * Uses German when the Android system locale starts with "de" (de, de-DE, de-CH, de-AT),
 * and English for all other system locales.
 */
final class Se64I18n {
    private Se64I18n() {}

    static boolean isGerman(Context ctx) {
        Locale loc = null;
        if (ctx != null) {
            try {
                Configuration cfg = ctx.getResources().getConfiguration();
                if (Build.VERSION.SDK_INT >= 24 && !cfg.getLocales().isEmpty()) {
                    loc = cfg.getLocales().get(0);
                } else {
                    @SuppressWarnings("deprecation")
                    Locale legacy = cfg.locale;
                    loc = legacy;
                }
            } catch (Throwable ignore) {}
        }
        if (loc == null) loc = Locale.getDefault();
        String lang = loc != null ? loc.getLanguage() : "";
        return lang != null && lang.toLowerCase(Locale.ROOT).startsWith("de");
    }

    static boolean isGerman() {
        return isGerman(null);
    }

    static String tr(Context ctx, String de, String en) {
        return isGerman(ctx) ? de : en;
    }

    static String tr(boolean de, String deText, String enText) {
        return de ? deText : enText;
    }

    static String trf(boolean de, String deFmt, String enFmt, Object... args) {
        return String.format(de ? Locale.GERMAN : Locale.US, de ? deFmt : enFmt, args);
    }
}

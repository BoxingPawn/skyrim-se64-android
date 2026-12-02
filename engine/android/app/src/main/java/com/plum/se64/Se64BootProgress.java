package com.plum.se64;

/** Measured successful Win32 reads (and live Lazy JIT cache growth), not a percentage or ETA. */
final class Se64BootProgress {
    static String text(long reads, long bytes) {
        return text(reads, bytes, false, 0L);
    }

    static String text(long reads, long bytes, boolean lazyJit, long jitCacheBytes) {
        reads = Math.max(0, reads);
        bytes = Math.max(0, bytes);
        jitCacheBytes = Math.max(0, jitCacheBytes);
        String mb = (bytes / 1_000_000) + "." + ((bytes % 1_000_000) / 100_000);
        String cacheMb = (jitCacheBytes / 1_000_000) + "." + ((jitCacheBytes % 1_000_000) / 100_000);
        if (lazyJit) {
            if (reads == 0) {
                if (Se64I18n.isGerman()) {
                    return "\u26A1 Lazy JIT kompiliert: " + cacheMb + " MB gecacht\n"
                            + "Folge-Starts laden direkt aus dem Cache \u00B7 Tippen zum Ausblenden";
                }
                return "\u26A1 Lazy JIT compiling: " + cacheMb + " MB cached\n"
                        + "Next launch loads straight from cache \u00B7 tap to hide";
            }
            if (Se64I18n.isGerman()) {
                return "\u26A1 Lazy JIT \u00B7 Lade: " + reads + " Zugriffe / " + mb + " MB (Cache: " + cacheMb + " MB)\n"
                        + "Tippen zum Ausblenden";
            }
            return "\u26A1 Lazy JIT \u00B7 Loading: " + reads + " reads / " + mb + " MB (Cache: " + cacheMb + " MB)\n"
                    + "Tap to hide";
        }
        if (Se64I18n.isGerman()) {
            return "Lade: " + reads + " Zugriffe / " + mb + " MB\n"
                    + "Erster Start kann 20+ Minuten dauern \u00B7 Tippen zum Ausblenden";
        }
        return "Loading: " + reads + " reads / " + mb + " MB\n"
                + "First start can take 20+ minutes \u00B7 tap to hide";
    }
}

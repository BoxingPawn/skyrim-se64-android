package com.plum.se64;

/** Live boot progress state (phase text + smooth 0..1000 progress bar value) for AOT & Lazy JIT. */
final class Se64BootProgress {
    static final class State {
        final String title;
        final String detail;
        final String hint;
        final int permille; // 0..1000

        State(String title, String detail, String hint, int permille) {
            this.title = title;
            this.detail = detail;
            this.hint = hint;
            this.permille = Math.max(0, Math.min(1000, permille));
        }

        int percent() {
            return permille / 10;
        }
    }

    /** Typical cold-boot Lazy JIT cache size at Main Menu (~34 MB) for bar estimation. */
    private static final long COLD_JIT_TARGET_BYTES = 34_000_000L;
    /** Typical Win32 file reads before Main Menu (~1,200 vanilla / ~2,500+ modded). */
    private static final long BOOT_READS_TARGET = 1_200L;

    static String text(long reads, long bytes) {
        return text(reads, bytes, false, 0L);
    }

    static String text(long reads, long bytes, boolean lazyJit, long jitCacheBytes) {
        State s = compute(reads, bytes, lazyJit, jitCacheBytes, false, 0L, 0);
        return s.title + "\n" + s.detail;
    }

    static State compute(long reads, long bytes, boolean lazyJit, long jitCacheBytes,
                         boolean warmCache, long elapsedSec, int prevPermille) {
        reads = Math.max(0, reads);
        bytes = Math.max(0, bytes);
        jitCacheBytes = Math.max(0, jitCacheBytes);
        elapsedSec = Math.max(0, elapsedSec);

        boolean de = Se64I18n.isGerman();
        String mb = (bytes / 1_000_000) + "." + ((bytes % 1_000_000) / 100_000);
        String cacheMb = (jitCacheBytes / 1_000_000) + "." + ((jitCacheBytes % 1_000_000) / 100_000);
        String timeStr = elapsedSec > 0 ? (" · " + elapsedSec + " s") : "";

        int p;
        String title;
        String detail;
        String hint;

        if (lazyJit) {
            if (warmCache) {
                // Warm start: cache is already populated -> jumps straight into loading & Vulkan init
                int readPart = (int) Math.min(620L, (reads * 620L) / BOOT_READS_TARGET);
                int timePart = (int) Math.min(200L, elapsedSec * 8L);
                p = 150 + Math.max(readPart, timePart);
                if (p > 960) p = 960;
                title = de
                        ? "\u26A1 Lazy JIT · Lade aus Cache (" + (p / 10) + "%" + timeStr + ")"
                        : "\u26A1 Lazy JIT · Loading from cache (" + (p / 10) + "%" + timeStr + ")";
                detail = de
                        ? "Cache: " + cacheMb + " MB · " + reads + " Dateien (" + mb + " MB)"
                        : "Cache: " + cacheMb + " MB · " + reads + " reads (" + mb + " MB)";
                hint = de
                        ? "Vulkan & Spieldaten werden vorbereitet · Tippen zum Ausblenden"
                        : "Preparing Vulkan & game data · tap to hide";
            } else {
                // First cold start: track real JIT cache growth (0..34 MB) + game reads + Vulkan init
                int jitPart = (int) Math.min(540L, (jitCacheBytes * 540L) / COLD_JIT_TARGET_BYTES);
                int readPart = (int) Math.min(240L, (reads * 240L) / BOOT_READS_TARGET);
                int timePart = (int) Math.min(180L, elapsedSec * 4L);
                int baseFloor = (int) Math.min(80L, 20L + elapsedSec * 3L);
                p = Math.max(baseFloor, 40 + jitPart + Math.max(readPart, timePart));
                if (p > 960) p = 960;

                if (jitCacheBytes < 18_000_000L && reads < 50) {
                    title = de
                            ? "\u26A1 Erster Start · Kompiliere ARM64 (" + (p / 10) + "%" + timeStr + ")"
                            : "\u26A1 First launch · Compiling ARM64 (" + (p / 10) + "%" + timeStr + ")";
                    detail = de
                            ? "On-Device JIT-Cache: " + cacheMb + " MB kompiliert"
                            : "On-device JIT cache: " + cacheMb + " MB compiled";
                } else if (elapsedSec >= 12 && reads >= 400) {
                    title = de
                            ? "\u26A1 Erster Start · Initialisiere Vulkan & Mods (" + (p / 10) + "%" + timeStr + ")"
                            : "\u26A1 First launch · Initializing Vulkan & mods (" + (p / 10) + "%" + timeStr + ")";
                    detail = de
                            ? "JIT-Cache: " + cacheMb + " MB · " + reads + " Dateien (" + mb + " MB)"
                            : "JIT cache: " + cacheMb + " MB · " + reads + " reads (" + mb + " MB)";
                } else {
                    title = de
                            ? "\u26A1 Erster Start · Lade Skyrim & Shader (" + (p / 10) + "%" + timeStr + ")"
                            : "\u26A1 First launch · Loading Skyrim & shaders (" + (p / 10) + "%" + timeStr + ")";
                    detail = de
                            ? "JIT-Cache: " + cacheMb + " MB · " + reads + " Dateien (" + mb + " MB)"
                            : "JIT cache: " + cacheMb + " MB · " + reads + " reads (" + mb + " MB)";
                }
                hint = de
                        ? "Kompiliert SkyrimSE.exe einmalig (~30–45 s) — Folge-Starts sind schneller · Tippen zum Ausblenden"
                        : "Compiles SkyrimSE.exe once (~30–45 s) — future starts load from cache · tap to hide";
            }
        } else {
            int readPart = (int) Math.min(780L, (reads * 780L) / BOOT_READS_TARGET);
            int timePart = (int) Math.min(180L, elapsedSec * 5L);
            p = Math.min(960, 40 + Math.max(readPart, timePart));
            title = de
                    ? "Lade Skyrim SE (" + (p / 10) + "%" + timeStr + ")"
                    : "Loading Skyrim SE (" + (p / 10) + "%" + timeStr + ")";
            detail = de
                    ? reads + " Dateien · " + mb + " MB geladen"
                    : reads + " reads · " + mb + " MB loaded";
            hint = de
                    ? "Shader & Spieldaten werden initialisiert · Tippen zum Ausblenden"
                    : "Initializing shaders & game data · tap to hide";
        }

        // Keep bar monotonically advancing so users never see it jump backwards
        if (p < prevPermille) p = prevPermille;
        return new State(title, detail, hint, p);
    }
}

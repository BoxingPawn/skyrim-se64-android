package com.plum.se64;

/** Measured successful Win32 reads, not files, a percentage or an ETA. */
final class Se64BootProgress {
    static String text(long reads, long bytes) {
        reads = Math.max(0, reads);
        bytes = Math.max(0, bytes);
        String mb = (bytes / 1_000_000) + "." + ((bytes % 1_000_000) / 100_000);
        if (Se64I18n.isGerman()) {
            return "Lade: " + reads + " Zugriffe / " + mb + " MB\n"
                    + "Erster Start kann 20+ Minuten dauern \u00B7 Tippen zum Ausblenden";
        }
        return "Loading: " + reads + " reads / " + mb + " MB\n"
                + "First start can take 20+ minutes \u00B7 tap to hide";
    }
}

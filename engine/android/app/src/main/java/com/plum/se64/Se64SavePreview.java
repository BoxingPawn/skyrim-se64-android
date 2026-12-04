package com.plum.se64;

import android.graphics.Bitmap;

import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.util.Locale;

/**
 * Pure-Java Skyrim SE (.ess) save header & embedded screenshot thumbnail reader.
 * Reads only the uncompressed header + RGBA/RGB thumbnail (~250 KB) in ~2 ms on a
 * background thread so the Launcher can display the player's latest character,
 * location, level, playtime, and a soft ambient backdrop with zero bundled artwork.
 */
final class Se64SavePreview {
    private static final byte[] ESS_MAGIC = "TESV_SAVEGAME".getBytes(StandardCharsets.US_ASCII);
    private static final int MAX_SHOT_DIM = 1024;

    static final class LatestSave {
        final String fileName;
        final String playerName;
        final int level;
        final String location;
        final String playtimeFormatted;
        final String raceFormatted;
        final int saveNumber;
        final long lastModifiedMs;
        final Bitmap thumbnail;
        final Bitmap ambientBlur;

        LatestSave(String fileName, String playerName, int level, String location,
                   String playtimeFormatted, String raceFormatted, int saveNumber,
                   long lastModifiedMs, Bitmap thumbnail, Bitmap ambientBlur) {
            this.fileName = fileName;
            this.playerName = playerName;
            this.level = level;
            this.location = location;
            this.playtimeFormatted = playtimeFormatted;
            this.raceFormatted = raceFormatted;
            this.saveNumber = saveNumber;
            this.lastModifiedMs = lastModifiedMs;
            this.thumbnail = thumbnail;
            this.ambientBlur = ambientBlur;
        }
    }

    private Se64SavePreview() {}

    /** Scans the profile's Saves directory and decodes the newest valid .ess save. */
    static LatestSave loadLatest(File profileDir) {
        if (profileDir == null) return null;
        File savesDir = new File(profileDir, "Documents/My Games/Skyrim Special Edition GOG/Saves");
        if (!savesDir.isDirectory()) return null;
        File[] files = savesDir.listFiles();
        if (files == null || files.length == 0) return null;

        File newest = null;
        long newestMs = Long.MIN_VALUE;
        for (File f : files) {
            if (!f.isFile()) continue;
            String n = f.getName().toLowerCase(Locale.ROOT);
            if (!n.endsWith(".ess")) continue;
            long m = f.lastModified();
            if (m > newestMs) {
                newestMs = m;
                newest = f;
            }
        }
        if (newest == null) return null;
        return parseEssFile(newest);
    }

    private static LatestSave parseEssFile(File file) {
        try (FileInputStream in = new FileInputStream(file)) {
            byte[] prefix = readExact(in, 17);
            if (prefix == null) return null;
            for (int i = 0; i < ESS_MAGIC.length; i++) {
                if (prefix[i] != ESS_MAGIC[i]) return null;
            }
            int headerSize = readLe32(prefix, 13);
            if (headerSize < 32 || headerSize > 65536) return null;

            byte[] hdr = readExact(in, headerSize);
            if (hdr == null) return null;

            int off = 0;
            int version = readLe32(hdr, off); off += 4;
            int saveNum = readLe32(hdr, off); off += 4;

            String[] strOut = new String[1];
            off = readWString(hdr, off, strOut);
            if (off < 0) return null;
            String playerName = strOut[0].trim();

            if (off + 4 > hdr.length) return null;
            int level = readLe32(hdr, off); off += 4;

            off = readWString(hdr, off, strOut);
            if (off < 0) return null;
            String location = strOut[0].trim();

            off = readWString(hdr, off, strOut);
            if (off < 0) return null;
            String rawPlaytime = strOut[0].trim();

            off = readWString(hdr, off, strOut);
            if (off < 0) return null;
            String rawRace = strOut[0].trim();

            /* playerSex(2) + playerCurExp(4) + playerLvlUpExp(4) + filetime(8) = 18 bytes */
            if (off + 18 + 8 > hdr.length) return null;
            off += 18;
            int shotW = readLe32(hdr, off); off += 4;
            int shotH = readLe32(hdr, off); off += 4;

            Bitmap thumb = null;
            Bitmap blur = null;
            if (shotW > 0 && shotW <= MAX_SHOT_DIM && shotH > 0 && shotH <= MAX_SHOT_DIM) {
                int bpp = (version >= 12) ? 4 : 3;
                int shotBytes = shotW * shotH * bpp;
                byte[] pixels = readExact(in, shotBytes);
                if (pixels != null) {
                    int[] argb = new int[shotW * shotH];
                    if (bpp == 4) {
                        for (int i = 0, p = 0; i < argb.length; i++, p += 4) {
                            int r = pixels[p] & 0xFF;
                            int g = pixels[p + 1] & 0xFF;
                            int b = pixels[p + 2] & 0xFF;
                            argb[i] = 0xFF000000 | (r << 16) | (g << 8) | b;
                        }
                    } else {
                        for (int i = 0, p = 0; i < argb.length; i++, p += 3) {
                            int r = pixels[p] & 0xFF;
                            int g = pixels[p + 1] & 0xFF;
                            int b = pixels[p + 2] & 0xFF;
                            argb[i] = 0xFF000000 | (r << 16) | (g << 8) | b;
                        }
                    }
                    thumb = Bitmap.createBitmap(argb, shotW, shotH, Bitmap.Config.ARGB_8888);
                    blur = createSoftAmbientBitmap(thumb);
                }
            }

            return new LatestSave(
                    file.getName(),
                    playerName.isEmpty() ? "Dragonborn" : playerName,
                    Math.max(1, level),
                    location.isEmpty() ? "Skyrim" : location,
                    formatPlaytime(rawPlaytime),
                    formatRace(rawRace),
                    saveNum,
                    file.lastModified(),
                    thumb,
                    blur
            );
        } catch (Throwable ignored) {
            return null;
        }
    }

    /** Downscales + 3-pass separable box-blurs into a tiny soft ambient backdrop bitmap (< 2 ms). */
    private static Bitmap createSoftAmbientBitmap(Bitmap src) {
        if (src == null) return null;
        int w = 72;
        int h = 44;
        Bitmap small = Bitmap.createScaledBitmap(src, w, h, true);
        int[] buf = new int[w * h];
        int[] tmp = new int[w * h];
        small.getPixels(buf, 0, w, 0, 0, w, h);
        for (int pass = 0; pass < 3; pass++) {
            boxBlurH(buf, tmp, w, h, 4);
            boxBlurV(tmp, buf, w, h, 4);
        }
        Bitmap out = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888);
        out.setPixels(buf, 0, w, 0, 0, w, h);
        if (small != src) small.recycle();
        return out;
    }

    private static void boxBlurH(int[] src, int[] dst, int w, int h, int r) {
        int span = r * 2 + 1;
        for (int y = 0; y < h; y++) {
            int row = y * w;
            int sr = 0, sg = 0, sb = 0;
            for (int x = -r; x <= r; x++) {
                int c = src[row + clamp(x, 0, w - 1)];
                sr += (c >> 16) & 0xFF;
                sg += (c >> 8) & 0xFF;
                sb += c & 0xFF;
            }
            for (int x = 0; x < w; x++) {
                dst[row + x] = 0xFF000000 | ((sr / span) << 16) | ((sg / span) << 8) | (sb / span);
                int cOut = src[row + clamp(x - r, 0, w - 1)];
                int cIn = src[row + clamp(x + r + 1, 0, w - 1)];
                sr += ((cIn >> 16) & 0xFF) - ((cOut >> 16) & 0xFF);
                sg += ((cIn >> 8) & 0xFF) - ((cOut >> 8) & 0xFF);
                sb += (cIn & 0xFF) - (cOut & 0xFF);
            }
        }
    }

    private static void boxBlurV(int[] src, int[] dst, int w, int h, int r) {
        int span = r * 2 + 1;
        for (int x = 0; x < w; x++) {
            int sr = 0, sg = 0, sb = 0;
            for (int y = -r; y <= r; y++) {
                int c = src[clamp(y, 0, h - 1) * w + x];
                sr += (c >> 16) & 0xFF;
                sg += (c >> 8) & 0xFF;
                sb += c & 0xFF;
            }
            for (int y = 0; y < h; y++) {
                dst[y * w + x] = 0xFF000000 | ((sr / span) << 16) | ((sg / span) << 8) | (sb / span);
                int cOut = src[clamp(y - r, 0, h - 1) * w + x];
                int cIn = src[clamp(y + r + 1, 0, h - 1) * w + x];
                sr += ((cIn >> 16) & 0xFF) - ((cOut >> 16) & 0xFF);
                sg += ((cIn >> 8) & 0xFF) - ((cOut >> 8) & 0xFF);
                sb += (cIn & 0xFF) - (cOut & 0xFF);
            }
        }
    }

    private static int clamp(int v, int lo, int hi) {
        return v < lo ? lo : (v > hi ? hi : v);
    }

    private static String formatPlaytime(String raw) {
        if (raw == null || raw.isEmpty()) return "";
        String[] parts = raw.split("\\.");
        if (parts.length >= 2) {
            try {
                int h = Integer.parseInt(parts[0]);
                int m = Integer.parseInt(parts[1]);
                if (h > 0) return h + "h " + m + "m";
                return m + "m";
            } catch (NumberFormatException ignored) {}
        }
        return raw;
    }

    private static String formatRace(String raw) {
        if (raw == null || raw.isEmpty()) return "";
        String s = raw.replace("RaceVampire", "").replace("Race", "");
        return s.isEmpty() ? raw : s;
    }

    private static byte[] readExact(FileInputStream in, int len) throws IOException {
        byte[] out = new byte[len];
        int got = 0;
        while (got < len) {
            int n = in.read(out, got, len - got);
            if (n <= 0) return null;
            got += n;
        }
        return out;
    }

    private static int readLe16(byte[] b, int o) {
        return (b[o] & 0xFF) | ((b[o + 1] & 0xFF) << 8);
    }

    private static int readLe32(byte[] b, int o) {
        return (b[o] & 0xFF)
                | ((b[o + 1] & 0xFF) << 8)
                | ((b[o + 2] & 0xFF) << 16)
                | ((b[o + 3] & 0xFF) << 24);
    }

    private static int readWString(byte[] b, int o, String[] out) {
        if (o + 2 > b.length) return -1;
        int n = readLe16(b, o);
        o += 2;
        if (o + n > b.length) return -1;
        out[0] = new String(b, o, n, StandardCharsets.UTF_8);
        return o + n;
    }
}

package com.plum.se64;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.HashMap;
import java.util.LinkedHashMap;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * Pure-Java SE64 runtime file builder & Anniversary Edition manager (zero {@code android.*}
 * dependencies so every PE, INI, and AE contract can be verified directly on HOST JDK).
 *
 * <p>Builds:
 * <ul>
 *   <li>{@code Game-image.bin} (58,973,696 B) directly from GOG 1.6.1179 {@code SkyrimSE.exe}.</li>
 *   <li>{@code Game-input.bin} (48 B) deterministic startup fixture.</li>
 *   <li>{@code redist-d3dx9_42.image} and {@code redist-x3daudio1_7.image} directly from GOG
 *       DirectX CABs (via {@link Se64CabExtractor}) or loose redist DLLs, with exact IAT
 *       bindings matching {@code redist64.py}.</li>
 *   <li>Normalized 1859-byte {@code source-file.bin} / {@code source-file.default} and
 *       unmodified 2035-byte {@code Game/Skyrim.ccc}.</li>
 *   <li>Atomic ON/OFF Anniversary Edition toggle moving the 70 AE Upgrade creations (140 files)
 *       between {@code Game/Data/} and {@code Game/AE-Disabled/} without ever modifying
 *       {@code Skyrim.ccc}, base SE/free creations, or saves.</li>
 * </ul>
 */
public final class Se64GameBuilder {
    public static final String GOG_EXE_SHA256 =
            "9b0fc7880c4b12d436bfb59bcae64868f176dbc04010adbd9bc2ecb64bc8ed3f";
    public static final long GOG_EXE_BYTES = 36_958_208L;

    public static final String EXPECTED_GAME_IMAGE_SHA256 =
            "9c90444d0fe8432247edd4a2105eacf6387f66e519435dd2bc80acb0b263fc9e";
    public static final int EXPECTED_GAME_IMAGE_BYTES = 58_973_696;

    public static final String EXPECTED_GAME_INPUT_SHA256 =
            "23e043aa2df2d0090d8c7b2c0507cc48a69f76dfca5957d604758af0502f8fbd";
    public static final int EXPECTED_GAME_INPUT_BYTES = 48;

    public static final String D3DX9_42_DLL_SHA256 =
            "1d6f5aa25ac2f1e55d3fd89cd5b33edd4de3709bf0353c75ab8645cebc087fa5";
    public static final String EXPECTED_D3DX9_42_IMAGE_SHA256 =
            "3635ed8f9c19b901714809aa6260dabc318a44dc6d7de7bf0eeff35dee3ae800";
    public static final int EXPECTED_D3DX9_42_IMAGE_BYTES = 0x275000;

    public static final String X3DAUDIO1_7_DLL_SHA256 =
            "9460709339701ad471a5cabe6365355f4d586dc4fcb86507c1331839dc555446";
    public static final String EXPECTED_X3DAUDIO1_7_IMAGE_SHA256 =
            "cbb661fa4460f5922cdbe34cf3faa5aae663e442c527a81b41cf4a0f54dec7d5";
    public static final int EXPECTED_X3DAUDIO1_7_IMAGE_BYTES = 0x9000;

    public static final String SKYRIM_CCC_SHA256 =
            "abdbd029c2aaf1c401c7537ae8bd9201258eb68a36f0513253c54d7c0e244a3b";
    public static final int SKYRIM_CCC_BYTES = 2035;

    public static final String D3DX9_42_CAB_NAME = "Aug2009_d3dx9_42_x64.cab";
    public static final String X3DAUDIO_CAB_NAME = "Feb2010_X3DAudio_x64.cab";

    private static final long THUNK_BASE = 0x7001000000L;
    private static final long REDIST_STOP_BASE = 0x7013000000L;

    public enum RedistKind {
        D3DX9_42("d3dx9_42.dll", D3DX9_42_DLL_SHA256,
                EXPECTED_D3DX9_42_IMAGE_BYTES, EXPECTED_D3DX9_42_IMAGE_SHA256,
                "redist-d3dx9_42.image"),
        X3DAUDIO1_7("X3DAudio1_7.dll", X3DAUDIO1_7_DLL_SHA256,
                EXPECTED_X3DAUDIO1_7_IMAGE_BYTES, EXPECTED_X3DAUDIO1_7_IMAGE_SHA256,
                "redist-x3daudio1_7.image");

        public final String dllName;
        public final String expectedDllSha256;
        public final int sizeOfImage;
        public final String expectedImageSha256;
        public final String outputFileName;

        RedistKind(String dllName, String expectedDllSha256, int sizeOfImage,
                   String expectedImageSha256, String outputFileName) {
            this.dllName = dllName;
            this.expectedDllSha256 = expectedDllSha256;
            this.sizeOfImage = sizeOfImage;
            this.expectedImageSha256 = expectedImageSha256;
            this.outputFileName = outputFileName;
        }
    }

    private static final Map<String, Long> SHARED_REDIST_BINDINGS;
    private static final Map<String, Long> X3D_BINDINGS;
    static {
        Map<String, Long> shared = new HashMap<>();
        shared.put("RtlCaptureContext", 0x7001000770L);
        shared.put("RtlLookupFunctionEntry", 0x7001000780L);
        shared.put("RtlVirtualUnwind", 0x7001000790L);
        SHARED_REDIST_BINDINGS = Collections.unmodifiableMap(shared);

        Map<String, Long> x3d = new HashMap<>(shared);
        x3d.put("tanf", 0x7001001e50L);
        x3d.put("cosf", 0x7001001f70L);
        x3d.put("acosf", 0x7001001f40L);
        x3d.put("atan2f", 0x7001001e20L);
        x3d.put("sin", 0x7001001f00L);
        x3d.put("sinf", 0x7001001f60L);
        X3D_BINDINGS = Collections.unmodifiableMap(x3d);
    }

    /** 5 base/free SE creations included in Skyrim SE (never toggled off with AE Upgrade). */
    public static final String[] FREE_SE_PLUGINS = {
        "ccBGSSSE001-Fish.esm",
        "ccBGSSSE025-AdvDSGS.esm",
        "ccBGSSSE037-Curios.esl",
        "ccQDRSSE001-SurvivalMode.esl",
        "_ResourcePack.esl",
    };

    /** Exact 70 Anniversary Edition Upgrade Creation Club plugins (paired 1:1 with <stem>.bsa). */
    public static final String[] AE_UPGRADE_PLUGINS = {
        "ccASVSSE001-ALMSIVI.esm",
        "ccBGSSSE002-ExoticArrows.esl",
        "ccBGSSSE003-Zombies.esl",
        "ccBGSSSE004-RuinsEdge.esl",
        "ccBGSSSE005-Goldbrand.esl",
        "ccBGSSSE006-StendarsHammer.esl",
        "ccBGSSSE007-Chrysamere.esl",
        "ccBGSSSE010-PetDwarvenArmoredMudcrab.esl",
        "ccBGSSSE011-HrsArmrElvn.esl",
        "ccBGSSSE012-HrsArmrStl.esl",
        "ccBGSSSE014-SpellPack01.esl",
        "ccBGSSSE019-StaffofSheogorath.esl",
        "ccBGSSSE020-GrayCowl.esl",
        "ccBGSSSE021-LordsMail.esl",
        "ccMTYSSE001-KnightsoftheNine.esl",
        "ccTWBSSE001-PuzzleDungeon.esm",
        "ccEEJSSE001-Hstead.esm",
        "ccQDRSSE002-Firewood.esl",
        "ccBGSSSE018-Shadowrend.esl",
        "ccBGSSSE035-PetNHound.esl",
        "ccFSVSSE001-Backpacks.esl",
        "ccEEJSSE002-Tower.esl",
        "ccEDHSSE001-NorJewel.esl",
        "ccVSVSSE002-Pets.esl",
        "ccBGSSSE034-MntUni.esl",
        "ccBGSSSE045-Hasedoki.esl",
        "ccBGSSSE008-Wraithguard.esl",
        "ccBGSSSE036-PetBWolf.esl",
        "ccFFBSSE001-ImperialDragon.esl",
        "ccMTYSSE002-VE.esl",
        "ccBGSSSE043-CrossElv.esl",
        "ccVSVSSE001-Winter.esl",
        "ccEEJSSE003-Hollow.esl",
        "ccBGSSSE016-Umbra.esm",
        "ccBGSSSE031-AdvCyrus.esm",
        "ccBGSSSE038-BowofShadows.esl",
        "ccBGSSSE040-AdvObGobs.esl",
        "ccBGSSSE050-BA_Daedric.esl",
        "ccBGSSSE052-BA_Iron.esl",
        "ccBGSSSE054-BA_Orcish.esl",
        "ccBGSSSE058-BA_Steel.esl",
        "ccBGSSSE059-BA_Dragonplate.esl",
        "ccBGSSSE061-BA_Dwarven.esl",
        "ccPEWSSE002-ArmsOfChaos.esl",
        "ccBGSSSE041-NetchLeather.esl",
        "ccEDHSSE002-SplKntSet.esl",
        "ccBGSSSE064-BA_Elven.esl",
        "ccBGSSSE063-BA_Ebony.esl",
        "ccBGSSSE062-BA_DwarvenMail.esl",
        "ccBGSSSE060-BA_Dragonscale.esl",
        "ccBGSSSE056-BA_Silver.esl",
        "ccBGSSSE055-BA_OrcishScaled.esl",
        "ccBGSSSE053-BA_Leather.esl",
        "ccBGSSSE051-BA_DaedricMail.esl",
        "ccBGSSSE057-BA_Stalhrim.esl",
        "ccBGSSSE066-Staves.esl",
        "ccBGSSSE067-DaedInv.esm",
        "ccBGSSSE068-Bloodfall.esl",
        "ccBGSSSE069-Contest.esl",
        "ccVSVSSE003-NecroArts.esl",
        "ccVSVSSE004-BeAFarmer.esl",
        "ccFFBSSE002-CrossbowPack.esl",
        "ccBGSSSE013-Dawnfang.esl",
        "ccRMSSSE001-NecroHouse.esl",
        "ccEDHSSE003-Redguard.esl",
        "ccEEJSSE004-Hall.esl",
        "ccEEJSSE005-Cave.esm",
        "ccKRTSSE001_Altar.esl",
        "ccCBHSSE001-Gaunt.esl",
        "ccAFDSSE001-DweSanctuary.esm",
    };

    private static final String[] CORE_ESM_NAMES = {
        "Skyrim.esm", "Update.esm", "Dawnguard.esm", "HearthFires.esm", "Dragonborn.esm"
    };

    private static final Map<String, String> LOWER_AE_PLUGINS = new LinkedHashMap<>();
    private static final Map<String, String> LOWER_AE_BSAS = new LinkedHashMap<>();
    private static final Map<String, String> LOWER_AE_ALL_FILES = new LinkedHashMap<>();
    private static final Set<String> LOWER_FREE_ALL_FILES = new LinkedHashSet<>();

    static {
        for (String plug : AE_UPGRADE_PLUGINS) {
            String stem = plug.substring(0, plug.lastIndexOf('.'));
            String bsa = stem + ".bsa";
            LOWER_AE_PLUGINS.put(plug.toLowerCase(Locale.ROOT), plug);
            LOWER_AE_BSAS.put(bsa.toLowerCase(Locale.ROOT), bsa);
            LOWER_AE_ALL_FILES.put(plug.toLowerCase(Locale.ROOT), plug);
            LOWER_AE_ALL_FILES.put(bsa.toLowerCase(Locale.ROOT), bsa);
        }
        for (String plug : FREE_SE_PLUGINS) {
            String stem = plug.substring(0, plug.lastIndexOf('.'));
            LOWER_FREE_ALL_FILES.add(plug.toLowerCase(Locale.ROOT));
            LOWER_FREE_ALL_FILES.add((stem + ".bsa").toLowerCase(Locale.ROOT));
        }
    }

    private static final Pattern LANG_LINE_RE =
            Pattern.compile("^(sLanguage=[A-Za-z]+)( *)(\\r\\n)", Pattern.MULTILINE | Pattern.UNIX_LINES);

    private Se64GameBuilder() {}

    public static boolean isAeUpgradePlugin(String filename) {
        return filename != null && LOWER_AE_PLUGINS.containsKey(filename.toLowerCase(Locale.ROOT));
    }

    public static boolean isAeUpgradeBsa(String filename) {
        return filename != null && LOWER_AE_BSAS.containsKey(filename.toLowerCase(Locale.ROOT));
    }

    public static boolean isAeUpgradeFile(String filename) {
        return filename != null && LOWER_AE_ALL_FILES.containsKey(filename.toLowerCase(Locale.ROOT));
    }

    /** Returns canonical mixed-case filename from Skyrim.ccc for any AE Upgrade plugin/BSA, or the original name. */
    public static String canonicalAeFilename(String filename) {
        if (filename == null) return "";
        String canon = LOWER_AE_ALL_FILES.get(filename.toLowerCase(Locale.ROOT));
        return canon != null ? canon : filename;
    }

    public static boolean isFreeCreationFile(String filename) {
        return filename != null && LOWER_FREE_ALL_FILES.contains(filename.toLowerCase(Locale.ROOT));
    }

    public static final class AeStatus {
        public int activePlugins;
        public int activeBsas;
        public int disabledPlugins;
        public int disabledBsas;

        public int totalPlugins() { return activePlugins + disabledPlugins; }
        public int totalBsas() { return activeBsas + disabledBsas; }
        public boolean isInstalled() { return totalPlugins() > 0 || totalBsas() > 0; }
        public boolean isEnabled() { return activePlugins > 0 && disabledPlugins == 0; }
        public boolean isMixed() { return activePlugins > 0 && disabledPlugins > 0; }
    }

    public static final class AeToggleResult {
        public boolean enabled;
        public int movedFiles;
        public AeStatus after = new AeStatus();
    }

    public static final class RuntimeStatus {
        public boolean hasGameImage;
        public boolean hasGameInput;
        public boolean hasRedistD3dx;
        public boolean hasRedistX3d;
        public boolean hasSourceIni;
        public boolean hasSkyrimCcc;
        public boolean skyrimCccValid;
        public boolean hasCoreData;
        public int coreEsmCount;
        public int freeCcCount;
        public int dataFileCount;
        public AeStatus ae = new AeStatus();

        public boolean isLaunchReady() {
            return hasGameImage && hasGameInput && hasRedistD3dx && hasRedistX3d
                    && hasSourceIni && hasSkyrimCcc && hasCoreData;
        }
    }

    public interface ProgressListener {
        void onProgress(int percent, String statusLine);
    }

    public static final class BuildSummary {
        public boolean builtGameImage;
        public boolean builtGameInput;
        public boolean builtRedistD3dx;
        public boolean builtRedistX3d;
        public boolean builtSourceIni;
        public boolean copiedSkyrimCcc;
        public int dataFilesCopied;
        public int dataFilesSkipped;
        public int aeFilesImported;
        public int aeFilesSkipped;
        public boolean usedSteamDataFallback;
    }

    /* ==================== Core PE64 & Runtime File Builders ==================== */

    public static String sha256Hex(byte[] data) {
        try {
            MessageDigest md = MessageDigest.getInstance("SHA-256");
            return toHex(md.digest(data));
        } catch (NoSuchAlgorithmException e) {
            throw new IllegalStateException(e);
        }
    }

    public static String sha256File(File f) throws IOException {
        try {
            MessageDigest md = MessageDigest.getInstance("SHA-256");
            byte[] buf = new byte[1 << 16];
            try (InputStream in = new FileInputStream(f)) {
                int n;
                while ((n = in.read(buf)) > 0) md.update(buf, 0, n);
            }
            return toHex(md.digest());
        } catch (NoSuchAlgorithmException e) {
            throw new IOException(e);
        }
    }

    public static byte[] buildGameImageBytes(byte[] exeBytes) throws IOException {
        if (exeBytes == null || exeBytes.length < 4096) {
            throw new IOException("Ungueltige oder zu kleine SkyrimSE.exe.");
        }
        String sha = sha256Hex(exeBytes);
        if (!GOG_EXE_SHA256.equals(sha)) {
            if (exeBytes.length > 35_000_000 && exeBytes.length != GOG_EXE_BYTES) {
                throw new IOException("Gefundene SkyrimSE.exe (" + exeBytes.length + " B, SHA "
                        + sha.substring(0, 12) + "...) ist nicht GOG 1.6.1179 (z. B. Steam 1.6.1170). "
                        + "Die rekompilierte ARM64-Engine benoetigt fuer Game-image.bin zwingend GOG 1.6.1179; "
                        + "Steam AE liefert die 70 AE-Inhalte + Deutsch ueber 'Steam AE-Ordner'.");
            }
            throw new IOException("SkyrimSE.exe SHA-256 stimmt nicht mit GOG 1.6.1179 ueberein (gefunden "
                    + sha.substring(0, 12) + "..., erwartet " + GOG_EXE_SHA256.substring(0, 12) + "...).");
        }

        PeHeader pe = parsePe64(exeBytes);
        int imgLen = 0;
        for (PeSection sec : pe.sections) {
            int end = sec.virtualAddress + sec.sizeOfRawData;
            if (end > imgLen) imgLen = end;
        }
        if (imgLen != EXPECTED_GAME_IMAGE_BYTES) {
            throw new IOException("Unerwartete Game-image Laenge: " + imgLen);
        }

        byte[] img = new byte[imgLen];
        int hdrCopy = Math.min(pe.sizeOfHeaders, Math.min(exeBytes.length, imgLen));
        System.arraycopy(exeBytes, 0, img, 0, hdrCopy);
        for (PeSection sec : pe.sections) {
            int avail = Math.max(0, Math.min(sec.sizeOfRawData, exeBytes.length - sec.pointerToRawData));
            if (avail > 0 && sec.virtualAddress + avail <= imgLen) {
                System.arraycopy(exeBytes, sec.pointerToRawData, img, sec.virtualAddress, avail);
            }
        }

        /* Bind all IAT entries in exact PE Import Directory order to 0x7001000000 + 16*idx */
        int impOff = pe.importRva;
        int impIdx = 0;
        while (impOff > 0 && impOff + 20 <= imgLen) {
            int oft = u32s(img, impOff);
            int nameRva = u32s(img, impOff + 12);
            int ft = u32s(img, impOff + 16);
            if (oft == 0 && ft == 0 && nameRva == 0) break;
            int lookup = (oft != 0) ? oft : ft;
            int slot = 0;
            while (lookup + slot * 8 + 8 <= imgLen && ft + slot * 8 + 8 <= imgLen) {
                long entry = u64(img, lookup + slot * 8);
                if (entry == 0L) break;
                writeLe64(img, ft + slot * 8, THUNK_BASE + 16L * impIdx);
                impIdx++;
                slot++;
            }
            impOff += 20;
        }

        /* Prepare TLS slot 0 (AddressOfIndex at +16 in 64-bit IMAGE_TLS_DIRECTORY64) */
        if (pe.tlsRva > 0 && pe.tlsRva + 24 <= imgLen) {
            long addrOfIndex = u64(img, pe.tlsRva + 16);
            long slotRva = addrOfIndex - pe.imageBase;
            if (slotRva >= 0 && slotRva + 4 <= imgLen) {
                writeLe32(img, (int) slotRva, 0);
            }
        }

        String outSha = sha256Hex(img);
        if (!EXPECTED_GAME_IMAGE_SHA256.equals(outSha)) {
            throw new IOException("Game-image.bin Pruefsumme unerwartet: " + outSha);
        }
        return img;
    }

    public static void buildGameImage(File gogExeFile, File outGameImage) throws IOException {
        byte[] exeBytes = Se64ConfigStore.readBounded(gogExeFile, 48 * 1024 * 1024);
        byte[] img = buildGameImageBytes(exeBytes);
        Se64ConfigStore.atomicWrite(outGameImage, img);
    }

    public static byte[] buildGameInputBytes() {
        byte[] b = new byte[EXPECTED_GAME_INPUT_BYTES];
        writeLe64(b, 0, 0L);
        writeLe64(b, 8, 0L);
        writeLe64(b, 16, 1L);
        writeLe64(b, 24, 0L);
        writeLe64(b, 32, 0L);
        writeLe64(b, 40, 0x6b8b3939b319ce7eL);
        return b;
    }

    public static void writeGameInputBin(File outGameInput) throws IOException {
        byte[] b = buildGameInputBytes();
        String sha = sha256Hex(b);
        if (!EXPECTED_GAME_INPUT_SHA256.equals(sha)) {
            throw new IOException("Game-input.bin SHA mismatch: " + sha);
        }
        Se64ConfigStore.atomicWrite(outGameInput, b);
    }

    public static byte[] buildRedistImageBytes(byte[] dllBytes, RedistKind kind) throws IOException {
        if (dllBytes == null || dllBytes.length < 512) {
            throw new IOException("Ungueltige DLL fuer " + kind.dllName);
        }
        String dllSha = sha256Hex(dllBytes);
        if (!kind.expectedDllSha256.equals(dllSha)) {
            throw new IOException(kind.dllName + " SHA-256 unerwartet: " + dllSha
                    + " (erwartet " + kind.expectedDllSha256 + ")");
        }

        PeHeader pe = parsePe64(dllBytes);
        int outLen = Math.max(pe.sizeOfImage, kind.sizeOfImage);
        byte[] data = new byte[outLen];
        int hdrCopy = Math.min(pe.sizeOfHeaders, Math.min(dllBytes.length, outLen));
        System.arraycopy(dllBytes, 0, data, 0, hdrCopy);
        for (PeSection sec : pe.sections) {
            int avail = Math.max(0, Math.min(sec.sizeOfRawData, dllBytes.length - sec.pointerToRawData));
            if (avail > 0 && sec.virtualAddress + avail <= outLen) {
                System.arraycopy(dllBytes, sec.pointerToRawData, data, sec.virtualAddress, avail);
            }
        }

        Map<String, Long> iatMap = (kind == RedistKind.X3DAUDIO1_7) ? X3D_BINDINGS : SHARED_REDIST_BINDINGS;
        int impOff = pe.importRva;
        int idx = 0;
        while (impOff > 0 && impOff + 20 <= outLen) {
            int oft = u32s(data, impOff);
            int nameRva = u32s(data, impOff + 12);
            int ft = u32s(data, impOff + 16);
            if (oft == 0 && ft == 0 && nameRva == 0) break;
            int lookup = (oft != 0) ? oft : ft;
            int slot = 0;
            while (lookup + slot * 8 + 8 <= outLen && ft + slot * 8 + 8 <= outLen) {
                long entry = u64(data, lookup + slot * 8);
                if (entry == 0L) break;
                String symName;
                if (entry < 0L) {
                    symName = "#" + (entry & 0xFFFFL);
                } else {
                    int hintNameRva = (int) (entry & 0x7FFFFFFFL) + 2;
                    symName = readAsciiCString(data, hintNameRva);
                }
                Long bound = iatMap.get(symName);
                long target = (bound != null) ? bound : (REDIST_STOP_BASE + 16L * idx);
                writeLe64(data, ft + slot * 8, target);
                idx++;
                slot++;
            }
            impOff += 20;
        }

        String outSha = sha256Hex(data);
        if (!kind.expectedImageSha256.equals(outSha)) {
            throw new IOException(kind.outputFileName + " SHA-256 unerwartet: " + outSha);
        }
        return data;
    }

    public static void buildRedistImageFromCabOrDll(File cabOrDll, RedistKind kind, File outImage) throws IOException {
        byte[] raw = Se64ConfigStore.readBounded(cabOrDll, 16 * 1024 * 1024);
        byte[] dllBytes;
        if (raw.length >= 4 && raw[0] == 'M' && raw[1] == 'S' && raw[2] == 'C' && raw[3] == 'F') {
            dllBytes = Se64CabExtractor.extractEntry(raw, kind.dllName);
        } else {
            dllBytes = raw;
        }
        byte[] img = buildRedistImageBytes(dllBytes, kind);
        Se64ConfigStore.atomicWrite(outImage, img);
    }

    /**
     * Normalizes a GOG (1859 B) or Steam (1858 B) {@code Skyrim_Default.ini} to the exact 1859-byte
     * CRLF ASCII layout expected by {@link Se64ConfigStore#patchSkyrimIniBytes}.
     */
    public static byte[] normalizeSourceIni(byte[] rawIni) throws IOException {
        if (rawIni == null || rawIni.length < 1500 || rawIni.length > 4096) {
            throw new IOException("Ungueltige Skyrim_Default.ini Groesse: " + (rawIni == null ? 0 : rawIni.length));
        }
        String s = new String(rawIni, StandardCharsets.US_ASCII);
        /* Normalize bare LF to CRLF if needed while checking strict ASCII */
        if (!s.contains("\r\n") && s.contains("\n")) {
            s = s.replace("\n", "\r\n");
        }
        if (s.length() < Se64ConfigStore.SOURCE_FILE_BYTES) {
            int pad = Se64ConfigStore.SOURCE_FILE_BYTES - s.length();
            Matcher m = LANG_LINE_RE.matcher(s);
            if (!m.find()) {
                throw new IOException("sLanguage= Zeile fehlt in Skyrim_Default.ini");
            }
            StringBuilder spaces = new StringBuilder(pad);
            for (int i = 0; i < pad; i++) spaces.append(' ');
            s = m.replaceFirst(Matcher.quoteReplacement(m.group(1) + spaces + m.group(3)));
        }
        byte[] out = s.getBytes(StandardCharsets.US_ASCII);
        if (out.length != Se64ConfigStore.SOURCE_FILE_BYTES) {
            throw new IOException("Skyrim_Default.ini konnte nicht auf " + Se64ConfigStore.SOURCE_FILE_BYTES
                    + " B normalisiert werden (aktuell " + out.length + " B).");
        }
        Se64ConfigStore.LanguageSpec spec = Se64ConfigStore.LanguageSpec.ENGLISH;
        Matcher lm = LANG_LINE_RE.matcher(s);
        if (lm.find()) {
            String v = lm.group(1).substring("sLanguage=".length());
            spec = Se64ConfigStore.LanguageSpec.fromIni(v);
        }
        /* Validate roundtrip compatibility with Se64ConfigStore */
        String curVoice = s.contains("Voices_de0.bsa") ? "de" : spec.defaultVoice;
        return Se64ConfigStore.patchSkyrimIniBytes(out, spec.iniValue, curVoice);
    }

    public static void provisionSourceIni(byte[] rawIni, File runDir, boolean forceOverwriteBin) throws IOException {
        byte[] norm = normalizeSourceIni(rawIni);
        File defFile = new File(runDir, "source-file.default");
        File origFile = new File(runDir, "source-file.orig");
        File binFile = new File(runDir, "source-file.bin");

        Se64ConfigStore.atomicWrite(defFile, norm);
        if (!origFile.isFile() || origFile.length() != Se64ConfigStore.SOURCE_FILE_BYTES) {
            Se64ConfigStore.atomicWrite(origFile, norm);
        }
        if (forceOverwriteBin || !binFile.isFile() || binFile.length() != Se64ConfigStore.SOURCE_FILE_BYTES) {
            Se64ConfigStore.atomicWrite(binFile, norm);
        }
    }

    public static void validateAndWriteSkyrimCcc(byte[] cccBytes, File outCcc) throws IOException {
        if (cccBytes == null || cccBytes.length != SKYRIM_CCC_BYTES) {
            throw new IOException("Skyrim.ccc Laenge ungueltig (" + (cccBytes == null ? 0 : cccBytes.length)
                    + " B, erwartet " + SKYRIM_CCC_BYTES + " B).");
        }
        String sha = sha256Hex(cccBytes);
        if (!SKYRIM_CCC_SHA256.equals(sha)) {
            throw new IOException("Skyrim.ccc SHA-256 stimmt nicht ueberein: " + sha);
        }
        if (outCcc.isFile() && outCcc.length() == SKYRIM_CCC_BYTES && SKYRIM_CCC_SHA256.equals(sha256File(outCcc))) {
            return;
        }
        Se64ConfigStore.atomicWrite(outCcc, cccBytes);
    }

    /* ==================== Runtime & Anniversary Edition Inspection / Toggle ==================== */

    public static RuntimeStatus inspectRuntime(File runDir) {
        RuntimeStatus st = new RuntimeStatus();
        if (runDir == null) return st;

        File img = new File(runDir, "Game-image.bin");
        st.hasGameImage = img.isFile() && img.length() == EXPECTED_GAME_IMAGE_BYTES;

        File inp = new File(runDir, "Game-input.bin");
        st.hasGameInput = inp.isFile() && inp.length() == EXPECTED_GAME_INPUT_BYTES;

        File d3d = new File(runDir, "redist-d3dx9_42.image");
        st.hasRedistD3dx = d3d.isFile() && d3d.length() == EXPECTED_D3DX9_42_IMAGE_BYTES;

        File x3d = new File(runDir, "redist-x3daudio1_7.image");
        st.hasRedistX3d = x3d.isFile() && x3d.length() == EXPECTED_X3DAUDIO1_7_IMAGE_BYTES;

        File ini = new File(runDir, "source-file.bin");
        st.hasSourceIni = ini.isFile() && ini.length() == Se64ConfigStore.SOURCE_FILE_BYTES;

        File ccc = new File(runDir, "Game/Skyrim.ccc");
        st.hasSkyrimCcc = ccc.isFile();
        st.skyrimCccValid = ccc.isFile() && ccc.length() == SKYRIM_CCC_BYTES;

        File dataDir = new File(runDir, "Game/Data");
        File[] files = dataDir.listFiles();
        if (files != null) {
            Set<String> lowerNames = new LinkedHashSet<>();
            for (File f : files) {
                if (f.isFile()) {
                    st.dataFileCount++;
                    lowerNames.add(f.getName().toLowerCase(Locale.ROOT));
                }
            }
            for (String core : CORE_ESM_NAMES) {
                if (lowerNames.contains(core.toLowerCase(Locale.ROOT))) st.coreEsmCount++;
            }
            for (String free : FREE_SE_PLUGINS) {
                if (lowerNames.contains(free.toLowerCase(Locale.ROOT))) st.freeCcCount++;
            }
            st.hasCoreData = lowerNames.contains("skyrim.esm") && lowerNames.contains("update.esm");
        }

        st.ae = inspectAe(runDir);
        return st;
    }

    public static AeStatus inspectAe(File runDir) {
        AeStatus ae = new AeStatus();
        if (runDir == null) return ae;
        countAeInDir(new File(runDir, "Game/Data"), ae, true);
        countAeInDir(new File(runDir, "Game/AE-Disabled"), ae, false);
        return ae;
    }

    private static void countAeInDir(File dir, AeStatus ae, boolean active) {
        File[] files = dir.listFiles();
        if (files == null) return;
        for (File f : files) {
            if (!f.isFile()) continue;
            String name = f.getName();
            if (isAeUpgradePlugin(name)) {
                if (active) ae.activePlugins++;
                else ae.disabledPlugins++;
            } else if (isAeUpgradeBsa(name)) {
                if (active) ae.activeBsas++;
                else ae.disabledBsas++;
            }
        }
    }

    /**
     * Atomically enables or disables Anniversary Edition (all 70 AE Upgrade plugins + 70 BSAs =
     * 140 files) by renaming files between {@code Game/Data/} and {@code Game/AE-Disabled/}.
     * NEVER modifies {@code Skyrim.ccc}, free creations, core ESMs, Mods, or Saves.
     */
    public static AeToggleResult setAnniversaryEnabled(File runDir, boolean enable) throws IOException {
        if (runDir == null) throw new IllegalArgumentException("runDir is null");
        File dataDir = new File(runDir, "Game/Data");
        File disabledDir = new File(runDir, "Game/AE-Disabled");
        if (!dataDir.isDirectory() && !dataDir.mkdirs()) {
            throw new IOException("Kann Game/Data nicht anlegen: " + dataDir);
        }
        if (!disabledDir.isDirectory() && !disabledDir.mkdirs()) {
            throw new IOException("Kann Game/AE-Disabled nicht anlegen: " + disabledDir);
        }

        File srcDir = enable ? disabledDir : dataDir;
        File dstDir = enable ? dataDir : disabledDir;
        File[] files = srcDir.listFiles();
        int moved = 0;
        if (files != null) {
            for (File src : files) {
                if (!src.isFile()) continue;
                String name = src.getName();
                if (!isAeUpgradeFile(name)) continue;
                /* Always land with canonical Skyrim.ccc mixed case */
                String dstName = canonicalAeFilename(name);
                File dst = new File(dstDir, dstName);
                moveFileSafe(src, dst);
                moved++;
            }
        }

        AeToggleResult res = new AeToggleResult();
        res.enabled = enable;
        res.movedFiles = moved;
        res.after = inspectAe(runDir);
        Se64ConfigStore.syncAnniversaryPrefs(runDir, null);
        return res;
    }

    private static void moveFileSafe(File src, File dst) throws IOException {
        if (src.equals(dst)) return;
        if (dst.isFile()) {
            if (dst.length() == src.length()) {
                if (!src.delete()) {
                    throw new IOException("Kann doppelte Quelle nicht entfernen: " + src);
                }
                return;
            }
            if (!dst.delete()) {
                throw new IOException("Kann Zieldatei nicht ersetzen: " + dst);
            }
        }
        if (src.renameTo(dst)) return;

        /* Cross-device fallback (rare: OBB is one mount) */
        File part = new File(dst.getParentFile(), dst.getName() + ".part");
        copyFileToPartAndRename(src, dst, part);
        if (!src.delete()) {
            throw new IOException("Quelle nach Kopie nicht loeschbar: " + src);
        }
    }

    /* ==================== Local-Folder Builder (shared core logic + HOST test) ==================== */

    public static BuildSummary buildFromLocalFolders(
            File gogDir, File steamAeDir, File runDir, boolean enableAe, ProgressListener cb)
            throws IOException {
        if (runDir == null) throw new IllegalArgumentException("runDir is null");
        ensureRunDirs(runDir);
        BuildSummary sum = new BuildSummary();

        File gogExe = findCaseFile(gogDir, "SkyrimSE.exe");
        File gogCcc = findCaseFile(gogDir, "Skyrim.ccc");
        File gogIni = findCaseFile(gogDir, "Skyrim_Default.ini");
        File gogRedist = findCaseSubdir(gogDir, "__redist");
        File gogDx = findCaseSubdir(gogRedist != null ? gogRedist : gogDir, "DirectX");
        File gogData = findCaseSubdir(gogDir, "Data");

        File steamData = findCaseSubdir(steamAeDir, "Data");
        if (steamData == null && steamAeDir != null && steamAeDir.isDirectory()
                && findCaseFile(steamAeDir, AE_UPGRADE_PLUGINS[0]) != null) {
            steamData = steamAeDir; /* user picked Data/ directly */
        }
        File steamCcc = findCaseFile(steamAeDir, "Skyrim.ccc");
        File steamIni = findCaseFile(steamAeDir, "Skyrim_Default.ini");

        if (cb != null) cb.onProgress(5, "Pruefe Ordner & Eingabedateien...");

        /* 1. Game-image.bin */
        File outImg = new File(runDir, "Game-image.bin");
        if (!outImg.isFile() || outImg.length() != EXPECTED_GAME_IMAGE_BYTES) {
            if (gogExe == null) {
                if (findCaseFile(steamAeDir, "SkyrimSE.exe") != null) {
                    throw new IOException("Nur Steam SkyrimSE.exe gefunden. Fuer Game-image.bin ist der "
                            + "GOG-1.6.1179-Ordner erforderlich.");
                }
                throw new IOException("GOG SkyrimSE.exe (1.6.1179) fehlt und Game-image.bin existiert noch nicht.");
            }
            if (cb != null) cb.onProgress(15, "Baue Game-image.bin aus GOG SkyrimSE.exe...");
            buildGameImage(gogExe, outImg);
            sum.builtGameImage = true;
        }

        /* 2. Game-input.bin */
        File outInput = new File(runDir, "Game-input.bin");
        if (!outInput.isFile() || outInput.length() != EXPECTED_GAME_INPUT_BYTES) {
            writeGameInputBin(outInput);
            sum.builtGameInput = true;
        }

        /* 3. DirectX redist images */
        if (cb != null) cb.onProgress(25, "Extrahiere DirectX-DLLs (d3dx9_42 / X3DAudio1_7)...");
        File outD3d = new File(runDir, RedistKind.D3DX9_42.outputFileName);
        if (!outD3d.isFile() || outD3d.length() != RedistKind.D3DX9_42.sizeOfImage) {
            File src = findFirstExisting(gogDir, gogDx, gogRedist, "d3dx9_42.dll", D3DX9_42_CAB_NAME);
            if (src == null) throw new IOException(D3DX9_42_CAB_NAME + " / d3dx9_42.dll nicht im GOG-Ordner gefunden.");
            buildRedistImageFromCabOrDll(src, RedistKind.D3DX9_42, outD3d);
            sum.builtRedistD3dx = true;
        }
        File outX3d = new File(runDir, RedistKind.X3DAUDIO1_7.outputFileName);
        if (!outX3d.isFile() || outX3d.length() != RedistKind.X3DAUDIO1_7.sizeOfImage) {
            File src = findFirstExisting(gogDir, gogDx, gogRedist, "X3DAudio1_7.dll", X3DAUDIO_CAB_NAME);
            if (src == null) throw new IOException(X3DAUDIO_CAB_NAME + " / X3DAudio1_7.dll nicht im GOG-Ordner gefunden.");
            buildRedistImageFromCabOrDll(src, RedistKind.X3DAUDIO1_7, outX3d);
            sum.builtRedistX3d = true;
        }

        /* 4. Skyrim.ccc */
        File cccSrc = (gogCcc != null) ? gogCcc : steamCcc;
        if (cccSrc != null) {
            File dstCcc = new File(runDir, "Game/Skyrim.ccc");
            if (!dstCcc.isFile() || dstCcc.length() != SKYRIM_CCC_BYTES) {
                validateAndWriteSkyrimCcc(Se64ConfigStore.readBounded(cccSrc, 4096), dstCcc);
                sum.copiedSkyrimCcc = true;
            }
        } else if (!new File(runDir, "Game/Skyrim.ccc").isFile()) {
            throw new IOException("Skyrim.ccc nicht gefunden.");
        }

        /* 5. source-file.bin / source-file.default */
        File iniSrc = (gogIni != null) ? gogIni : steamIni;
        if (iniSrc != null) {
            File sf = new File(runDir, "source-file.bin");
            if (!sf.isFile() || sf.length() != Se64ConfigStore.SOURCE_FILE_BYTES) {
                provisionSourceIni(Se64ConfigStore.readBounded(iniSrc, 8192), runDir, true);
                sum.builtSourceIni = true;
            }
        } else if (!new File(runDir, "source-file.bin").isFile()) {
            throw new IOException("Skyrim_Default.ini nicht gefunden.");
        }

        /* 6. Data/ (GOG primary, Steam Data fallback if GOG Data missing) */
        File activeData = new File(runDir, "Game/Data");
        File disabledAe = new File(runDir, "Game/AE-Disabled");
        File aeDestDir = enableAe ? activeData : disabledAe;

        boolean hasExistingCoreData = new File(activeData, "Skyrim.esm").isFile()
                && new File(activeData, "Update.esm").isFile();
        File coreSrcData = gogData;
        if (coreSrcData == null && !hasExistingCoreData && steamData != null) {
            coreSrcData = steamData;
            sum.usedSteamDataFallback = true;
        }
        if (coreSrcData != null) {
            File[] items = coreSrcData.listFiles();
            int total = (items != null) ? items.length : 0;
            for (int i = 0; i < total; i++) {
                File f = items[i];
                String name = f.getName();
                if (f.isDirectory()) {
                    copyDirRecursive(f, new File(activeData, name), sum);
                    continue;
                }
                if (isAeUpgradeFile(name)) {
                    String canon = canonicalAeFilename(name);
                    if (copyIfMissing(f, new File(aeDestDir, canon), activeData, disabledAe)) {
                        sum.aeFilesImported++;
                    } else {
                        sum.aeFilesSkipped++;
                    }
                } else {
                    String canonCore = canonicalCoreOrVoiceName(name);
                    if (copyIfMissing(f, new File(activeData, canonCore), null, null)) {
                        sum.dataFilesCopied++;
                    } else {
                        sum.dataFilesSkipped++;
                    }
                }
                if (cb != null && ((i & 7) == 0 || i + 1 == total)) {
                    int pct = 30 + (int) (35.0 * (i + 1) / Math.max(1, total));
                    cb.onProgress(pct, "Basis-Daten: " + name);
                }
            }
        }

        /* 7. Steam AE Upgrade additions (+ optional German Voices_de0.bsa) */
        if (steamData != null && !steamData.equals(coreSrcData)) {
            File[] items = steamData.listFiles();
            int total = (items != null) ? items.length : 0;
            for (int i = 0; i < total; i++) {
                File f = items[i];
                if (!f.isFile()) continue;
                String name = f.getName();
                if (isAeUpgradeFile(name)) {
                    String canon = canonicalAeFilename(name);
                    if (copyIfMissing(f, new File(aeDestDir, canon), activeData, disabledAe)) {
                        sum.aeFilesImported++;
                    } else {
                        sum.aeFilesSkipped++;
                    }
                } else if (name.toLowerCase(Locale.ROOT).startsWith("skyrim - voices_")
                        && name.toLowerCase(Locale.ROOT).endsWith(".bsa")) {
                    String canon = canonicalCoreOrVoiceName(name);
                    if (copyIfMissing(f, new File(activeData, canon), null, null)) {
                        sum.dataFilesCopied++;
                    } else {
                        sum.dataFilesSkipped++;
                    }
                }
                if (cb != null && ((i & 7) == 0 || i + 1 == total)) {
                    int pct = 65 + (int) (35.0 * (i + 1) / Math.max(1, total));
                    cb.onProgress(pct, "Steam AE / Stimmen: " + name);
                }
            }
        }

        if (cb != null) cb.onProgress(100, "Fertig.");
        return sum;
    }

    public static void ensureRunDirs(File runDir) throws IOException {
        String[] rels = {
            "Game", "Game/Data", "Game/AE-Disabled",
            "WritableData", "LocalAppData", "Documents", "captures", "logs"
        };
        if (!runDir.isDirectory() && !runDir.mkdirs()) {
            throw new IOException("Kann Run-Ordner nicht anlegen: " + runDir);
        }
        for (String r : rels) {
            File d = new File(runDir, r);
            if (!d.isDirectory() && !d.mkdirs()) {
                throw new IOException("Kann Unterordner nicht anlegen: " + d);
            }
        }
    }

    /** Canonicalizes core SE / free-CC / Voice BSA names even when source NTFS/SMB lowercased them. */
    public static String canonicalCoreOrVoiceName(String name) {
        if (name == null) return "";
        String lower = name.toLowerCase(Locale.ROOT);
        for (String c : CORE_ESM_NAMES) {
            if (c.toLowerCase(Locale.ROOT).equals(lower)) return c;
        }
        for (String p : FREE_SE_PLUGINS) {
            String stem = p.substring(0, p.lastIndexOf('.'));
            if (p.toLowerCase(Locale.ROOT).equals(lower)) return p;
            if ((stem + ".bsa").toLowerCase(Locale.ROOT).equals(lower)) return stem + ".bsa";
        }
        if (lower.startsWith("skyrim - voices_") && lower.endsWith(".bsa") && lower.length() >= 22) {
            return "Skyrim - Voices_" + lower.substring("skyrim - voices_".length());
        }
        if (lower.startsWith("skyrim - ") && lower.endsWith(".bsa")) {
            String rest = name.substring("skyrim - ".length());
            if (!rest.isEmpty()) {
                return "Skyrim - " + Character.toUpperCase(rest.charAt(0)) + rest.substring(1);
            }
        }
        return name;
    }

    /* ==================== Private PE64 & I/O Helpers ==================== */

    private static final class PeSection {
        final int virtualAddress;
        final int sizeOfRawData;
        final int pointerToRawData;

        PeSection(int va, int rsz, int ptr) {
            this.virtualAddress = va;
            this.sizeOfRawData = rsz;
            this.pointerToRawData = ptr;
        }
    }

    private static final class PeHeader {
        int sizeOfImage;
        int sizeOfHeaders;
        long imageBase;
        int importRva;
        int tlsRva;
        final List<PeSection> sections = new ArrayList<>();
    }

    private static PeHeader parsePe64(byte[] raw) throws IOException {
        if (raw.length < 0x100 || raw[0] != 'M' || raw[1] != 'Z') {
            throw new IOException("Kein gueltiges MZ-Executable.");
        }
        int eLfanew = u32s(raw, 0x3C);
        if (eLfanew < 0 || eLfanew + 0x120 > raw.length
                || raw[eLfanew] != 'P' || raw[eLfanew + 1] != 'E'
                || raw[eLfanew + 2] != 0 || raw[eLfanew + 3] != 0) {
            throw new IOException("Ungueltiger PE-Header.");
        }
        int coffOff = eLfanew + 4;
        int numSec = u16(raw, coffOff + 2);
        int optSz = u16(raw, coffOff + 16);
        int optOff = coffOff + 20;
        if (u16(raw, optOff) != 0x020B) {
            throw new IOException("Erwartet PE32+ (AMD64), gefunden Magic 0x"
                    + Integer.toHexString(u16(raw, optOff)));
        }

        PeHeader h = new PeHeader();
        h.imageBase = u64(raw, optOff + 24);
        h.sizeOfImage = u32s(raw, optOff + 56);
        h.sizeOfHeaders = u32s(raw, optOff + 60);
        int numDirs = u32s(raw, optOff + 108);
        if (numDirs > 1) h.importRva = u32s(raw, optOff + 112 + 8);
        if (numDirs > 9) h.tlsRva = u32s(raw, optOff + 112 + 9 * 8);

        int secOff = optOff + optSz;
        for (int i = 0; i < numSec; i++) {
            int so = secOff + i * 40;
            if (so + 40 > raw.length) break;
            int va = u32s(raw, so + 12);
            int rsz = u32s(raw, so + 16);
            int ptr = u32s(raw, so + 20);
            h.sections.add(new PeSection(va, rsz, ptr));
        }
        return h;
    }

    private static void copyDirRecursive(File srcDir, File dstDir, BuildSummary sum) throws IOException {
        if (!dstDir.isDirectory() && !dstDir.mkdirs()) {
            throw new IOException("Cannot create dir: " + dstDir);
        }
        File[] list = srcDir.listFiles();
        if (list == null) return;
        for (File f : list) {
            File t = new File(dstDir, f.getName());
            if (f.isDirectory()) {
                copyDirRecursive(f, t, sum);
            } else if (copyIfMissing(f, t, null, null)) {
                sum.dataFilesCopied++;
            } else {
                sum.dataFilesSkipped++;
            }
        }
    }

    private static boolean copyIfMissing(File src, File dst, File altCheckA, File altCheckB) throws IOException {
        long sz = src.length();
        if (dst.isFile() && dst.length() == sz) return false;
        if (altCheckA != null && existsMatching(altCheckA, dst.getName(), sz)) return false;
        if (altCheckB != null && existsMatching(altCheckB, dst.getName(), sz)) return false;
        File parent = dst.getParentFile();
        if (parent != null && !parent.isDirectory() && !parent.mkdirs()) {
            throw new IOException("Cannot create dir: " + parent);
        }
        File part = new File(parent, dst.getName() + ".part");
        copyFileToPartAndRename(src, dst, part);
        return true;
    }

    private static boolean existsMatching(File dir, String canonName, long sz) {
        if (dir == null || !dir.isDirectory()) return false;
        File direct = new File(dir, canonName);
        if (direct.isFile() && direct.length() == sz) return true;
        File[] list = dir.listFiles();
        if (list == null) return false;
        for (File f : list) {
            if (f.isFile() && f.getName().equalsIgnoreCase(canonName) && f.length() == sz) return true;
        }
        return false;
    }

    private static void copyFileToPartAndRename(File src, File dst, File part) throws IOException {
        try (InputStream in = new FileInputStream(src);
             OutputStream out = new FileOutputStream(part)) {
            byte[] buf = new byte[1 << 16];
            int n;
            while ((n = in.read(buf)) > 0) out.write(buf, 0, n);
        } catch (IOException e) {
            part.delete();
            throw e;
        }
        if (part.length() != src.length()) {
            part.delete();
            throw new IOException("Copy size mismatch: " + dst.getName());
        }
        if (!part.renameTo(dst)) {
            if (dst.exists()) dst.delete();
            if (!part.renameTo(dst)) {
                part.delete();
                throw new IOException("Rename failed: " + dst);
            }
        }
    }

    private static File findCaseFile(File dir, String targetName) {
        if (dir == null || !dir.isDirectory()) return null;
        File direct = new File(dir, targetName);
        if (direct.isFile()) return direct;
        File[] list = dir.listFiles();
        if (list == null) return null;
        for (File f : list) {
            if (f.isFile() && f.getName().equalsIgnoreCase(targetName)) return f;
        }
        return null;
    }

    private static File findCaseSubdir(File dir, String targetName) {
        if (dir == null || !dir.isDirectory()) return null;
        File direct = new File(dir, targetName);
        if (direct.isDirectory()) return direct;
        File[] list = dir.listFiles();
        if (list == null) return null;
        for (File f : list) {
            if (f.isDirectory() && f.getName().equalsIgnoreCase(targetName)) return f;
        }
        return null;
    }

    private static File findFirstExisting(File d1, File d2, File d3, String nameA, String nameB) {
        File[] dirs = {d2, d3, d1};
        for (File d : dirs) {
            File f = findCaseFile(d, nameA);
            if (f != null) return f;
            f = findCaseFile(d, nameB);
            if (f != null) return f;
        }
        return null;
    }

    private static String readAsciiCString(byte[] data, int off) throws IOException {
        if (off < 0 || off >= data.length) {
            throw new IOException("Import name RVA out of bounds: " + off);
        }
        int end = off;
        while (end < data.length && data[end] != 0) end++;
        return new String(data, off, end - off, StandardCharsets.US_ASCII);
    }

    private static int u16(byte[] b, int off) {
        return (b[off] & 0xFF) | ((b[off + 1] & 0xFF) << 8);
    }

    private static int u32s(byte[] b, int off) {
        return (b[off] & 0xFF)
                | ((b[off + 1] & 0xFF) << 8)
                | ((b[off + 2] & 0xFF) << 16)
                | ((b[off + 3] & 0xFF) << 24);
    }

    private static long u64(byte[] b, int off) {
        return ((b[off] & 0xFFL))
                | ((b[off + 1] & 0xFFL) << 8)
                | ((b[off + 2] & 0xFFL) << 16)
                | ((b[off + 3] & 0xFFL) << 24)
                | ((b[off + 4] & 0xFFL) << 32)
                | ((b[off + 5] & 0xFFL) << 40)
                | ((b[off + 6] & 0xFFL) << 48)
                | ((b[off + 7] & 0xFFL) << 56);
    }

    private static void writeLe32(byte[] b, int off, int val) {
        b[off] = (byte) (val & 0xFF);
        b[off + 1] = (byte) ((val >>> 8) & 0xFF);
        b[off + 2] = (byte) ((val >>> 16) & 0xFF);
        b[off + 3] = (byte) ((val >>> 24) & 0xFF);
    }

    private static void writeLe64(byte[] b, int off, long val) {
        b[off] = (byte) (val & 0xFF);
        b[off + 1] = (byte) ((val >>> 8) & 0xFF);
        b[off + 2] = (byte) ((val >>> 16) & 0xFF);
        b[off + 3] = (byte) ((val >>> 24) & 0xFF);
        b[off + 4] = (byte) ((val >>> 32) & 0xFF);
        b[off + 5] = (byte) ((val >>> 40) & 0xFF);
        b[off + 6] = (byte) ((val >>> 48) & 0xFF);
        b[off + 7] = (byte) ((val >>> 56) & 0xFF);
    }

    private static String toHex(byte[] digest) {
        StringBuilder sb = new StringBuilder(digest.length * 2);
        for (byte b : digest) {
            sb.append(Character.forDigit((b >> 4) & 0xF, 16));
            sb.append(Character.forDigit(b & 0xF, 16));
        }
        return sb.toString();
    }
}

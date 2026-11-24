package com.plum.se64;

import java.io.Closeable;
import java.io.File;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.nio.ByteOrder;
import java.nio.MappedByteBuffer;
import java.nio.channels.FileChannel;
import java.nio.charset.StandardCharsets;
import java.util.Locale;

/**
 * Pure-Java lock-free shared-memory bridge matching {@code skse/se64_skse_ui_shm64.h} byte-for-byte.
 *
 * <p>Serves SKSE Menu Framework, imGui Icons, Prisma UI WebViews, Physique Wheel, FSMP/CBPC/MPF/CNO/Awww
 * runtime toggles, EngineFixes, and Skyrim Priority via {@code <runDir>/skse-ui.shm} with ZERO JNI exports.
 */
public final class Se64SkseUiShmBridge implements Closeable {
    public static final int SHM_MAGIC = 0x534B5549; /* 'SKUI' */
    public static final int SHM_VERSION = 1;
    public static final int SHM_SIZE = 4096;
    public static final String FILE_NAME = "skse-ui.shm";

    public static final int CMD_NONE = 0;
    public static final int CMD_PW_PREVIEW = 1;
    public static final int CMD_PW_COMMIT = 2;
    public static final int CMD_SET_TOGGLE = 3;
    public static final int CMD_SET_FLOAT = 4;
    public static final int CMD_SET_PRIORITY = 5;
    public static final int CMD_FSMP_RESET = 6;
    public static final int CMD_WRITE_CRASHLOG = 7;

    public static final int TOG_FSMP_ENABLED = 0;
    public static final int TOG_FSMP_WIND = 1;
    public static final int TOG_CBPC_ENABLED = 2;
    public static final int TOG_MPF_ENABLED = 3;
    public static final int TOG_CNO_METRIC = 4;
    public static final int TOG_AWWW_ENABLED = 5;
    public static final int TOG_ENGFIX_ALL = 6;
    public static final int TOG_PW_WEIGHT_LINK = 7;

    public static final int PARAM_FSMP_WIND_STR = 0;
    public static final int PARAM_AWWW_FACE_STR = 1;

    /* Live game-context telemetry bits published in OFF_FLAGS (matches Se64SkuiGameCtxFlags) */
    public static final int CTX_MAIN_MENU    = 1 << 0;
    public static final int CTX_LOADING      = 1 << 1;
    public static final int CTX_DIALOGUE     = 1 << 2;
    public static final int CTX_INVENTORY    = 1 << 3;
    public static final int CTX_MAP          = 1 << 4;
    public static final int CTX_LOCKPICK     = 1 << 5;
    public static final int CTX_TEXT_INPUT   = 1 << 6;
    public static final int CTX_WEAPON_DRAWN = 1 << 7;
    public static final int CTX_SNEAKING     = 1 << 8;
    public static final int CTX_IN_WORLD     = 1 << 9;
    public static final int CTX_VALID        = 1 << 15;

    static final int OFF_MAGIC = 0;
    static final int OFF_VERSION = 4;
    static final int OFF_SEQ = 8;
    static final int OFF_CMD_SEQ = 12;
    static final int OFF_CMD_ACK = 16;
    static final int OFF_FLAGS = 20;
    static final int OFF_UPDATED_MS = 24;

    static final int OFF_SMF_KEY_DX = 32;
    static final int OFF_SMF_FREEZE = 36;
    static final int OFF_SMF_BLUR = 37;
    static final int OFF_SMF_THEME_ID = 38;

    static final int OFF_FSMP_ENABLED = 40;
    static final int OFF_FSMP_WIND = 41;
    static final int OFF_CBPC_ENABLED = 42;
    static final int OFF_MPF_ENABLED = 43;
    static final int OFF_CNO_METRIC = 44;
    static final int OFF_AWWW_ENABLED = 45;
    static final int OFF_ENGFIX_ALL = 46;
    static final int OFF_PW_WEIGHT_LINK = 47;

    static final int OFF_FSMP_WIND_STR = 48;
    static final int OFF_AWWW_FACE_STR = 52;
    static final int OFF_PRIO_LEVEL = 56;
    static final int OFF_OAR_RULES = 60;
    static final int OFF_MPF_APPLIED = 64;
    static final int OFF_ADDRLIB_ENTRIES = 68;
    static final int OFF_IMGUI_ICONS = 72;
    static final int OFF_PW_TRI_SETS = 76;

    static final int OFF_PW_MORPHS = 80;
    static final int OFF_PW_REV = 116;
    static final int OFF_PW_FID = 120;

    static final int OFF_SMF_KEY_STR = 124;
    static final int OFF_SMF_THEME_NAME = 140;
    static final int OFF_ACTIVE_VIEW = 172;
    static final int OFF_STATUS_LINE = 300;

    static final int OFF_CMD_KIND = 2048;
    static final int OFF_CMD_IARGS = 2052;
    static final int OFF_CMD_FARGS = 2068;
    static final int OFF_CMD_TEXT = 2116;

    private static final int READ_RETRIES = 64;

    public static final class Snapshot {
        public long seq;
        public long cmdSeq;
        public long cmdAck;
        public int ctxFlags;
        public long updatedMs;
        public int smfToggleKeyDx;
        public boolean smfFreezeTime;
        public boolean smfBlurBg;
        public int smfThemeId;
        public boolean fsmpEnabled;
        public boolean fsmpWindEnabled;
        public boolean cbpcEnabled;
        public boolean mpfEnabled;
        public boolean cnoMetric;
        public boolean awwwEnabled;
        public boolean engfixAllOn;
        public boolean pwWeightLink;
        public float fsmpWindStrength;
        public float awwwFaceStrength;
        public int priorityLevel;
        public int oarRulesCount;
        public int mpfActorsApplied;
        public int addrlibEntries;
        public int imguiIconsCount;
        public int pwTriSets;
        public final float[] pwMorphs = new float[9];
        public long pwRevision;
        public long pwActorFid;
        public String smfToggleKeyStr = "F1";
        public String smfThemeName = "SKYRIMDEFAULT";
        public String activePrismaView = "";
        public String statusLine = "";
    }

    private final File shmFile;
    private RandomAccessFile raf;
    private MappedByteBuffer buf;
    private final byte[] strBuf = new byte[256];
    private volatile int memFence;

    public Se64SkseUiShmBridge(File runDir) {
        this.shmFile = new File(runDir, FILE_NAME);
    }

    public static boolean isUiModPresent(File runDir) {
        if (runDir == null) return false;
        String[] bases = new String[]{"Mods", "Data"};
        for (String base : bases) {
            File b = new File(runDir, base);
            if (new File(b, "SKSE/Plugins/SKSEMenuFramework.ini").isFile()) return true;
            if (new File(b, "SKSE/Plugins/PhysiqueWheel.ini").isFile()) return true;
            if (new File(b, "PrismaUI/views").isDirectory()) return true;
            if (new File(b, "Interface/ImGuiIcons/Icons").isDirectory()) return true;
        }
        return false;
    }

    public boolean openIfExistsOrCreate(boolean create) {
        if (buf != null) return true;
        if (!create && (!shmFile.isFile() || shmFile.length() < SHM_SIZE)) return false;
        try {
            File p = shmFile.getParentFile();
            if (p != null && !p.isDirectory()) p.mkdirs();
            raf = new RandomAccessFile(shmFile, "rw");
            if (raf.length() < SHM_SIZE) raf.setLength(SHM_SIZE);
            buf = raf.getChannel().map(FileChannel.MapMode.READ_WRITE, 0, SHM_SIZE);
            buf.order(ByteOrder.LITTLE_ENDIAN);
            if (buf.getInt(OFF_MAGIC) != SHM_MAGIC || buf.getInt(OFF_VERSION) != SHM_VERSION) {
                for (int i = 0; i < SHM_SIZE; i += 4) buf.putInt(i, 0);
                buf.putInt(OFF_MAGIC, SHM_MAGIC);
                buf.putInt(OFF_VERSION, SHM_VERSION);
                buf.force();
            }
            memFence++;
            return true;
        } catch (IOException e) {
            close();
            return false;
        }
    }

    public boolean readSnapshot(Snapshot out) {
        if (out == null || !openIfExistsOrCreate(false)) return false;
        MappedByteBuffer b = buf;
        for (int attempt = 0; attempt < READ_RETRIES; attempt++) {
            int ignored = memFence;
            if (b.getInt(OFF_MAGIC) != SHM_MAGIC || b.getInt(OFF_VERSION) != SHM_VERSION) return false;
            int s1 = b.getInt(OFF_SEQ);
            if ((s1 & 1) != 0) continue;
            memFence = ignored + 1;

            out.seq = s1 & 0xFFFFFFFFL;
            out.cmdSeq = b.getInt(OFF_CMD_SEQ) & 0xFFFFFFFFL;
            out.cmdAck = b.getInt(OFF_CMD_ACK) & 0xFFFFFFFFL;
            out.ctxFlags = b.getInt(OFF_FLAGS);
            out.updatedMs = b.getLong(OFF_UPDATED_MS);

            out.smfToggleKeyDx = b.getInt(OFF_SMF_KEY_DX);
            out.smfFreezeTime = b.get(OFF_SMF_FREEZE) != 0;
            out.smfBlurBg = b.get(OFF_SMF_BLUR) != 0;
            out.smfThemeId = b.get(OFF_SMF_THEME_ID) & 0xFF;

            out.fsmpEnabled = b.get(OFF_FSMP_ENABLED) != 0;
            out.fsmpWindEnabled = b.get(OFF_FSMP_WIND) != 0;
            out.cbpcEnabled = b.get(OFF_CBPC_ENABLED) != 0;
            out.mpfEnabled = b.get(OFF_MPF_ENABLED) != 0;
            out.cnoMetric = b.get(OFF_CNO_METRIC) != 0;
            out.awwwEnabled = b.get(OFF_AWWW_ENABLED) != 0;
            out.engfixAllOn = b.get(OFF_ENGFIX_ALL) != 0;
            out.pwWeightLink = b.get(OFF_PW_WEIGHT_LINK) != 0;

            out.fsmpWindStrength = b.getFloat(OFF_FSMP_WIND_STR);
            out.awwwFaceStrength = b.getFloat(OFF_AWWW_FACE_STR);
            out.priorityLevel = b.getInt(OFF_PRIO_LEVEL);
            out.oarRulesCount = b.getInt(OFF_OAR_RULES);
            out.mpfActorsApplied = b.getInt(OFF_MPF_APPLIED);
            out.addrlibEntries = b.getInt(OFF_ADDRLIB_ENTRIES);
            out.imguiIconsCount = b.getInt(OFF_IMGUI_ICONS);
            out.pwTriSets = b.getInt(OFF_PW_TRI_SETS);

            for (int i = 0; i < 9; i++) out.pwMorphs[i] = b.getFloat(OFF_PW_MORPHS + i * 4);
            out.pwRevision = b.getInt(OFF_PW_REV) & 0xFFFFFFFFL;
            out.pwActorFid = b.getInt(OFF_PW_FID) & 0xFFFFFFFFL;

            out.smfToggleKeyStr = readCString(b, OFF_SMF_KEY_STR, 16);
            out.smfThemeName = readCString(b, OFF_SMF_THEME_NAME, 32);
            out.activePrismaView = readCString(b, OFF_ACTIVE_VIEW, 128);
            out.statusLine = readCString(b, OFF_STATUS_LINE, 256);

            memFence++;
            int s2 = b.getInt(OFF_SEQ);
            if (s1 == s2) return true;
        }
        return false;
    }

    /** Fast lock-free read of live game-context telemetry flags for adaptive touch controls. */
    public int readCtxFlags() {
        if (!openIfExistsOrCreate(false)) return 0;
        MappedByteBuffer b = buf;
        for (int attempt = 0; attempt < 8; attempt++) {
            int ignored = memFence;
            if (b.getInt(OFF_MAGIC) != SHM_MAGIC || b.getInt(OFF_VERSION) != SHM_VERSION) return 0;
            int s1 = b.getInt(OFF_SEQ);
            if ((s1 & 1) != 0) continue;
            memFence = ignored + 1;
            int flags = b.getInt(OFF_FLAGS);
            memFence++;
            if (b.getInt(OFF_SEQ) == s1) return flags;
        }
        return 0;
    }

    public static String describeContextDe(int ctxFlags) {
        return describeContext(true, ctxFlags);
    }

    public static String describeContext(boolean de, int ctxFlags) {
        if ((ctxFlags & CTX_VALID) == 0) return de ? "Standard" : "Default";
        if ((ctxFlags & CTX_MAIN_MENU) != 0) return de ? "Hauptmen\u00FC" : "Main Menu";
        if ((ctxFlags & CTX_LOADING) != 0) return de ? "Ladebildschirm" : "Loading";
        if ((ctxFlags & CTX_DIALOGUE) != 0) return de ? "Dialog" : "Dialogue";
        if ((ctxFlags & CTX_LOCKPICK) != 0) return de ? "Schlossknacken" : "Lockpicking";
        if ((ctxFlags & CTX_MAP) != 0) return de ? "Weltkarte" : "World Map";
        if ((ctxFlags & CTX_TEXT_INPUT) != 0) return de ? "Texteingabe" : "Text / Character";
        if ((ctxFlags & CTX_INVENTORY) != 0) return de ? "Men\u00FC / Inventar" : "Menu / Inventory";
        if ((ctxFlags & CTX_IN_WORLD) != 0) {
            boolean weapon = (ctxFlags & CTX_WEAPON_DRAWN) != 0;
            boolean sneak = (ctxFlags & CTX_SNEAKING) != 0;
            if (weapon && sneak) return de ? "Kampf (Schleichen)" : "Combat (Sneaking)";
            if (weapon) return de ? "Kampf (Waffe gezogen)" : "Combat (Weapon Drawn)";
            if (sneak) return de ? "Schleichen" : "Sneaking";
            return de ? "Erkunden" : "Exploring";
        }
        return de ? "Men\u00FC" : "Menu";
    }

    public synchronized boolean sendCommand(int kind, int[] iargs, float[] fargs, String text) {
        if (!openIfExistsOrCreate(true)) return false;
        MappedByteBuffer b = buf;
        int ignored = memFence;
        int curSeq = b.getInt(OFF_CMD_SEQ);
        b.putInt(OFF_CMD_KIND, kind);
        for (int i = 0; i < 4; i++) {
            b.putInt(OFF_CMD_IARGS + i * 4, (iargs != null && i < iargs.length) ? iargs[i] : 0);
        }
        for (int i = 0; i < 12; i++) {
            b.putFloat(OFF_CMD_FARGS + i * 4, (fargs != null && i < fargs.length) ? fargs[i] : 0f);
        }
        writeCString(b, OFF_CMD_TEXT, 256, text != null ? text : "");
        memFence = ignored + 1;
        b.putInt(OFF_CMD_SEQ, curSeq + 1);
        b.force();
        memFence++;
        return true;
    }

    public boolean sendPhysiqueMorphs(float[] v9, boolean commit) {
        if (v9 == null || v9.length < 9) return false;
        return sendCommand(commit ? CMD_PW_COMMIT : CMD_PW_PREVIEW, null, v9, null);
    }

    public boolean sendToggle(int toggleId, boolean enabled) {
        return sendCommand(CMD_SET_TOGGLE, new int[]{toggleId, enabled ? 1 : 0}, null, null);
    }

    public boolean sendFloat(int paramId, float val) {
        return sendCommand(CMD_SET_FLOAT, new int[]{paramId}, new float[]{val}, null);
    }

    public boolean sendPriority(int level) {
        return sendCommand(CMD_SET_PRIORITY, new int[]{level}, null, null);
    }

    public boolean sendFsmpReset() {
        return sendCommand(CMD_FSMP_RESET, null, null, null);
    }

    public boolean sendWriteCrashDiag(String reason) {
        return sendCommand(CMD_WRITE_CRASHLOG, null, null, reason);
    }

    /** Parses CSV from Physique Wheel JS {@code window.onMorphsPreview/Commit(csv)}. */
    public static float[] parsePhysiqueCsv(String csv) {
        float[] out = new float[9];
        if (csv == null || csv.trim().isEmpty()) return null;
        String[] parts = csv.split(",");
        if (parts.length < 9) return null;
        for (int i = 0; i < 9; i++) {
            try {
                float v = Float.parseFloat(parts[i].trim());
                if (Float.isNaN(v) || Float.isInfinite(v)) v = 0f;
                if (v < 0f) v = 0f;
                if (v > 1f) v = 1f;
                out[i] = v;
            } catch (NumberFormatException e) {
                return null;
            }
        }
        return out;
    }

    public static String formatPhysiqueCsv(float[] v9) {
        if (v9 == null || v9.length < 9) return "0,0,0,0,0,0,0,0,0";
        return String.format(Locale.US,
                "%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f,%.4f",
                v9[0], v9[1], v9[2], v9[3], v9[4], v9[5], v9[6], v9[7], v9[8]);
    }

    private String readCString(MappedByteBuffer b, int off, int cap) {
        int n = Math.min(cap, strBuf.length);
        for (int i = 0; i < n; i++) {
            byte ch = b.get(off + i);
            strBuf[i] = ch;
            if (ch == 0) return new String(strBuf, 0, i, StandardCharsets.UTF_8);
        }
        return new String(strBuf, 0, n, StandardCharsets.UTF_8);
    }

    private static void writeCString(MappedByteBuffer b, int off, int cap, String s) {
        byte[] utf8 = s.getBytes(StandardCharsets.UTF_8);
        int lim = Math.min(utf8.length, cap - 1);
        for (int i = 0; i < lim; i++) b.put(off + i, utf8[i]);
        b.put(off + lim, (byte) 0);
    }

    @Override
    public synchronized void close() {
        buf = null;
        if (raf != null) {
            try { raf.close(); } catch (IOException ignore) {}
            raf = null;
        }
    }
}

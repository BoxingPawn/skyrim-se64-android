package com.plum.se64;

import java.io.Closeable;
import java.io.File;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.nio.ByteOrder;
import java.nio.MappedByteBuffer;
import java.nio.channels.FileChannel;

/**
 * Pure-Java lock-free shared-memory bridge matching {@code se64_perf_ctl64.h} byte-for-byte
 * (zero {@code android.*} dependencies, zero JNI exports).
 *
 * <p>Enables live Cinematic Color Grading switching from the In-Game Side-Drawer and live
 * ADPF / Thermal Step-Down / VFS Negative-Cache telemetry display.
 */
public final class Se64PerfCtlBridge implements Closeable {
    public static final int SHM_MAGIC = 0x53455043; /* 'SEPC' */
    public static final int SHM_VERSION = 1;
    public static final int SHM_SIZE = 64;
    public static final String FILE_NAME = "se64-perf-ctl.shm";

    public static final int COLOR_OFF = 0;
    public static final int COLOR_NATURAL = 1;
    public static final int COLOR_CINEMATIC = 2;
    public static final int COLOR_VIVID = 3;

    public static final String[] COLOR_LABELS = {
            "Aus (Original)", "Nat\u00FCrlich", "Kinematisch (ENB)", "Kr\u00E4ftig"
    };
    public static final String[] COLOR_LABELS_EN = {
            "Off (Original)", "Natural", "Cinematic (ENB)", "Vivid"
    };
    public static final String[] COLOR_SHORT_LABELS = {
            "Aus", "Nat\u00FCrlich", "Kino", "Kr\u00E4ftig"
    };
    public static final String[] COLOR_SHORT_LABELS_EN = {
            "Off", "Natural", "Cinema", "Vivid"
    };

    public static String[] colorLabels(boolean de) {
        return de ? COLOR_LABELS : COLOR_LABELS_EN;
    }

    public static String[] colorShortLabels(boolean de) {
        return de ? COLOR_SHORT_LABELS : COLOR_SHORT_LABELS_EN;
    }

    private static final int OFF_MAGIC = 0;
    private static final int OFF_VERSION = 4;
    private static final int OFF_COLOR_GRADE = 8;
    private static final int OFF_EFFECTIVE_FPS = 12;
    private static final int OFF_BASE_FPS = 16;
    private static final int OFF_THERMAL_STEP = 20;
    private static final int OFF_THERMAL_HEADROOM = 24;
    private static final int OFF_ADPF_ACTIVE = 28;
    private static final int OFF_AFFINITY_LO = 32;
    private static final int OFF_VFS_NEG_HITS = 36;
    private static final int OFF_VFS_NEG_STORES = 40;

    public static final class Snapshot {
        public boolean valid;
        public int colorGrade;
        public int effectiveFps;
        public int baseFps;
        public int thermalStep;
        public float thermalHeadroom = -1f;
        public boolean adpfActive;
        public int affinityMaskLo;
        public long vfsNegHits;
        public long vfsNegStores;
    }

    private final File shmFile;
    private RandomAccessFile raf;
    private MappedByteBuffer buf;

    public Se64PerfCtlBridge(File runDir) {
        this.shmFile = new File(runDir, FILE_NAME);
    }

    public boolean openIfExists() {
        if (buf != null) return true;
        if (!shmFile.isFile() || shmFile.length() < SHM_SIZE) return false;
        try {
            raf = new RandomAccessFile(shmFile, "rw");
            if (raf.length() < SHM_SIZE) { close(); return false; }
            buf = raf.getChannel().map(FileChannel.MapMode.READ_WRITE, 0, SHM_SIZE);
            buf.order(ByteOrder.LITTLE_ENDIAN);
            if (buf.getInt(OFF_MAGIC) != SHM_MAGIC || buf.getInt(OFF_VERSION) != SHM_VERSION) {
                close();
                return false;
            }
            return true;
        } catch (IOException e) {
            close();
            return false;
        }
    }

    public boolean setColorGrade(int mode) {
        int clamped = Math.max(COLOR_OFF, Math.min(COLOR_VIVID, mode));
        if (!openIfExists()) return false;
        buf.putInt(OFF_COLOR_GRADE, clamped);
        return true;
    }

    public boolean readSnapshot(Snapshot out) {
        if (out == null) return false;
        out.valid = false;
        if (!openIfExists()) return false;
        if (buf.getInt(OFF_MAGIC) != SHM_MAGIC || buf.getInt(OFF_VERSION) != SHM_VERSION) return false;
        out.valid = true;
        out.colorGrade = Math.max(0, Math.min(COLOR_VIVID, buf.getInt(OFF_COLOR_GRADE)));
        out.effectiveFps = buf.getInt(OFF_EFFECTIVE_FPS);
        out.baseFps = buf.getInt(OFF_BASE_FPS);
        out.thermalStep = buf.getInt(OFF_THERMAL_STEP);
        out.thermalHeadroom = Float.intBitsToFloat(buf.getInt(OFF_THERMAL_HEADROOM));
        out.adpfActive = buf.getInt(OFF_ADPF_ACTIVE) != 0;
        out.affinityMaskLo = buf.getInt(OFF_AFFINITY_LO);
        out.vfsNegHits = buf.getInt(OFF_VFS_NEG_HITS) & 0xFFFFFFFFL;
        out.vfsNegStores = buf.getInt(OFF_VFS_NEG_STORES) & 0xFFFFFFFFL;
        return true;
    }

    @Override
    public void close() {
        buf = null;
        if (raf != null) {
            try { raf.close(); } catch (IOException ignore) {}
            raf = null;
        }
    }
}

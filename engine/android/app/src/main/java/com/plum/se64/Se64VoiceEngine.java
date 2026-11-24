package com.plum.se64;

import android.content.Context;
import android.content.pm.PackageManager;
import android.media.AudioAttributes;
import android.media.AudioFormat;
import android.media.AudioRecord;
import android.media.AudioTrack;
import android.media.MediaRecorder;
import android.media.audiofx.AcousticEchoCanceler;
import android.media.audiofx.AutomaticGainControl;
import android.media.audiofx.NoiseSuppressor;
import android.os.Process;
import android.util.Log;

import java.io.BufferedReader;
import java.io.Closeable;
import java.io.File;
import java.io.FileInputStream;
import java.io.InputStreamReader;
import java.net.DatagramPacket;
import java.net.DatagramSocket;
import java.net.InetAddress;
import java.net.SocketTimeoutException;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;

/**
 * SE64 Co-op 3D Proximity Voice Chat Engine (Android).
 *
 * <p>Pure-Java 16 kHz mono IMA-ADPCM capture + 3D stereo proximity mixer with hardware
 * AEC/NS/AGC, zero external C libraries, zero overhead when solo (started only when
 * {@code se64.coop} is active). Communicates over localhost UDP with {@code coop-client-sidecar}
 * using the {@code CVHB} / {@code CVTX} / {@code CVRX} wire format.
 */
public final class Se64VoiceEngine implements Closeable {
    private static final String TAG = "se64-voice";

    public static final int SAMPLE_RATE = 16000;
    public static final int FRAME_SAMPLES = 640; /* 40 ms @ 16 kHz */
    public static final int ADPCM_FRAME_BYTES = 4 + (FRAME_SAMPLES / 2); /* 324 bytes */
    public static final int MAX_SLOTS = 4;

    public static final int FLAG_WHISPER = 0x01;
    public static final int FLAG_DIALOGUE_BOOST = 0x02;

    private static final byte[] MAGIC_HB = {'C', 'V', 'H', 'B'};
    private static final byte[] MAGIC_TX = {'C', 'V', 'T', 'X'};
    private static final byte[] MAGIC_RX = {'C', 'V', 'R', 'X'};

    /* ==================== Pure-Java DSP Core (HOST JDK Testable) ==================== */

    public static final class Dsp {
        private static final int[] INDEX_TABLE = {
                -1, -1, -1, -1, 2, 4, 6, 8,
                -1, -1, -1, -1, 2, 4, 6, 8
        };
        private static final int[] STEP_TABLE = {
                7, 8, 9, 10, 11, 12, 13, 14, 16, 17,
                19, 21, 23, 25, 28, 31, 34, 37, 41, 45,
                50, 55, 60, 66, 73, 80, 88, 97, 107, 118,
                130, 143, 157, 173, 190, 209, 230, 253, 279, 307,
                337, 371, 408, 449, 494, 544, 598, 658, 724, 796,
                876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066,
                2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358,
                5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899,
                15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767
        };

        public static final class AdpcmState {
            public int predictor;
            public int index;
        }

        public static final class LipFeatures {
            public int rms;      /* 0..255 */
            public int lipOpen;  /* 0..255 */
            public int lipRound; /* 0..255 */
            public int lipFric;  /* 0..255 */
        }

        public static final class SpatialGain {
            public float gainL;
            public float gainR;
            public float lowpassAlpha; /* 0.15 (far/muffled) .. 1.0 (close/clear) */
        }

        private Dsp() {}

        /** Encodes {@code count} PCM16 samples into self-contained IMA-ADPCM frame (4B header + count/2 B). */
        public static int encodeImaAdpcm(short[] pcm, int count, AdpcmState st, byte[] out, int outOff) {
            if (count <= 0) return 0;
            int pred = pcm[0];
            int idx = clamp(st.index, 0, 88);
            out[outOff] = (byte) (pred & 0xFF);
            out[outOff + 1] = (byte) ((pred >> 8) & 0xFF);
            out[outOff + 2] = (byte) idx;
            out[outOff + 3] = 0;
            int pos = outOff + 4;
            int step = STEP_TABLE[idx];
            int packedByte = 0;
            boolean highNib = false;
            for (int i = 0; i < count; i++) {
                int diff = pcm[i] - pred;
                int sign = 0;
                if (diff < 0) {
                    sign = 8;
                    diff = -diff;
                }
                int code = 0;
                int vpdiff = step >> 3;
                if (diff >= step) { code |= 4; diff -= step; vpdiff += step; }
                if (diff >= (step >> 1)) { code |= 2; diff -= (step >> 1); vpdiff += (step >> 1); }
                if (diff >= (step >> 2)) { code |= 1; vpdiff += (step >> 2); }
                if (sign != 0) pred -= vpdiff; else pred += vpdiff;
                if (pred > 32767) pred = 32767;
                else if (pred < -32768) pred = -32768;
                code |= sign;
                idx = clamp(idx + INDEX_TABLE[code], 0, 88);
                step = STEP_TABLE[idx];
                if (!highNib) {
                    packedByte = code & 0x0F;
                    highNib = true;
                } else {
                    out[pos++] = (byte) (packedByte | ((code & 0x0F) << 4));
                    highNib = false;
                }
            }
            if (highNib) {
                out[pos++] = (byte) packedByte;
            }
            st.predictor = pred;
            st.index = idx;
            return pos - outOff;
        }

        /** Decodes self-contained IMA-ADPCM frame back into {@code outPcm}. Returns sample count. */
        public static int decodeImaAdpcm(byte[] in, int inOff, int inLen, short[] outPcm) {
            if (inLen < 4) return 0;
            int pred = (short) ((in[inOff] & 0xFF) | ((in[inOff + 1] & 0xFF) << 8));
            int idx = clamp(in[inOff + 2] & 0xFF, 0, 88);
            int step = STEP_TABLE[idx];
            int outPos = 0;
            int maxSamples = Math.min(outPcm.length, (inLen - 4) * 2);
            for (int i = 4; i < inLen && outPos < maxSamples; i++) {
                int b = in[inOff + i] & 0xFF;
                for (int n = 0; n < 2 && outPos < maxSamples; n++) {
                    int code = (n == 0) ? (b & 0x0F) : ((b >> 4) & 0x0F);
                    int vpdiff = step >> 3;
                    if ((code & 4) != 0) vpdiff += step;
                    if ((code & 2) != 0) vpdiff += (step >> 1);
                    if ((code & 1) != 0) vpdiff += (step >> 2);
                    if ((code & 8) != 0) pred -= vpdiff; else pred += vpdiff;
                    if (pred > 32767) pred = 32767;
                    else if (pred < -32768) pred = -32768;
                    idx = clamp(idx + INDEX_TABLE[code], 0, 88);
                    step = STEP_TABLE[idx];
                    outPcm[outPos++] = (short) pred;
                }
            }
            return outPos;
        }

        /**
         * Extracts lightweight real-time speech envelope + 3-band lip-sync phonemes from a
         * 16 kHz mono frame:
         * <ul>
         *   <li>{@code lipOpen}  — overall vocal energy (jaw open: Aah / BigAah)</li>
         *   <li>{@code lipRound} — low-frequency vowel ratio (&lt;800 Hz: Oh / Ooh / W)</li>
         *   <li>{@code lipFric}  — high-frequency/zero-crossing fricative energy (FV / S / Sh)</li>
         * </ul>
         */
        public static void extractLipFeatures(short[] pcm, int count, LipFeatures out) {
            if (count <= 0) {
                out.rms = 0; out.lipOpen = 0; out.lipRound = 0; out.lipFric = 0;
                return;
            }
            double sumSq = 0.0;
            double lowSq = 0.0;
            double highSq = 0.0;
            double lp = 0.0;
            double prev = 0.0;
            int zc = 0;
            final double lpAlpha = 0.24; /* ~750 Hz 1-pole low-pass at 16 kHz */
            for (int i = 0; i < count; i++) {
                double s = pcm[i] / 32768.0;
                sumSq += s * s;
                lp += lpAlpha * (s - lp);
                lowSq += lp * lp;
                double hp = s - prev;
                highSq += hp * hp;
                if (i > 0 && ((s >= 0.0 && prev < 0.0) || (s < 0.0 && prev >= 0.0))) {
                    zc++;
                }
                prev = s;
            }
            double rms = Math.sqrt(sumSq / count);
            double lowRms = Math.sqrt(lowSq / count);
            double highRms = Math.sqrt(highSq / count);
            double zcr = (double) zc / count; /* ~0.04 vowels, ~0.25-0.45 fricatives */

            /* Noise floor gate so background hiss keeps mouth closed */
            double norm = Math.max(0.0, (rms - 0.008) / 0.16);
            norm = Math.min(1.0, Math.pow(norm, 0.72));

            int rmsByte = clamp((int) Math.round(Math.min(1.0, rms * 5.0) * 255.0), 0, 255);
            if (norm <= 0.01) {
                out.rms = rmsByte;
                out.lipOpen = 0;
                out.lipRound = 0;
                out.lipFric = 0;
                return;
            }

            double lowRatio = (rms > 1e-5) ? Math.min(1.0, (lowRms / rms) * 1.15) : 0.0;
            double fricScore = Math.min(1.0,
                    Math.max(0.0, (zcr - 0.10) * 3.0) * 0.65
                    + Math.min(1.0, (highRms / (rms + 1e-5)) * 0.55) * 0.35);

            double open = norm * (1.0 - 0.45 * fricScore);
            double round = norm * lowRatio * (1.0 - 0.65 * fricScore);
            double fric = norm * fricScore;

            out.rms = rmsByte;
            out.lipOpen = clamp((int) Math.round(open * 255.0), 0, 255);
            out.lipRound = clamp((int) Math.round(round * 255.0), 0, 255);
            out.lipFric = clamp((int) Math.round(fric * 255.0), 0, 255);
        }

        /**
         * Computes 3D proximity stereo gains and distance muffling (low-pass alpha).
         * <ul>
         *   <li>Different cell without shared-dialogue boost &rarr; completely silent (0, 0).</li>
         *   <li>Normal speech: full up to 4 m, smooth quadratic roll-off to silent at 24 m.</li>
         *   <li>Whisper (speaker sneaking): full up to 2.5 m, silent at 8 m.</li>
         *   <li>Shared BG3 dialogue boost: minimum 0.65 gain even across cell boundary.</li>
         *   <li>Equal-power stereo pan from {@code pan} (-1 left .. +1 right).</li>
         * </ul>
         */
        public static void computeSpatialGain(
                float distMeters,
                float pan,
                boolean sameCell,
                int flags,
                float masterGain,
                float playerGain,
                SpatialGain out
        ) {
            boolean dialogueBoost = (flags & FLAG_DIALOGUE_BOOST) != 0;
            boolean whisper = (flags & FLAG_WHISPER) != 0;
            if (!sameCell && !dialogueBoost) {
                out.gainL = 0f;
                out.gainR = 0f;
                out.lowpassAlpha = 0.2f;
                return;
            }
            float minD = whisper ? 2.5f : 4.0f;
            float maxD = whisper ? 8.0f : 24.0f;
            float d = Math.max(0f, distMeters);
            float att;
            if (!sameCell) {
                att = 0.65f;
            } else if (d <= minD) {
                att = 1.0f;
            } else if (d >= maxD) {
                att = 0.0f;
            } else {
                float t = (d - minD) / (maxD - minD);
                att = (1.0f - t) * (1.0f - t);
            }
            if (dialogueBoost && att < 0.65f) {
                att = 0.65f;
            }
            float total = Math.max(0f, att * masterGain * playerGain);
            if (total <= 0.0005f) {
                out.gainL = 0f;
                out.gainR = 0f;
                out.lowpassAlpha = 0.25f;
                return;
            }
            float clampedPan = Math.max(-1f, Math.min(1f, pan));
            /* Equal-power pan law: pan -1 -> (1, 0.25), 0 -> (0.707, 0.707), +1 -> (0.25, 1)
             * Keep subtle 0.22 bleed to opposite ear so headphones feel natural in 3D space. */
            double angle = (clampedPan * 0.5 + 0.5) * (Math.PI * 0.5);
            float l = (float) Math.cos(angle);
            float r = (float) Math.sin(angle);
            l = 0.22f + 0.78f * l;
            r = 0.22f + 0.78f * r;
            /* Normalize so center = ~1.0 */
            out.gainL = total * l;
            out.gainR = total * r;
            float distFrac = Math.min(1f, d / maxD);
            out.lowpassAlpha = sameCell ? (1.0f - 0.72f * distFrac) : 0.75f;
        }

        private static int clamp(int v, int lo, int hi) {
            return Math.max(lo, Math.min(hi, v));
        }
    }

    /* ==================== Runtime Voice Engine ==================== */

    private static final class RemoteVoiceSlot {
        final short[] decoded = new short[FRAME_SAMPLES];
        final short[] queued = new short[FRAME_SAMPLES * 2];
        int queuedSamples;
        float distMeters = 999f;
        float pan;
        boolean sameCell;
        int flags;
        float lpState;
        long lastRxMs;
        int lastRms;
        volatile boolean muted;
        volatile int volumePct = 100; /* 0..150 */
    }

    private final Context appContext;
    private final File runDir;
    private final File portFile;

    private volatile boolean running;
    private volatile Se64ConfigStore.VoiceMode mode = Se64ConfigStore.VoiceMode.VAD;
    private volatile boolean muted;
    private volatile boolean pttHeld;
    private volatile int vadThresholdPct = 18; /* 5..80 */
    private volatile int masterVolumePct = 100; /* 0..150 */
    private volatile int localMicLevelPct; /* 0..100 for live UI meter */
    private volatile boolean localTransmitting;
    private volatile boolean micPermissionGranted;
    private volatile int sidecarPort;

    private final RemoteVoiceSlot[] slots = new RemoteVoiceSlot[MAX_SLOTS];
    private final Object slotLock = new Object();

    private DatagramSocket udpSock;
    private Thread txThread;
    private Thread rxThread;
    private Thread mixThread;

    public Se64VoiceEngine(Context context, File runDir) {
        this.appContext = context.getApplicationContext();
        this.runDir = runDir;
        this.portFile = new File(runDir, "coop-voice.port");
        for (int i = 0; i < MAX_SLOTS; i++) {
            slots[i] = new RemoteVoiceSlot();
        }
        Se64ConfigStore.UiConfig ui = Se64ConfigStore.readUiConfig(runDir);
        this.mode = ui.voiceMode;
        this.vadThresholdPct = ui.voiceVadThreshold;
        this.masterVolumePct = ui.voiceMasterVolume;
        refreshPermissionState();
    }

    public boolean refreshPermissionState() {
        boolean ok = false;
        try {
            ok = appContext.checkPermission(
                    android.Manifest.permission.RECORD_AUDIO,
                    Process.myPid(),
                    Process.myUid()
            ) == PackageManager.PERMISSION_GRANTED;
        } catch (Throwable ignore) {}
        micPermissionGranted = ok;
        return ok;
    }

    public boolean hasMicPermission() { return micPermissionGranted; }
    public Se64ConfigStore.VoiceMode getMode() { return mode; }
    public boolean isMuted() { return muted; }
    public boolean isPttHeld() { return pttHeld; }
    public int getVadThresholdPct() { return vadThresholdPct; }
    public int getMasterVolumePct() { return masterVolumePct; }
    public int getLocalMicLevelPct() { return localMicLevelPct; }
    public boolean isLocalTransmitting() { return localTransmitting; }
    public boolean isConnectedToSidecar() { return sidecarPort > 0 && running; }

    public void setMode(Se64ConfigStore.VoiceMode newMode) {
        this.mode = newMode != null ? newMode : Se64ConfigStore.VoiceMode.VAD;
        if (this.mode == Se64ConfigStore.VoiceMode.OFF) {
            localTransmitting = false;
            localMicLevelPct = 0;
        }
    }

    public void setMuted(boolean m) {
        this.muted = m;
        if (m) localTransmitting = false;
    }

    public boolean toggleMute() {
        boolean next = !muted;
        setMuted(next);
        return next;
    }

    public void setPttHeld(boolean held) {
        this.pttHeld = held;
        if (!held && mode == Se64ConfigStore.VoiceMode.PTT) {
            localTransmitting = false;
        }
    }

    public void setVadThresholdPct(int pct) {
        this.vadThresholdPct = Math.max(5, Math.min(80, pct));
    }

    public void setMasterVolumePct(int pct) {
        this.masterVolumePct = Math.max(0, Math.min(150, pct));
    }

    public boolean isSlotMuted(int slot) {
        return slot >= 0 && slot < MAX_SLOTS && slots[slot].muted;
    }

    public void setSlotMuted(int slot, boolean m) {
        if (slot >= 0 && slot < MAX_SLOTS) slots[slot].muted = m;
    }

    public boolean toggleSlotMute(int slot) {
        if (slot < 0 || slot >= MAX_SLOTS) return false;
        boolean next = !slots[slot].muted;
        slots[slot].muted = next;
        return next;
    }

    public int getSlotVolumePct(int slot) {
        return (slot >= 0 && slot < MAX_SLOTS) ? slots[slot].volumePct : 100;
    }

    public void setSlotVolumePct(int slot, int pct) {
        if (slot >= 0 && slot < MAX_SLOTS) {
            slots[slot].volumePct = Math.max(0, Math.min(150, pct));
        }
    }

    public int adjustSlotVolumePct(int slot, int delta) {
        if (slot < 0 || slot < 0 || slot >= MAX_SLOTS) return 100;
        int next = Math.max(0, Math.min(150, slots[slot].volumePct + delta));
        slots[slot].volumePct = next;
        if (next > 0 && slots[slot].muted) slots[slot].muted = false;
        return next;
    }

    public boolean isSlotSpeaking(int slot) {
        if (slot < 0 || slot >= MAX_SLOTS) return false;
        RemoteVoiceSlot s = slots[slot];
        return (System.currentTimeMillis() - s.lastRxMs) < 300L && s.lastRms > 10;
    }

    public float getSlotLastDistanceM(int slot) {
        if (slot < 0 || slot >= MAX_SLOTS) return -1f;
        RemoteVoiceSlot s = slots[slot];
        if ((System.currentTimeMillis() - s.lastRxMs) > 2000L) return -1f;
        return s.sameCell ? s.distMeters : -1f;
    }

    public synchronized void start() {
        if (running) return;
        refreshPermissionState();
        try {
            udpSock = new DatagramSocket(0, InetAddress.getByName("127.0.0.1"));
            udpSock.setSoTimeout(250);
        } catch (Exception e) {
            Log.e(TAG, "UDP voice socket open failed: " + e.getMessage());
            return;
        }
        running = true;

        rxThread = new Thread(this::rxLoop, "se64-voice-rx");
        rxThread.setDaemon(true);
        rxThread.start();

        mixThread = new Thread(this::mixLoop, "se64-voice-mix");
        mixThread.setDaemon(true);
        mixThread.start();

        txThread = new Thread(this::txLoop, "se64-voice-tx");
        txThread.setDaemon(true);
        txThread.start();

        Log.i(TAG, "voice engine started mode=" + mode.id + " micPerm=" + micPermissionGranted);
    }

    @Override
    public synchronized void close() {
        running = false;
        localTransmitting = false;
        localMicLevelPct = 0;
        sidecarPort = 0;
        DatagramSocket s = udpSock;
        udpSock = null;
        if (s != null) {
            try { s.close(); } catch (Throwable ignore) {}
        }
        joinQuietly(txThread);
        joinQuietly(rxThread);
        joinQuietly(mixThread);
        txThread = null;
        rxThread = null;
        mixThread = null;
        Log.i(TAG, "voice engine stopped");
    }

    private static void joinQuietly(Thread t) {
        if (t == null) return;
        t.interrupt();
        try { t.join(400); } catch (InterruptedException ignore) {}
    }

    private int readSidecarPort() {
        if (!portFile.isFile()) return 0;
        try (BufferedReader br = new BufferedReader(
                new InputStreamReader(new FileInputStream(portFile), StandardCharsets.US_ASCII))) {
            String line = br.readLine();
            if (line == null) return 0;
            int p = Integer.parseInt(line.trim());
            return (p > 0 && p <= 65535) ? p : 0;
        } catch (Throwable ignore) {
            return 0;
        }
    }

    private void sendHeartbeat(InetAddress lo, int port) {
        DatagramSocket s = udpSock;
        if (s == null || port <= 0) return;
        try {
            s.send(new DatagramPacket(MAGIC_HB, MAGIC_HB.length, lo, port));
        } catch (Throwable ignore) {}
    }

    private void txLoop() {
        Process.setThreadPriority(Process.THREAD_PRIORITY_AUDIO);
        InetAddress lo;
        try {
            lo = InetAddress.getByName("127.0.0.1");
        } catch (Exception e) {
            return;
        }

        AudioRecord rec = null;
        AcousticEchoCanceler aec = null;
        NoiseSuppressor ns = null;
        AutomaticGainControl agc = null;

        short[] pcm = new short[FRAME_SAMPLES];
        byte[] pkt = new byte[12 + ADPCM_FRAME_BYTES];
        System.arraycopy(MAGIC_TX, 0, pkt, 0, 4);
        Dsp.AdpcmState encState = new Dsp.AdpcmState();
        Dsp.LipFeatures lip = new Dsp.LipFeatures();
        int seq = 0;
        int hangoverFrames = 0;
        long lastPortPollMs = 0L;
        long lastHbMs = 0L;

        try {
            while (running) {
                long now = System.currentTimeMillis();
                if (now - lastPortPollMs >= 1000L) {
                    lastPortPollMs = now;
                    sidecarPort = readSidecarPort();
                }
                int port = sidecarPort;
                if (port > 0 && now - lastHbMs >= 1500L) {
                    lastHbMs = now;
                    sendHeartbeat(lo, port);
                }

                boolean wantMic = (mode != Se64ConfigStore.VoiceMode.OFF) && !muted && micPermissionGranted;
                if (!wantMic) {
                    if (rec != null) {
                        releaseFx(aec, ns, agc);
                        aec = null; ns = null; agc = null;
                        releaseRecord(rec);
                        rec = null;
                    }
                    localMicLevelPct = 0;
                    localTransmitting = false;
                    hangoverFrames = 0;
                    try { Thread.sleep(80); } catch (InterruptedException e) { break; }
                    continue;
                }

                if (rec == null) {
                    rec = openAudioRecord();
                    if (rec == null) {
                        try { Thread.sleep(500); } catch (InterruptedException e) { break; }
                        continue;
                    }
                    int sid = rec.getAudioSessionId();
                    try {
                        if (AcousticEchoCanceler.isAvailable()) {
                            aec = AcousticEchoCanceler.create(sid);
                            if (aec != null) aec.setEnabled(true);
                        }
                    } catch (Throwable ignore) {}
                    try {
                        if (NoiseSuppressor.isAvailable()) {
                            ns = NoiseSuppressor.create(sid);
                            if (ns != null) ns.setEnabled(true);
                        }
                    } catch (Throwable ignore) {}
                    try {
                        if (AutomaticGainControl.isAvailable()) {
                            agc = AutomaticGainControl.create(sid);
                            if (agc != null) agc.setEnabled(true);
                        }
                    } catch (Throwable ignore) {}
                    try {
                        rec.startRecording();
                    } catch (Throwable t) {
                        Log.w(TAG, "AudioRecord start failed: " + t.getMessage());
                        releaseFx(aec, ns, agc);
                        aec = null; ns = null; agc = null;
                        releaseRecord(rec);
                        rec = null;
                        try { Thread.sleep(500); } catch (InterruptedException e) { break; }
                        continue;
                    }
                }

                int read = rec.read(pcm, 0, FRAME_SAMPLES);
                if (read <= 0) {
                    try { Thread.sleep(20); } catch (InterruptedException e) { break; }
                    continue;
                }
                if (read < FRAME_SAMPLES) {
                    Arrays.fill(pcm, read, FRAME_SAMPLES, (short) 0);
                }

                Dsp.extractLipFeatures(pcm, FRAME_SAMPLES, lip);
                int levelPct = Math.min(100, (lip.rms * 100) / 255);
                localMicLevelPct = levelPct;

                boolean shouldSend;
                if (mode == Se64ConfigStore.VoiceMode.PTT) {
                    shouldSend = pttHeld;
                } else {
                    if (levelPct >= vadThresholdPct) {
                        hangoverFrames = 7; /* ~280 ms hangover after speech ends */
                        shouldSend = true;
                    } else if (hangoverFrames > 0) {
                        hangoverFrames--;
                        shouldSend = true;
                    } else {
                        shouldSend = false;
                    }
                }
                localTransmitting = shouldSend;

                if (shouldSend && port > 0 && udpSock != null) {
                    int adpcmLen = Dsp.encodeImaAdpcm(pcm, FRAME_SAMPLES, encState, pkt, 12);
                    seq = (seq + 1) & 0xFFFF;
                    pkt[4] = (byte) (seq & 0xFF);
                    pkt[5] = (byte) ((seq >> 8) & 0xFF);
                    pkt[6] = 0; /* codec 0 = IMA-ADPCM 16 kHz mono */
                    pkt[7] = 0; /* flags populated by sidecar (SNEAKING / IN_DIALOGUE) */
                    pkt[8] = (byte) lip.rms;
                    pkt[9] = (byte) lip.lipOpen;
                    pkt[10] = (byte) lip.lipRound;
                    pkt[11] = (byte) lip.lipFric;
                    try {
                        udpSock.send(new DatagramPacket(pkt, 12 + adpcmLen, lo, port));
                    } catch (Throwable ignore) {}
                }
            }
        } finally {
            releaseFx(aec, ns, agc);
            releaseRecord(rec);
        }
    }

    private AudioRecord openAudioRecord() {
        int minBuf = AudioRecord.getMinBufferSize(
                SAMPLE_RATE, AudioFormat.CHANNEL_IN_MONO, AudioFormat.ENCODING_PCM_16BIT);
        int bufSize = Math.max(minBuf * 2, FRAME_SAMPLES * 2 * 4);
        int[] sources = {
                MediaRecorder.AudioSource.VOICE_COMMUNICATION,
                MediaRecorder.AudioSource.MIC
        };
        for (int src : sources) {
            try {
                AudioRecord ar = new AudioRecord(
                        src, SAMPLE_RATE, AudioFormat.CHANNEL_IN_MONO,
                        AudioFormat.ENCODING_PCM_16BIT, bufSize);
                if (ar.getState() == AudioRecord.STATE_INITIALIZED) {
                    return ar;
                }
                ar.release();
            } catch (Throwable t) {
                Log.w(TAG, "AudioRecord source=" + src + " failed: " + t.getMessage());
            }
        }
        return null;
    }

    private static void releaseRecord(AudioRecord rec) {
        if (rec == null) return;
        try { rec.stop(); } catch (Throwable ignore) {}
        try { rec.release(); } catch (Throwable ignore) {}
    }

    private static void releaseFx(AcousticEchoCanceler aec, NoiseSuppressor ns, AutomaticGainControl agc) {
        if (aec != null) { try { aec.release(); } catch (Throwable ignore) {} }
        if (ns != null) { try { ns.release(); } catch (Throwable ignore) {} }
        if (agc != null) { try { agc.release(); } catch (Throwable ignore) {} }
    }

    private void rxLoop() {
        byte[] buf = new byte[1500];
        DatagramPacket dp = new DatagramPacket(buf, buf.length);
        short[] tmpPcm = new short[FRAME_SAMPLES];
        while (running) {
            DatagramSocket s = udpSock;
            if (s == null) break;
            try {
                dp.setLength(buf.length);
                s.receive(dp);
                int len = dp.getLength();
                if (len < 24) continue;
                if (buf[0] != MAGIC_RX[0] || buf[1] != MAGIC_RX[1]
                        || buf[2] != MAGIC_RX[2] || buf[3] != MAGIC_RX[3]) {
                    continue;
                }
                int slot = (buf[4] & 0xFF) | ((buf[5] & 0xFF) << 8);
                if (slot < 0 || slot >= MAX_SLOTS) continue;
                int codec = buf[8] & 0xFF;
                if (codec != 0) continue;
                int flags = buf[9] & 0xFF;
                int rms = buf[10] & 0xFF;
                boolean sameCell = (buf[14] & 0xFF) != 0;
                float distM = Float.intBitsToFloat(le32(buf, 16));
                float pan = Float.intBitsToFloat(le32(buf, 20));
                int decodedN = Dsp.decodeImaAdpcm(buf, 24, len - 24, tmpPcm);
                if (decodedN <= 0) continue;

                synchronized (slotLock) {
                    RemoteVoiceSlot rs = slots[slot];
                    rs.distMeters = Float.isFinite(distM) ? distM : 999f;
                    rs.pan = Float.isFinite(pan) ? pan : 0f;
                    rs.sameCell = sameCell;
                    rs.flags = flags;
                    rs.lastRms = rms;
                    rs.lastRxMs = System.currentTimeMillis();
                    int space = rs.queued.length - rs.queuedSamples;
                    if (decodedN > space) {
                        /* Drop oldest samples to prevent jitter latency buildup */
                        int drop = decodedN - space;
                        int keep = rs.queuedSamples - drop;
                        if (keep > 0) {
                            System.arraycopy(rs.queued, drop, rs.queued, 0, keep);
                            rs.queuedSamples = keep;
                        } else {
                            rs.queuedSamples = 0;
                        }
                    }
                    System.arraycopy(tmpPcm, 0, rs.queued, rs.queuedSamples, decodedN);
                    rs.queuedSamples += decodedN;
                }
            } catch (SocketTimeoutException ignore) {
            } catch (Throwable t) {
                if (running) {
                    try { Thread.sleep(50); } catch (InterruptedException e) { break; }
                }
            }
        }
    }

    private void mixLoop() {
        Process.setThreadPriority(Process.THREAD_PRIORITY_AUDIO);
        AudioTrack track = null;
        float[] mixL = new float[FRAME_SAMPLES];
        float[] mixR = new float[FRAME_SAMPLES];
        short[] stereoOut = new short[FRAME_SAMPLES * 2];
        Dsp.SpatialGain sg = new Dsp.SpatialGain();

        try {
            while (running) {
                boolean anyAudio = false;
                Arrays.fill(mixL, 0f);
                Arrays.fill(mixR, 0f);
                float master = masterVolumePct / 100f;

                synchronized (slotLock) {
                    for (int i = 0; i < MAX_SLOTS; i++) {
                        RemoteVoiceSlot rs = slots[i];
                        if (rs.queuedSamples <= 0) continue;
                        int take = Math.min(FRAME_SAMPLES, rs.queuedSamples);
                        System.arraycopy(rs.queued, 0, rs.decoded, 0, take);
                        int rem = rs.queuedSamples - take;
                        if (rem > 0) {
                            System.arraycopy(rs.queued, take, rs.queued, 0, rem);
                        }
                        rs.queuedSamples = rem;

                        if (rs.muted || rs.volumePct <= 0 || master <= 0.001f) continue;
                        Dsp.computeSpatialGain(
                                rs.distMeters, rs.pan, rs.sameCell, rs.flags,
                                master, rs.volumePct / 100f, sg);
                        if (sg.gainL <= 0.0005f && sg.gainR <= 0.0005f) continue;

                        anyAudio = true;
                        float lp = rs.lpState;
                        float alpha = sg.lowpassAlpha;
                        for (int k = 0; k < take; k++) {
                            float s = rs.decoded[k];
                            lp += alpha * (s - lp);
                            mixL[k] += lp * sg.gainL;
                            mixR[k] += lp * sg.gainR;
                        }
                        rs.lpState = lp;
                    }
                }

                if (!anyAudio) {
                    if (track != null) {
                        try { Thread.sleep(35); } catch (InterruptedException e) { break; }
                    } else {
                        try { Thread.sleep(40); } catch (InterruptedException e) { break; }
                    }
                    continue;
                }

                if (track == null) {
                    track = openAudioTrack();
                    if (track == null) {
                        try { Thread.sleep(200); } catch (InterruptedException e) { break; }
                        continue;
                    }
                    try { track.play(); } catch (Throwable ignore) {}
                }

                for (int k = 0; k < FRAME_SAMPLES; k++) {
                    int l = Math.round(mixL[k]);
                    int r = Math.round(mixR[k]);
                    if (l > 32767) l = 32767; else if (l < -32768) l = -32768;
                    if (r > 32767) r = 32767; else if (r < -32768) r = -32768;
                    stereoOut[k * 2] = (short) l;
                    stereoOut[k * 2 + 1] = (short) r;
                }
                try {
                    track.write(stereoOut, 0, stereoOut.length);
                } catch (Throwable ignore) {}
            }
        } finally {
            if (track != null) {
                try { track.stop(); } catch (Throwable ignore) {}
                try { track.release(); } catch (Throwable ignore) {}
            }
        }
    }

    private AudioTrack openAudioTrack() {
        try {
            int minBuf = AudioTrack.getMinBufferSize(
                    SAMPLE_RATE, AudioFormat.CHANNEL_OUT_STEREO, AudioFormat.ENCODING_PCM_16BIT);
            int bufSize = Math.max(minBuf * 2, FRAME_SAMPLES * 4 * 3);
            AudioTrack at = new AudioTrack.Builder()
                    .setAudioAttributes(new AudioAttributes.Builder()
                            .setUsage(AudioAttributes.USAGE_GAME)
                            .setContentType(AudioAttributes.CONTENT_TYPE_SPEECH)
                            .build())
                    .setAudioFormat(new AudioFormat.Builder()
                            .setEncoding(AudioFormat.ENCODING_PCM_16BIT)
                            .setSampleRate(SAMPLE_RATE)
                            .setChannelMask(AudioFormat.CHANNEL_OUT_STEREO)
                            .build())
                    .setBufferSizeInBytes(bufSize)
                    .setTransferMode(AudioTrack.MODE_STREAM)
                    .build();
            if (at.getState() == AudioTrack.STATE_INITIALIZED) {
                return at;
            }
            at.release();
        } catch (Throwable t) {
            Log.w(TAG, "AudioTrack open failed: " + t.getMessage());
        }
        return null;
    }

    private static int le32(byte[] b, int o) {
        return (b[o] & 0xFF)
                | ((b[o + 1] & 0xFF) << 8)
                | ((b[o + 2] & 0xFF) << 16)
                | ((b[o + 3] & 0xFF) << 24);
    }
}

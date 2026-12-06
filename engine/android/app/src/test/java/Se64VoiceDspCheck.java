import com.plum.se64.Se64ConfigStore;
import com.plum.se64.Se64VoiceEngine;

import java.io.File;

/**
 * Pure-Java HOST JDK verification for SE64 3D Proximity Voice DSP, CVTX/CVRX wire protocol,
 * MicConditioner, and UiConfig persistence.
 */
public final class Se64VoiceDspCheck {
    private static void check(boolean cond, String msg) {
        if (!cond) throw new AssertionError("FAIL: " + msg);
    }

    private static double computeSnrDb(short[] ref, short[] test) {
        double sigPow = 0.0, errPow = 0.0;
        for (int i = 0; i < ref.length; i++) {
            double e = ref[i] - test[i];
            sigPow += (double) ref[i] * ref[i];
            errPow += e * e;
        }
        return 10.0 * Math.log10(sigPow / Math.max(1.0, errPow));
    }

    public static void main(String[] args) throws Exception {
        /* 1. IMA-ADPCM roundtrip on 440 Hz voice-band sine wave (INCLUDING cold frame 0!) */
        short[] src = new short[Se64VoiceEngine.FRAME_SAMPLES];
        for (int i = 0; i < src.length; i++) {
            src[i] = (short) Math.round(14000.0 * Math.sin(2.0 * Math.PI * 440.0 * i / Se64VoiceEngine.SAMPLE_RATE));
        }
        byte[] enc = new byte[Se64VoiceEngine.ADPCM_FRAME_BYTES];
        Se64VoiceEngine.Dsp.AdpcmState st = new Se64VoiceEngine.Dsp.AdpcmState();
        int encLen0 = Se64VoiceEngine.Dsp.encodeImaAdpcm(src, src.length, st, enc, 0);
        check(encLen0 == Se64VoiceEngine.ADPCM_FRAME_BYTES, "adpcm len0=" + encLen0);
        short[] dec0 = new short[Se64VoiceEngine.FRAME_SAMPLES];
        int decLen0 = Se64VoiceEngine.Dsp.decodeImaAdpcm(enc, 0, encLen0, dec0);
        check(decLen0 == src.length, "decLen0=" + decLen0);
        double snr0Db = computeSnrDb(src, dec0);
        check(snr0Db > 26.0, "IMA-ADPCM cold frame-0 SNR too low: " + snr0Db);

        int encLen = Se64VoiceEngine.Dsp.encodeImaAdpcm(src, src.length, st, enc, 0);
        check(encLen == Se64VoiceEngine.ADPCM_FRAME_BYTES, "adpcm len=" + encLen);
        short[] dec = new short[Se64VoiceEngine.FRAME_SAMPLES];
        int decLen = Se64VoiceEngine.Dsp.decodeImaAdpcm(enc, 0, encLen, dec);
        check(decLen == src.length, "decLen=" + decLen);
        double snrDb = computeSnrDb(src, dec);
        check(snrDb > 26.0, "IMA-ADPCM steady SNR too low: " + snrDb);

        /* 1b. CVTX (14-byte header + ADPCM) and CVRX (20-byte header + ADPCM) exact Rust wire contract */
        Se64VoiceEngine.Dsp.LipFeatures txLip = new Se64VoiceEngine.Dsp.LipFeatures();
        Se64VoiceEngine.Dsp.extractLipFeatures(src, src.length, txLip);
        byte[] cvtx = new byte[Se64VoiceEngine.CVTX_HEADER_BYTES + Se64VoiceEngine.ADPCM_FRAME_BYTES];
        Se64VoiceEngine.Dsp.AdpcmState txSt = new Se64VoiceEngine.Dsp.AdpcmState();
        int cvtxLen = Se64VoiceEngine.Dsp.encodeCvtxPacket(src, src.length, 0x1234, 0x01, txLip, txSt, cvtx);
        check(cvtxLen == 14 + 324, "cvtxLen=" + cvtxLen);
        check(cvtx[0] == 'C' && cvtx[1] == 'V' && cvtx[2] == 'T' && cvtx[3] == 'X', "CVTX magic");
        check((cvtx[4] & 0xFF) == 0x34 && (cvtx[5] & 0xFF) == 0x12, "CVTX seq LE");
        int cvtxPlen = (cvtx[12] & 0xFF) | ((cvtx[13] & 0xFF) << 8);
        check(cvtxPlen == 324, "CVTX plen=" + cvtxPlen);

        /* Construct Rust-format CVRX packet (exact layout of coop-client-sidecar/src/voice.rs encode_local_rx) */
        byte[] cvrx = new byte[Se64VoiceEngine.CVRX_HEADER_BYTES + cvtxPlen];
        cvrx[0] = 'C'; cvrx[1] = 'V'; cvrx[2] = 'R'; cvrx[3] = 'X';
        cvrx[4] = 2; cvrx[5] = 0;         /* sender_slot = 2 */
        cvrx[6] = 0x34; cvrx[7] = 0x12;   /* seq = 0x1234 */
        cvrx[8] = 0;                      /* codec = 0 */
        cvrx[9] = 0x01;                   /* flags = WHISPER */
        cvrx[10] = (byte) txLip.rms;
        cvrx[11] = (byte) txLip.lipOpen;
        cvrx[12] = (byte) txLip.lipRound;
        cvrx[13] = (byte) txLip.lipFric;
        cvrx[14] = 1;                     /* same_cell = 1 */
        cvrx[15] = (byte) (-65);          /* pan_i8 = -65 -> -0.65f */
        cvrx[16] = 45; cvrx[17] = 0;      /* dist_dm = 45 -> 4.5 m */
        cvrx[18] = (byte) (cvtxPlen & 0xFF);
        cvrx[19] = (byte) ((cvtxPlen >> 8) & 0xFF);
        System.arraycopy(cvtx, 14, cvrx, 20, cvtxPlen);

        Se64VoiceEngine.Dsp.CvrxHeader hdr = new Se64VoiceEngine.Dsp.CvrxHeader();
        check(Se64VoiceEngine.Dsp.decodeCvrxHeader(cvrx, cvrx.length, hdr), "decodeCvrxHeader failed");
        check(hdr.slot == 2 && hdr.seq == 0x1234 && hdr.codec == 0 && hdr.flags == 1, "CVRX basic fields");
        check(hdr.sameCell && !hdr.distUnknown, "CVRX sameCell/distUnknown");
        check(Math.abs(hdr.pan - (-0.65f)) < 0.001f, "CVRX pan=" + hdr.pan);
        check(Math.abs(hdr.distMeters - 4.5f) < 0.001f, "CVRX distM=" + hdr.distMeters);
        check(hdr.payloadOffset == 20 && hdr.payloadLen == 324, "CVRX payload slice");

        short[] rxPcm = new short[Se64VoiceEngine.FRAME_SAMPLES];
        int rxDecN = Se64VoiceEngine.Dsp.decodeImaAdpcm(cvrx, hdr.payloadOffset, hdr.payloadLen, rxPcm);
        check(rxDecN == Se64VoiceEngine.FRAME_SAMPLES, "rxDecN=" + rxDecN);
        double wireSnrDb = computeSnrDb(src, rxPcm);
        check(wireSnrDb > 26.0, "CVTX->CVRX wire SNR too low: " + wireSnrDb);

        /* 1c. Unknown distance (0xFFFF) with same_cell=1 must fallback to clear close range (2.0 m), never silence! */
        cvrx[16] = (byte) 0xFF; cvrx[17] = (byte) 0xFF;
        check(Se64VoiceEngine.Dsp.decodeCvrxHeader(cvrx, cvrx.length, hdr), "decodeCvrxHeader unk failed");
        check(hdr.distUnknown && Math.abs(hdr.distMeters - 2.0f) < 0.01f, "unk dist fallback=" + hdr.distMeters);

        /* 1d. MicConditioner: strips DC offset + lifts quiet arm's-length speech cleanly */
        Se64VoiceEngine.Dsp.MicConditioner mc = new Se64VoiceEngine.Dsp.MicConditioner();
        short[] quietDc = new short[Se64VoiceEngine.FRAME_SAMPLES];
        for (int f = 0; f < 6; f++) {
            for (int i = 0; i < quietDc.length; i++) {
                quietDc[i] = (short) (2500 + Math.round(900.0 * Math.sin(2.0 * Math.PI * 350.0 * (f * quietDc.length + i) / Se64VoiceEngine.SAMPLE_RATE)));
            }
            mc.processInPlace(quietDc, quietDc.length);
        }
        double meanDc = 0.0, rmsOut = 0.0;
        for (short v : quietDc) { meanDc += v; rmsOut += (double) v * v; }
        meanDc /= quietDc.length;
        rmsOut = Math.sqrt(rmsOut / quietDc.length);
        check(Math.abs(meanDc) < 150.0, "DC offset not removed: mean=" + meanDc);
        check(rmsOut > 1200.0 && rmsOut < 12000.0, "Quiet speech not lifted cleanly: rmsOut=" + rmsOut);

        /* 2. Lip-sync feature extraction: silence vs low vowel vs high fricative */
        Se64VoiceEngine.Dsp.LipFeatures fSil = new Se64VoiceEngine.Dsp.LipFeatures();
        Se64VoiceEngine.Dsp.extractLipFeatures(new short[Se64VoiceEngine.FRAME_SAMPLES], Se64VoiceEngine.FRAME_SAMPLES, fSil);
        check(fSil.lipOpen == 0 && fSil.lipRound == 0 && fSil.lipFric == 0, "silence must close mouth");

        Se64VoiceEngine.Dsp.LipFeatures fVowel = new Se64VoiceEngine.Dsp.LipFeatures();
        Se64VoiceEngine.Dsp.extractLipFeatures(src, src.length, fVowel);
        check(fVowel.lipOpen > 120 && fVowel.lipRound > 100 && fVowel.lipFric < 60,
                "vowel features unexpected: open=" + fVowel.lipOpen + " round=" + fVowel.lipRound + " fric=" + fVowel.lipFric);

        short[] fric = new short[Se64VoiceEngine.FRAME_SAMPLES];
        for (int i = 0; i < fric.length; i++) {
            fric[i] = (short) ((i % 2 == 0 ? 1 : -1) * 9000);
        }
        Se64VoiceEngine.Dsp.LipFeatures fFric = new Se64VoiceEngine.Dsp.LipFeatures();
        Se64VoiceEngine.Dsp.extractLipFeatures(fric, fric.length, fFric);
        check(fFric.lipFric > 100 && fFric.lipFric > fFric.lipRound,
                "fricative features unexpected: fric=" + fFric.lipFric + " round=" + fFric.lipRound);

        /* 3. 3D spatial proximity & stereo pan */
        Se64VoiceEngine.Dsp.SpatialGain sg = new Se64VoiceEngine.Dsp.SpatialGain();
        Se64VoiceEngine.Dsp.computeSpatialGain(2.0f, 0.0f, false, 0, 1.0f, 1.0f, sg);
        check(sg.gainL == 0f && sg.gainR == 0f, "different cell must be silent");

        Se64VoiceEngine.Dsp.computeSpatialGain(30.0f, 0.0f, true, 0, 1.0f, 1.0f, sg);
        check(sg.gainL == 0f && sg.gainR == 0f, "beyond 24m must be silent");

        Se64VoiceEngine.Dsp.computeSpatialGain(9.0f, 0.0f, true, Se64VoiceEngine.FLAG_WHISPER, 1.0f, 1.0f, sg);
        check(sg.gainL == 0f && sg.gainR == 0f, "whisper beyond 8m must be silent");

        Se64VoiceEngine.Dsp.computeSpatialGain(2.0f, 1.0f, true, 0, 1.0f, 1.0f, sg);
        check(sg.gainR > sg.gainL * 2.0f, "pan=+1 must favor right channel: L=" + sg.gainL + " R=" + sg.gainR);

        Se64VoiceEngine.Dsp.computeSpatialGain(50.0f, 0.0f, false, Se64VoiceEngine.FLAG_DIALOGUE_BOOST, 1.0f, 1.0f, sg);
        check(sg.gainL > 0.3f && sg.gainR > 0.3f, "dialogue boost must be audible");

        /* 4. UiConfig roundtrip */
        File tmpDir = java.nio.file.Files.createTempDirectory("se64-uiconf").toFile();
        try {
            Se64ConfigStore.UiConfig u = new Se64ConfigStore.UiConfig();
            u.touchMode = Se64ConfigStore.TouchMode.OFF;
            u.touchOpacity = 40;
            u.touchContextAdaptive = false;
            u.menuHandleAutoHide = false;
            u.voiceMode = Se64ConfigStore.VoiceMode.PTT;
            u.voiceVadThreshold = 33;
            u.voiceMasterVolume = 125;
            Se64ConfigStore.writeUiConfig(tmpDir, u);
            Se64ConfigStore.UiConfig r = Se64ConfigStore.readUiConfig(tmpDir);
            check(r.touchMode == Se64ConfigStore.TouchMode.OFF, "touchMode");
            check(r.touchOpacity == 40, "touchOpacity");
            check(!r.touchContextAdaptive, "touchAdaptive");
            check(!r.menuHandleAutoHide, "menuHandleAutoHide");
            check(r.voiceMode == Se64ConfigStore.VoiceMode.PTT, "voiceMode");
            check(r.voiceVadThreshold == 33, "vad");
            check(r.voiceMasterVolume == 125, "vol");
        } finally {
            new File(tmpDir, Se64ConfigStore.UI_CONFIG_FILE).delete();
            tmpDir.delete();
        }

        System.out.println("SE64_VOICE_DSP_CHECK_PASS snr0Db=" + String.format(java.util.Locale.US, "%.1f", snr0Db)
                + " snrDb=" + String.format(java.util.Locale.US, "%.1f", snrDb)
                + " wireSnrDb=" + String.format(java.util.Locale.US, "%.1f", wireSnrDb)
                + " condRms=" + Math.round(rmsOut));
    }
}

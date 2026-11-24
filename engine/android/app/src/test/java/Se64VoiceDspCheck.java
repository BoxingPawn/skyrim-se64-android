import com.plum.se64.Se64ConfigStore;
import com.plum.se64.Se64VoiceEngine;

import java.io.File;

/**
 * Pure-Java HOST JDK verification for SE64 3D Proximity Voice DSP & UiConfig persistence.
 */
public final class Se64VoiceDspCheck {
    private static void check(boolean cond, String msg) {
        if (!cond) throw new AssertionError("FAIL: " + msg);
    }

    public static void main(String[] args) throws Exception {
        /* 1. IMA-ADPCM roundtrip on 440 Hz voice-band sine wave */
        short[] src = new short[Se64VoiceEngine.FRAME_SAMPLES];
        for (int i = 0; i < src.length; i++) {
            src[i] = (short) Math.round(14000.0 * Math.sin(2.0 * Math.PI * 440.0 * i / Se64VoiceEngine.SAMPLE_RATE));
        }
        byte[] enc = new byte[Se64VoiceEngine.ADPCM_FRAME_BYTES];
        /* Warm up predictor on frame 0, then verify steady-state IMA-ADPCM SNR on frame 1 */
        Se64VoiceEngine.Dsp.AdpcmState st = new Se64VoiceEngine.Dsp.AdpcmState();
        int encLen0 = Se64VoiceEngine.Dsp.encodeImaAdpcm(src, src.length, st, enc, 0);
        check(encLen0 == Se64VoiceEngine.ADPCM_FRAME_BYTES, "adpcm len0=" + encLen0);
        int encLen = Se64VoiceEngine.Dsp.encodeImaAdpcm(src, src.length, st, enc, 0);
        check(encLen == Se64VoiceEngine.ADPCM_FRAME_BYTES, "adpcm len=" + encLen);

        short[] dec = new short[Se64VoiceEngine.FRAME_SAMPLES];
        int decLen = Se64VoiceEngine.Dsp.decodeImaAdpcm(enc, 0, encLen, dec);
        check(decLen == src.length, "decLen=" + decLen);
        double sigPow = 0.0, errPow = 0.0;
        for (int i = 0; i < src.length; i++) {
            double e = src[i] - dec[i];
            sigPow += (double) src[i] * src[i];
            errPow += e * e;
        }
        double snrDb = 10.0 * Math.log10(sigPow / Math.max(1.0, errPow));
        check(snrDb > 26.0, "IMA-ADPCM steady SNR too low: " + snrDb);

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

        System.out.println("SE64_VOICE_DSP_CHECK_PASS snrDb=" + String.format(java.util.Locale.US, "%.1f", snrDb));
    }
}

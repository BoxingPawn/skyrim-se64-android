package com.plum.se64;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.Comparator;
import java.util.HashMap;
import java.util.LinkedHashMap;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.TreeMap;
import java.util.TreeSet;

/**
 * Pure-Java 64-bit Havok Packfile ({@code hk_2010.2.0-r1}) parser, mutator, serializer, and
 * SSE BSA v105 + LZ4-frame reader (zero external dependencies, zero {@code android.*} dependencies).
 */
public final class Se64HavokPackfile {
    public static final int MAGIC0 = 0x57E0E057;
    public static final int MAGIC1 = 0x10C0C010;
    public static final int HK_DONT_DEALLOCATE = 0x80000000;
    public static final String CONTENTS_VERSION = "hk_2010.2.0-r1";

    public static final int SIG_HK_CLASS = 0x75585EF6;
    public static final int SIG_HK_CLASS_MEMBER = 0x5C7EA4C2;
    public static final int SIG_HK_CLASS_ENUM = 0x8A3609CF;
    public static final int SIG_HK_CLASS_ENUM_ITEM = 0xCE6F8A6C;
    public static final int SIG_HK_ROOT_LEVEL_CONTAINER = 0x2772C11E;
    public static final int SIG_HKB_CHARACTER_STRING_DATA = 0x655B42BC;
    public static final int SIG_HKB_MIRRORED_SKELETON_INFO = 0xC6C2DA4F;
    public static final int SIG_HKB_BONE_WEIGHT_ARRAY = 0xCD902B77;
    public static final int SIG_HKB_BEHAVIOR_GRAPH = 0xB1218F86;
    public static final int SIG_HKB_BEHAVIOR_GRAPH_DATA = 0x095ACA5D;
    public static final int SIG_HKB_BEHAVIOR_GRAPH_STRING_DATA = 0xC713064E;
    public static final int SIG_HKB_VARIABLE_VALUE_SET = 0x27812D8D;
    public static final int SIG_HKB_STATE_MACHINE = 0x816C1DCB;
    public static final int SIG_HKB_STATE_MACHINE_STATE_INFO = 0x0ED7F9D0;
    public static final int SIG_HKB_STATE_MACHINE_TRANSITION_INFO_ARRAY = 0xE397B11E;
    public static final int SIG_HKB_STATE_MACHINE_EVENT_PROPERTY_ARRAY = 0xB07B4388;
    public static final int SIG_HKB_BEHAVIOR_REFERENCE_GENERATOR = 0x0FCB5423;
    public static final int SIG_HKB_CLIP_GENERATOR = 0x333B85B9;
    public static final int SIG_HKB_CLIP_TRIGGER_ARRAY = 0x59C23A0F;
    public static final int SIG_HKB_MANUAL_SELECTOR_GENERATOR = 0xD932FAB8;
    public static final int SIG_HKB_VARIABLE_BINDING_SET = 0x338AD4FF;
    public static final int SIG_HKB_STRING_EVENT_PAYLOAD = 0xED04256A;
    public static final int SIG_HKB_BLENDING_TRANSITION_EFFECT = 0xFD8584FE;
    public static final int SIG_HKB_MODIFIER_GENERATOR = 0x1F81FAE6;
    public static final int SIG_HKB_MODIFIER_LIST = 0xA4180CA1;
    public static final int SIG_HKB_EVALUATE_EXPRESSION_MODIFIER = 0xF900F6BE;
    public static final int SIG_HKB_EXPRESSION_DATA_ARRAY = 0x4B9EE1A2;
    public static final int SIG_BS_MODIFY_ONCE_MODIFIER = 0x1E20A97A;
    public static final int SIG_BS_IS_ACTIVE_MODIFIER = 0xB0FDE45A;
    public static final int SIG_BS_EVENT_ON_DEACTIVATE_MODIFIER = 0x1062D993;

    public static final int FLAG_DISABLE_CONDITION = 0x0100;
    public static final int FLAG_TO_NESTED_STATE_ID_IS_VALID = 0x0200;
    public static final int FLAG_IS_LOCAL_WILDCARD = 0x0400;
    public static final int FLAG_IS_GLOBAL_WILDCARD = 0x0800;
    public static final int FLAG_ALLOW_SELF_TRANSITION = 0x2000;

    public static final byte VAR_TYPE_BOOL = 0;
    public static final byte VAR_TYPE_INT32 = 3;
    public static final byte VAR_TYPE_REAL = 4;

    private Se64HavokPackfile() {}

    public static final class LocalFixup {
        public int srcRel;
        public int dstRel;

        public LocalFixup(int srcRel, int dstRel) {
            this.srcRel = srcRel;
            this.dstRel = dstRel;
        }
    }

    public static final class GlobalFixup {
        public int srcRel;
        public int targetObjId;

        public GlobalFixup(int srcRel, int targetObjId) {
            this.srcRel = srcRel;
            this.targetObjId = targetObjId;
        }
    }

    public static final class HkObject {
        public int id;
        public String className;
        public int classSig;
        public int origStartOff;
        public byte[] rawBytes;
        public final List<LocalFixup> localFixups = new ArrayList<>();
        public final List<GlobalFixup> globalFixups = new ArrayList<>();

        public HkObject(int id, String className, int classSig, byte[] rawBytes) {
            this.id = id;
            this.className = className;
            this.classSig = classSig;
            this.rawBytes = rawBytes;
        }

        public HkObject deepCopy(int newId) {
            HkObject cp = new HkObject(newId, className, classSig, Arrays.copyOf(rawBytes, rawBytes.length));
            for (LocalFixup lf : localFixups) cp.localFixups.add(new LocalFixup(lf.srcRel, lf.dstRel));
            for (GlobalFixup gf : globalFixups) cp.globalFixups.add(new GlobalFixup(gf.srcRel, gf.targetObjId));
            return cp;
        }
    }

    public static final class Packfile {
        public final LinkedHashMap<String, Integer> classSignatures = new LinkedHashMap<>();
        public final List<HkObject> objects = new ArrayList<>();
        public int rootObjId = -1;

        public HkObject getObject(int id) {
            if (id < 0 || id >= objects.size()) return null;
            HkObject obj = objects.get(id);
            if (obj != null && obj.id == id) return obj;
            for (HkObject o : objects) {
                if (o.id == id) return o;
            }
            return null;
        }

        public int addObject(String className, int classSig, byte[] rawBytes) {
            classSignatures.put(className, classSig);
            int id = objects.size();
            HkObject o = new HkObject(id, className, classSig, rawBytes);
            objects.add(o);
            return id;
        }
    }

    public static final class AuditResult {
        public boolean valid;
        public String error = "";
        public int objectCount;
        public int localFixupCount;
        public int globalFixupCount;
        public int crossObjectLocalFixups;
        public int badGlobalDestinations;
        public final Set<String> classNames = new LinkedHashSet<>();
    }

    public static final class TransitionSpec {
        public int eventId = -1;
        public int toStateId = 0;
        public int fromNestedStateId = 0;
        public int toNestedStateId = 0;
        public int priority = 0;
        public int flags = FLAG_DISABLE_CONDITION;
        public int transitionObjId = -1;
        public int conditionObjId = -1;
    }

    public static final class ClipTriggerSpec {
        public float localTime;
        public int eventId;
        public int payloadObjId = -1;
        public boolean relativeToEndOfClip;
        public boolean acyclic;
        public boolean isAnnotation;
    }

    public static final class MotionData {
        public float duration;
        public float[] transT = new float[0];
        public float[] transX = new float[0];
        public float[] transY = new float[0];
        public float[] transZ = new float[0];
        public float[] rotT = new float[0];
        public float[] rotX = new float[0];
        public float[] rotY = new float[0];
        public float[] rotZ = new float[0];
        public float[] rotW = new float[0];
    }

    /* ==================== Packfile Parsing, Auditing & Serialization ==================== */

    public static Packfile parse(byte[] bytes) throws IOException {
        if (bytes == null || bytes.length < 64 + 3 * 48) {
            throw new IOException("HKX-Datei zu klein");
        }
        ByteBuffer bb = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN);
        int m0 = bb.getInt(0);
        int m1 = bb.getInt(4);
        if (m0 != MAGIC0 || m1 != MAGIC1) {
            throw new IOException(String.format(Locale.US, "Ungueltige HKX-Signatur: 0x%08x/0x%08x", m0, m1));
        }
        int ptrSize = bytes[16] & 0xFF;
        int endian = bytes[17] & 0xFF;
        int numSec = bb.getInt(20);
        if (ptrSize != 8 || endian != 1 || numSec != 3) {
            throw new IOException("Nur 64-bit Little-Endian SSE HKX unterstuetzt (ptr="
                    + ptrSize + " endian=" + endian + " secs=" + numSec + ")");
        }
        int contentsSecIdx = bb.getInt(24);
        int contentsSecOff = bb.getInt(28);

        int secHdrBase = findSectionHeadersOffset(bytes);
        int cnAbs = bb.getInt(secHdrBase + 20);
        int cnEnd = bb.getInt(secHdrBase + 44);
        int dHdr = secHdrBase + 2 * 48;
        int dAbs = bb.getInt(dHdr + 20);
        int dLoc = bb.getInt(dHdr + 24);
        int dGlob = bb.getInt(dHdr + 28);
        int dVirt = bb.getInt(dHdr + 32);
        int dExp = bb.getInt(dHdr + 36);

        if (cnAbs < 0 || cnAbs + cnEnd > bytes.length || dAbs < 0 || dAbs + dExp > bytes.length) {
            throw new IOException("HKX Section-Grenzen ungueltig");
        }

        Packfile pf = new Packfile();
        Map<Integer, String> cnByOff = new LinkedHashMap<>();
        int p = 0;
        while (p + 5 < cnEnd) {
            int sig = bb.getInt(cnAbs + p);
            if (sig == -1) break;
            int no = p + 5;
            int end = no;
            while (end < cnEnd && bytes[cnAbs + end] != 0) end++;
            String cname = new String(bytes, cnAbs + no, end - no, StandardCharsets.US_ASCII);
            cnByOff.put(no, cname);
            pf.classSignatures.put(cname, sig);
            p = end + 1;
        }

        List<int[]> virtEntries = new ArrayList<>();
        for (int off = dVirt; off + 12 <= dExp; off += 12) {
            int o = bb.getInt(dAbs + off);
            if (o == -1) break;
            int no = bb.getInt(dAbs + off + 8);
            virtEntries.add(new int[]{o, no});
        }
        if (virtEntries.isEmpty()) {
            throw new IOException("HKX enthaelt keine virtuellen Objekte");
        }
        Collections.sort(virtEntries, new Comparator<int[]>() {
            @Override public int compare(int[] a, int[] b) {
                return Integer.compare(a[0], b[0]);
            }
        });

        TreeMap<Integer, Integer> objIdByOrigOff = new TreeMap<>();
        for (int i = 0; i < virtEntries.size(); i++) {
            int st = virtEntries.get(i)[0];
            int no = virtEntries.get(i)[1];
            int end = (i + 1 < virtEntries.size()) ? virtEntries.get(i + 1)[0] : dLoc;
            if (st < 0 || end < st || dAbs + end > bytes.length) {
                throw new IOException("Ungueltige HKX Objekt-Grenzen bei 0x" + Integer.toHexString(st));
            }
            String cname = cnByOff.get(no);
            if (cname == null) throw new IOException("Unbekannter HKX Klassenname-Offset: " + no);
            int sig = pf.classSignatures.get(cname);
            byte[] slice = Arrays.copyOfRange(bytes, dAbs + st, dAbs + end);
            HkObject obj = new HkObject(i, cname, sig, slice);
            obj.origStartOff = st;
            pf.objects.add(obj);
            objIdByOrigOff.put(st, i);
        }

        if (contentsSecIdx == 2) {
            Integer rootId = objIdByOrigOff.get(contentsSecOff);
            pf.rootObjId = rootId != null ? rootId : 0;
        } else {
            pf.rootObjId = 0;
        }

        for (int off = dLoc; off + 8 <= dGlob; off += 8) {
            int src = bb.getInt(dAbs + off);
            if (src == -1) break;
            int dst = bb.getInt(dAbs + off + 4);
            Map.Entry<Integer, Integer> eSrc = objIdByOrigOff.floorEntry(src);
            Map.Entry<Integer, Integer> eDst = objIdByOrigOff.floorEntry(dst);
            if (eSrc == null || eDst == null || !eSrc.getValue().equals(eDst.getValue())) {
                throw new IOException("HKX Cross-Object LocalFixup nicht unterstuetzt: src=0x"
                        + Integer.toHexString(src) + " dst=0x" + Integer.toHexString(dst));
            }
            HkObject owner = pf.objects.get(eSrc.getValue());
            owner.localFixups.add(new LocalFixup(src - owner.origStartOff, dst - owner.origStartOff));
        }

        for (int off = dGlob; off + 12 <= dVirt; off += 12) {
            int src = bb.getInt(dAbs + off);
            if (src == -1) break;
            int sec = bb.getInt(dAbs + off + 4);
            int dst = bb.getInt(dAbs + off + 8);
            Map.Entry<Integer, Integer> eSrc = objIdByOrigOff.floorEntry(src);
            Integer targetId = objIdByOrigOff.get(dst);
            if (sec != 2 || eSrc == null || targetId == null) {
                throw new IOException("HKX ungueltiger GlobalFixup: sec=" + sec + " dst=0x" + Integer.toHexString(dst));
            }
            HkObject owner = pf.objects.get(eSrc.getValue());
            owner.globalFixups.add(new GlobalFixup(src - owner.origStartOff, targetId));
        }
        return pf;
    }

    public static byte[] serialize(Packfile pf) throws IOException {
        if (pf == null || pf.objects.isEmpty()) throw new IOException("Leeres Packfile");
        // Ensure standard preamble classes appear first in __classnames__ so hkRootLevelContainer starts at 0x4b.
        LinkedHashMap<String, Integer> classes = new LinkedHashMap<>();
        classes.put("hkClass", SIG_HK_CLASS);
        classes.put("hkClassMember", SIG_HK_CLASS_MEMBER);
        classes.put("hkClassEnum", SIG_HK_CLASS_ENUM);
        classes.put("hkClassEnumItem", SIG_HK_CLASS_ENUM_ITEM);
        classes.put("hkRootLevelContainer", SIG_HK_ROOT_LEVEL_CONTAINER);
        for (Map.Entry<String, Integer> e : pf.classSignatures.entrySet()) {
            classes.putIfAbsent(e.getKey(), e.getValue());
        }
        for (HkObject obj : pf.objects) {
            classes.putIfAbsent(obj.className, obj.classSig);
        }

        ByteArrayOutputStream cnBos = new ByteArrayOutputStream(4096);
        Map<String, Integer> cnNameOff = new HashMap<>();
        int rootClassNameOff = 0x4b;
        for (Map.Entry<String, Integer> e : classes.entrySet()) {
            writeIntLE(cnBos, e.getValue());
            cnBos.write(0x09);
            int no = cnBos.size();
            cnNameOff.put(e.getKey(), no);
            if ("hkRootLevelContainer".equals(e.getKey())) rootClassNameOff = no;
            cnBos.write(e.getKey().getBytes(StandardCharsets.US_ASCII));
            cnBos.write(0);
        }
        padFill(cnBos, 16, (byte) 0xFF);
        byte[] cnBytes = cnBos.toByteArray();

        int nObj = pf.objects.size();
        int[] objOffsets = new int[nObj];
        ByteArrayOutputStream dataBos = new ByteArrayOutputStream(65536);
        for (int i = 0; i < nObj; i++) {
            alignStream(dataBos, 16, (byte) 0);
            HkObject o = pf.objects.get(i);
            objOffsets[i] = dataBos.size();
            dataBos.write(o.rawBytes);
            alignStream(dataBos, 16, (byte) 0);
        }

        int dLoc = dataBos.size();
        List<int[]> allLoc = new ArrayList<>();
        for (int i = 0; i < nObj; i++) {
            HkObject o = pf.objects.get(i);
            int base = objOffsets[i];
            for (LocalFixup lf : o.localFixups) {
                allLoc.add(new int[]{base + lf.srcRel, base + lf.dstRel});
            }
        }
        Collections.sort(allLoc, new Comparator<int[]>() {
            @Override public int compare(int[] a, int[] b) {
                return Integer.compare(a[0], b[0]);
            }
        });
        for (int[] lf : allLoc) {
            writeIntLE(dataBos, lf[0]);
            writeIntLE(dataBos, lf[1]);
        }
        alignStream(dataBos, 16, (byte) 0xFF);

        int dGlob = dataBos.size();
        List<int[]> allGlob = new ArrayList<>();
        for (int i = 0; i < nObj; i++) {
            HkObject o = pf.objects.get(i);
            int base = objOffsets[i];
            for (GlobalFixup gf : o.globalFixups) {
                if (gf.targetObjId < 0 || gf.targetObjId >= nObj) {
                    throw new IOException("Ungueltige targetObjId=" + gf.targetObjId);
                }
                allGlob.add(new int[]{base + gf.srcRel, 2, objOffsets[gf.targetObjId]});
            }
        }
        Collections.sort(allGlob, new Comparator<int[]>() {
            @Override public int compare(int[] a, int[] b) {
                return Integer.compare(a[0], b[0]);
            }
        });
        for (int[] gf : allGlob) {
            writeIntLE(dataBos, gf[0]);
            writeIntLE(dataBos, gf[1]);
            writeIntLE(dataBos, gf[2]);
        }
        alignStream(dataBos, 16, (byte) 0xFF);

        int dVirt = dataBos.size();
        for (int i = 0; i < nObj; i++) {
            HkObject o = pf.objects.get(i);
            writeIntLE(dataBos, objOffsets[i]);
            writeIntLE(dataBos, 0);
            writeIntLE(dataBos, cnNameOff.get(o.className));
        }
        alignStream(dataBos, 16, (byte) 0xFF);

        int dEnd = dataBos.size();
        byte[] dataBytes = dataBos.toByteArray();

        int hdrTotal = 64 + 3 * 48; // 208 (0xd0)
        int cnAbs = hdrTotal;
        int typesAbs = cnAbs + cnBytes.length;
        int dAbs = typesAbs;
        byte[] out = new byte[dAbs + dataBytes.length];
        ByteBuffer bb = ByteBuffer.wrap(out).order(ByteOrder.LITTLE_ENDIAN);

        bb.putInt(0, MAGIC0);
        bb.putInt(4, MAGIC1);
        bb.putInt(8, 0);
        bb.putInt(12, 8);
        out[16] = 8;
        out[17] = 1;
        out[18] = 0;
        out[19] = 1;
        bb.putInt(20, 3);
        bb.putInt(24, 2);
        int rootOff = (pf.rootObjId >= 0 && pf.rootObjId < nObj) ? objOffsets[pf.rootObjId] : 0;
        bb.putInt(28, rootOff);
        bb.putInt(32, 0);
        bb.putInt(36, rootClassNameOff);
        byte[] cv = CONTENTS_VERSION.getBytes(StandardCharsets.US_ASCII);
        System.arraycopy(cv, 0, out, 40, cv.length);
        out[40 + cv.length] = 0;
        out[55] = (byte) 0xFF;
        bb.putInt(56, 0);
        bb.putInt(60, -1);

        writeSectionHeader(out, bb, 64, "__classnames__", cnAbs, cnBytes.length, cnBytes.length, cnBytes.length, cnBytes.length, cnBytes.length, cnBytes.length);
        writeSectionHeader(out, bb, 112, "__types__", typesAbs, 0, 0, 0, 0, 0, 0);
        writeSectionHeader(out, bb, 160, "__data__", dAbs, dLoc, dGlob, dVirt, dEnd, dEnd, dEnd);

        System.arraycopy(cnBytes, 0, out, cnAbs, cnBytes.length);
        System.arraycopy(dataBytes, 0, out, dAbs, dataBytes.length);
        return out;
    }

    public static AuditResult auditPackfile(byte[] bytes) {
        AuditResult r = new AuditResult();
        if (bytes == null || bytes.length < 208) {
            r.error = "HKX kleiner als 208 Bytes";
            return r;
        }
        ByteBuffer bb = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN);
        if (bb.getInt(0) != MAGIC0 || bb.getInt(4) != MAGIC1) {
            r.error = "Ungueltige HKX-Magic";
            return r;
        }
        if ((bytes[16] & 0xFF) != 8 || (bytes[17] & 0xFF) != 1 || bb.getInt(20) != 3) {
            r.error = "Kein 64-bit Little-Endian 3-Section HKX";
            return r;
        }
        int secHdrBase;
        try {
            secHdrBase = findSectionHeadersOffset(bytes);
        } catch (IOException e) {
            r.error = e.getMessage();
            return r;
        }
        int cnAbs = bb.getInt(secHdrBase + 20);
        int cnEnd = bb.getInt(secHdrBase + 44);
        int dHdr = secHdrBase + 96;
        int dAbs = bb.getInt(dHdr + 20);
        int dLoc = bb.getInt(dHdr + 24);
        int dGlob = bb.getInt(dHdr + 28);
        int dVirt = bb.getInt(dHdr + 32);
        int dExp = bb.getInt(dHdr + 36);
        int dEnd = bb.getInt(dHdr + 44);
        if (cnAbs < 0 || cnAbs + cnEnd > bytes.length || dAbs < 0 || dAbs + dEnd > bytes.length
                || dLoc < 0 || dGlob < dLoc || dVirt < dGlob || dExp < dVirt || dEnd < dExp) {
            r.error = "Section offsets inkonsistent";
            return r;
        }
        Map<Integer, String> cn = new LinkedHashMap<>();
        int p = 0;
        while (p + 5 < cnEnd) {
            int sig = bb.getInt(cnAbs + p);
            if (sig == -1) break;
            int no = p + 5;
            int end = no;
            while (end < cnEnd && bytes[cnAbs + end] != 0) end++;
            String cname = new String(bytes, cnAbs + no, end - no, StandardCharsets.US_ASCII);
            cn.put(no, cname);
            p = end + 1;
        }
        TreeSet<Integer> objStarts = new TreeSet<>();
        for (int off = dVirt; off + 12 <= dExp; off += 12) {
            int o = bb.getInt(dAbs + off);
            if (o == -1) break;
            int no = bb.getInt(dAbs + off + 8);
            String cname = cn.get(no);
            if (cname == null) {
                r.error = "VirtualFixup verweist auf unbekannten ClassOffset " + no;
                return r;
            }
            if ((o & 0xF) != 0) {
                r.error = "Objekt nicht 16B-aligned bei 0x" + Integer.toHexString(o);
                return r;
            }
            objStarts.add(o);
            r.classNames.add(cname);
        }
        r.objectCount = objStarts.size();
        if (r.objectCount == 0) {
            r.error = "Keine Objekte im Packfile";
            return r;
        }
        for (int off = dLoc; off + 8 <= dGlob; off += 8) {
            int s = bb.getInt(dAbs + off);
            if (s == -1) break;
            int d = bb.getInt(dAbs + off + 4);
            r.localFixupCount++;
            Integer oS = objStarts.floor(s);
            Integer oD = objStarts.floor(d);
            if (oS == null || oD == null || !oS.equals(oD) || d < 0 || d >= dLoc) {
                r.crossObjectLocalFixups++;
            }
        }
        for (int off = dGlob; off + 12 <= dVirt; off += 12) {
            int s = bb.getInt(dAbs + off);
            if (s == -1) break;
            int sec = bb.getInt(dAbs + off + 4);
            int d = bb.getInt(dAbs + off + 8);
            r.globalFixupCount++;
            if (sec != 2 || !objStarts.contains(d)) {
                r.badGlobalDestinations++;
            }
        }
        if (r.crossObjectLocalFixups > 0 || r.badGlobalDestinations > 0) {
            r.error = "Fixup-Invariante verletzt: crossLoc=" + r.crossObjectLocalFixups
                    + " badGlob=" + r.badGlobalDestinations;
            return r;
        }
        r.valid = true;
        return r;
    }

    /* ==================== Object Query & Mutator Helpers ==================== */

    public static HkObject findFirstByClass(Packfile pf, String className) {
        for (HkObject o : pf.objects) {
            if (className.equals(o.className)) return o;
        }
        return null;
    }

    public static List<HkObject> findAllByClass(Packfile pf, String className) {
        List<HkObject> out = new ArrayList<>();
        for (HkObject o : pf.objects) {
            if (className.equals(o.className)) out.add(o);
        }
        return out;
    }

    public static String readCStringField(HkObject obj, int fieldOff) {
        Integer dst = getLocalDst(obj, fieldOff);
        if (dst == null || dst < 0 || dst >= obj.rawBytes.length) return "";
        int end = dst;
        while (end < obj.rawBytes.length && obj.rawBytes[end] != 0) end++;
        return new String(obj.rawBytes, dst, end - dst, StandardCharsets.UTF_8);
    }

    public static HkObject findStateMachineByName(Packfile pf, String name) {
        for (HkObject o : pf.objects) {
            if ("hkbStateMachine".equals(o.className) && name.equalsIgnoreCase(readCStringField(o, 56))) {
                return o;
            }
        }
        return null;
    }

    public static HkObject findBlendingTransitionByName(Packfile pf, String name) {
        for (HkObject o : pf.objects) {
            if ("hkbBlendingTransitionEffect".equals(o.className) && name.equalsIgnoreCase(readCStringField(o, 56))) {
                return o;
            }
        }
        return null;
    }

    public static List<String> readStringArray(HkObject obj, int fieldOff) {
        ByteBuffer bb = ByteBuffer.wrap(obj.rawBytes).order(ByteOrder.LITTLE_ENDIAN);
        int cnt = bb.getInt(fieldOff + 8);
        Integer arrDst = getLocalDst(obj, fieldOff);
        if (cnt <= 0 || arrDst == null) return new ArrayList<>();
        List<String> out = new ArrayList<>(cnt);
        for (int i = 0; i < cnt; i++) {
            Integer sDst = getLocalDst(obj, arrDst + i * 8);
            if (sDst == null || sDst < 0 || sDst >= obj.rawBytes.length) {
                out.add("");
            } else {
                int end = sDst;
                while (end < obj.rawBytes.length && obj.rawBytes[end] != 0) end++;
                out.add(new String(obj.rawBytes, sDst, end - sDst, StandardCharsets.UTF_8));
            }
        }
        return out;
    }

    /** Replaces/appends a {@code hkArray<hkStringPtr>} on {@code obj} at {@code fieldOff}. */
    public static void writeStringArray(HkObject obj, int fieldOff, List<String> values) {
        ByteBuffer cur = ByteBuffer.wrap(obj.rawBytes).order(ByteOrder.LITTLE_ENDIAN);
        int oldCnt = cur.getInt(fieldOff + 8);
        Integer oldArrDst = getLocalDst(obj, fieldOff);
        removeLocalFixup(obj, fieldOff);
        if (oldArrDst != null && oldCnt > 0) {
            removeLocalFixupsInRange(obj, oldArrDst, oldArrDst + oldCnt * 8);
        }

        if (values == null || values.isEmpty()) {
            cur.putLong(fieldOff, 0L);
            cur.putInt(fieldOff + 8, 0);
            cur.putInt(fieldOff + 12, HK_DONT_DEALLOCATE);
            return;
        }

        ByteArrayOutputStream tail = new ByteArrayOutputStream();
        int baseOff = align16(obj.rawBytes.length);
        int padLead = baseOff - obj.rawBytes.length;
        for (int i = 0; i < padLead; i++) tail.write(0);

        int n = values.size();
        int arrStart = baseOff;
        int ptrBytes = align16(n * 8);
        for (int i = 0; i < ptrBytes; i++) tail.write(0);

        int[] strOffs = new int[n];
        for (int i = 0; i < n; i++) {
            alignStream(tail, 16, (byte) 0);
            strOffs[i] = obj.rawBytes.length + tail.size();
            byte[] b = values.get(i).getBytes(StandardCharsets.UTF_8);
            tail.write(b, 0, b.length);
            tail.write(0);
        }
        alignStream(tail, 16, (byte) 0);

        byte[] added = tail.toByteArray();
        byte[] merged = Arrays.copyOf(obj.rawBytes, obj.rawBytes.length + added.length);
        System.arraycopy(added, 0, merged, obj.rawBytes.length, added.length);
        obj.rawBytes = merged;

        ByteBuffer bb = ByteBuffer.wrap(obj.rawBytes).order(ByteOrder.LITTLE_ENDIAN);
        bb.putLong(fieldOff, 0L);
        bb.putInt(fieldOff + 8, n);
        bb.putInt(fieldOff + 12, HK_DONT_DEALLOCATE | n);
        obj.localFixups.add(new LocalFixup(fieldOff, arrStart));
        for (int i = 0; i < n; i++) {
            obj.localFixups.add(new LocalFixup(arrStart + i * 8, strOffs[i]));
        }
    }

    public static void appendBehaviorAnimationPaths(Packfile pf, List<String> newAnimPaths) throws IOException {
        HkObject csd = findFirstByClass(pf, "hkbCharacterStringData");
        if (csd == null) throw new IOException("hkbCharacterStringData fehlt");
        List<String> existing = readStringArray(csd, 48);
        Set<String> seen = new LinkedHashSet<>();
        for (String s : existing) seen.add(s.toLowerCase(Locale.ROOT).replace('/', '\\'));
        boolean changed = false;
        for (String p : newAnimPaths) {
            String norm = p.replace('/', '\\');
            if (seen.add(norm.toLowerCase(Locale.ROOT))) {
                existing.add(norm);
                changed = true;
            }
        }
        if (changed) writeStringArray(csd, 48, existing);
    }

    public static void extendMirroredSkeletonInfo(HkObject msi, int targetBones) {
        ByteBuffer bb = ByteBuffer.wrap(msi.rawBytes).order(ByteOrder.LITTLE_ENDIAN);
        int oldCnt = bb.getInt(40);
        if (targetBones <= oldCnt) return;
        Integer oldArr = getLocalDst(msi, 32);
        removeLocalFixup(msi, 32);

        int newArr = align16(msi.rawBytes.length);
        int newBytesLen = align16(targetBones * 2);
        byte[] merged = Arrays.copyOf(msi.rawBytes, newArr + newBytesLen);
        if (oldArr != null && oldCnt > 0) {
            System.arraycopy(msi.rawBytes, oldArr, merged, newArr, oldCnt * 2);
        }
        ByteBuffer mbb = ByteBuffer.wrap(merged).order(ByteOrder.LITTLE_ENDIAN);
        for (int i = oldCnt; i < targetBones; i++) {
            mbb.putShort(newArr + i * 2, (short) i);
        }
        mbb.putLong(32, 0L);
        mbb.putInt(40, targetBones);
        mbb.putInt(44, HK_DONT_DEALLOCATE | targetBones);
        msi.rawBytes = merged;
        msi.localFixups.add(new LocalFixup(32, newArr));
    }

    public static void extendBoneWeightArray(HkObject bwa, int targetBones, float fillVal) {
        ByteBuffer bb = ByteBuffer.wrap(bwa.rawBytes).order(ByteOrder.LITTLE_ENDIAN);
        int oldCnt = bb.getInt(56);
        if (oldCnt != 99 || targetBones <= oldCnt) return;
        Integer oldArr = getLocalDst(bwa, 48);
        removeLocalFixup(bwa, 48);

        int newArr = align16(bwa.rawBytes.length);
        int newBytesLen = align16(targetBones * 4);
        byte[] merged = Arrays.copyOf(bwa.rawBytes, newArr + newBytesLen);
        if (oldArr != null && oldCnt > 0) {
            System.arraycopy(bwa.rawBytes, oldArr, merged, newArr, oldCnt * 4);
        }
        ByteBuffer mbb = ByteBuffer.wrap(merged).order(ByteOrder.LITTLE_ENDIAN);
        for (int i = oldCnt; i < targetBones; i++) {
            mbb.putFloat(newArr + i * 4, fillVal);
        }
        mbb.putLong(48, 0L);
        mbb.putInt(56, targetBones);
        mbb.putInt(60, HK_DONT_DEALLOCATE | targetBones);
        bwa.rawBytes = merged;
        bwa.localFixups.add(new LocalFixup(48, newArr));
    }

    /** Ensures every event in {@code eventNames} exists in {@code pf} and returns name->id map. */
    public static Map<String, Integer> ensureBehaviorEvents(Packfile pf, List<String> eventNames) throws IOException {
        HkObject strData = findFirstByClass(pf, "hkbBehaviorGraphStringData");
        HkObject gData = findFirstByClass(pf, "hkbBehaviorGraphData");
        if (strData == null || gData == null) throw new IOException("BehaviorGraphData fehlt");

        List<String> events = readStringArray(strData, 16);
        Map<String, Integer> map = new LinkedHashMap<>();
        for (int i = 0; i < events.size(); i++) {
            map.putIfAbsent(events.get(i).toLowerCase(Locale.ROOT), i);
        }
        int oldCnt = events.size();
        for (String name : eventNames) {
            String low = name.toLowerCase(Locale.ROOT);
            if (!map.containsKey(low)) {
                map.put(low, events.size());
                events.add(name);
            }
        }
        if (events.size() > oldCnt) {
            writeStringArray(strData, 16, events);
            resizeStructArrayPreserveZeros(gData, 64, oldCnt, events.size(), 4);
        }
        return map;
    }

    /** Ensures every variable in {@code varNames} exists in {@code pf} and returns name->id map. */
    public static Map<String, Integer> ensureBehaviorVariables(
            Packfile pf, List<String> varNames, byte[] varTypes, int[] initWordValues) throws IOException {
        HkObject strData = findFirstByClass(pf, "hkbBehaviorGraphStringData");
        HkObject gData = findFirstByClass(pf, "hkbBehaviorGraphData");
        Integer vvsId = gData != null ? getGlobalDst(gData, 112) : null;
        HkObject vvs = vvsId != null ? pf.getObject(vvsId) : findFirstByClass(pf, "hkbVariableValueSet");
        if (strData == null || gData == null || vvs == null) {
            throw new IOException("BehaviorGraphData/VariableValueSet fehlt");
        }

        List<String> vars = readStringArray(strData, 48);
        Map<String, Integer> map = new LinkedHashMap<>();
        for (int i = 0; i < vars.size(); i++) {
            map.putIfAbsent(vars.get(i).toLowerCase(Locale.ROOT), i);
        }
        int oldCnt = vars.size();
        List<Integer> addedIndices = new ArrayList<>();
        for (int k = 0; k < varNames.size(); k++) {
            String name = varNames.get(k);
            String low = name.toLowerCase(Locale.ROOT);
            if (!map.containsKey(low)) {
                map.put(low, vars.size());
                vars.add(name);
                addedIndices.add(k);
            }
        }
        if (vars.size() > oldCnt) {
            writeStringArray(strData, 48, vars);
            int viArr = resizeStructArrayPreserveZeros(gData, 32, oldCnt, vars.size(), 6);
            int wvArr = resizeStructArrayPreserveZeros(vvs, 16, oldCnt, vars.size(), 4);
            ByteBuffer gbb = ByteBuffer.wrap(gData.rawBytes).order(ByteOrder.LITTLE_ENDIAN);
            ByteBuffer vbb = ByteBuffer.wrap(vvs.rawBytes).order(ByteOrder.LITTLE_ENDIAN);
            for (int n = 0; n < addedIndices.size(); n++) {
                int specIdx = addedIndices.get(n);
                int slot = oldCnt + n;
                // hkbVariableInfo (6 B): role=0(2), flags=0(2), type(1), pad=0(1)
                gData.rawBytes[viArr + slot * 6 + 4] = varTypes[specIdx];
                gbb.putShort(viArr + slot * 6, (short) 0);
                gbb.putShort(viArr + slot * 6 + 2, (short) 0);
                vbb.putInt(wvArr + slot * 4, initWordValues[specIdx]);
            }
        }
        return map;
    }

    public static void appendStateMachineStates(Packfile pf, HkObject sm, List<Integer> addStateIds) {
        if (addStateIds == null || addStateIds.isEmpty()) return;
        ByteBuffer cur = ByteBuffer.wrap(sm.rawBytes).order(ByteOrder.LITTLE_ENDIAN);
        int oldCnt = cur.getInt(152);
        Integer oldArr = getLocalDst(sm, 144);
        int[] oldTargets = new int[oldCnt];
        for (int i = 0; i < oldCnt; i++) {
            Integer t = oldArr != null ? getGlobalDst(sm, oldArr + i * 8) : null;
            oldTargets[i] = t != null ? t : -1;
        }
        removeLocalFixup(sm, 144);
        if (oldArr != null && oldCnt > 0) {
            removeGlobalFixupsInRange(sm, oldArr, oldArr + oldCnt * 8);
        }

        int newCnt = oldCnt + addStateIds.size();
        int newArr = align16(sm.rawBytes.length);
        byte[] merged = Arrays.copyOf(sm.rawBytes, newArr + align16(newCnt * 8));
        ByteBuffer mbb = ByteBuffer.wrap(merged).order(ByteOrder.LITTLE_ENDIAN);
        mbb.putLong(144, 0L);
        mbb.putInt(152, newCnt);
        mbb.putInt(156, HK_DONT_DEALLOCATE | newCnt);
        sm.rawBytes = merged;
        sm.localFixups.add(new LocalFixup(144, newArr));

        for (int i = 0; i < oldCnt; i++) {
            if (oldTargets[i] >= 0) sm.globalFixups.add(new GlobalFixup(newArr + i * 8, oldTargets[i]));
        }
        for (int i = 0; i < addStateIds.size(); i++) {
            sm.globalFixups.add(new GlobalFixup(newArr + (oldCnt + i) * 8, addStateIds.get(i)));
        }
    }

    public static void appendTransitions(HkObject trArrayObj, List<TransitionSpec> specs) {
        if (specs == null || specs.isEmpty()) return;
        ByteBuffer cur = ByteBuffer.wrap(trArrayObj.rawBytes).order(ByteOrder.LITTLE_ENDIAN);
        int oldCnt = cur.getInt(24);
        Integer oldArr = getLocalDst(trArrayObj, 16);
        int newCnt = oldCnt + specs.size();

        int newArr = align16(trArrayObj.rawBytes.length);
        byte[] merged = Arrays.copyOf(trArrayObj.rawBytes, newArr + align16(newCnt * 72));
        if (oldArr != null && oldCnt > 0) {
            System.arraycopy(trArrayObj.rawBytes, oldArr, merged, newArr, oldCnt * 72);
            int delta = newArr - oldArr;
            int oldEnd = oldArr + oldCnt * 72;
            for (GlobalFixup gf : trArrayObj.globalFixups) {
                if (gf.srcRel >= oldArr && gf.srcRel < oldEnd) gf.srcRel += delta;
            }
            for (LocalFixup lf : trArrayObj.localFixups) {
                if (lf.srcRel >= oldArr && lf.srcRel < oldEnd) lf.srcRel += delta;
            }
        }
        removeLocalFixup(trArrayObj, 16);
        trArrayObj.rawBytes = merged;
        trArrayObj.localFixups.add(new LocalFixup(16, newArr));

        ByteBuffer mbb = ByteBuffer.wrap(trArrayObj.rawBytes).order(ByteOrder.LITTLE_ENDIAN);
        mbb.putLong(16, 0L);
        mbb.putInt(24, newCnt);
        mbb.putInt(28, HK_DONT_DEALLOCATE | newCnt);

        for (int i = 0; i < specs.size(); i++) {
            TransitionSpec s = specs.get(i);
            int eo = newArr + (oldCnt + i) * 72;
            writeTransitionAt(trArrayObj, mbb, eo, s);
        }
    }

    public static int createTransitionInfoArray(Packfile pf, List<TransitionSpec> specs) {
        int n = specs != null ? specs.size() : 0;
        int arrStart = 32;
        byte[] b = new byte[arrStart + align16(n * 72)];
        ByteBuffer bb = ByteBuffer.wrap(b).order(ByteOrder.LITTLE_ENDIAN);
        bb.putInt(24, n);
        bb.putInt(28, HK_DONT_DEALLOCATE | n);
        int id = pf.addObject("hkbStateMachineTransitionInfoArray", SIG_HKB_STATE_MACHINE_TRANSITION_INFO_ARRAY, b);
        HkObject obj = pf.getObject(id);
        if (n > 0) {
            obj.localFixups.add(new LocalFixup(16, arrStart));
            for (int i = 0; i < n; i++) {
                writeTransitionAt(obj, bb, arrStart + i * 72, specs.get(i));
            }
        }
        return id;
    }

    private static void writeTransitionAt(HkObject owner, ByteBuffer bb, int eo, TransitionSpec s) {
        bb.putInt(eo, -1);
        bb.putInt(eo + 4, -1);
        bb.putFloat(eo + 8, 0f);
        bb.putFloat(eo + 12, 0f);
        bb.putInt(eo + 16, -1);
        bb.putInt(eo + 20, -1);
        bb.putFloat(eo + 24, 0f);
        bb.putFloat(eo + 28, 0f);
        if (s.transitionObjId >= 0) owner.globalFixups.add(new GlobalFixup(eo + 32, s.transitionObjId));
        if (s.conditionObjId >= 0) owner.globalFixups.add(new GlobalFixup(eo + 40, s.conditionObjId));
        bb.putInt(eo + 48, s.eventId);
        bb.putInt(eo + 52, s.toStateId);
        bb.putInt(eo + 56, s.fromNestedStateId);
        bb.putInt(eo + 60, s.toNestedStateId);
        bb.putShort(eo + 64, (short) s.priority);
        bb.putShort(eo + 66, (short) s.flags);
    }

    public static int createBehaviorReferenceGenerator(Packfile pf, String name, String behaviorRelPath) {
        byte[] bName = name.getBytes(StandardCharsets.UTF_8);
        byte[] bPath = behaviorRelPath.replace('/', '\\').getBytes(StandardCharsets.UTF_8);
        int s1 = 96;
        int s2 = align16(s1 + bName.length + 1);
        int tot = align16(s2 + bPath.length + 1);
        byte[] b = new byte[tot];
        ByteBuffer bb = ByteBuffer.wrap(b).order(ByteOrder.LITTLE_ENDIAN);
        bb.putInt(36, HK_DONT_DEALLOCATE);
        System.arraycopy(bName, 0, b, s1, bName.length);
        System.arraycopy(bPath, 0, b, s2, bPath.length);
        int id = pf.addObject("hkbBehaviorReferenceGenerator", SIG_HKB_BEHAVIOR_REFERENCE_GENERATOR, b);
        HkObject obj = pf.getObject(id);
        obj.localFixups.add(new LocalFixup(56, s1));
        obj.localFixups.add(new LocalFixup(72, s2));
        return id;
    }

    public static int createStateInfo(
            Packfile pf, String name, int stateId, int generatorObjId,
            int enterNotifyObjId, int exitNotifyObjId, int transitionsObjId, int varBindObjId) {
        byte[] bn = name.getBytes(StandardCharsets.UTF_8);
        int sOff = 128;
        byte[] b = new byte[align16(sOff + bn.length + 1)];
        ByteBuffer bb = ByteBuffer.wrap(b).order(ByteOrder.LITTLE_ENDIAN);
        bb.putInt(36, HK_DONT_DEALLOCATE);
        bb.putInt(60, HK_DONT_DEALLOCATE);
        System.arraycopy(bn, 0, b, sOff, bn.length);
        bb.putInt(104, stateId);
        bb.putFloat(108, 1.0f);
        b[112] = 1; // enable
        int id = pf.addObject("hkbStateMachineStateInfo", SIG_HKB_STATE_MACHINE_STATE_INFO, b);
        HkObject obj = pf.getObject(id);
        obj.localFixups.add(new LocalFixup(96, sOff));
        if (varBindObjId >= 0) obj.globalFixups.add(new GlobalFixup(16, varBindObjId));
        if (enterNotifyObjId >= 0) obj.globalFixups.add(new GlobalFixup(64, enterNotifyObjId));
        if (exitNotifyObjId >= 0) obj.globalFixups.add(new GlobalFixup(72, exitNotifyObjId));
        if (transitionsObjId >= 0) obj.globalFixups.add(new GlobalFixup(80, transitionsObjId));
        if (generatorObjId >= 0) obj.globalFixups.add(new GlobalFixup(88, generatorObjId));
        return id;
    }

    public static int createStringEventPayload(Packfile pf, String data) {
        byte[] bd = data.getBytes(StandardCharsets.UTF_8);
        byte[] b = new byte[align16(32 + bd.length + 1)];
        System.arraycopy(bd, 0, b, 32, bd.length);
        int id = pf.addObject("hkbStringEventPayload", SIG_HKB_STRING_EVENT_PAYLOAD, b);
        pf.getObject(id).localFixups.add(new LocalFixup(16, 32));
        return id;
    }

    public static int createEventPropertyArray(Packfile pf, int[] eventIds, int[] payloadObjIds) {
        int n = eventIds != null ? eventIds.length : 0;
        byte[] b = new byte[32 + align16(n * 16)];
        ByteBuffer bb = ByteBuffer.wrap(b).order(ByteOrder.LITTLE_ENDIAN);
        bb.putInt(24, n);
        bb.putInt(28, HK_DONT_DEALLOCATE | n);
        int id = pf.addObject("hkbStateMachineEventPropertyArray", SIG_HKB_STATE_MACHINE_EVENT_PROPERTY_ARRAY, b);
        HkObject obj = pf.getObject(id);
        if (n > 0) {
            obj.localFixups.add(new LocalFixup(16, 32));
            for (int i = 0; i < n; i++) {
                bb.putInt(32 + i * 16, eventIds[i]);
                if (payloadObjIds != null && i < payloadObjIds.length && payloadObjIds[i] >= 0) {
                    obj.globalFixups.add(new GlobalFixup(32 + i * 16 + 8, payloadObjIds[i]));
                }
            }
        }
        return id;
    }

    public static int createClipTriggerArray(Packfile pf, List<ClipTriggerSpec> triggers) {
        int n = triggers != null ? triggers.size() : 0;
        byte[] b = new byte[32 + align16(n * 32)];
        ByteBuffer bb = ByteBuffer.wrap(b).order(ByteOrder.LITTLE_ENDIAN);
        bb.putInt(24, n);
        bb.putInt(28, HK_DONT_DEALLOCATE | n);
        int id = pf.addObject("hkbClipTriggerArray", SIG_HKB_CLIP_TRIGGER_ARRAY, b);
        HkObject obj = pf.getObject(id);
        if (n > 0) {
            obj.localFixups.add(new LocalFixup(16, 32));
            for (int i = 0; i < n; i++) {
                ClipTriggerSpec ts = triggers.get(i);
                int eo = 32 + i * 32;
                bb.putFloat(eo, ts.localTime);
                bb.putInt(eo + 8, ts.eventId);
                if (ts.payloadObjId >= 0) obj.globalFixups.add(new GlobalFixup(eo + 16, ts.payloadObjId));
                b[eo + 24] = ts.relativeToEndOfClip ? (byte) 1 : (byte) 0;
                b[eo + 25] = ts.acyclic ? (byte) 1 : (byte) 0;
                b[eo + 26] = ts.isAnnotation ? (byte) 1 : (byte) 0;
            }
        }
        return id;
    }

    public static int createClipGenerator(
            Packfile pf, String name, String animRelPath, boolean looping, int triggersObjId) {
        byte[] bn = name.getBytes(StandardCharsets.UTF_8);
        byte[] ba = animRelPath.replace('/', '\\').getBytes(StandardCharsets.UTF_8);
        int s1 = 272;
        int s2 = align16(s1 + bn.length + 1);
        byte[] b = new byte[align16(s2 + ba.length + 1)];
        ByteBuffer bb = ByteBuffer.wrap(b).order(ByteOrder.LITTLE_ENDIAN);
        bb.putInt(36, HK_DONT_DEALLOCATE);
        bb.putFloat(100, 1.0f); // playbackSpeed
        bb.putShort(112, (short) -1); // animationBindingIndex
        b[114] = looping ? (byte) 1 : (byte) 0; // mode
        b[115] = 0; // flags
        bb.putInt(132, HK_DONT_DEALLOCATE);
        bb.putInt(236, HK_DONT_DEALLOCATE);
        System.arraycopy(bn, 0, b, s1, bn.length);
        System.arraycopy(ba, 0, b, s2, ba.length);
        int id = pf.addObject("hkbClipGenerator", SIG_HKB_CLIP_GENERATOR, b);
        HkObject obj = pf.getObject(id);
        obj.localFixups.add(new LocalFixup(56, s1));
        obj.localFixups.add(new LocalFixup(72, s2));
        if (triggersObjId >= 0) obj.globalFixups.add(new GlobalFixup(80, triggersObjId));
        return id;
    }

    public static int createVariableBindingSet(
            Packfile pf, String[] memberPaths, int[] varIndices, byte[] bindingTypes) {
        int n = memberPaths.length;
        int arrOff = 48;
        int strOff = arrOff + align16(n * 40);
        ByteArrayOutputStream strBos = new ByteArrayOutputStream();
        int[] sRel = new int[n];
        for (int i = 0; i < n; i++) {
            alignStream(strBos, 16, (byte) 0);
            sRel[i] = strOff + strBos.size();
            byte[] p = memberPaths[i].getBytes(StandardCharsets.UTF_8);
            strBos.write(p, 0, p.length);
            strBos.write(0);
        }
        alignStream(strBos, 16, (byte) 0);
        byte[] sb = strBos.toByteArray();
        byte[] b = new byte[strOff + sb.length];
        System.arraycopy(sb, 0, b, strOff, sb.length);
        ByteBuffer bb = ByteBuffer.wrap(b).order(ByteOrder.LITTLE_ENDIAN);
        bb.putInt(24, n);
        bb.putInt(28, HK_DONT_DEALLOCATE | n);
        bb.putInt(32, -1); // indexOfBindingToEnable
        int id = pf.addObject("hkbVariableBindingSet", SIG_HKB_VARIABLE_BINDING_SET, b);
        HkObject obj = pf.getObject(id);
        if (n > 0) {
            obj.localFixups.add(new LocalFixup(16, arrOff));
            for (int i = 0; i < n; i++) {
                int eo = arrOff + i * 40;
                obj.localFixups.add(new LocalFixup(eo, sRel[i]));
                bb.putInt(eo + 28, varIndices[i]);
                b[eo + 32] = (byte) -1;
                b[eo + 33] = bindingTypes != null ? bindingTypes[i] : (byte) 0;
            }
        }
        return id;
    }

    public static int createManualSelectorGenerator(
            Packfile pf, String name, int varBindObjId, int[] childGeneratorIds) {
        byte[] bn = name.getBytes(StandardCharsets.UTF_8);
        int sOff = 96;
        int arrOff = align16(sOff + bn.length + 1);
        int n = childGeneratorIds != null ? childGeneratorIds.length : 0;
        byte[] b = new byte[arrOff + align16(n * 8)];
        ByteBuffer bb = ByteBuffer.wrap(b).order(ByteOrder.LITTLE_ENDIAN);
        bb.putInt(36, HK_DONT_DEALLOCATE);
        System.arraycopy(bn, 0, b, sOff, bn.length);
        bb.putInt(80, n);
        bb.putInt(84, HK_DONT_DEALLOCATE | n);
        int id = pf.addObject("hkbManualSelectorGenerator", SIG_HKB_MANUAL_SELECTOR_GENERATOR, b);
        HkObject obj = pf.getObject(id);
        if (varBindObjId >= 0) obj.globalFixups.add(new GlobalFixup(16, varBindObjId));
        obj.localFixups.add(new LocalFixup(56, sOff));
        if (n > 0) {
            obj.localFixups.add(new LocalFixup(72, arrOff));
            for (int i = 0; i < n; i++) {
                if (childGeneratorIds[i] >= 0) obj.globalFixups.add(new GlobalFixup(arrOff + i * 8, childGeneratorIds[i]));
            }
        }
        return id;
    }

    public static int createBlendingTransitionEffect(
            Packfile pf, String name, float duration, int selfTransMode, int eventMode) {
        byte[] bn = name.getBytes(StandardCharsets.UTF_8);
        int sOff = 144;
        byte[] b = new byte[align16(sOff + bn.length + 1)];
        ByteBuffer bb = ByteBuffer.wrap(b).order(ByteOrder.LITTLE_ENDIAN);
        bb.putInt(36, HK_DONT_DEALLOCATE);
        System.arraycopy(bn, 0, b, sOff, bn.length);
        b[72] = (byte) selfTransMode;
        b[73] = (byte) eventMode;
        bb.putFloat(80, duration);
        bb.putInt(124, HK_DONT_DEALLOCATE);
        int id = pf.addObject("hkbBlendingTransitionEffect", SIG_HKB_BLENDING_TRANSITION_EFFECT, b);
        pf.getObject(id).localFixups.add(new LocalFixup(56, sOff));
        return id;
    }

    public static int createStateMachine(
            Packfile pf, String name, int varBindObjId, int startStateId,
            int selfTransitionMode, int[] stateObjIds, int wildcardTransitionsObjId) {
        byte[] bn = name.getBytes(StandardCharsets.UTF_8);
        int n = stateObjIds != null ? stateObjIds.length : 0;
        int sOff = 272;
        int arrOff = align16(sOff + bn.length + 1);
        byte[] b = new byte[arrOff + align16(n * 8)];
        ByteBuffer bb = ByteBuffer.wrap(b).order(ByteOrder.LITTLE_ENDIAN);
        bb.putInt(36, HK_DONT_DEALLOCATE);
        System.arraycopy(bn, 0, b, sOff, bn.length);
        bb.putInt(72, -1); // eventToSend.id
        bb.putInt(96, startStateId);
        bb.putInt(108, -1); // returnToPreviousStateEventId
        bb.putInt(112, -1); // randomTransitionEventId
        bb.putInt(116, -1); // transitionToNextHigherStateEventId
        bb.putInt(120, -1); // transitionToNextLowerStateEventId
        bb.putInt(124, -1); // syncVariableIndex
        b[132] = 0; // wrapAroundStateId
        b[133] = 32; // maxSimultaneousTransitions
        b[134] = 0; // startStateMode = DEFAULT
        b[135] = (byte) selfTransitionMode;
        bb.putInt(152, n);
        bb.putInt(156, HK_DONT_DEALLOCATE | n);
        bb.putInt(188, HK_DONT_DEALLOCATE);
        bb.putInt(204, HK_DONT_DEALLOCATE);
        bb.putInt(220, HK_DONT_DEALLOCATE);
        bb.putInt(236, HK_DONT_DEALLOCATE);

        int id = pf.addObject("hkbStateMachine", SIG_HKB_STATE_MACHINE, b);
        HkObject obj = pf.getObject(id);
        if (varBindObjId >= 0) obj.globalFixups.add(new GlobalFixup(16, varBindObjId));
        obj.localFixups.add(new LocalFixup(56, sOff));
        if (n > 0) {
            obj.localFixups.add(new LocalFixup(144, arrOff));
            for (int i = 0; i < n; i++) {
                if (stateObjIds[i] >= 0) obj.globalFixups.add(new GlobalFixup(arrOff + i * 8, stateObjIds[i]));
            }
        }
        if (wildcardTransitionsObjId >= 0) obj.globalFixups.add(new GlobalFixup(160, wildcardTransitionsObjId));
        return id;
    }

    public static int createModifierGenerator(Packfile pf, String name, int modifierObjId, int generatorObjId) {
        byte[] bn = name.getBytes(StandardCharsets.UTF_8);
        byte[] b = new byte[align16(96 + bn.length + 1)];
        ByteBuffer bb = ByteBuffer.wrap(b).order(ByteOrder.LITTLE_ENDIAN);
        bb.putInt(36, HK_DONT_DEALLOCATE);
        bb.putLong(48, 1L);
        System.arraycopy(bn, 0, b, 96, bn.length);
        int id = pf.addObject("hkbModifierGenerator", SIG_HKB_MODIFIER_GENERATOR, b);
        HkObject obj = pf.getObject(id);
        obj.localFixups.add(new LocalFixup(56, 96));
        if (modifierObjId >= 0) obj.globalFixups.add(new GlobalFixup(72, modifierObjId));
        if (generatorObjId >= 0) obj.globalFixups.add(new GlobalFixup(80, generatorObjId));
        return id;
    }

    public static int createModifierList(Packfile pf, String name, int[] modifierObjIds) {
        byte[] bn = name.getBytes(StandardCharsets.UTF_8);
        int n = modifierObjIds != null ? modifierObjIds.length : 0;
        int arrOff = align16(96 + bn.length + 1);
        byte[] b = new byte[arrOff + align16(n * 8)];
        ByteBuffer bb = ByteBuffer.wrap(b).order(ByteOrder.LITTLE_ENDIAN);
        bb.putInt(36, HK_DONT_DEALLOCATE);
        bb.putLong(48, 1L);
        System.arraycopy(bn, 0, b, 96, bn.length);
        b[72] = 1; // enable
        bb.putInt(88, n);
        bb.putInt(92, HK_DONT_DEALLOCATE | n);
        int id = pf.addObject("hkbModifierList", SIG_HKB_MODIFIER_LIST, b);
        HkObject obj = pf.getObject(id);
        obj.localFixups.add(new LocalFixup(56, 96));
        if (n > 0) {
            obj.localFixups.add(new LocalFixup(80, arrOff));
            for (int i = 0; i < n; i++) {
                if (modifierObjIds[i] >= 0) obj.globalFixups.add(new GlobalFixup(arrOff + i * 8, modifierObjIds[i]));
            }
        }
        return id;
    }

    public static int createEventOnDeactivateModifier(Packfile pf, String name, int eventId, int payloadObjId) {
        byte[] bn = name.getBytes(StandardCharsets.UTF_8);
        byte[] b = new byte[align16(96 + bn.length + 1)];
        ByteBuffer bb = ByteBuffer.wrap(b).order(ByteOrder.LITTLE_ENDIAN);
        bb.putInt(36, HK_DONT_DEALLOCATE);
        bb.putLong(48, 3L);
        System.arraycopy(bn, 0, b, 96, bn.length);
        b[72] = 1;
        bb.putInt(80, eventId);
        int id = pf.addObject("BSEventOnDeactivateModifier", SIG_BS_EVENT_ON_DEACTIVATE_MODIFIER, b);
        HkObject obj = pf.getObject(id);
        obj.localFixups.add(new LocalFixup(56, 96));
        if (payloadObjId >= 0) obj.globalFixups.add(new GlobalFixup(88, payloadObjId));
        return id;
    }

    public static int createIsActiveModifier(Packfile pf, String name, int varBindObjId, boolean[] invertFlags5) {
        byte[] bn = name.getBytes(StandardCharsets.UTF_8);
        byte[] b = new byte[align16(96 + bn.length + 1)];
        ByteBuffer bb = ByteBuffer.wrap(b).order(ByteOrder.LITTLE_ENDIAN);
        bb.putInt(36, HK_DONT_DEALLOCATE);
        bb.putLong(48, 2L);
        System.arraycopy(bn, 0, b, 96, bn.length);
        b[72] = 1;
        for (int i = 0; i < 5; i++) {
            b[73 + i * 2] = 0; // bIsActive{i} = false
            b[74 + i * 2] = (invertFlags5 != null && i < invertFlags5.length && invertFlags5[i]) ? (byte) 1 : (byte) 0;
        }
        int id = pf.addObject("BSIsActiveModifier", SIG_BS_IS_ACTIVE_MODIFIER, b);
        HkObject obj = pf.getObject(id);
        obj.localFixups.add(new LocalFixup(56, 96));
        if (varBindObjId >= 0) obj.globalFixups.add(new GlobalFixup(16, varBindObjId));
        return id;
    }

    public static int createExpressionSetVarModifier(Packfile pf, String name, String expression) {
        byte[] be = expression.getBytes(StandardCharsets.UTF_8);
        int arrOff = 32;
        int strOff = arrOff + 32; // align16(1 * 24)
        byte[] edaBytes = new byte[strOff + align16(be.length + 1)];
        ByteBuffer ebb = ByteBuffer.wrap(edaBytes).order(ByteOrder.LITTLE_ENDIAN);
        ebb.putInt(24, 1);
        ebb.putInt(28, HK_DONT_DEALLOCATE | 1);
        ebb.putInt(arrOff + 8, -1);
        ebb.putInt(arrOff + 12, -1);
        System.arraycopy(be, 0, edaBytes, strOff, be.length);
        int edaId = pf.addObject("hkbExpressionDataArray", SIG_HKB_EXPRESSION_DATA_ARRAY, edaBytes);
        HkObject edaObj = pf.getObject(edaId);
        edaObj.localFixups.add(new LocalFixup(16, arrOff));
        edaObj.localFixups.add(new LocalFixup(arrOff, strOff));

        byte[] bn = (name + "_EEM").getBytes(StandardCharsets.UTF_8);
        byte[] eemBytes = new byte[align16(112 + bn.length + 1)];
        ByteBuffer mbb = ByteBuffer.wrap(eemBytes).order(ByteOrder.LITTLE_ENDIAN);
        mbb.putInt(36, HK_DONT_DEALLOCATE);
        mbb.putLong(48, 2L);
        System.arraycopy(bn, 0, eemBytes, 112, bn.length);
        eemBytes[72] = 1;
        mbb.putInt(108, HK_DONT_DEALLOCATE);
        int eemId = pf.addObject("hkbEvaluateExpressionModifier", SIG_HKB_EVALUATE_EXPRESSION_MODIFIER, eemBytes);
        HkObject eemObj = pf.getObject(eemId);
        eemObj.localFixups.add(new LocalFixup(56, 112));
        eemObj.globalFixups.add(new GlobalFixup(80, edaId));

        byte[] bmn = name.getBytes(StandardCharsets.UTF_8);
        byte[] moBytes = new byte[align16(112 + bmn.length + 1)];
        ByteBuffer obb = ByteBuffer.wrap(moBytes).order(ByteOrder.LITTLE_ENDIAN);
        obb.putInt(36, HK_DONT_DEALLOCATE);
        obb.putLong(48, 3L);
        System.arraycopy(bmn, 0, moBytes, 112, bmn.length);
        moBytes[72] = 1;
        int moId = pf.addObject("BSModifyOnceModifier", SIG_BS_MODIFY_ONCE_MODIFIER, moBytes);
        HkObject moObj = pf.getObject(moId);
        moObj.localFixups.add(new LocalFixup(56, 112));
        moObj.globalFixups.add(new GlobalFixup(80, eemId));
        return moId;
    }

    public static void rewireGlobalTargets(Packfile pf, int oldTargetId, int newTargetId, int exceptOwnerObjId) {
        for (HkObject obj : pf.objects) {
            if (obj.id == exceptOwnerObjId) continue;
            for (GlobalFixup gf : obj.globalFixups) {
                if (gf.targetObjId == oldTargetId) {
                    gf.targetObjId = newTargetId;
                }
            }
        }
    }

    /* ==================== Skeleton & Animation Clip Extractors ==================== */

    public static int readSkeletonBoneCount(byte[] hkxBytes) throws IOException {
        Packfile pf = parse(hkxBytes);
        int maxBones = 0;
        for (HkObject obj : pf.objects) {
            if ("hkaSkeleton".equals(obj.className) && obj.rawBytes.length >= 56) {
                int cnt = ByteBuffer.wrap(obj.rawBytes).order(ByteOrder.LITTLE_ENDIAN).getInt(48);
                if (cnt > maxBones && cnt < 4096) maxBones = cnt;
            }
        }
        return maxBones;
    }

    public static MotionData extractClipMotionData(byte[] hkxBytes) throws IOException {
        Packfile pf = parse(hkxBytes);
        MotionData md = new MotionData();
        for (HkObject obj : pf.objects) {
            if (("hkaSplineCompressedAnimation".equals(obj.className)
                    || "hkaInterleavedUncompressedAnimation".equals(obj.className)
                    || "hkaWaveletCompressedAnimation".equals(obj.className)
                    || "hkaDeltaCompressedAnimation".equals(obj.className))
                    && obj.rawBytes.length >= 24) {
                float d = ByteBuffer.wrap(obj.rawBytes).order(ByteOrder.LITTLE_ENDIAN).getFloat(20);
                if (Float.isFinite(d) && d > 0f && md.duration <= 0f) md.duration = d;
            } else if ("hkaDefaultAnimatedReferenceFrame".equals(obj.className) && obj.rawBytes.length >= 72) {
                ByteBuffer bb = ByteBuffer.wrap(obj.rawBytes).order(ByteOrder.LITTLE_ENDIAN);
                float refDur = bb.getFloat(48);
                if (Float.isFinite(refDur) && refDur > 0f) md.duration = refDur;
                int nSamples = bb.getInt(64);
                Integer arrOff = getLocalDst(obj, 56);
                if (nSamples > 0 && nSamples <= 100000 && arrOff != null
                        && arrOff + nSamples * 16 <= obj.rawBytes.length) {
                    md.transT = new float[nSamples];
                    md.transX = new float[nSamples];
                    md.transY = new float[nSamples];
                    md.transZ = new float[nSamples];
                    md.rotT = new float[nSamples];
                    md.rotX = new float[nSamples];
                    md.rotY = new float[nSamples];
                    md.rotZ = new float[nSamples];
                    md.rotW = new float[nSamples];
                    float denom = Math.max(1, nSamples - 1);
                    float effDur = md.duration > 0f ? md.duration : (denom / 30.0f);
                    for (int i = 0; i < nSamples; i++) {
                        int off = arrOff + i * 16;
                        float x = bb.getFloat(off);
                        float y = bb.getFloat(off + 4);
                        float z = bb.getFloat(off + 8);
                        float yaw = bb.getFloat(off + 12);
                        float t = (i * effDur) / denom;
                        md.transT[i] = t;
                        md.transX[i] = cleanFloat(x);
                        md.transY[i] = cleanFloat(y);
                        md.transZ[i] = cleanFloat(z);
                        double half = yaw * 0.5;
                        md.rotT[i] = t;
                        md.rotX[i] = 0f;
                        md.rotY[i] = 0f;
                        md.rotZ[i] = cleanFloat((float) Math.sin(half));
                        md.rotW[i] = cleanFloat((float) Math.cos(half));
                    }
                }
            }
        }
        return md;
    }

    /* ==================== SSE BSA v105 + Standard LZ4-Frame Extractor ==================== */

    public static Map<String, byte[]> extractFromBsa(File bsaFile, Set<String> wantRelPathsLower) throws IOException {
        Map<String, byte[]> result = new LinkedHashMap<>();
        if (bsaFile == null || !bsaFile.isFile() || wantRelPathsLower == null || wantRelPathsLower.isEmpty()) {
            return result;
        }
        try (RandomAccessFile raf = new RandomAccessFile(bsaFile, "r")) {
            byte[] hdr = new byte[36];
            raf.readFully(hdr);
            ByteBuffer bb = ByteBuffer.wrap(hdr).order(ByteOrder.LITTLE_ENDIAN);
            if (hdr[0] != 'B' || hdr[1] != 'S' || hdr[2] != 'A' || hdr[3] != 0) {
                throw new IOException("Keine gueltige BSA-Datei: " + bsaFile.getName());
            }
            int version = bb.getInt(4);
            int offset = bb.getInt(8);
            int archFlags = bb.getInt(12);
            int folderCount = bb.getInt(16);
            int fileCount = bb.getInt(20);
            int totalFileNameLen = bb.getInt(28);
            if (version != 105) {
                throw new IOException("Nicht unterstuetzte BSA-Version " + version + " (erwartet SSE 105)");
            }

            raf.seek(offset);
            byte[] fRecBytes = new byte[folderCount * 24];
            raf.readFully(fRecBytes);
            ByteBuffer fbb = ByteBuffer.wrap(fRecBytes).order(ByteOrder.LITTLE_ENDIAN);
            int[] fCounts = new int[folderCount];
            for (int i = 0; i < folderCount; i++) {
                fCounts[i] = fbb.getInt(i * 24 + 8);
            }

            String[] folderNames = new String[folderCount];
            long[][] fileSizes = new long[folderCount][];
            long[][] fileOffsets = new long[folderCount][];
            for (int i = 0; i < folderCount; i++) {
                int nlen = raf.readUnsignedByte();
                byte[] nb = new byte[nlen];
                raf.readFully(nb);
                int sl = nb.length > 0 && nb[nb.length - 1] == 0 ? nb.length - 1 : nb.length;
                folderNames[i] = new String(nb, 0, sl, StandardCharsets.ISO_8859_1);
                int cnt = fCounts[i];
                byte[] recs = new byte[cnt * 16];
                raf.readFully(recs);
                ByteBuffer rbb = ByteBuffer.wrap(recs).order(ByteOrder.LITTLE_ENDIAN);
                fileSizes[i] = new long[cnt];
                fileOffsets[i] = new long[cnt];
                for (int j = 0; j < cnt; j++) {
                    fileSizes[i][j] = rbb.getInt(j * 16 + 8) & 0xFFFFFFFFL;
                    fileOffsets[i][j] = rbb.getInt(j * 16 + 12) & 0xFFFFFFFFL;
                }
            }

            byte[] namesBlob = new byte[totalFileNameLen];
            raf.readFully(namesBlob);
            int namePos = 0;
            boolean archCompressed = (archFlags & 0x004) != 0;
            boolean embedNames = (archFlags & 0x100) != 0;

            for (int i = 0; i < folderCount; i++) {
                String fnNorm = folderNames[i].replace('\\', '/').toLowerCase(Locale.ROOT);
                for (int j = 0; j < fCounts[i]; j++) {
                    int end = namePos;
                    while (end < namesBlob.length && namesBlob[end] != 0) end++;
                    String fileName = new String(namesBlob, namePos, end - namePos, StandardCharsets.ISO_8859_1);
                    namePos = Math.min(namesBlob.length, end + 1);
                    String relLow = (fnNorm.isEmpty() ? fileName : (fnNorm + "/" + fileName)).toLowerCase(Locale.ROOT);
                    if (!wantRelPathsLower.contains(relLow)) continue;

                    long rawSizeFlag = fileSizes[i][j];
                    int rsz = (int) (rawSizeFlag & 0x3FFFFFFFL);
                    boolean compressed = archCompressed ^ ((rawSizeFlag & 0x40000000L) != 0);
                    raf.seek(fileOffsets[i][j]);
                    if (embedNames) {
                        int ebLen = raf.readUnsignedByte();
                        raf.skipBytes(ebLen);
                        rsz -= (1 + ebLen);
                    }
                    if (rsz < 0 || rsz > 64 * 1024 * 1024) continue;
                    byte[] payload = new byte[rsz];
                    raf.readFully(payload);
                    if (!compressed) {
                        result.put(relLow, payload);
                    } else {
                        if (payload.length < 8) throw new IOException("BSA LZ4 Eintrag zu klein: " + relLow);
                        int uncompSize = ByteBuffer.wrap(payload).order(ByteOrder.LITTLE_ENDIAN).getInt(0);
                        result.put(relLow, decompressLz4Frame(payload, 4, payload.length - 4, uncompSize));
                    }
                    if (result.size() == wantRelPathsLower.size()) return result;
                }
            }
        }
        return result;
    }

    private static byte[] decompressLz4Frame(byte[] src, int off, int len, int expectedSize) throws IOException {
        if (len < 7) throw new IOException("LZ4 Frame zu klein");
        ByteBuffer bb = ByteBuffer.wrap(src).order(ByteOrder.LITTLE_ENDIAN);
        int magic = bb.getInt(off);
        if (magic != 0x184D2204) {
            throw new IOException(String.format(Locale.US, "Erwartet LZ4 Frame 0x184D2204, erhalten 0x%08x", magic));
        }
        int flg = src[off + 4] & 0xFF;
        boolean blockIndep = (flg & 0x20) != 0;
        boolean blockCksum = (flg & 0x10) != 0;
        boolean hasContentSize = (flg & 0x08) != 0;
        boolean hasDictId = (flg & 0x01) != 0;
        int pos = off + 6; // magic(4) + FLG(1) + BD(1)
        if (hasContentSize) pos += 8;
        if (hasDictId) pos += 4;
        pos += 1; // Header checksum byte

        byte[] out = new byte[Math.max(0, expectedSize)];
        int outPos = 0;
        int end = off + len;
        while (pos + 4 <= end) {
            int blkSizeRaw = bb.getInt(pos);
            pos += 4;
            if (blkSizeRaw == 0) break; // EndMark
            boolean uncomp = (blkSizeRaw & 0x80000000) != 0;
            int blkLen = blkSizeRaw & 0x7FFFFFFF;
            if (pos + blkLen > end) throw new IOException("LZ4 Block abgeschnitten");
            if (uncomp) {
                if (outPos + blkLen > out.length) out = Arrays.copyOf(out, outPos + blkLen);
                System.arraycopy(src, pos, out, outPos, blkLen);
                outPos += blkLen;
            } else {
                outPos = decompressLz4Block(src, pos, blkLen, out, outPos);
                if (!blockIndep && outPos > out.length) throw new IOException("LZ4 Overflow");
            }
            pos += blkLen;
            if (blockCksum) pos += 4;
        }
        return outPos == out.length ? out : Arrays.copyOf(out, outPos);
    }

    private static int decompressLz4Block(byte[] src, int srcOff, int srcLen, byte[] dst, int dstOff)
            throws IOException {
        int s = srcOff;
        int sEnd = srcOff + srcLen;
        int d = dstOff;
        while (s < sEnd) {
            int token = src[s++] & 0xFF;
            int litLen = (token >>> 4) & 0xF;
            if (litLen == 15) {
                int add;
                do {
                    if (s >= sEnd) throw new IOException("LZ4 literal length EOF");
                    add = src[s++] & 0xFF;
                    litLen += add;
                } while (add == 255);
            }
            if (s + litLen > sEnd || d + litLen > dst.length) {
                throw new IOException("LZ4 literal overflow");
            }
            System.arraycopy(src, s, dst, d, litLen);
            s += litLen;
            d += litLen;
            if (s >= sEnd) break;

            if (s + 2 > sEnd) throw new IOException("LZ4 match offset EOF");
            int matchOff = (src[s] & 0xFF) | ((src[s + 1] & 0xFF) << 8);
            s += 2;
            if (matchOff <= 0 || d - matchOff < 0) {
                throw new IOException("LZ4 ungueltiger matchOff=" + matchOff + " d=" + d);
            }
            int matchLen = (token & 0xF) + 4;
            if ((token & 0xF) == 15) {
                int add;
                do {
                    if (s >= sEnd) throw new IOException("LZ4 match length EOF");
                    add = src[s++] & 0xFF;
                    matchLen += add;
                } while (add == 255);
            }
            if (d + matchLen > dst.length) throw new IOException("LZ4 match overflow");
            int mPos = d - matchOff;
            for (int i = 0; i < matchLen; i++) {
                dst[d++] = dst[mPos++];
            }
        }
        return d;
    }

    /* ==================== Internal Binary Helpers ==================== */

    private static int resizeStructArrayPreserveZeros(
            HkObject obj, int fieldOff, int oldCnt, int newCnt, int elemSize) {
        Integer oldArr = getLocalDst(obj, fieldOff);
        removeLocalFixup(obj, fieldOff);
        int newArr = align16(obj.rawBytes.length);
        byte[] merged = Arrays.copyOf(obj.rawBytes, newArr + align16(newCnt * elemSize));
        if (oldArr != null && oldCnt > 0) {
            System.arraycopy(obj.rawBytes, oldArr, merged, newArr, oldCnt * elemSize);
        }
        ByteBuffer mbb = ByteBuffer.wrap(merged).order(ByteOrder.LITTLE_ENDIAN);
        mbb.putLong(fieldOff, 0L);
        mbb.putInt(fieldOff + 8, newCnt);
        mbb.putInt(fieldOff + 12, HK_DONT_DEALLOCATE | newCnt);
        obj.rawBytes = merged;
        obj.localFixups.add(new LocalFixup(fieldOff, newArr));
        return newArr;
    }

    private static int findSectionHeadersOffset(byte[] bytes) throws IOException {
        for (int i = 48; i <= 128 && i + 3 * 48 <= bytes.length; i += 16) {
            if (bytes[i] == '_' && bytes[i + 1] == '_' && bytes[i + 2] == 'c' && bytes[i + 3] == 'l') {
                return i;
            }
        }
        throw new IOException("HKX __classnames__ Section-Header nicht gefunden");
    }

    private static void writeSectionHeader(
            byte[] out, ByteBuffer bb, int pos, String name,
            int absStart, int loc, int glob, int virt, int exp, int imp, int endOff) {
        Arrays.fill(out, pos, pos + 20, (byte) 0);
        byte[] nb = name.getBytes(StandardCharsets.US_ASCII);
        System.arraycopy(nb, 0, out, pos, Math.min(nb.length, 19));
        out[pos + 19] = (byte) 0xFF;
        bb.putInt(pos + 20, absStart);
        bb.putInt(pos + 24, loc);
        bb.putInt(pos + 28, glob);
        bb.putInt(pos + 32, virt);
        bb.putInt(pos + 36, exp);
        bb.putInt(pos + 40, imp);
        bb.putInt(pos + 44, endOff);
    }

    public static Integer getLocalDst(HkObject obj, int srcRel) {
        for (LocalFixup lf : obj.localFixups) {
            if (lf.srcRel == srcRel) return lf.dstRel;
        }
        return null;
    }

    public static Integer getGlobalDst(HkObject obj, int srcRel) {
        for (GlobalFixup gf : obj.globalFixups) {
            if (gf.srcRel == srcRel) return gf.targetObjId;
        }
        return null;
    }

    private static void removeLocalFixup(HkObject obj, int srcRel) {
        for (int i = obj.localFixups.size() - 1; i >= 0; i--) {
            if (obj.localFixups.get(i).srcRel == srcRel) obj.localFixups.remove(i);
        }
    }

    private static void removeLocalFixupsInRange(HkObject obj, int fromInclusive, int toExclusive) {
        for (int i = obj.localFixups.size() - 1; i >= 0; i--) {
            int s = obj.localFixups.get(i).srcRel;
            if (s >= fromInclusive && s < toExclusive) obj.localFixups.remove(i);
        }
    }

    private static void removeGlobalFixupsInRange(HkObject obj, int fromInclusive, int toExclusive) {
        for (int i = obj.globalFixups.size() - 1; i >= 0; i--) {
            int s = obj.globalFixups.get(i).srcRel;
            if (s >= fromInclusive && s < toExclusive) obj.globalFixups.remove(i);
        }
    }

    private static void writeIntLE(ByteArrayOutputStream bos, int v) {
        bos.write(v & 0xFF);
        bos.write((v >>> 8) & 0xFF);
        bos.write((v >>> 16) & 0xFF);
        bos.write((v >>> 24) & 0xFF);
    }

    private static void alignStream(ByteArrayOutputStream bos, int align, byte fill) {
        int rem = bos.size() % align;
        if (rem != 0) {
            for (int i = align - rem; i > 0; i--) bos.write(fill & 0xFF);
        }
    }

    private static void padFill(ByteArrayOutputStream bos, int align, byte fill) {
        writeIntLE(bos, -1);
        alignStream(bos, align, fill);
    }

    private static int align16(int v) {
        return (v + 15) & ~15;
    }

    private static float cleanFloat(float v) {
        if (!Float.isFinite(v) || Math.abs(v) < 1e-6f) return 0f;
        return v;
    }
}

package com.plum.se64;

import java.io.ByteArrayOutputStream;
import java.io.EOFException;
import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;

/**
 * Pure-Java MS-CAB (v1.3) reader and MS-LZX (window 15..21) / uncompressed decompressor.
 * Zero {@code android.*} dependencies so it can be verified directly on HOST JDK against
 * real DirectX cabinet files ({@code Aug2009_d3dx9_42_x64.cab}, {@code Feb2010_X3DAudio_x64.cab}).
 */
public final class Se64CabExtractor {
    private static final int FLAG_PREV_CABINET = 0x0001;
    private static final int FLAG_NEXT_CABINET = 0x0002;
    private static final int FLAG_RESERVE_PRESENT = 0x0004;

    private static final int COMPRESS_NONE = 0;
    private static final int COMPRESS_LZX = 3;

    private static final int LZX_MIN_MATCH = 2;
    private static final int LZX_NUM_CHARS = 256;
    private static final int LZX_PRETREE_NUM_ELEMENTS = 20;
    private static final int LZX_ALIGNED_NUM_ELEMENTS = 8;
    private static final int LZX_NUM_PRIMARY_LENGTHS = 7;
    private static final int LZX_NUM_SECONDARY_LENGTHS = 249;
    private static final int LZX_FRAME_SIZE = 32768;

    private static final int[] EXTRA_BITS = new int[51];
    private static final int[] POSITION_BASE = new int[51];

    static {
        int base = 0;
        for (int i = 0; i < EXTRA_BITS.length; i++) {
            int eb = (i < 4) ? 0 : (i >= 36 ? 17 : ((i - 2) >> 1));
            EXTRA_BITS[i] = eb;
            POSITION_BASE[i] = base;
            base += (1 << eb);
        }
    }

    private Se64CabExtractor() {}

    public static final class CabEntry {
        public final String name;
        public final long size;
        public final long folderOffset;
        public final int folderIndex;

        CabEntry(String name, long size, long folderOffset, int folderIndex) {
            this.name = name;
            this.size = size;
            this.folderOffset = folderOffset;
            this.folderIndex = folderIndex;
        }
    }

    private static final class CabFolder {
        final long coffCabStart;
        final int cCFData;
        final int typeCompress;

        CabFolder(long coffCabStart, int cCFData, int typeCompress) {
            this.coffCabStart = coffCabStart;
            this.cCFData = cCFData;
            this.typeCompress = typeCompress;
        }
    }

    private static final class CabArchive {
        final byte[] raw;
        final int cbCFData;
        final List<CabFolder> folders = new ArrayList<>();
        final List<CabEntry> entries = new ArrayList<>();

        CabArchive(byte[] raw) throws IOException {
            this.raw = raw;
            if (raw == null || raw.length < 36
                    || raw[0] != 'M' || raw[1] != 'S' || raw[2] != 'C' || raw[3] != 'F') {
                throw new IOException("Invalid MS-CAB header signature");
            }
            long coffFiles = u32(raw, 16);
            int cFolders = u16(raw, 26);
            int cFiles = u16(raw, 28);
            int flags = u16(raw, 30);

            int pos = 36;
            int cbCFFolder = 0;
            int cfDataRes = 0;
            if ((flags & FLAG_RESERVE_PRESENT) != 0) {
                int cbCFHeader = u16(raw, pos);
                cbCFFolder = raw[pos + 2] & 0xFF;
                cfDataRes = raw[pos + 3] & 0xFF;
                pos += 4 + cbCFHeader;
            }
            this.cbCFData = cfDataRes;

            if ((flags & FLAG_PREV_CABINET) != 0) {
                pos = skipCString(raw, pos);
                pos = skipCString(raw, pos);
            }
            if ((flags & FLAG_NEXT_CABINET) != 0) {
                pos = skipCString(raw, pos);
                pos = skipCString(raw, pos);
            }

            for (int i = 0; i < cFolders; i++) {
                long coffCabStart = u32(raw, pos);
                int cCFData = u16(raw, pos + 4);
                int typeCompress = u16(raw, pos + 6);
                pos += 8 + cbCFFolder;
                folders.add(new CabFolder(coffCabStart, cCFData, typeCompress));
            }

            int fpos = (int) coffFiles;
            for (int i = 0; i < cFiles; i++) {
                long cbFile = u32(raw, fpos);
                long uoff = u32(raw, fpos + 4);
                int iFolder = u16(raw, fpos + 8);
                fpos += 16;
                int nul = findNul(raw, fpos);
                String name = new String(raw, fpos, nul - fpos, StandardCharsets.US_ASCII);
                fpos = nul + 1;
                entries.add(new CabEntry(name, cbFile, uoff, iFolder));
            }
        }
    }

    public static byte[] extractEntry(File cabFile, String entryNameIgnoreCase) throws IOException {
        if (cabFile == null || !cabFile.isFile()) {
            throw new IOException("Missing CAB file: " + cabFile);
        }
        long len = cabFile.length();
        if (len <= 0 || len > 32L * 1024L * 1024L) {
            throw new IOException("Unsupported CAB size: " + len);
        }
        byte[] all = new byte[(int) len];
        try (InputStream in = new FileInputStream(cabFile)) {
            int off = 0;
            while (off < all.length) {
                int n = in.read(all, off, all.length - off);
                if (n < 0) break;
                off += n;
            }
            if (off != all.length) throw new EOFException("Short read reading CAB: " + cabFile);
        }
        return extractEntry(all, entryNameIgnoreCase);
    }

    public static byte[] extractEntry(byte[] cabBytes, String entryNameIgnoreCase) throws IOException {
        if (entryNameIgnoreCase == null || entryNameIgnoreCase.isEmpty()) {
            throw new IllegalArgumentException("Empty entry name");
        }
        CabArchive arc = new CabArchive(cabBytes);
        CabEntry target = null;
        for (CabEntry e : arc.entries) {
            String base = e.name;
            int slash = Math.max(base.lastIndexOf('/'), base.lastIndexOf('\\'));
            if (slash >= 0) base = base.substring(slash + 1);
            if (base.equalsIgnoreCase(entryNameIgnoreCase) || e.name.equalsIgnoreCase(entryNameIgnoreCase)) {
                target = e;
                break;
            }
        }
        if (target == null) {
            throw new IOException("CAB entry not found: " + entryNameIgnoreCase);
        }
        if (target.folderIndex < 0 || target.folderIndex >= arc.folders.size()) {
            throw new IOException("Unsupported split/invalid CAB folder index: " + target.folderIndex);
        }
        CabFolder folder = arc.folders.get(target.folderIndex);
        long neededEndLong = target.folderOffset + target.size;
        if (neededEndLong < 0 || neededEndLong > Integer.MAX_VALUE) {
            throw new IOException("Entry span too large: " + neededEndLong);
        }
        int neededEnd = (int) neededEndLong;

        byte[] folderData = decompressFolder(arc, folder, neededEnd);
        if (folderData.length < neededEnd) {
            throw new IOException("Decompressed CAB folder shorter than expected: "
                    + folderData.length + " < " + neededEnd);
        }
        return Arrays.copyOfRange(folderData, (int) target.folderOffset, neededEnd);
    }

    private static byte[] decompressFolder(CabArchive arc, CabFolder folder, int neededBytes) throws IOException {
        int method = folder.typeCompress & 0x000F;
        List<byte[]> compressedChunks = new ArrayList<>(folder.cCFData);
        List<Integer> uncompSizes = new ArrayList<>(folder.cCFData);

        int pos = (int) folder.coffCabStart;
        long totalUncomp = 0;
        for (int i = 0; i < folder.cCFData; i++) {
            if (pos + 8 + arc.cbCFData > arc.raw.length) {
                throw new EOFException("Truncated CFDATA block " + i);
            }
            int cbData = u16(arc.raw, pos + 4);
            int cbUncomp = u16(arc.raw, pos + 6);
            pos += 8 + arc.cbCFData;
            if (pos + cbData > arc.raw.length) {
                throw new EOFException("Truncated CFDATA payload " + i);
            }
            compressedChunks.add(Arrays.copyOfRange(arc.raw, pos, pos + cbData));
            uncompSizes.add(cbUncomp);
            pos += cbData;
            totalUncomp += cbUncomp;
        }

        if (method == COMPRESS_NONE) {
            ByteArrayOutputStream out = new ByteArrayOutputStream((int) Math.min(neededBytes, totalUncomp));
            for (byte[] ch : compressedChunks) {
                int take = Math.min(ch.length, neededBytes - out.size());
                if (take > 0) out.write(ch, 0, take);
                if (out.size() >= neededBytes) break;
            }
            return out.toByteArray();
        }

        if (method != COMPRESS_LZX) {
            throw new IOException("Unsupported CAB compression method: " + method);
        }

        int windowBits = (folder.typeCompress >>> 8) & 0x1F;
        if (windowBits < 15 || windowBits > 21) {
            throw new IOException("Unsupported LZX window bits: " + windowBits);
        }
        return new LzxDecoder(windowBits, compressedChunks, uncompSizes).decodeUntil(neededBytes);
    }

    /* ==================== MS-LZX Decoder ==================== */

    private static final class HuffTable {
        final int maxSym;
        final int[] lengths;
        int[] lookup; // decoded symbol | (len << 16), size 1 << TABLE_BITS
        static final int TABLE_BITS = 12;

        HuffTable(int maxSym) {
            this.maxSym = maxSym;
            this.lengths = new int[maxSym];
        }

        void build() throws IOException {
            int tableSize = 1 << TABLE_BITS;
            if (lookup == null) lookup = new int[tableSize];
            Arrays.fill(lookup, -1);

            int pos = 0;
            for (int bitNum = 1; bitNum <= TABLE_BITS; bitNum++) {
                int bitMask = 1 << (TABLE_BITS - bitNum);
                for (int sym = 0; sym < maxSym; sym++) {
                    if (lengths[sym] == bitNum) {
                        int end = pos + bitMask;
                        if (end > tableSize) {
                            throw new IOException("Invalid LZX Huffman table (oversubscribed <=12)");
                        }
                        int val = (bitNum << 16) | sym;
                        Arrays.fill(lookup, pos, end, val);
                        pos = end;
                    }
                }
            }

            if (pos != tableSize) {
                pos <<= (16 - TABLE_BITS);
                for (int bitNum = TABLE_BITS + 1; bitNum <= 16; bitNum++) {
                    int bitMask = 1 << (16 - bitNum);
                    for (int sym = 0; sym < maxSym; sym++) {
                        if (lengths[sym] == bitNum) {
                            int idx = pos >>> (16 - TABLE_BITS);
                            if (lookup[idx] == -1) {
                                /* Point to long-code path; handled in decodeSlow */
                                lookup[idx] = 0;
                            }
                            pos += bitMask;
                        }
                    }
                }
            }
        }

        int decode(LzxDecoder d) throws IOException {
            d.ensureBits(16);
            int code16 = d.peekBits(16);
            int entry = lookup[code16 >>> (16 - TABLE_BITS)];
            if (entry > 0) {
                int len = entry >>> 16;
                d.skipBits(len);
                return entry & 0xFFFF;
            }
            /* Fallback canonical match for lengths 13..16 */
            int pos = 0;
            for (int bitNum = 1; bitNum <= 16; bitNum++) {
                int shifted = code16 >>> (16 - bitNum);
                pos <<= 1;
                for (int sym = 0; sym < maxSym; sym++) {
                    if (lengths[sym] == bitNum) {
                        if (pos == shifted) {
                            d.skipBits(bitNum);
                            return sym;
                        }
                        pos++;
                    }
                }
            }
            throw new IOException("Corrupt LZX Huffman symbol in stream");
        }
    }

    private static final class LzxDecoder {
        final int windowSize;
        final int windowMask;
        final int numPosSlots;
        final int mainElements;
        final byte[] window;

        final List<byte[]> chunks;
        final List<Integer> chunkUncompSizes;

        final HuffTable mainTable;
        final HuffTable lenTable = new HuffTable(LZX_NUM_SECONDARY_LENGTHS);
        final HuffTable preTable = new HuffTable(LZX_PRETREE_NUM_ELEMENTS);
        final HuffTable alignedTable = new HuffTable(LZX_ALIGNED_NUM_ELEMENTS);

        long bitBuf = 0L;
        int bitsLeft = 0;

        int chunkIdx = 0;
        byte[] curChunk = new byte[0];
        int curChunkPos = 0;

        int windowPos = 0;
        int r0 = 1, r1 = 1, r2 = 1;
        boolean headerRead = false;
        boolean intelStarted = false;
        int intelFilesize = 0;
        long intelCurPos = 0;
        int blockType = 0;
        int blockRemaining = 0;
        boolean uncompOddPending = false;

        LzxDecoder(int windowBits, List<byte[]> chunks, List<Integer> chunkUncompSizes) {
            this.windowSize = 1 << windowBits;
            this.windowMask = windowSize - 1;
            if (windowBits == 21) this.numPosSlots = 50;
            else if (windowBits == 20) this.numPosSlots = 42;
            else this.numPosSlots = windowBits * 2;
            this.mainElements = LZX_NUM_CHARS + (numPosSlots << 3);
            this.mainTable = new HuffTable(mainElements);
            this.window = new byte[windowSize];
            this.chunks = chunks;
            this.chunkUncompSizes = chunkUncompSizes;
        }

        private int nextByte() {
            while (curChunkPos >= curChunk.length) {
                if (chunkIdx >= chunks.size()) {
                    return 0;
                }
                curChunk = chunks.get(chunkIdx++);
                curChunkPos = 0;
            }
            return curChunk[curChunkPos++] & 0xFF;
        }

        void ensureBits(int n) {
            while (bitsLeft < n) {
                int b0 = nextByte();
                int b1 = nextByte();
                long word = ((b1 << 8) | b0) & 0xFFFFL;
                bitBuf |= (word << (48 - bitsLeft));
                bitsLeft += 16;
            }
        }

        int peekBits(int n) {
            ensureBits(n);
            return (int) (bitBuf >>> (64 - n));
        }

        void skipBits(int n) {
            bitBuf <<= n;
            bitsLeft -= n;
        }

        int readBits(int n) {
            if (n == 0) return 0;
            ensureBits(n);
            int val = (int) (bitBuf >>> (64 - n));
            bitBuf <<= n;
            bitsLeft -= n;
            return val;
        }

        private int readUnalignedRawByte() throws IOException {
            if (curChunkPos >= curChunk.length) {
                while (curChunkPos >= curChunk.length) {
                    if (chunkIdx >= chunks.size()) throw new EOFException("EOF inside uncompressed LZX block");
                    curChunk = chunks.get(chunkIdx++);
                    curChunkPos = 0;
                }
            }
            return curChunk[curChunkPos++] & 0xFF;
        }

        private int readLe32Raw() throws IOException {
            int b0 = readUnalignedRawByte();
            int b1 = readUnalignedRawByte();
            int b2 = readUnalignedRawByte();
            int b3 = readUnalignedRawByte();
            return b0 | (b1 << 8) | (b2 << 16) | (b3 << 24);
        }

        private void alignForUncompressed() throws IOException {
            /* Match libmspack: ENSURE_BITS(16); if bitsleft > 16 rewind unread 16-bit word; bitsleft = 0 */
            int fullWords = bitsLeft >>> 4;
            int rem = bitsLeft & 15;
            if (fullWords > 0) {
                if (curChunkPos >= fullWords * 2) {
                    curChunkPos -= fullWords * 2;
                } else {
                    throw new IOException("Cannot rewind cross-chunk word buffer in uncompressed LZX");
                }
            }
            bitsLeft = rem;
            if (rem == 0) {
                /* Pad 16 zero bits when header already ended at a 16-bit boundary */
                readUnalignedRawByte();
                readUnalignedRawByte();
            }
            bitBuf = 0L;
            bitsLeft = 0;
        }

        private void readLengths(int[] target, int first, int last) throws IOException {
            for (int i = 0; i < LZX_PRETREE_NUM_ELEMENTS; i++) {
                preTable.lengths[i] = readBits(4);
            }
            preTable.build();

            int i = first;
            while (i < last) {
                int z = preTable.decode(this);
                if (z == 17) {
                    int y = readBits(4) + 4;
                    while (y-- > 0 && i < last) target[i++] = 0;
                } else if (z == 18) {
                    int y = readBits(5) + 20;
                    while (y-- > 0 && i < last) target[i++] = 0;
                } else if (z == 19) {
                    int y = readBits(1) + 4;
                    int next = preTable.decode(this);
                    int sym = (target[i] - next + 17) % 17;
                    while (y-- > 0 && i < last) target[i++] = sym;
                } else {
                    target[i] = (target[i] - z + 17) % 17;
                    i++;
                }
            }
        }

        private void startNextBlock() throws IOException {
            if (uncompOddPending) {
                uncompOddPending = false;
                readUnalignedRawByte();
            }
            blockType = readBits(3);
            int hi = readBits(16);
            int lo = readBits(8);
            blockRemaining = (hi << 8) | lo;

            if (blockType == 1) {
                readLengths(mainTable.lengths, 0, 256);
                readLengths(mainTable.lengths, 256, mainElements);
                mainTable.build();
                if (mainTable.lengths[0xE8] != 0) intelStarted = true;
                readLengths(lenTable.lengths, 0, LZX_NUM_SECONDARY_LENGTHS);
                lenTable.build();
            } else if (blockType == 2) {
                for (int i = 0; i < LZX_ALIGNED_NUM_ELEMENTS; i++) {
                    alignedTable.lengths[i] = readBits(3);
                }
                alignedTable.build();
                readLengths(mainTable.lengths, 0, 256);
                readLengths(mainTable.lengths, 256, mainElements);
                mainTable.build();
                if (mainTable.lengths[0xE8] != 0) intelStarted = true;
                readLengths(lenTable.lengths, 0, LZX_NUM_SECONDARY_LENGTHS);
                lenTable.build();
            } else if (blockType == 3) {
                intelStarted = true;
                uncompOddPending = (blockRemaining & 1) != 0;
                alignForUncompressed();
                r0 = readLe32Raw();
                r1 = readLe32Raw();
                r2 = readLe32Raw();
            } else {
                throw new IOException("Invalid LZX block type: " + blockType);
            }
        }

        byte[] decodeUntil(int neededBytes) throws IOException {
            ByteArrayOutputStream out = new ByteArrayOutputStream(neededBytes);

            for (int frameIdx = 0; frameIdx < chunkUncompSizes.size() && out.size() < neededBytes; frameIdx++) {
                int frameLen = chunkUncompSizes.get(frameIdx);
                if (!headerRead) {
                    headerRead = true;
                    int hasIntel = readBits(1);
                    if (hasIntel != 0) {
                        int hi = readBits(16);
                        int lo = readBits(16);
                        intelFilesize = (hi << 16) | lo;
                    }
                }

                byte[] frameBuf = new byte[frameLen];
                int framePos = 0;

                while (framePos < frameLen) {
                    if (blockRemaining == 0) {
                        startNextBlock();
                    }
                    int todo = Math.min(blockRemaining, frameLen - framePos);

                    if (blockType == 3) {
                        for (int k = 0; k < todo; k++) {
                            byte b = (byte) readUnalignedRawByte();
                            window[windowPos] = b;
                            frameBuf[framePos++] = b;
                            windowPos = (windowPos + 1) & windowMask;
                        }
                        blockRemaining -= todo;
                        if (blockRemaining == 0) {
                            /* If block had odd length, skip single padding byte before bit reads resume */
                            /* Tracked cleanly: parity of total block bytes; read 1 pad byte if uncompressed was odd! */
                        }
                        continue;
                    }

                    /* Verbatim (1) or Aligned (2) */
                    while (todo > 0) {
                        int mainSym = mainTable.decode(this);
                        if (mainSym < LZX_NUM_CHARS) {
                            byte b = (byte) mainSym;
                            window[windowPos] = b;
                            frameBuf[framePos++] = b;
                            windowPos = (windowPos + 1) & windowMask;
                            blockRemaining--;
                            todo--;
                            continue;
                        }

                        mainSym -= LZX_NUM_CHARS;
                        int matchLen = (mainSym & LZX_NUM_PRIMARY_LENGTHS);
                        if (matchLen == LZX_NUM_PRIMARY_LENGTHS) {
                            int extraLen = lenTable.decode(this);
                            matchLen += extraLen;
                        }
                        matchLen += LZX_MIN_MATCH;

                        int matchOffset = mainSym >>> 3;
                        if (matchOffset > 2) {
                            int extraBits = EXTRA_BITS[matchOffset];
                            matchOffset = POSITION_BASE[matchOffset] - 2;
                            if (blockType == 2 && extraBits >= 3) {
                                int verbatimBits = readBits(extraBits - 3) << 3;
                                int alignedBits = alignedTable.decode(this);
                                matchOffset += verbatimBits + alignedBits;
                            } else if (extraBits > 0) {
                                matchOffset += readBits(extraBits);
                            }
                            r2 = r1;
                            r1 = r0;
                            r0 = matchOffset;
                        } else if (matchOffset == 0) {
                            matchOffset = r0;
                        } else if (matchOffset == 1) {
                            matchOffset = r1;
                            r1 = r0;
                            r0 = matchOffset;
                        } else {
                            matchOffset = r2;
                            r2 = r0;
                            r0 = matchOffset;
                        }

                        int runSrc = (windowPos - matchOffset) & windowMask;
                        for (int m = 0; m < matchLen; m++) {
                            byte b = window[(runSrc + m) & windowMask];
                            window[(windowPos + m) & windowMask] = b;
                            if (framePos + m < frameLen) {
                                frameBuf[framePos + m] = b;
                            }
                        }
                        windowPos = (windowPos + matchLen) & windowMask;
                        framePos += matchLen;
                        blockRemaining -= matchLen;
                        todo -= matchLen;
                    }
                }

                /* At 32768-byte frame boundary, align compressed bitstream to next 16-bit word */
                if (frameLen == LZX_FRAME_SIZE && bitsLeft > 0) {
                    int rem = bitsLeft & 15;
                    if (rem > 0) skipBits(rem);
                }

                /* Reverse Intel E8 call translation for this frame */
                if (intelStarted && intelFilesize > 0 && frameLen > 10 && intelCurPos < 0xC0000000L) {
                    int limit = frameLen - 10;
                    int curpos = (int) intelCurPos;
                    for (int p = 0; p < limit; ) {
                        if ((frameBuf[p] & 0xFF) != 0xE8) {
                            p++;
                            curpos++;
                        } else {
                            int absOff = (frameBuf[p + 1] & 0xFF)
                                    | ((frameBuf[p + 2] & 0xFF) << 8)
                                    | ((frameBuf[p + 3] & 0xFF) << 16)
                                    | ((frameBuf[p + 4] & 0xFF) << 24);
                            if (absOff >= -curpos && absOff < intelFilesize) {
                                int relOff = (absOff >= 0) ? (absOff - curpos) : (absOff + intelFilesize);
                                frameBuf[p + 1] = (byte) (relOff & 0xFF);
                                frameBuf[p + 2] = (byte) ((relOff >>> 8) & 0xFF);
                                frameBuf[p + 3] = (byte) ((relOff >>> 16) & 0xFF);
                                frameBuf[p + 4] = (byte) ((relOff >>> 24) & 0xFF);
                            }
                            p += 5;
                            curpos += 5;
                        }
                    }
                }
                intelCurPos += frameLen;

                int take = Math.min(frameLen, neededBytes - out.size());
                if (take > 0) out.write(frameBuf, 0, take);
            }
            return out.toByteArray();
        }
    }

    private static int u16(byte[] b, int off) {
        return (b[off] & 0xFF) | ((b[off + 1] & 0xFF) << 8);
    }

    private static long u32(byte[] b, int off) {
        return ((b[off] & 0xFFL)
                | ((b[off + 1] & 0xFFL) << 8)
                | ((b[off + 2] & 0xFFL) << 16)
                | ((b[off + 3] & 0xFFL) << 24));
    }

    private static int findNul(byte[] b, int off) throws IOException {
        while (off < b.length) {
            if (b[off] == 0) return off;
            off++;
        }
        throw new EOFException("Unterminated C string in CAB");
    }

    private static int skipCString(byte[] b, int off) throws IOException {
        return findNul(b, off) + 1;
    }
}

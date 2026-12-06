package com.plum.se64;

import java.io.Closeable;
import java.io.File;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.nio.ByteOrder;
import java.nio.MappedByteBuffer;
import java.nio.channels.FileChannel;
import java.nio.charset.StandardCharsets;

/**
 * Pure-Java lock-free shared-memory bridge matching {@code coop/coop_hud_shm64.h} byte-for-byte.
 *
 * <p>Uses {@link FileChannel#map} with {@link ByteOrder#LITTLE_ENDIAN} and volatile memory fences
 * so Android UI and HOST JVM contract tests share the exact same ABI with ZERO extra JNI exports.
 */
public final class CoopShmBridge implements Closeable {
    public static final int SHM_MAGIC = 0x5345434F; /* 'SECO' */
    public static final int SHM_VERSION = 1;
    public static final int SHM_KIND_HUD = 1;
    public static final int SHM_KIND_CMD = 2;
    public static final int HUD_SHM_SIZE = 4096;
    public static final int CMD_SHM_SIZE = 4096;

    public static final String HUD_FILE_NAME = "coop-hud.shm";
    public static final String CMD_FILE_NAME = "coop-cmd.shm";

    public static final int CONN_DISABLED = 0;
    public static final int CONN_CONNECTING = 1;
    public static final int CONN_CONNECTED = 2;
    public static final int CONN_ERROR = 3;

    public static final int ROLE_NONE = 0;
    public static final int ROLE_CLIENT = 1;
    public static final int ROLE_AUTHORITY = 2;
    public static final int ROLE_WORLDHOST = 3;

    public static final int WIPE_NONE = 0;
    public static final int WIPE_RESPAWN_INN = 1;
    public static final int WIPE_RELOAD_CHECKPOINT = 2;

    public static final int CMD_NONE = 0;
    public static final int CMD_SEND_CHAT = 1;
    public static final int CMD_BG3_VOTE = 2;
    public static final int CMD_BG3_LISTEN_TOGGLE = 3;
    public static final int CMD_GIVE_UP = 4;
    public static final int CMD_LEAVE_COOP = 5;
    public static final int CMD_GIVE_ITEM = 6;
    public static final int CMD_FOLLOW_GROUP = 7;
    public static final int CMD_SAVE_CHECKPOINT = 8;
    public static final int CMD_REVIVE_ALLY = 9;
    public static final int CMD_TELEPORT_TO_PLAYER = 10;
    public static final int CMD_OPEN_NATIVE_MENU = 11;
    public static final int CMD_INTERACT_PARTNER = 12;

    public static final int MAX_MEMBERS = 4;
    public static final int WORLD_CAP = 64;
    public static final int ERROR_CAP = 128;
    public static final int NAME_CAP = 25;
    public static final int NPC_NAME_CAP = 65;
    public static final int SUBTITLE_CAP = 256;
    public static final int MAX_CHOICES = 12;
    public static final int CHOICE_CAP = 128;
    public static final int CHAT_RING = 8;
    public static final int CHAT_TEXT_CAP = 160;
    public static final int SLOT_NONE = 0xFF;
    public static final int NO_PICK = -1;
    public static final int HP_UNKNOWN = 0xFF;
    public static final int DIST_UNKNOWN = 0xFFFF;

    /* Bitflags for Member.statusFlags (matching SE64_COOP_MFLAG_*) */
    public static final int MFLAG_HAS_TELEMETRY = 0x01;
    public static final int MFLAG_SAME_CELL = 0x02;
    public static final int MFLAG_IN_INTERIOR = 0x04;
    public static final int MFLAG_IN_DIALOGUE = 0x08;
    public static final int MFLAG_WEAPON_DRAWN = 0x10;
    public static final int MFLAG_SNEAKING = 0x20;
    public static final int MFLAG_HAS_DISTANCE = 0x40;

    public static final int CMD_RING_CAP = 16;
    public static final int CMD_RING_MASK = CMD_RING_CAP - 1;
    public static final int CMD_ENTRY_SIZE = 176;
    public static final int CMD_TEXT_CAP = 160;

    /* Byte offsets inside Se64CoopHudShm (header = 32B, payload base = 32) */
    static final int HUD_OFF_MAGIC = 0;
    static final int HUD_OFF_VERSION = 4;
    static final int HUD_OFF_KIND = 8;
    static final int HUD_OFF_SIZE = 12;
    static final int HUD_OFF_SEQ = 16;
    static final int HUD_OFF_UPDATED_MS = 24;
    static final int HUD_OFF_PAYLOAD = 32;

    /* Byte offsets inside Se64CoopHudShm (absolute, payload base + field offset) */
    static final int OFF_CONN_STATE = HUD_OFF_PAYLOAD + 0;
    static final int OFF_LOCAL_PLAYER_ID = HUD_OFF_PAYLOAD + 4;
    static final int OFF_AUTHORITY_ID = HUD_OFF_PAYLOAD + 8;
    static final int OFF_RTT_MS = HUD_OFF_PAYLOAD + 12;
    static final int OFF_LOCAL_SLOT = HUD_OFF_PAYLOAD + 14;
    static final int OFF_ONLINE_COUNT = HUD_OFF_PAYLOAD + 15;
    static final int OFF_WORLD_NAME = HUD_OFF_PAYLOAD + 16;
    static final int OFF_ERROR_TEXT = HUD_OFF_PAYLOAD + 80;
    static final int OFF_MEMBERS = HUD_OFF_PAYLOAD + 208;
    static final int MEMBER_STRIDE = 40;
    static final int OFF_LEASH_ACTIVE = HUD_OFF_PAYLOAD + 368;
    static final int OFF_LEASH_FROZEN = HUD_OFF_PAYLOAD + 369;
    static final int OFF_LEASH_WARN_SEC = HUD_OFF_PAYLOAD + 370;
    static final int OFF_LOCAL_DOWNED = HUD_OFF_PAYLOAD + 372;
    static final int OFF_PARTY_WIPE_ACTION = HUD_OFF_PAYLOAD + 373;
    static final int OFF_BLEEDOUT_SEC = HUD_OFF_PAYLOAD + 374;
    static final int OFF_PENDING_GRANTS = HUD_OFF_PAYLOAD + 376;
    static final int OFF_DLG_SESSION_ID = HUD_OFF_PAYLOAD + 380;
    static final int OFF_DLG_ACTIVE = HUD_OFF_PAYLOAD + 384;
    static final int OFF_DLG_IS_SPEAKER = HUD_OFF_PAYLOAD + 385;
    static final int OFF_DLG_IS_LISTENING = HUD_OFF_PAYLOAD + 386;
    static final int OFF_DLG_CHOICE_COUNT = HUD_OFF_PAYLOAD + 387;
    static final int OFF_DLG_PICKED_IDX = HUD_OFF_PAYLOAD + 388;
    static final int OFF_DLG_SPEAKER_NAME = HUD_OFF_PAYLOAD + 392;
    static final int OFF_DLG_NPC_NAME = HUD_OFF_PAYLOAD + 420;
    static final int OFF_DLG_SUBTITLE = HUD_OFF_PAYLOAD + 488;
    static final int OFF_DLG_CHOICES = HUD_OFF_PAYLOAD + 744;
    static final int CHOICE_STRIDE = 132;
    static final int OFF_CHAT_TOTAL_SEQ = HUD_OFF_PAYLOAD + 2328;
    static final int OFF_CHAT_COUNT = HUD_OFF_PAYLOAD + 2332;
    static final int OFF_CHAT_RING = HUD_OFF_PAYLOAD + 2336;
    static final int CHAT_STRIDE = 196;

    /* Backward-compatible tail extension inside Se64CoopHudShm (offsets 3936..4095) */
    static final int OFF_JOIN_OFFER_ACTIVE = 3936;
    static final int OFF_JOIN_OFFER_CELL_ID = 3940;
    static final int OFF_JOIN_OFFER_LEAD_NAME = 3944;
    static final int OFF_SNAPSHOT_REV = 3972;
    static final int OFF_REVIVE_TARGET_ID = 3976;
    static final int OFF_REVIVE_PROGRESS_PCT = 3980;

    /* Byte offsets inside Se64CoopCmdShm */
    static final int CMD_OFF_MAGIC = 0;
    static final int CMD_OFF_VERSION = 4;
    static final int CMD_OFF_KIND = 8;
    static final int CMD_OFF_SIZE = 12;
    static final int CMD_OFF_HEAD = 16;
    static final int CMD_OFF_TAIL = 20;
    static final int CMD_OFF_CAPACITY = 24;
    static final int CMD_OFF_DROPPED = 28;
    static final int CMD_OFF_ENTRIES = 32;

    private static final int READ_RETRIES = 64;

    public static final class Member {
        public long playerId;
        public int rttMs;
        public int slot;
        public boolean downed;
        public int role;
        public boolean online;
        public int healthPct = HP_UNKNOWN;
        public int statusFlags;
        public String name = "";
        public int bearingOctant;
        public int distanceM = DIST_UNKNOWN;

        private static final String[] ARROWS = {
            "", "↑", "↗", "→", "↘", "↓", "↙", "←", "↖"
        };
        public String bearingArrow() {
            return (bearingOctant >= 1 && bearingOctant <= 8) ? ARROWS[bearingOctant] : "";
        }

        public boolean hasTelemetry() { return (statusFlags & MFLAG_HAS_TELEMETRY) != 0; }
        public boolean sameCell() { return (statusFlags & MFLAG_SAME_CELL) != 0; }
        public boolean inInterior() { return (statusFlags & MFLAG_IN_INTERIOR) != 0; }
        public boolean inDialogue() { return (statusFlags & MFLAG_IN_DIALOGUE) != 0; }
        public boolean weaponDrawn() { return (statusFlags & MFLAG_WEAPON_DRAWN) != 0; }
        public boolean sneaking() { return (statusFlags & MFLAG_SNEAKING) != 0; }
        public boolean hasDistance() {
            return (statusFlags & MFLAG_HAS_DISTANCE) != 0 && distanceM != DIST_UNKNOWN;
        }
    }

    public static final class DialogueChoice {
        public String prompt = "";
        public boolean saidBefore;
        public int voteMask;
    }

    public static final class ChatMessage {
        public long seq;
        public long senderId;
        public String senderName = "";
        public String text = "";
    }

    public static final class HudSnapshot {
        public long seq;
        public long updatedMs;
        public int connState;
        public long localPlayerId;
        public long authorityId;
        public int rttMs;
        public int localSlot = SLOT_NONE;
        public int onlineCount;
        public String worldName = "";
        public String errorText = "";
        public final Member[] members = new Member[MAX_MEMBERS];

        public boolean leashActive;
        public boolean leashFrozenView;
        public int leashWarningSeconds;

        public boolean localDowned;
        public int partyWipeAction;
        public int bleedoutSecondsLeft;
        public long pendingGrants;

        public long dlgSessionId;
        public boolean dlgActive;
        public boolean dlgIsSpeaker;
        public boolean dlgIsListening;
        public int dlgChoiceCount;
        public int dlgPickedIdx = NO_PICK;
        public String dlgSpeakerName = "";
        public String dlgNpcName = "";
        public String dlgSubtitle = "";
        public final DialogueChoice[] dlgChoices = new DialogueChoice[MAX_CHOICES];

        public long chatTotalSeq;
        public int chatCount;
        public final ChatMessage[] chatRing = new ChatMessage[CHAT_RING];

        public boolean joinOfferActive;
        public long joinOfferCellId;
        public String joinOfferLeadName = "";
        public long snapshotRev;
        public long reviveTargetId;
        public int reviveProgressPct;

        public boolean isLocalAuthority() {
            return localPlayerId != 0L && authorityId == localPlayerId;
        }

        public HudSnapshot() {
            for (int i = 0; i < MAX_MEMBERS; i++) members[i] = new Member();
            for (int i = 0; i < MAX_CHOICES; i++) dlgChoices[i] = new DialogueChoice();
            for (int i = 0; i < CHAT_RING; i++) chatRing[i] = new ChatMessage();
        }
    }

    private final File hudFile;
    private final File cmdFile;
    private RandomAccessFile hudRaf;
    private MappedByteBuffer hudBuf;
    private RandomAccessFile cmdRaf;
    private MappedByteBuffer cmdBuf;
    private final byte[] tmpStr = new byte[SUBTITLE_CAP];

    /* Volatile field providing acquire/release memory barriers compatible with Java 8+ / ART. */
    private volatile int memFence;

    public CoopShmBridge(File runDir) {
        this.hudFile = new File(runDir, HUD_FILE_NAME);
        this.cmdFile = new File(runDir, CMD_FILE_NAME);
    }

    private boolean ensureHudMapped() {
        if (hudBuf != null) return true;
        if (!hudFile.isFile() || hudFile.length() < HUD_SHM_SIZE) return false;
        try {
            hudRaf = new RandomAccessFile(hudFile, "r");
            hudBuf = hudRaf.getChannel().map(FileChannel.MapMode.READ_ONLY, 0, HUD_SHM_SIZE);
            hudBuf.order(ByteOrder.LITTLE_ENDIAN);
            return true;
        } catch (IOException e) {
            closeHud();
            return false;
        }
    }

    private boolean ensureCmdMapped() {
        if (cmdBuf != null) return true;
        try {
            File parent = cmdFile.getParentFile();
            if (parent != null && !parent.isDirectory()) parent.mkdirs();
            cmdRaf = new RandomAccessFile(cmdFile, "rw");
            if (cmdRaf.length() < CMD_SHM_SIZE) {
                cmdRaf.setLength(CMD_SHM_SIZE);
            }
            cmdBuf = cmdRaf.getChannel().map(FileChannel.MapMode.READ_WRITE, 0, CMD_SHM_SIZE);
            cmdBuf.order(ByteOrder.LITTLE_ENDIAN);
            if (!isCmdHeaderValid(cmdBuf)) {
                initCmdHeader(cmdBuf);
            }
            return true;
        } catch (IOException e) {
            closeCmd();
            return false;
        }
    }

    private boolean isHudHeaderValid(MappedByteBuffer b) {
        return b.getInt(HUD_OFF_MAGIC) == SHM_MAGIC
                && b.getInt(HUD_OFF_VERSION) == SHM_VERSION
                && b.getInt(HUD_OFF_KIND) == SHM_KIND_HUD
                && b.getInt(HUD_OFF_SIZE) == HUD_SHM_SIZE;
    }

    private boolean isCmdHeaderValid(MappedByteBuffer b) {
        return b.getInt(CMD_OFF_MAGIC) == SHM_MAGIC
                && b.getInt(CMD_OFF_VERSION) == SHM_VERSION
                && b.getInt(CMD_OFF_KIND) == SHM_KIND_CMD
                && b.getInt(CMD_OFF_SIZE) == CMD_SHM_SIZE
                && b.getInt(CMD_OFF_CAPACITY) == CMD_RING_CAP;
    }

    private void initCmdHeader(MappedByteBuffer b) {
        for (int i = 0; i < CMD_SHM_SIZE; i += 8) {
            b.putLong(i, 0L);
        }
        b.putInt(CMD_OFF_MAGIC, SHM_MAGIC);
        b.putInt(CMD_OFF_VERSION, SHM_VERSION);
        b.putInt(CMD_OFF_KIND, SHM_KIND_CMD);
        b.putInt(CMD_OFF_SIZE, CMD_SHM_SIZE);
        b.putInt(CMD_OFF_HEAD, 0);
        b.putInt(CMD_OFF_TAIL, 0);
        b.putInt(CMD_OFF_CAPACITY, CMD_RING_CAP);
        b.putInt(CMD_OFF_DROPPED, 0);
        memFence = 1;
    }

    /**
     * Reads a consistent seqlock snapshot from {@code coop-hud.shm}.
     *
     * @return {@code true} if a valid consistent snapshot was read into {@code out}.
     */
    public boolean readHud(HudSnapshot out) {
        if (out == null || !ensureHudMapped()) return false;
        MappedByteBuffer b = hudBuf;
        if (!isHudHeaderValid(b)) return false;

        for (int attempt = 0; attempt < READ_RETRIES; attempt++) {
            int fenceRead = memFence;
            int s1 = b.getInt(HUD_OFF_SEQ);
            if ((s1 & 1) != 0) continue;
            memFence = fenceRead; /* acquire barrier */

            long updatedMs = b.getLong(HUD_OFF_UPDATED_MS);
            int connState = b.getInt(OFF_CONN_STATE);
            long localPlayerId = u32(b.getInt(OFF_LOCAL_PLAYER_ID));
            long authorityId = u32(b.getInt(OFF_AUTHORITY_ID));
            int rttMs = u16(b.getShort(OFF_RTT_MS));
            int localSlot = u8(b.get(OFF_LOCAL_SLOT));
            int onlineCount = clamp(u8(b.get(OFF_ONLINE_COUNT)), 0, MAX_MEMBERS);
            String worldName = readCString(b, OFF_WORLD_NAME, WORLD_CAP);
            String errorText = readCString(b, OFF_ERROR_TEXT, ERROR_CAP);

            for (int i = 0; i < MAX_MEMBERS; i++) {
                int base = OFF_MEMBERS + i * MEMBER_STRIDE;
                Member m = out.members[i];
                m.playerId = u32(b.getInt(base + 0));
                m.rttMs = u16(b.getShort(base + 4));
                m.slot = u8(b.get(base + 6));
                m.downed = b.get(base + 7) != 0;
                m.role = u8(b.get(base + 8));
                m.online = b.get(base + 9) != 0;
                m.healthPct = u8(b.get(base + 10));
                m.statusFlags = u8(b.get(base + 11));
                m.name = readCString(b, base + 12, NAME_CAP);
                m.bearingOctant = u8(b.get(base + 37));
                m.distanceM = u16(b.getShort(base + 38));
            }

            boolean leashActive = b.get(OFF_LEASH_ACTIVE) != 0;
            boolean leashFrozen = b.get(OFF_LEASH_FROZEN) != 0;
            int leashWarnSec = u16(b.getShort(OFF_LEASH_WARN_SEC));

            boolean localDowned = b.get(OFF_LOCAL_DOWNED) != 0;
            int wipeAction = u8(b.get(OFF_PARTY_WIPE_ACTION));
            int bleedoutSec = u16(b.getShort(OFF_BLEEDOUT_SEC));
            long pendingGrants = u32(b.getInt(OFF_PENDING_GRANTS));

            long dlgSessionId = u32(b.getInt(OFF_DLG_SESSION_ID));
            boolean dlgActive = b.get(OFF_DLG_ACTIVE) != 0;
            boolean dlgIsSpeaker = b.get(OFF_DLG_IS_SPEAKER) != 0;
            boolean dlgIsListening = b.get(OFF_DLG_IS_LISTENING) != 0;
            int dlgChoiceCount = clamp(u8(b.get(OFF_DLG_CHOICE_COUNT)), 0, MAX_CHOICES);
            int dlgPickedIdx = b.getInt(OFF_DLG_PICKED_IDX);
            String dlgSpeakerName = readCString(b, OFF_DLG_SPEAKER_NAME, NAME_CAP);
            String dlgNpcName = readCString(b, OFF_DLG_NPC_NAME, NPC_NAME_CAP);
            String dlgSubtitle = readCString(b, OFF_DLG_SUBTITLE, SUBTITLE_CAP);

            for (int i = 0; i < MAX_CHOICES; i++) {
                int base = OFF_DLG_CHOICES + i * CHOICE_STRIDE;
                DialogueChoice c = out.dlgChoices[i];
                c.prompt = readCString(b, base + 0, CHOICE_CAP);
                c.saidBefore = b.get(base + 128) != 0;
                c.voteMask = u8(b.get(base + 129)) & 0x0F;
            }

            long chatTotalSeq = u32(b.getInt(OFF_CHAT_TOTAL_SEQ));
            int chatCount = clamp(b.getInt(OFF_CHAT_COUNT), 0, CHAT_RING);
            for (int i = 0; i < CHAT_RING; i++) {
                int base = OFF_CHAT_RING + i * CHAT_STRIDE;
                ChatMessage cm = out.chatRing[i];
                cm.seq = u32(b.getInt(base + 0));
                cm.senderId = u32(b.getInt(base + 4));
                cm.senderName = readCString(b, base + 8, NAME_CAP);
                cm.text = readCString(b, base + 36, CHAT_TEXT_CAP);
            }

            boolean joinOfferActive = b.get(OFF_JOIN_OFFER_ACTIVE) != 0;
            long joinOfferCellId = u32(b.getInt(OFF_JOIN_OFFER_CELL_ID));
            String joinOfferLeadName = readCString(b, OFF_JOIN_OFFER_LEAD_NAME, NAME_CAP);
            long snapshotRev = u32(b.getInt(OFF_SNAPSHOT_REV));
            long reviveTargetId = u32(b.getInt(OFF_REVIVE_TARGET_ID));
            int reviveProgressPct = clamp(u8(b.get(OFF_REVIVE_PROGRESS_PCT)), 0, 100);

            fenceRead = memFence; /* acquire barrier before re-reading seq */
            int s2 = b.getInt(HUD_OFF_SEQ);
            if (s1 == s2 && (s2 & 1) == 0) {
                out.seq = u32(s1);
                out.updatedMs = updatedMs;
                out.connState = connState;
                out.localPlayerId = localPlayerId;
                out.authorityId = authorityId;
                out.rttMs = rttMs;
                out.localSlot = localSlot;
                out.onlineCount = onlineCount;
                out.worldName = worldName;
                out.errorText = errorText;
                out.leashActive = leashActive;
                out.leashFrozenView = leashFrozen;
                out.leashWarningSeconds = leashWarnSec;
                out.localDowned = localDowned;
                out.partyWipeAction = wipeAction;
                out.bleedoutSecondsLeft = bleedoutSec;
                out.pendingGrants = pendingGrants;
                out.dlgSessionId = dlgSessionId;
                out.dlgActive = dlgActive;
                out.dlgIsSpeaker = dlgIsSpeaker;
                out.dlgIsListening = dlgIsListening;
                out.dlgChoiceCount = dlgChoiceCount;
                out.dlgPickedIdx = dlgPickedIdx;
                out.dlgSpeakerName = dlgSpeakerName;
                out.dlgNpcName = dlgNpcName;
                out.dlgSubtitle = dlgSubtitle;
                out.chatTotalSeq = chatTotalSeq;
                out.chatCount = chatCount;
                out.joinOfferActive = joinOfferActive;
                out.joinOfferCellId = joinOfferCellId;
                out.joinOfferLeadName = joinOfferLeadName;
                out.snapshotRev = snapshotRev;
                out.reviveTargetId = reviveTargetId;
                out.reviveProgressPct = reviveProgressPct;
                return true;
            }
        }
        return false;
    }

    /** Push a command into the SPSC ring in {@code coop-cmd.shm}. Returns false if full or I/O failed. */
    public boolean pushCommand(int kind, int arg0, int arg1, String text) {
        return pushCommand(kind, arg0, arg1, 0, text);
    }

    public boolean pushCommand(int kind, int arg0, int arg1, int flags, String text) {
        if (!ensureCmdMapped()) return false;
        MappedByteBuffer b = cmdBuf;
        if (!isCmdHeaderValid(b)) {
            initCmdHeader(b);
        }
        int fence = memFence;
        int tail = b.getInt(CMD_OFF_TAIL);
        int head = b.getInt(CMD_OFF_HEAD);
        long used = ((long) (tail - head)) & 0xFFFFFFFFL;
        if (used >= CMD_RING_CAP) {
            b.putInt(CMD_OFF_DROPPED, b.getInt(CMD_OFF_DROPPED) + 1);
            memFence = fence + 1;
            return false;
        }

        int slotIdx = tail & CMD_RING_MASK;
        int base = CMD_OFF_ENTRIES + slotIdx * CMD_ENTRY_SIZE;
        b.putInt(base + 0, kind);
        b.putInt(base + 4, arg0);
        b.putInt(base + 8, arg1);
        b.putInt(base + 12, flags);
        writeCString(b, base + 16, CMD_TEXT_CAP, text);

        memFence = fence + 1; /* release barrier before advancing tail */
        b.putInt(CMD_OFF_TAIL, tail + 1);
        memFence = fence + 2;
        return true;
    }

    public boolean sendChat(String text) {
        if (text == null) return false;
        String trimmed = text.trim();
        if (trimmed.isEmpty()) return false;
        return pushCommand(CMD_SEND_CHAT, 0, 0, trimmed);
    }

    public boolean sendBg3Vote(int choiceIdx, long dlgSessionId) {
        if (choiceIdx < -1 || choiceIdx >= MAX_CHOICES) return false;
        return pushCommand(CMD_BG3_VOTE, choiceIdx, (int) dlgSessionId, null);
    }

    public boolean sendBg3ListenToggle(boolean listening) {
        return pushCommand(CMD_BG3_LISTEN_TOGGLE, listening ? 1 : 0, 0, null);
    }

    public boolean sendGiveUp() {
        return pushCommand(CMD_GIVE_UP, 0, 0, null);
    }

    public boolean sendLeaveCoop() {
        return pushCommand(CMD_LEAVE_COOP, 0, 0, null);
    }

    public boolean sendGiveItem(long targetPlayerId, int formId, int count, String itemName) {
        if (targetPlayerId <= 0L || formId == 0 || count <= 0) return false;
        return pushCommand(CMD_GIVE_ITEM, count, formId, (int) targetPlayerId,
                itemName != null ? itemName : "");
    }

    public boolean sendFollowGroup() {
        return pushCommand(CMD_FOLLOW_GROUP, 0, 0, null);
    }

    public boolean sendSaveCheckpoint() {
        return pushCommand(CMD_SAVE_CHECKPOINT, 0, 0, null);
    }

    public boolean sendReviveAlly(long targetPlayerId) {
        return pushCommand(CMD_REVIVE_ALLY, 0, (int) targetPlayerId, null);
    }

    public boolean sendTeleportToPlayer(long targetPlayerId) {
        return pushCommand(CMD_TELEPORT_TO_PLAYER, 0, (int) targetPlayerId, null);
    }

    public boolean sendOpenNativeMenu() {
        return pushCommand(CMD_OPEN_NATIVE_MENU, 0, 0, null);
    }

    public boolean sendInteractPartner() {
        return pushCommand(CMD_INTERACT_PARTNER, 0, 0, null);
    }

    private String readCString(MappedByteBuffer b, int offset, int cap) {
        int len = 0;
        while (len < cap) {
            byte ch = b.get(offset + len);
            if (ch == 0) break;
            tmpStr[len++] = ch;
        }
        return len == 0 ? "" : new String(tmpStr, 0, len, StandardCharsets.UTF_8);
    }

    private static void writeCString(MappedByteBuffer b, int offset, int cap, String text) {
        int maxOut = cap - 1;
        int out = 0;
        if (text != null && !text.isEmpty()) {
            byte[] src = text.getBytes(StandardCharsets.UTF_8);
            for (int i = 0; i < src.length && out < maxOut; i++) {
                int v = src[i] & 0xFF;
                if (v < 0x20 || v == 0x7F) {
                    if (v == '\t' || v == '\n' || v == '\r') {
                        b.put(offset + out++, (byte) ' ');
                    }
                    continue;
                }
                b.put(offset + out++, (byte) v);
            }
            /* Trim incomplete UTF-8 multi-byte trailing sequence if truncated */
            if (out > 0 && ((b.get(offset + out - 1) & 0x80) != 0)) {
                int start = out - 1;
                while (start > 0 && ((b.get(offset + start) & 0xC0) == 0x80)) {
                    start--;
                }
                int lead = b.get(offset + start) & 0xFF;
                int need;
                if ((lead & 0xE0) == 0xC0) need = 2;
                else if ((lead & 0xF0) == 0xE0) need = 3;
                else if ((lead & 0xF8) == 0xF0) need = 4;
                else need = 0;
                if (need == 0 || (out - start) < need) {
                    out = start;
                }
            }
        }
        for (int i = out; i < cap; i++) {
            b.put(offset + i, (byte) 0);
        }
    }

    private static long u32(int v) { return ((long) v) & 0xFFFFFFFFL; }
    private static int u16(short v) { return ((int) v) & 0xFFFF; }
    private static int u8(byte v) { return ((int) v) & 0xFF; }
    private static int clamp(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

    private void closeHud() {
        hudBuf = null;
        if (hudRaf != null) {
            try { hudRaf.close(); } catch (IOException ignore) {}
            hudRaf = null;
        }
    }

    private void closeCmd() {
        cmdBuf = null;
        if (cmdRaf != null) {
            try { cmdRaf.close(); } catch (IOException ignore) {}
            cmdRaf = null;
        }
    }

    @Override
    public void close() {
        closeHud();
        closeCmd();
    }
}

package com.plum.se64;

import android.app.AlertDialog;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Context;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.os.Handler;
import android.os.Looper;
import android.text.InputType;
import android.text.TextUtils;
import android.util.Log;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputMethodManager;
import android.widget.Button;
import android.widget.CheckBox;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.Toast;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.Closeable;
import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.Locale;

/**
 * Non-blocking Skyrim-themed In-Game Side-Drawer Menu Overlay.
 *
 * <p>Designed to stay completely out of the player's way during gameplay:
 * <ul>
 *   <li>Auto-fading thin top-center handle (16% idle opacity) + top-center downward edge-swipe
 *       gesture, plus Gamepad shortcuts ({@code Select+L1} menu, {@code Select+R1} Mute/PTT).</li>
 *   <li>Compact semi-transparent left Side-Drawer (~38% screen width, max 390 dp) leaving &gt;60%
 *       of live Skyrim gameplay visible.</li>
 *   <li>Always-visible 1-tap Voice Quick-Bar (Mute/PTT, live green mic meter, mode switch) and
 *       1-tap tactical callouts.</li>
 *   <li>Three focused tabs: {@code GRUPPE} (roster with live speaking indicators &amp; per-player
 *       Mute + Volume, collapsible chat, collapsible server setup), {@code STEUERUNG} (Touch,
 *       Auto-Hide, Voice mode/VAD/master volume), and {@code TOOLS} (SKSE, Physique, keyboard,
 *       diagnostics).</li>
 * </ul>
 */
final class Se64InGameMenuOverlay extends FrameLayout implements Closeable {
    private static final String TAG = "se64-ingame-menu";
    private static final long POLL_MS = 180L;
    private static final long HANDLE_IDLE_FADE_MS = 3200L;

    interface Host {
        void onCoopEnabled();
        void onCoopDisabled();
        void onCoopNativeUiChanged(boolean nativeUi);
        void onTouchModeChanged(Se64ConfigStore.TouchMode mode, int opacityPct, boolean contextAdaptive);
        void onVoiceConfigChanged(Se64ConfigStore.VoiceMode mode, int vadThresholdPct, int masterVolumePct);
        void onRequestMicPermission();
        Se64VoiceEngine getVoiceEngine();
        void onToggleKeyboard();
        void onToggleConsole();
        boolean hasSkseUi();
        void onOpenSksePanel();
        void onOpenPhysiqueWheel();
        String describePhysicalGamepad();
        void onOpenTouchLayoutEditor();
        void onColorGradeChanged(int mode);
        void onTimedAutosaveChanged(int minutes);
        Se64PerfCtlBridge getPerfCtlBridge();
    }

    private final File runDir;
    private final File socketDir;
    private final Host host;
    private final float density;
    private final Handler handler = new Handler(Looper.getMainLooper());
    private final CoopShmBridge shm;
    private final CoopShmBridge.HudSnapshot snap = new CoopShmBridge.HudSnapshot();

    private boolean active;
    private boolean attached;
    private boolean menuOpen;
    private int activeTab; /* 0 = GRUPPE, 1 = STEUERUNG, 2 = TOOLS */
    private int drawerWidthPx;
    private long lastHandlePulseMs;
    private boolean serverSectionExpanded;
    private boolean chatSectionExpanded;

    /* Unobtrusive top-center handle + invisible edge-swipe strip */
    private final FrameLayout topSwipeZone;
    private final TextView handleBtn;
    private final TextView reviveQuickBtn;
    private long reviveQuickTargetId = 0L;
    private float swipeStartY;
    private boolean swipeTriggered;

    /* Semi-transparent scrim + left Side-Drawer */
    private final View scrimView;
    private final LinearLayout drawerPanel;
    private final Button[] tabBtns = new Button[3];
    private final View[] tabPages = new View[3];

    /* Always-visible Voice & Callout Quick-Bar inside drawer */
    private Button quickMuteBtn;
    private Button quickVoiceModeBtn;
    private View quickMicMeterFill;
    private TextView quickMicStateText;
    private LinearLayout quickCalloutRow;

    /* Tab 0: GRUPPE */
    private TextView coopStatusText;
    private LinearLayout coopPartyBox;
    private Button coopSaveCkptBtn;
    private Button coopFollowBtn;
    private Button coopNativeMenuBtn;
    private Button coopNativeUiToggleBtn;
    private Button chatToggleBtn;
    private LinearLayout coopLiveChatSection;
    private LinearLayout coopChatLines;
    private ScrollView coopChatScroll;
    private EditText coopChatInput;
    private Button serverToggleBtn;
    private LinearLayout serverSetupBody;
    private EditText coopUriInput;
    private EditText coopNameInput;
    private CheckBox coopActorsCheck;
    private TextView coopFormStatus;
    private Button coopConnectBtn;
    private Button coopDisconnectBtn;
    private LinearLayout coopRecentBox;
    private long lastChatSeq = -1L;
    private String lastPartyRenderSig = "";
    private String cachedServerHost = "";
    private long cachedServerHostAtMs = 0L;

    /* Tab 1: STEUERUNG */
    private TextView gamepadDetectText;
    private TextView liveSituationText;
    private final Button[] modeBtns = new Button[3];
    private final Button[] adaptiveBtns = new Button[2];
    private final Button[] opBtns = new Button[3];
    private final Button[] handleHideBtns = new Button[2];
    private final Button[] voiceModeBtns = new Button[3];
    private final Button[] vadBtns = new Button[3];
    private TextView masterVolText;
    private Button micPermBtn;

    /* Tab 2: TOOLS */
    private final Button[] colorBtns = new Button[4];
    private final Button[] autosaveBtns = new Button[5];
    private TextView diagText;

    /* Persisted UI & Voice settings */
    private Se64ConfigStore.TouchMode curTouchMode = Se64ConfigStore.TouchMode.AUTO;
    private int curTouchOpacity = 55;
    private boolean curTouchAdaptive = true;
    private boolean curHandleAutoHide = true;
    private boolean curCoopNativeUi = true;
    private Se64ConfigStore.VoiceMode curVoiceMode = Se64ConfigStore.VoiceMode.VAD;
    private int curVadThreshold = 18;
    private int curMasterVol = 100;
    private int curTimedAutosaveMin = 0;
    private int curColorGrade = 0;
    private final Se64PerfCtlBridge.Snapshot perfSnap = new Se64PerfCtlBridge.Snapshot();
    private int liveGameCtxFlags;

    private final Runnable pollTask = new Runnable() {
        @Override public void run() {
            if (!attached || !active) return;
            refreshLiveState();
            handler.postDelayed(this, POLL_MS);
        }
    };

    Se64InGameMenuOverlay(Context context, File runDir, File socketDir, Host host) {
        super(context);
        this.runDir = runDir;
        this.socketDir = socketDir != null ? socketDir : runDir;
        this.host = host;
        this.density = context.getResources().getDisplayMetrics().density;
        this.shm = new CoopShmBridge(runDir);

        Se64ConfigStore.UiConfig ui = Se64ConfigStore.readUiConfig(runDir);
        this.curTouchMode = ui.touchMode;
        this.curTouchOpacity = ui.touchOpacity;
        this.curTouchAdaptive = ui.touchContextAdaptive;
        this.curHandleAutoHide = ui.menuHandleAutoHide;
        this.curCoopNativeUi = ui.coopNativeUiMode;
        this.curVoiceMode = ui.voiceMode;
        this.curVadThreshold = ui.voiceVadThreshold;
        this.curMasterVol = ui.voiceMasterVolume;
        this.curTimedAutosaveMin = ui.timedAutosaveMin;
        this.curColorGrade = Se64ConfigStore.readGraphics(runDir).colorGrade;

        setClickable(false);
        setFocusable(false);

        /* 1. Invisible top-center swipe strip + sleek auto-fading Nordic pill handle */
        topSwipeZone = new FrameLayout(context);
        topSwipeZone.setClickable(true);
        topSwipeZone.setFocusable(false);
        topSwipeZone.setOnTouchListener((v, ev) -> handleTopEdgeTouch(ev));
        LayoutParams szLp = new LayoutParams(dp(240), dp(34));
        szLp.gravity = Gravity.TOP | Gravity.CENTER_HORIZONTAL;
        addView(topSwipeZone, szLp);

        handleBtn = new TextView(context);
        handleBtn.setText(tr("\u25C7 MEN\u00DC", "\u25C7 MENU"));
        handleBtn.setTextColor(Se64SkyrimTheme.TEXT_PRIMARY);
        handleBtn.setTypeface(Typeface.SERIF, Typeface.BOLD);
        handleBtn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 9.5f);
        handleBtn.setLetterSpacing(0.11f);
        handleBtn.setGravity(Gravity.CENTER);
        handleBtn.setPadding(dp(10), dp(1), dp(10), dp(1));
        handleBtn.setBackground(Se64SkyrimTheme.medallionBg(density, false));
        handleBtn.setAlpha(curHandleAutoHide ? 0.18f : 0.45f);
        handleBtn.setClickable(false);
        FrameLayout.LayoutParams hLp = new FrameLayout.LayoutParams(LayoutParams.WRAP_CONTENT, dp(19));
        hLp.gravity = Gravity.TOP | Gravity.CENTER_HORIZONTAL;
        hLp.topMargin = dp(2);
        topSwipeZone.addView(handleBtn, hLp);

        /* 1b. Unobtrusive glowing emerald Ally Revive quick-action pill (GONE unless ally downed) */
        reviveQuickBtn = new TextView(context);
        reviveQuickBtn.setTextColor(0xFFE8FFF0);
        reviveQuickBtn.setTypeface(Typeface.SERIF, Typeface.BOLD);
        reviveQuickBtn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11.5f);
        reviveQuickBtn.setGravity(Gravity.CENTER);
        reviveQuickBtn.setPadding(dp(14), dp(6), dp(14), dp(6));
        reviveQuickBtn.setBackground(Se64SkyrimTheme.insetBg(density, 0xFF6BE89C));
        reviveQuickBtn.setVisibility(View.GONE);
        reviveQuickBtn.setOnClickListener(v -> {
            if (reviveQuickTargetId != 0L && shm.sendReviveAlly(reviveQuickTargetId)) {
                reviveQuickBtn.setText(tr("\u271A Belebe wieder...", "\u271A Reviving..."));
            }
        });
        LayoutParams rqLp = new LayoutParams(LayoutParams.WRAP_CONTENT, LayoutParams.WRAP_CONTENT);
        rqLp.gravity = Gravity.TOP | Gravity.CENTER_HORIZONTAL;
        rqLp.topMargin = dp(44);
        addView(reviveQuickBtn, rqLp);

        /* 2. Soft transparent scrim (game stays clearly visible on the right!) */
        scrimView = new View(context);
        scrimView.setBackgroundColor(0x48040507);
        scrimView.setVisibility(View.GONE);
        scrimView.setOnClickListener(v -> setMenuOpen(false));
        addView(scrimView, new LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.MATCH_PARENT));

        /* 3. Compact Semi-Transparent Left Side-Drawer (~38% width, max 390 dp) */
        drawerPanel = new LinearLayout(context);
        drawerPanel.setOrientation(LinearLayout.VERTICAL);
        drawerPanel.setPadding(dp(12), dp(10), dp(12), dp(10));
        drawerPanel.setBackground(drawerBg());
        drawerPanel.setClickable(true);
        drawerPanel.setVisibility(View.GONE);

        int screenW = context.getResources().getDisplayMetrics().widthPixels;
        drawerWidthPx = Math.max(dp(300), Math.min(dp(390), Math.round(screenW * 0.39f)));
        LayoutParams dLp = new LayoutParams(drawerWidthPx, LayoutParams.MATCH_PARENT);
        dLp.gravity = Gravity.START | Gravity.TOP;
        dLp.setMargins(dp(6), dp(6), 0, dp(6));
        addView(drawerPanel, dLp);

        /* Compact Drawer Header */
        LinearLayout hdr = new LinearLayout(context);
        hdr.setOrientation(LinearLayout.HORIZONTAL);
        hdr.setGravity(Gravity.CENTER_VERTICAL);
        drawerPanel.addView(hdr, matchWrap());

        TextView title = Se64SkyrimTheme.makeSectionHeader(context, density, "SKYRIM SE64");
        title.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12.5f);
        title.setTextColor(Se64SkyrimTheme.TEXT_GOLD);
        hdr.addView(title, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));

        Button closeBtn = makeCompactBtn(context, "\u2715");
        closeBtn.setOnClickListener(v -> setMenuOpen(false));
        hdr.addView(closeBtn);

        /* Always-visible 1-Tap Quick-Bar: Voice Mute / Level / Mode + Callouts */
        drawerPanel.addView(buildQuickBar(context), topLp(6));
        drawerPanel.addView(Se64SkyrimTheme.makeDivider(context, density, true));

        /* 3 Underline Tabs (L1 / R1 switchable) */
        LinearLayout tabRow = new LinearLayout(context);
        tabRow.setOrientation(LinearLayout.HORIZONTAL);
        drawerPanel.addView(tabRow, matchWrap());
        String[] labels = { tr("GRUPPE", "PARTY"), tr("STEUERUNG", "CONTROLS"), "TOOLS" };
        for (int i = 0; i < 3; i++) {
            final int idx = i;
            Button tb = new Button(context);
            tb.setText(labels[i]);
            tb.setAllCaps(false);
            tb.setTypeface(Typeface.SERIF, Typeface.BOLD);
            tb.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10.5f);
            tb.setLetterSpacing(0.08f);
            tb.setMinimumHeight(dp(28));
            tb.setMinHeight(dp(28));
            tb.setPadding(dp(4), dp(2), dp(4), dp(3));
            tb.setFocusable(true);
            tb.setOnClickListener(v -> selectTab(idx));
            tabBtns[i] = tb;
            tabRow.addView(tb, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));
        }

        FrameLayout content = new FrameLayout(context);
        LinearLayout.LayoutParams cfLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, 0, 1f);
        cfLp.topMargin = dp(6);
        drawerPanel.addView(content, cfLp);

        tabPages[0] = buildGroupPage(context);
        tabPages[1] = buildControlsPage(context);
        tabPages[2] = buildToolsPage(context);
        for (int i = 0; i < 3; i++) {
            content.addView(tabPages[i], new FrameLayout.LayoutParams(
                    FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT));
        }
        selectTab(0);
    }

    private boolean isDe() {
        return Se64I18n.isGerman(getContext());
    }

    private String tr(String de, String en) {
        return Se64I18n.tr(isDe(), de, en);
    }

    private GradientDrawable drawerBg() {
        GradientDrawable gd = new GradientDrawable();
        gd.setColor(0xD60C0E12); /* ~84% obsidian translucent so live world shines gently */
        gd.setCornerRadius(dp(6));
        gd.setStroke(Math.max(1, dp(1)), Se64SkyrimTheme.BORDER_SILVER);
        return gd;
    }

    private boolean handleTopEdgeTouch(MotionEvent ev) {
        int act = ev.getActionMasked();
        if (act == MotionEvent.ACTION_DOWN) {
            swipeStartY = ev.getRawY();
            swipeTriggered = false;
            pulseHandle();
            return true;
        } else if (act == MotionEvent.ACTION_MOVE) {
            if (!swipeTriggered && (ev.getRawY() - swipeStartY) >= dp(20)) {
                swipeTriggered = true;
                setMenuOpen(true);
            }
            return true;
        } else if (act == MotionEvent.ACTION_UP) {
            if (!swipeTriggered) {
                toggleMenu();
            }
            return true;
        }
        return false;
    }

    private void pulseHandle() {
        lastHandlePulseMs = System.currentTimeMillis();
        if (!menuOpen) {
            handleBtn.animate().alpha(0.75f).setDuration(120).start();
        }
    }

    private View buildQuickBar(Context ctx) {
        LinearLayout box = new LinearLayout(ctx);
        box.setOrientation(LinearLayout.VERTICAL);

        /* Row 1: Mic Mute/PTT + live level bar + Mode cycle */
        LinearLayout voiceRow = new LinearLayout(ctx);
        voiceRow.setOrientation(LinearLayout.HORIZONTAL);
        voiceRow.setGravity(Gravity.CENTER_VERTICAL);
        voiceRow.setPadding(dp(6), dp(5), dp(6), dp(5));
        voiceRow.setBackground(Se64SkyrimTheme.insetBg(density, Se64SkyrimTheme.BORDER_DIM));

        quickMuteBtn = makeCompactBtn(ctx, tr("\uD83C\uDF99 Aktiv", "\uD83C\uDF99 Active"));
        quickMuteBtn.setOnClickListener(v -> onQuickMicClick());
        quickMuteBtn.setOnTouchListener((v, ev) -> {
            Se64VoiceEngine ve = host != null ? host.getVoiceEngine() : null;
            if (ve != null && curVoiceMode == Se64ConfigStore.VoiceMode.PTT && !ve.isMuted()) {
                int a = ev.getActionMasked();
                if (a == MotionEvent.ACTION_DOWN) {
                    ve.setPttHeld(true);
                    refreshVoiceQuickBar();
                    return true;
                } else if (a == MotionEvent.ACTION_UP || a == MotionEvent.ACTION_CANCEL) {
                    ve.setPttHeld(false);
                    refreshVoiceQuickBar();
                    return true;
                }
            }
            return false;
        });
        voiceRow.addView(quickMuteBtn);

        LinearLayout meterCol = new LinearLayout(ctx);
        meterCol.setOrientation(LinearLayout.VERTICAL);
        quickMicStateText = new TextView(ctx);
        quickMicStateText.setText("3D Voice");
        quickMicStateText.setTextColor(Se64SkyrimTheme.TEXT_MUTED);
        quickMicStateText.setTextSize(TypedValue.COMPLEX_UNIT_SP, 9.5f);
        quickMicStateText.setSingleLine(true);
        meterCol.addView(quickMicStateText, matchWrap());

        FrameLayout meterTrack = new FrameLayout(ctx);
        meterTrack.setBackgroundColor(0xFF1A1E24);
        quickMicMeterFill = new View(ctx);
        quickMicMeterFill.setBackgroundColor(0xFF3FA36C);
        meterTrack.addView(quickMicMeterFill, new FrameLayout.LayoutParams(dp(2), dp(5)));
        LinearLayout.LayoutParams mtLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, dp(5));
        mtLp.topMargin = dp(3);
        meterCol.addView(meterTrack, mtLp);

        LinearLayout.LayoutParams mcLp = new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
        mcLp.leftMargin = dp(8);
        mcLp.rightMargin = dp(8);
        voiceRow.addView(meterCol, mcLp);

        quickVoiceModeBtn = makeCompactBtn(ctx, "VAD");
        quickVoiceModeBtn.setOnClickListener(v -> cycleVoiceMode());
        voiceRow.addView(quickVoiceModeBtn);

        box.addView(voiceRow, matchWrap());

        /* Row 2: 1-Tap Tactical Callouts (visible when Co-op enabled) */
        quickCalloutRow = new LinearLayout(ctx);
        quickCalloutRow.setOrientation(LinearLayout.HORIZONTAL);
        quickCalloutRow.setVisibility(View.GONE);
        String[] callouts = isDe()
                ? new String[]{"Folgt mir", "Wartet", "Hilfe!", "Bereit"}
                : new String[]{"Follow me", "Wait", "Help!", "Ready"};
        for (int i = 0; i < callouts.length; i++) {
            final String msg = callouts[i];
            Button cb = makeCompactBtn(ctx, msg);
            cb.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10f);
            cb.setOnClickListener(v -> shm.sendChat(msg));
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
            if (i > 0) lp.leftMargin = dp(4);
            quickCalloutRow.addView(cb, lp);
        }
        box.addView(quickCalloutRow, topLp(5));
        return box;
    }

    private View buildGroupPage(Context ctx) {
        ScrollView sv = new ScrollView(ctx);
        sv.setFillViewport(true);
        LinearLayout col = new LinearLayout(ctx);
        col.setOrientation(LinearLayout.VERTICAL);

        coopStatusText = new TextView(ctx);
        coopStatusText.setTextColor(Se64SkyrimTheme.TEXT_GOLD);
        coopStatusText.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11f);
        coopStatusText.setTypeface(Typeface.SERIF, Typeface.BOLD);
        coopStatusText.setPadding(dp(8), dp(6), dp(8), dp(6));
        coopStatusText.setBackground(Se64SkyrimTheme.insetBg(density, Se64SkyrimTheme.BORDER_DIM));
        col.addView(coopStatusText, matchWrap());

        coopPartyBox = new LinearLayout(ctx);
        coopPartyBox.setOrientation(LinearLayout.VERTICAL);
        coopPartyBox.setPadding(0, dp(5), 0, dp(2));
        col.addView(coopPartyBox, matchWrap());

        coopFollowBtn = Se64SkyrimTheme.makePrimaryButton(ctx, density, tr("\u21AA GRUPPE FOLGEN", "\u21AA FOLLOW GROUP"));
        coopFollowBtn.setMinimumHeight(dp(32));
        coopFollowBtn.setMinHeight(dp(32));
        coopFollowBtn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10.5f);
        coopFollowBtn.setVisibility(View.GONE);
        coopFollowBtn.setOnClickListener(v -> {
            if (shm.sendFollowGroup()) {
                coopFollowBtn.setText(tr("FOLGE GRUPPE...", "FOLLOWING..."));
            }
        });
        col.addView(coopFollowBtn, topLp(5));

        coopSaveCkptBtn = makeCompactBtn(ctx, tr("WELT-CHECKPOINT SPEICHERN", "SAVE WORLD CHECKPOINT"));
        coopSaveCkptBtn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10.5f);
        coopSaveCkptBtn.setVisibility(View.GONE);
        coopSaveCkptBtn.setOnClickListener(v -> {
            if (shm.sendSaveCheckpoint()) {
                coopSaveCkptBtn.setText(tr("SPEICHERE CHECKPOINT...", "SAVING CHECKPOINT..."));
            }
        });
        col.addView(coopSaveCkptBtn, topLp(5));

        /* Wave 25: Open native Skyrim MessageBoxMenu Co-op UI + Toggle Native In-Game Mode */
        coopNativeMenuBtn = Se64SkyrimTheme.makePrimaryButton(ctx, density,
                tr("\u2726 SKYRIM CO-OP MEN\u00DC IM SPIEL", "\u2726 OPEN NATIVE SKYRIM CO-OP MENU"));
        coopNativeMenuBtn.setMinimumHeight(dp(32));
        coopNativeMenuBtn.setMinHeight(dp(32));
        coopNativeMenuBtn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10.0f);
        coopNativeMenuBtn.setOnClickListener(v -> {
            shm.sendOpenNativeMenu();
            setMenuOpen(false);
        });
        col.addView(coopNativeMenuBtn, topLp(5));

        coopNativeUiToggleBtn = makeCompactBtn(ctx, "");
        coopNativeUiToggleBtn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 9.8f);
        coopNativeUiToggleBtn.setOnClickListener(v -> {
            curCoopNativeUi = !curCoopNativeUi;
            persistUiConfig();
            refreshNativeUiToggleText();
            if (host != null) host.onCoopNativeUiChanged(curCoopNativeUi);
            updateHandleAlpha(false);
        });
        refreshNativeUiToggleText();
        col.addView(coopNativeUiToggleBtn, topLp(4));

        /* Collapsible Chat */
        chatToggleBtn = makeCollapsibleHeader(ctx, tr("\u25B8 GRUPPEN-CHAT", "\u25B8 PARTY CHAT"));
        chatToggleBtn.setOnClickListener(v -> {
            chatSectionExpanded = !chatSectionExpanded;
            updateCollapsibleVisibility();
        });
        col.addView(chatToggleBtn, topLp(6));

        coopLiveChatSection = new LinearLayout(ctx);
        coopLiveChatSection.setOrientation(LinearLayout.VERTICAL);
        coopLiveChatSection.setVisibility(View.GONE);
        col.addView(coopLiveChatSection, topLp(4));

        coopChatScroll = new ScrollView(ctx);
        coopChatScroll.setBackground(Se64SkyrimTheme.insetBg(density, Se64SkyrimTheme.BORDER_DIM));
        coopChatScroll.setPadding(dp(7), dp(5), dp(7), dp(5));
        coopChatLines = new LinearLayout(ctx);
        coopChatLines.setOrientation(LinearLayout.VERTICAL);
        coopChatScroll.addView(coopChatLines);
        coopLiveChatSection.addView(coopChatScroll, new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, dp(84)));

        LinearLayout sendRow = new LinearLayout(ctx);
        sendRow.setOrientation(LinearLayout.HORIZONTAL);
        sendRow.setGravity(Gravity.CENTER_VERTICAL);
        coopChatInput = Se64SkyrimTheme.makeEditText(ctx, density, tr("Nachricht...", "Message..."));
        coopChatInput.setSingleLine(true);
        coopChatInput.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11.5f);
        coopChatInput.setImeOptions(EditorInfo.IME_ACTION_SEND | EditorInfo.IME_FLAG_NO_EXTRACT_UI);
        coopChatInput.setOnEditorActionListener((v, act, ev) -> {
            if (act == EditorInfo.IME_ACTION_SEND) { sendChatFromInput(); return true; }
            return false;
        });
        sendRow.addView(coopChatInput, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));

        Button sendBtn = Se64SkyrimTheme.makePrimaryButton(ctx, density, tr("Senden", "Send"));
        sendBtn.setMinimumHeight(dp(30));
        sendBtn.setMinHeight(dp(30));
        sendBtn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10.5f);
        sendBtn.setPadding(dp(8), dp(2), dp(8), dp(2));
        sendBtn.setOnClickListener(v -> sendChatFromInput());
        LinearLayout.LayoutParams sbLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        sbLp.leftMargin = dp(5);
        sendRow.addView(sendBtn, sbLp);
        coopLiveChatSection.addView(sendRow, topLp(5));

        /* Collapsible Server Setup / Switch */
        serverToggleBtn = makeCollapsibleHeader(ctx, tr("\u25B8 SERVER BEITRETEN / WECHSELN", "\u25B8 JOIN / SWITCH SERVER"));
        serverToggleBtn.setOnClickListener(v -> {
            serverSectionExpanded = !serverSectionExpanded;
            updateCollapsibleVisibility();
        });
        col.addView(serverToggleBtn, topLp(6));

        serverSetupBody = new LinearLayout(ctx);
        serverSetupBody.setOrientation(LinearLayout.VERTICAL);
        col.addView(serverSetupBody, topLp(4));

        LinearLayout uriRow = new LinearLayout(ctx);
        uriRow.setOrientation(LinearLayout.HORIZONTAL);
        uriRow.setGravity(Gravity.CENTER_VERTICAL);
        coopUriInput = Se64SkyrimTheme.makeEditText(ctx, density, "se64coop://host:27500/token?fp=...");
        coopUriInput.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_URI);
        coopUriInput.setSingleLine(true);
        coopUriInput.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11f);
        uriRow.addView(coopUriInput, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));

        Button pasteBtn = makeCompactBtn(ctx, tr("Einf\u00FCgen", "Paste"));
        pasteBtn.setOnClickListener(v -> pasteClipboard());
        LinearLayout.LayoutParams pbLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        pbLp.leftMargin = dp(4);
        uriRow.addView(pasteBtn, pbLp);
        serverSetupBody.addView(uriRow, matchWrap());

        coopNameInput = Se64SkyrimTheme.makeEditText(ctx, density, "Dovahkiin");
        coopNameInput.setSingleLine(true);
        coopNameInput.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11.5f);
        serverSetupBody.addView(coopNameInput, topLp(5));

        coopActorsCheck = Se64SkyrimTheme.makeCheckBox(ctx, density,
                tr("Volle Mitspieler-Sync (Puppets & Lip-Sync)", "Full Player Sync (Puppets & Lip-Sync)"));
        coopActorsCheck.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11f);
        serverSetupBody.addView(coopActorsCheck, topLp(3));

        coopFormStatus = new TextView(ctx);
        coopFormStatus.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10.5f);
        coopFormStatus.setVisibility(View.GONE);
        serverSetupBody.addView(coopFormStatus, topLp(3));

        LinearLayout btnRow = new LinearLayout(ctx);
        btnRow.setOrientation(LinearLayout.HORIZONTAL);
        coopConnectBtn = Se64SkyrimTheme.makePrimaryButton(ctx, density, tr("VERBINDEN", "CONNECT"));
        coopConnectBtn.setMinimumHeight(dp(32));
        coopConnectBtn.setMinHeight(dp(32));
        coopConnectBtn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10.5f);
        coopConnectBtn.setOnClickListener(v -> connectFromForm());
        btnRow.addView(coopConnectBtn, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));

        coopDisconnectBtn = Se64SkyrimTheme.makeDangerButton(ctx, density, tr("VERLASSEN", "LEAVE"));
        coopDisconnectBtn.setMinimumHeight(dp(32));
        coopDisconnectBtn.setMinHeight(dp(32));
        coopDisconnectBtn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10.5f);
        coopDisconnectBtn.setOnClickListener(v -> disconnectCoop());
        LinearLayout.LayoutParams dcLp = new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
        dcLp.leftMargin = dp(6);
        btnRow.addView(coopDisconnectBtn, dcLp);
        serverSetupBody.addView(btnRow, topLp(6));

        serverSetupBody.addView(Se64SkyrimTheme.makeFieldLabel(ctx, density, tr("GESPEICHERTE SERVER", "SAVED SERVERS")), topLp(8));
        coopRecentBox = new LinearLayout(ctx);
        coopRecentBox.setOrientation(LinearLayout.VERTICAL);
        serverSetupBody.addView(coopRecentBox, matchWrap());

        sv.addView(col);
        return sv;
    }

    private View buildControlsPage(Context ctx) {
        ScrollView sv = new ScrollView(ctx);
        sv.setFillViewport(true);
        LinearLayout col = new LinearLayout(ctx);
        col.setOrientation(LinearLayout.VERTICAL);

        gamepadDetectText = new TextView(ctx);
        gamepadDetectText.setTextColor(Se64SkyrimTheme.TEXT_PRIMARY);
        gamepadDetectText.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11f);
        gamepadDetectText.setPadding(dp(8), dp(6), dp(8), dp(6));
        gamepadDetectText.setBackground(Se64SkyrimTheme.insetBg(density, Se64SkyrimTheme.BORDER_DIM));
        col.addView(gamepadDetectText, matchWrap());

        liveSituationText = new TextView(ctx);
        liveSituationText.setTextColor(Se64SkyrimTheme.TEXT_GOLD);
        liveSituationText.setTypeface(Typeface.SERIF, Typeface.BOLD);
        liveSituationText.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10.5f);
        liveSituationText.setPadding(dp(8), dp(5), dp(8), dp(5));
        liveSituationText.setBackground(Se64SkyrimTheme.insetBg(density, Se64SkyrimTheme.BORDER_DIM));
        col.addView(liveSituationText, topLp(5));

        TextView shortcutHint = new TextView(ctx);
        shortcutHint.setText(tr(
                "Gamepad:  Select + L1 = Men\u00FC   \u00B7   Select + R1 = Mikro/PTT   \u00B7   L1/R1 = Tabs",
                "Gamepad:  Select + L1 = Menu   \u00B7   Select + R1 = Mic/PTT   \u00B7   L1/R1 = Tabs"));
        shortcutHint.setTextColor(Se64SkyrimTheme.TEXT_MUTED);
        shortcutHint.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10f);
        col.addView(shortcutHint, topLp(5));

        /* 3D Proximity Voice Settings */
        col.addView(Se64SkyrimTheme.makeFieldLabel(ctx, density, tr("3D PROXIMITY VOICE-CHAT", "3D PROXIMITY VOICE CHAT")), topLp(9));
        LinearLayout vModeRow = new LinearLayout(ctx);
        vModeRow.setOrientation(LinearLayout.HORIZONTAL);
        Se64ConfigStore.VoiceMode[] vModes = {
                Se64ConfigStore.VoiceMode.OFF,
                Se64ConfigStore.VoiceMode.VAD,
                Se64ConfigStore.VoiceMode.PTT
        };
        String[] vLabels = { tr("Aus", "Off"), tr("Aktiv (VAD)", "Active (VAD)"), "PTT" };
        for (int i = 0; i < 3; i++) {
            final Se64ConfigStore.VoiceMode vm = vModes[i];
            Button b = makeCompactBtn(ctx, vLabels[i]);
            b.setOnClickListener(v -> applyVoiceSettings(vm, curVadThreshold, curMasterVol));
            voiceModeBtns[i] = b;
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
            if (i > 0) lp.leftMargin = dp(4);
            vModeRow.addView(b, lp);
        }
        col.addView(vModeRow, matchWrap());

        col.addView(Se64SkyrimTheme.makeFieldLabel(ctx, density,
                tr("MIKROFON-EMPFINDLICHKEIT (VAD)", "MIC SENSITIVITY (VAD)")), topLp(7));
        LinearLayout vadRow = new LinearLayout(ctx);
        vadRow.setOrientation(LinearLayout.HORIZONTAL);
        final int[] vads = {10, 18, 30};
        String[] vadLabels = { tr("Sensibel", "Sensitive"), "Normal", tr("Ruhig", "Quiet") };
        for (int i = 0; i < 3; i++) {
            final int thr = vads[i];
            Button b = makeCompactBtn(ctx, vadLabels[i]);
            b.setOnClickListener(v -> applyVoiceSettings(curVoiceMode, thr, curMasterVol));
            vadBtns[i] = b;
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
            if (i > 0) lp.leftMargin = dp(4);
            vadRow.addView(b, lp);
        }
        col.addView(vadRow, matchWrap());

        LinearLayout volRow = new LinearLayout(ctx);
        volRow.setOrientation(LinearLayout.HORIZONTAL);
        volRow.setGravity(Gravity.CENTER_VERTICAL);
        masterVolText = new TextView(ctx);
        masterVolText.setTextColor(Se64SkyrimTheme.TEXT_PRIMARY);
        masterVolText.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11f);
        volRow.addView(masterVolText, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));
        Button volMinus = makeCompactBtn(ctx, "\u2212");
        volMinus.setOnClickListener(v -> applyVoiceSettings(curVoiceMode, curVadThreshold, Math.max(0, curMasterVol - 25)));
        Button volPlus = makeCompactBtn(ctx, "+");
        volPlus.setOnClickListener(v -> applyVoiceSettings(curVoiceMode, curVadThreshold, Math.min(150, curMasterVol + 25)));
        volRow.addView(volMinus);
        LinearLayout.LayoutParams vpLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        vpLp.leftMargin = dp(4);
        volRow.addView(volPlus, vpLp);
        col.addView(volRow, topLp(6));

        micPermBtn = Se64SkyrimTheme.makePrimaryButton(ctx, density,
                tr("Mikrofon-Berechtigung erlauben", "Grant Microphone Permission"));
        micPermBtn.setMinimumHeight(dp(30));
        micPermBtn.setMinHeight(dp(30));
        micPermBtn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10.5f);
        micPermBtn.setVisibility(View.GONE);
        micPermBtn.setOnClickListener(v -> {
            if (host != null) host.onRequestMicPermission();
        });
        col.addView(micPermBtn, topLp(5));

        col.addView(Se64SkyrimTheme.makeDivider(ctx, density, false));

        /* Menu Handle Auto-Hide */
        col.addView(Se64SkyrimTheme.makeFieldLabel(ctx, density,
                tr("MEN\u00DC-LASCHE OBEN", "TOP MENU HANDLE")), topLp(6));
        LinearLayout hideRow = new LinearLayout(ctx);
        hideRow.setOrientation(LinearLayout.HORIZONTAL);
        String[] hideLabels = { tr("Auto-Ausblenden", "Auto-Hide"), tr("Immer sichtbar", "Always Visible") };
        for (int i = 0; i < 2; i++) {
            final boolean ah = (i == 0);
            Button b = makeCompactBtn(ctx, hideLabels[i]);
            b.setOnClickListener(v -> applyHandleAutoHide(ah));
            handleHideBtns[i] = b;
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
            if (i > 0) lp.leftMargin = dp(4);
            hideRow.addView(b, lp);
        }
        col.addView(hideRow, matchWrap());

        /* Touch Controls */
        col.addView(Se64SkyrimTheme.makeFieldLabel(ctx, density,
                tr("TOUCH-CONTROLLER", "TOUCH CONTROLLER")), topLp(8));
        LinearLayout modeRow = new LinearLayout(ctx);
        modeRow.setOrientation(LinearLayout.HORIZONTAL);
        Se64ConfigStore.TouchMode[] modes = {
                Se64ConfigStore.TouchMode.AUTO,
                Se64ConfigStore.TouchMode.ON,
                Se64ConfigStore.TouchMode.OFF
        };
        String[] modeLabels = { "Auto", tr("Immer an", "Always On"), tr("Aus", "Off") };
        for (int i = 0; i < 3; i++) {
            final Se64ConfigStore.TouchMode m = modes[i];
            Button b = makeCompactBtn(ctx, modeLabels[i]);
            b.setOnClickListener(v -> applyTouchSettings(m, curTouchOpacity, curTouchAdaptive));
            modeBtns[i] = b;
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
            if (i > 0) lp.leftMargin = dp(4);
            modeRow.addView(b, lp);
        }
        col.addView(modeRow, matchWrap());

        LinearLayout adaptRow = new LinearLayout(ctx);
        adaptRow.setOrientation(LinearLayout.HORIZONTAL);
        String[] adaptLabels = { tr("Situationsangepasst", "Context-Adaptive"), tr("Alle Tasten", "All Buttons") };
        for (int i = 0; i < 2; i++) {
            final boolean ad = (i == 0);
            Button b = makeCompactBtn(ctx, adaptLabels[i]);
            b.setOnClickListener(v -> applyTouchSettings(curTouchMode, curTouchOpacity, ad));
            adaptiveBtns[i] = b;
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
            if (i > 0) lp.leftMargin = dp(4);
            adaptRow.addView(b, lp);
        }
        col.addView(adaptRow, topLp(5));

        LinearLayout opRow = new LinearLayout(ctx);
        opRow.setOrientation(LinearLayout.HORIZONTAL);
        final int[] ops = {35, 55, 75};
        String[] opLabels = {"35%", "55%", "75%"};
        for (int i = 0; i < 3; i++) {
            final int pct = ops[i];
            Button b = makeCompactBtn(ctx, opLabels[i]);
            b.setOnClickListener(v -> applyTouchSettings(curTouchMode, pct, curTouchAdaptive));
            opBtns[i] = b;
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
            if (i > 0) lp.leftMargin = dp(4);
            opRow.addView(b, lp);
        }
        col.addView(opRow, topLp(5));

        Button layoutEditBtn = Se64SkyrimTheme.makeSecondaryButton(ctx, density,
                tr("Touch-Layout anpassen (Ziehen & Gr\u00F6\u00DFe)", "Customize Touch Layout (Drag & Resize)"));
        layoutEditBtn.setMinimumHeight(dp(32));
        layoutEditBtn.setMinHeight(dp(32));
        layoutEditBtn.setOnClickListener(v -> {
            setMenuOpen(false);
            if (host != null) host.onOpenTouchLayoutEditor();
        });
        col.addView(layoutEditBtn, topLp(7));

        sv.addView(col);
        return sv;
    }

    private View buildToolsPage(Context ctx) {
        ScrollView sv = new ScrollView(ctx);
        sv.setFillViewport(true);
        LinearLayout col = new LinearLayout(ctx);
        col.setOrientation(LinearLayout.VERTICAL);

        /* Zero-FPS-cost live Cinematic Color Grading */
        col.addView(Se64SkyrimTheme.makeFieldLabel(ctx, density,
                tr("FARBSTIL (0 FPS KOSTEN \u2014 LIVE)", "COLOR STYLE (0 FPS COST \u2014 LIVE)")), matchWrap());
        LinearLayout cgRow = new LinearLayout(ctx);
        cgRow.setOrientation(LinearLayout.HORIZONTAL);
        String[] cgLabels = Se64PerfCtlBridge.colorShortLabels(isDe());
        for (int i = 0; i < 4; i++) {
            final int mode = i;
            Button b = makeCompactBtn(ctx, cgLabels[i]);
            b.setOnClickListener(v -> applyColorGrade(mode));
            colorBtns[i] = b;
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
            if (i > 0) lp.leftMargin = dp(3);
            cgRow.addView(b, lp);
        }
        col.addView(cgRow, matchWrap());

        /* Timed Autosave */
        col.addView(Se64SkyrimTheme.makeFieldLabel(ctx, density,
                tr("AUTO-SPEICHERN (IM SPIEL)", "AUTO-SAVE (IN-GAME)")), topLp(8));
        LinearLayout asRow = new LinearLayout(ctx);
        asRow.setOrientation(LinearLayout.HORIZONTAL);
        final int[] asOpts = {0, 3, 5, 10, 15};
        final String[] asLabels = { tr("Aus", "Off"), "3m", "5m", "10m", "15m" };
        for (int i = 0; i < 5; i++) {
            final int mins = asOpts[i];
            Button b = makeCompactBtn(ctx, asLabels[i]);
            b.setOnClickListener(v -> applyTimedAutosave(mins));
            autosaveBtns[i] = b;
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
            if (i > 0) lp.leftMargin = dp(3);
            asRow.addView(b, lp);
        }
        col.addView(asRow, matchWrap());

        if (host != null && host.hasSkseUi()) {
            Button skseBtn = Se64SkyrimTheme.makeSecondaryButton(ctx, density,
                    tr("SKSE Mod-Panel \u00F6ffnen", "Open SKSE Mod Panel"));
            skseBtn.setMinimumHeight(dp(34));
            skseBtn.setMinHeight(dp(34));
            skseBtn.setOnClickListener(v -> { setMenuOpen(false); host.onOpenSksePanel(); });
            col.addView(skseBtn, topLp(8));

            Button physBtn = Se64SkyrimTheme.makeSecondaryButton(ctx, density,
                    tr("Physique Rad \u00F6ffnen", "Open Physique Wheel"));
            physBtn.setMinimumHeight(dp(34));
            physBtn.setMinHeight(dp(34));
            physBtn.setOnClickListener(v -> { setMenuOpen(false); host.onOpenPhysiqueWheel(); });
            col.addView(physBtn, topLp(6));
        }

        Button consoleBtn = Se64SkyrimTheme.makeSecondaryButton(ctx, density,
                tr("Konsole (~) + Tastatur", "Open Console (~) + Keyboard"));
        consoleBtn.setMinimumHeight(dp(34));
        consoleBtn.setMinHeight(dp(34));
        consoleBtn.setOnClickListener(v -> {
            setMenuOpen(false);
            if (host != null) host.onToggleConsole();
        });
        col.addView(consoleBtn, topLp(6));

        Button kbBtn = Se64SkyrimTheme.makeSecondaryButton(ctx, density,
                tr("Bildschirmtastatur umschalten", "Toggle On-Screen Keyboard"));
        kbBtn.setMinimumHeight(dp(34));
        kbBtn.setMinHeight(dp(34));
        kbBtn.setOnClickListener(v -> {
            setMenuOpen(false);
            if (host != null) host.onToggleKeyboard();
        });
        col.addView(kbBtn, topLp(6));

        col.addView(Se64SkyrimTheme.makeFieldLabel(ctx, density,
                tr("LEISTUNG, CO-OP & VOICE DIAGNOSE", "PERFORMANCE, CO-OP & VOICE DIAGNOSTICS")), topLp(10));
        diagText = new TextView(ctx);
        diagText.setTextColor(Se64SkyrimTheme.TEXT_MUTED);
        diagText.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10.5f);
        diagText.setPadding(dp(8), dp(6), dp(8), dp(6));
        diagText.setBackground(Se64SkyrimTheme.insetBg(density, Se64SkyrimTheme.BORDER_DIM));
        col.addView(diagText, matchWrap());

        sv.addView(col);
        return sv;
    }

    private Button makeCompactBtn(Context ctx, String text) {
        Button b = Se64SkyrimTheme.makeSecondaryButton(ctx, density, text);
        b.setMinimumHeight(dp(28));
        b.setMinHeight(dp(28));
        b.setMinimumWidth(dp(28));
        b.setMinWidth(dp(28));
        b.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10.5f);
        b.setPadding(dp(7), dp(2), dp(7), dp(2));
        b.setFocusable(true);
        return b;
    }

    private Button makeCollapsibleHeader(Context ctx, String text) {
        Button b = Se64SkyrimTheme.makeSecondaryButton(ctx, density, text);
        b.setGravity(Gravity.START | Gravity.CENTER_VERTICAL);
        b.setMinimumHeight(dp(28));
        b.setMinHeight(dp(28));
        b.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10.5f);
        b.setPadding(dp(8), dp(2), dp(8), dp(2));
        b.setFocusable(true);
        return b;
    }

    private void selectTab(int idx) {
        activeTab = Math.max(0, Math.min(2, idx));
        for (int i = 0; i < 3; i++) {
            boolean sel = (i == activeTab);
            tabPages[i].setVisibility(sel ? View.VISIBLE : View.GONE);
            tabBtns[i].setBackground(Se64SkyrimTheme.navTabBg(density, sel));
            tabBtns[i].setTextColor(sel ? Se64SkyrimTheme.TEXT_BRIGHT : Se64SkyrimTheme.TEXT_MUTED);
        }
        if (activeTab == 0) populateCoopForm();
        else if (activeTab == 1) refreshControlsUi();
        else refreshToolsUi();
    }

    private void onQuickMicClick() {
        Se64VoiceEngine ve = host != null ? host.getVoiceEngine() : null;
        if (curVoiceMode == Se64ConfigStore.VoiceMode.OFF) {
            applyVoiceSettings(Se64ConfigStore.VoiceMode.VAD, curVadThreshold, curMasterVol);
            if (ve != null && !ve.hasMicPermission() && host != null) {
                host.onRequestMicPermission();
            }
            return;
        }
        if (ve != null) {
            if (!ve.hasMicPermission() && host != null) {
                host.onRequestMicPermission();
                return;
            }
            ve.toggleMute();
            refreshVoiceQuickBar();
        }
    }

    private void cycleVoiceMode() {
        Se64ConfigStore.VoiceMode next = (curVoiceMode == Se64ConfigStore.VoiceMode.VAD)
                ? Se64ConfigStore.VoiceMode.PTT
                : (curVoiceMode == Se64ConfigStore.VoiceMode.PTT
                ? Se64ConfigStore.VoiceMode.OFF
                : Se64ConfigStore.VoiceMode.VAD);
        applyVoiceSettings(next, curVadThreshold, curMasterVol);
        if (next != Se64ConfigStore.VoiceMode.OFF && host != null) {
            Se64VoiceEngine ve = host.getVoiceEngine();
            if (ve != null && !ve.hasMicPermission()) host.onRequestMicPermission();
        }
    }

    private void updateCollapsibleVisibility() {
        boolean enabled = CoopSidecarManager.isCoopEnabled(runDir);
        chatToggleBtn.setVisibility(enabled ? View.VISIBLE : View.GONE);
        chatToggleBtn.setText((chatSectionExpanded ? "\u25BE " : "\u25B8 ") + tr("GRUPPEN-CHAT", "PARTY CHAT"));
        coopLiveChatSection.setVisibility(enabled && chatSectionExpanded ? View.VISIBLE : View.GONE);

        serverToggleBtn.setText((serverSectionExpanded ? "\u25BE " : "\u25B8 ")
                + (enabled ? tr("SERVER WECHSELN / VERLASSEN", "SWITCH / LEAVE SERVER")
                           : tr("SERVER BEITRETEN", "JOIN SERVER")));
        serverSetupBody.setVisibility(serverSectionExpanded ? View.VISIBLE : View.GONE);
    }

    private void populateCoopForm() {
        CoopSidecarManager.CoopConfig cfg = CoopSidecarManager.readCoopConfig(runDir);
        List<String> recent = Se64ConfigStore.readRecentCoopServers(runDir);
        if (coopUriInput.getText().length() == 0) {
            String u = !cfg.inviteUri.isEmpty() ? cfg.inviteUri : (recent.isEmpty() ? "" : recent.get(0));
            coopUriInput.setText(u);
        }
        if (coopNameInput.getText().length() == 0) {
            coopNameInput.setText(!cfg.displayName.isEmpty() ? cfg.displayName : "Dovahkiin");
        }
        coopActorsCheck.setChecked(cfg.activeActors);
        boolean enabled = CoopSidecarManager.isCoopEnabled(runDir);
        coopDisconnectBtn.setVisibility(enabled ? View.VISIBLE : View.GONE);
        quickCalloutRow.setVisibility(enabled ? View.VISIBLE : View.GONE);
        /* When offline, auto-expand server join form; when connected, keep it tucked away */
        serverSectionExpanded = !enabled;
        updateCollapsibleVisibility();
        renderRecentServers(recent);
        lastPartyRenderSig = "";
        refreshLiveState();
    }

    private void renderRecentServers(List<String> recent) {
        coopRecentBox.removeAllViews();
        if (recent.isEmpty()) {
            TextView tv = new TextView(getContext());
            tv.setText(tr("Keine gespeicherten Server.", "No saved servers."));
            tv.setTextColor(Se64SkyrimTheme.TEXT_MUTED);
            tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10.5f);
            coopRecentBox.addView(tv);
            return;
        }
        for (int i = 0; i < recent.size(); i++) {
            final String uri = recent.get(i);
            CoopSidecarManager.ParsedInvite p = CoopSidecarManager.parseInviteUri(uri);
            String label = p != null ? p.host + ":" + p.port + " (" + (p.world.isEmpty() ? "tamriel" : p.world) + ")" : uri;
            LinearLayout row = new LinearLayout(getContext());
            row.setOrientation(LinearLayout.HORIZONTAL);
            row.setGravity(Gravity.CENTER_VERTICAL);
            LinearLayout.LayoutParams lp = matchWrap();
            if (i > 0) lp.topMargin = dp(4);

            TextView lbl = new TextView(getContext());
            lbl.setText(label);
            lbl.setTextColor(Se64SkyrimTheme.TEXT_PRIMARY);
            lbl.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10.5f);
            lbl.setSingleLine(true);
            lbl.setEllipsize(TextUtils.TruncateAt.END);
            row.addView(lbl, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));

            Button join = makeCompactBtn(getContext(), tr("Beitreten", "Join"));
            join.setOnClickListener(v -> {
                coopUriInput.setText(uri);
                connectFromForm();
            });
            row.addView(join);
            coopRecentBox.addView(row, lp);
        }
    }

    void setLiveGameContext(int ctxFlags) {
        if (this.liveGameCtxFlags == ctxFlags) return;
        this.liveGameCtxFlags = ctxFlags;
        if (liveSituationText != null) {
            liveSituationText.setText(tr("Situation:  ", "Context:  ")
                    + Se64SkseUiShmBridge.describeContext(isDe(), ctxFlags));
        }
    }

    private void refreshControlsUi() {
        String gp = host != null ? host.describePhysicalGamepad() : "";
        gamepadDetectText.setText(gp != null && !gp.isEmpty()
                ? "Controller: " + gp
                : tr("Kein Gamepad erkannt (Touch bei Auto)", "No gamepad detected (Touch active in Auto)"));
        liveSituationText.setText(tr("Situation:  ", "Context:  ")
                + Se64SkseUiShmBridge.describeContext(isDe(), liveGameCtxFlags));

        Se64ConfigStore.TouchMode[] modes = {
                Se64ConfigStore.TouchMode.AUTO,
                Se64ConfigStore.TouchMode.ON,
                Se64ConfigStore.TouchMode.OFF
        };
        for (int i = 0; i < 3; i++) {
            styleToggle(modeBtns[i], modes[i] == curTouchMode);
        }
        styleToggle(adaptiveBtns[0], curTouchAdaptive);
        styleToggle(adaptiveBtns[1], !curTouchAdaptive);
        int[] ops = {35, 55, 75};
        for (int i = 0; i < 3; i++) {
            styleToggle(opBtns[i], Math.abs(curTouchOpacity - ops[i]) <= 10);
        }
        styleToggle(handleHideBtns[0], curHandleAutoHide);
        styleToggle(handleHideBtns[1], !curHandleAutoHide);

        Se64ConfigStore.VoiceMode[] vModes = {
                Se64ConfigStore.VoiceMode.OFF,
                Se64ConfigStore.VoiceMode.VAD,
                Se64ConfigStore.VoiceMode.PTT
        };
        for (int i = 0; i < 3; i++) {
            styleToggle(voiceModeBtns[i], vModes[i] == curVoiceMode);
        }
        int[] vads = {10, 18, 30};
        for (int i = 0; i < 3; i++) {
            styleToggle(vadBtns[i], Math.abs(curVadThreshold - vads[i]) <= 5);
        }
        masterVolText.setText(tr("Voice-Lautst\u00E4rke:  ", "Voice Volume:  ") + curMasterVol + " %");

        Se64VoiceEngine ve = host != null ? host.getVoiceEngine() : null;
        boolean needPerm = (curVoiceMode != Se64ConfigStore.VoiceMode.OFF)
                && (ve == null || !ve.hasMicPermission());
        micPermBtn.setVisibility(needPerm ? View.VISIBLE : View.GONE);
    }

    private void refreshToolsUi() {
        Se64PerfCtlBridge pb = host != null ? host.getPerfCtlBridge() : null;
        if (pb != null && pb.readSnapshot(perfSnap) && perfSnap.valid) {
            curColorGrade = perfSnap.colorGrade;
        }
        for (int i = 0; i < 4; i++) {
            if (colorBtns[i] != null) styleToggle(colorBtns[i], i == curColorGrade);
        }
        final int[] asOpts = {0, 3, 5, 10, 15};
        for (int i = 0; i < 5; i++) {
            if (autosaveBtns[i] != null) styleToggle(autosaveBtns[i], asOpts[i] == curTimedAutosaveMin);
        }

        Se64VoiceEngine ve = host != null ? host.getVoiceEngine() : null;
        File lipFile = new File(runDir, "coop-voice-lip.shm");
        File portFile = new File(runDir, "coop-voice.port");
        boolean de = isDe();
        StringBuilder sb = new StringBuilder();
        if (perfSnap.valid) {
            sb.append("ADPF-Boost: ").append(perfSnap.adpfActive ? tr("Aktiv", "Active") : "Standby");
            if (perfSnap.affinityMaskLo != 0) {
                sb.append(tr(" | Kerne: 0x", " | Cores: 0x")).append(Integer.toHexString(perfSnap.affinityMaskLo));
            }
            sb.append('\n');
            String thermStr = perfSnap.thermalHeadroom >= 0f
                    ? String.format(java.util.Locale.US, "%.0f%%", perfSnap.thermalHeadroom * 100f)
                    : "N/A";
            sb.append("Thermal: ").append(thermStr);
            if (perfSnap.thermalStep > 0) {
                sb.append(" (Step-Down -> ").append(perfSnap.effectiveFps).append(" FPS)");
            } else if (perfSnap.effectiveFps > 0) {
                sb.append(" (").append(tr("Limit ", "Cap ")).append(perfSnap.effectiveFps).append(" FPS)");
            }
            sb.append('\n');
            sb.append("VFS-Neg-Cache: ").append(perfSnap.vfsNegHits)
                    .append(" Hits / ").append(perfSnap.vfsNegStores).append(tr(" Pfade\n", " paths\n"));
        }
        sb.append("Co-op: ").append(CoopSidecarManager.isCoopEnabled(runDir) ? tr("Ja", "Yes") : tr("Nein (Solo)", "No (Solo)"));
        sb.append(" | Voice: ").append(curVoiceMode.label(de)).append('\n');
        if (ve != null) {
            sb.append(tr("Mikrofon: ", "Microphone: ")).append(ve.hasMicPermission() ? tr("Erteilt", "Granted") : tr("Fehlt", "Missing"))
                    .append(tr(" | Pegel: ", " | Level: ")).append(ve.getLocalMicLevelPct()).append(" %\n");
            sb.append(tr("Voice-Pakete: TX=", "Voice Packets: TX=")).append(ve.getTxFrames())
                    .append(" | RX=").append(ve.getRxFrames())
                    .append(tr(" | Fehler=", " | Bad=")).append(ve.getRxBadPackets()).append('\n');
        }
        sb.append("Lip-Sync SHM: ").append(lipFile.isFile() ? (tr("Aktiv (", "Active (") + lipFile.length() + " B)") : tr("Bereit", "Ready"))
                .append(" | Port: ").append(portFile.isFile() ? "OK" : "-");
        diagText.setText(sb.toString());
    }

    private void applyColorGrade(int mode) {
        curColorGrade = Math.max(0, Math.min(3, mode));
        if (host != null) host.onColorGradeChanged(curColorGrade);
        refreshToolsUi();
    }

    private void applyTimedAutosave(int minutes) {
        curTimedAutosaveMin = minutes;
        persistUiConfig();
        if (host != null) host.onTimedAutosaveChanged(minutes);
        refreshToolsUi();
    }

    private void styleToggle(Button b, boolean selected) {
        b.setBackground(selected ? Se64SkyrimTheme.primaryBtnBg(density) : Se64SkyrimTheme.secondaryBtnBg(density));
        b.setTextColor(selected ? Se64SkyrimTheme.TEXT_BRIGHT : Se64SkyrimTheme.TEXT_MUTED);
    }

    private void persistUiConfig() {
        Se64ConfigStore.UiConfig cfg = new Se64ConfigStore.UiConfig();
        cfg.touchMode = curTouchMode;
        cfg.touchOpacity = curTouchOpacity;
        cfg.touchContextAdaptive = curTouchAdaptive;
        cfg.menuHandleAutoHide = curHandleAutoHide;
        cfg.coopNativeUiMode = curCoopNativeUi;
        cfg.voiceMode = curVoiceMode;
        cfg.voiceVadThreshold = curVadThreshold;
        cfg.voiceMasterVolume = curMasterVol;
        cfg.timedAutosaveMin = curTimedAutosaveMin;
        try {
            Se64ConfigStore.writeUiConfig(runDir, cfg);
        } catch (IOException e) {
            Log.w(TAG, "writeUiConfig failed: " + e.getMessage());
        }
    }

    private void applyTouchSettings(Se64ConfigStore.TouchMode mode, int opacityPct, boolean adaptive) {
        curTouchMode = mode;
        curTouchOpacity = opacityPct;
        curTouchAdaptive = adaptive;
        persistUiConfig();
        if (host != null) host.onTouchModeChanged(mode, opacityPct, adaptive);
        refreshControlsUi();
    }

    private void applyHandleAutoHide(boolean autoHide) {
        curHandleAutoHide = autoHide;
        persistUiConfig();
        refreshControlsUi();
        updateHandleAlpha(false);
    }

    private void applyVoiceSettings(Se64ConfigStore.VoiceMode vmode, int vadPct, int volPct) {
        curVoiceMode = vmode;
        curVadThreshold = vadPct;
        curMasterVol = volPct;
        persistUiConfig();
        if (host != null) host.onVoiceConfigChanged(vmode, vadPct, volPct);
        refreshVoiceQuickBar();
        if (activeTab == 1) refreshControlsUi();
    }

    private void pasteClipboard() {
        try {
            ClipboardManager cm = (ClipboardManager) getContext().getSystemService(Context.CLIPBOARD_SERVICE);
            if (cm != null && cm.hasPrimaryClip() && cm.getPrimaryClip().getItemCount() > 0) {
                CharSequence cs = cm.getPrimaryClip().getItemAt(0).coerceToText(getContext());
                if (cs != null) coopUriInput.setText(cs.toString().trim());
            }
        } catch (Throwable ignore) {}
    }

    private void connectFromForm() {
        String uri = coopUriInput.getText().toString().trim();
        String err = CoopSidecarManager.validateInviteUri(uri);
        if (err != null) {
            coopFormStatus.setText(err);
            coopFormStatus.setTextColor(Se64SkyrimTheme.STATUS_ERR);
            coopFormStatus.setVisibility(View.VISIBLE);
            return;
        }
        try {
            String name = coopNameInput.getText().toString().trim();
            if (name.isEmpty()) name = "Dovahkiin";
            CoopSidecarManager.writeCoopConfig(runDir, socketDir, uri, name, coopActorsCheck.isChecked());
            Se64ConfigStore.rememberRecentCoopServer(runDir, uri);
            coopFormStatus.setText(tr("Verbindung gestartet...", "Connecting..."));
            coopFormStatus.setTextColor(Se64SkyrimTheme.STATUS_OK);
            coopFormStatus.setVisibility(View.VISIBLE);
            if (host != null) host.onCoopEnabled();
            populateCoopForm();
        } catch (IOException | IllegalArgumentException e) {
            coopFormStatus.setText(tr("Fehler: ", "Error: ") + e.getMessage());
            coopFormStatus.setTextColor(Se64SkyrimTheme.STATUS_ERR);
            coopFormStatus.setVisibility(View.VISIBLE);
        }
    }

    private void disconnectCoop() {
        shm.sendLeaveCoop();
        CoopSidecarManager.disableCoop(runDir);
        if (host != null) host.onCoopDisabled();
        coopFormStatus.setText(tr("Co-op getrennt.", "Co-op disconnected."));
        coopFormStatus.setTextColor(Se64SkyrimTheme.TEXT_MUTED);
        coopFormStatus.setVisibility(View.VISIBLE);
        populateCoopForm();
    }

    private void sendChatFromInput() {
        String txt = coopChatInput.getText().toString().trim();
        if (txt.isEmpty()) return;
        if (shm.sendChat(txt)) {
            coopChatInput.setText("");
            hideIme(coopChatInput);
        }
    }

    private void hideIme(View v) {
        try {
            InputMethodManager imm = (InputMethodManager) getContext().getSystemService(Context.INPUT_METHOD_SERVICE);
            if (imm != null) imm.hideSoftInputFromWindow(v.getWindowToken(), 0);
        } catch (Throwable ignore) {}
    }

    private void refreshVoiceQuickBar() {
        Se64VoiceEngine ve = host != null ? host.getVoiceEngine() : null;
        quickVoiceModeBtn.setText(curVoiceMode == Se64ConfigStore.VoiceMode.OFF ? tr("Aus", "Off")
                : curVoiceMode == Se64ConfigStore.VoiceMode.PTT ? "PTT" : "VAD");
        if (curVoiceMode == Se64ConfigStore.VoiceMode.OFF) {
            quickMuteBtn.setText(tr("\uD83D\uDD07 Aus", "\uD83D\uDD07 Off"));
            styleToggle(quickMuteBtn, false);
            quickMicStateText.setText(tr("Voice deaktiviert", "Voice disabled"));
            updateMicMeter(0, false);
            return;
        }
        if (ve == null) {
            quickMuteBtn.setText(tr("\uD83C\uDF99 Bereit", "\uD83C\uDF99 Ready"));
            styleToggle(quickMuteBtn, false);
            quickMicStateText.setText(tr("Aktiv im Co-op", "Active in Co-op"));
            updateMicMeter(0, false);
            return;
        }
        if (!ve.hasMicPermission()) {
            quickMuteBtn.setText(tr("\uD83C\uDF99 Erlauben", "\uD83C\uDF99 Allow"));
            styleToggle(quickMuteBtn, true);
            quickMicStateText.setText(tr("Mikrofon-Recht n\u00F6tig", "Mic permission required"));
            updateMicMeter(0, false);
            return;
        }
        if (ve.isMuted()) {
            quickMuteBtn.setText(tr("\uD83D\uDD07 Stumm", "\uD83D\uDD07 Muted"));
            styleToggle(quickMuteBtn, false);
            quickMicStateText.setText(tr("Mikrofon stumm (Select+R1)", "Mic muted (Select+R1)"));
            updateMicMeter(0, false);
        } else if (curVoiceMode == Se64ConfigStore.VoiceMode.PTT) {
            boolean held = ve.isPttHeld();
            quickMuteBtn.setText(held ? tr("\uD83C\uDF99 SENDET", "\uD83C\uDF99 LIVE") : tr("\uD83C\uDF99 Halten", "\uD83C\uDF99 Hold"));
            styleToggle(quickMuteBtn, held);
            quickMicStateText.setText(held ? tr("Push-to-Talk aktiv", "Push-to-Talk active") : tr("Halten / Select+R1", "Hold / Select+R1"));
            updateMicMeter(ve.getLocalMicLevelPct(), held);
        } else {
            boolean tx = ve.isLocalTransmitting();
            quickMuteBtn.setText(tx ? tr("\uD83C\uDF99 Spricht", "\uD83C\uDF99 Talking") : tr("\uD83C\uDF99 Aktiv", "\uD83C\uDF99 Active"));
            styleToggle(quickMuteBtn, tx);
            quickMicStateText.setText(tx ? tr("3D Voice sendet", "3D Voice transmitting") : tr("3D Voice bereit", "3D Voice ready"));
            updateMicMeter(ve.getLocalMicLevelPct(), tx);
        }
    }

    private void updateMicMeter(int levelPct, boolean activeTx) {
        View parent = (View) quickMicMeterFill.getParent();
        int maxW = parent != null && parent.getWidth() > 0 ? parent.getWidth() : dp(100);
        int w = Math.max(dp(2), Math.round(maxW * (Math.max(0, Math.min(100, levelPct)) / 100f)));
        FrameLayout.LayoutParams lp = (FrameLayout.LayoutParams) quickMicMeterFill.getLayoutParams();
        if (lp.width != w) {
            lp.width = w;
            quickMicMeterFill.setLayoutParams(lp);
        }
        quickMicMeterFill.setBackgroundColor(activeTx ? 0xFF4CD980 : 0xFF566B60);
    }

    private void refreshNativeUiToggleText() {
        if (coopNativeUiToggleBtn == null) return;
        if (curCoopNativeUi) {
            coopNativeUiToggleBtn.setText(tr(
                    "\u2713 CO-OP UI: NATIV IM SPIEL (OVERLAY AUS)",
                    "\u2713 CO-OP UI: NATIVE IN-GAME (HIDE OVERLAY)"));
            coopNativeUiToggleBtn.setTextColor(Se64SkyrimTheme.STATUS_OK);
        } else {
            coopNativeUiToggleBtn.setText(tr(
                    "CO-OP UI: KLASSISCHES ANDROID-OVERLAY",
                    "CO-OP UI: CLASSIC ANDROID OVERLAY"));
            coopNativeUiToggleBtn.setTextColor(Se64SkyrimTheme.TEXT_PRIMARY);
        }
    }

    private void updateHandleAlpha(boolean importantActivity) {
        if (menuOpen) {
            handleBtn.setVisibility(View.VISIBLE);
            handleBtn.setAlpha(0.88f);
            return;
        }
        /* Wave 25: In Native In-Game UI mode during Co-op, hide floating top pill completely
         * (Select+Start / L3+R3 opens Skyrim's native Co-op menu; Select+L1 or top swipe opens drawer). */
        if (curCoopNativeUi && CoopSidecarManager.isCoopEnabled(runDir)) {
            handleBtn.setAlpha(0.0f);
            handleBtn.setVisibility(View.INVISIBLE);
            return;
        }
        handleBtn.setVisibility(View.VISIBLE);
        if (importantActivity) {
            lastHandlePulseMs = System.currentTimeMillis();
        }
        long idle = System.currentTimeMillis() - lastHandlePulseMs;
        float target;
        if (!curHandleAutoHide) {
            target = 0.45f;
        } else if (idle < HANDLE_IDLE_FADE_MS) {
            target = 0.52f;
        } else {
            target = 0.16f;
        }
        if (Math.abs(handleBtn.getAlpha() - target) > 0.04f) {
            handleBtn.animate().alpha(target).setDuration(260).start();
        }
    }

    private void refreshLiveState() {
        boolean enabled = CoopSidecarManager.isCoopEnabled(runDir);
        boolean hasHud = enabled && shm.readHud(snap);
        Se64VoiceEngine ve = host != null ? host.getVoiceEngine() : null;

        boolean anySpeaking = false;
        if (ve != null) {
            if (ve.isLocalTransmitting()) anySpeaking = true;
            for (int i = 0; i < Se64VoiceEngine.MAX_SLOTS; i++) {
                if (ve.isSlotSpeaking(i)) anySpeaking = true;
            }
        }

        if (!enabled) {
            reviveQuickTargetId = 0L;
            reviveQuickBtn.setVisibility(View.GONE);
            handleBtn.setText(tr("\u25C7 MEN\u00DC", "\u25C7 MENU"));
            handleBtn.setBackground(Se64SkyrimTheme.medallionBg(density, false));
            updateHandleAlpha(false);
            if (menuOpen) {
                refreshVoiceQuickBar();
                if (activeTab == 0) {
                    coopStatusText.setText(tr("SOLO-MODUS  \u00B7  Kein Co-op aktiv", "SOLO MODE  \u00B7  No Co-op active"));
                    if (!"solo".equals(lastPartyRenderSig)) {
                        lastPartyRenderSig = "solo";
                        coopPartyBox.removeAllViews();
                    }
                } else if (activeTab == 2) {
                    refreshToolsUi();
                }
            }
            return;
        }

        int activeCount = 0;
        if (hasHud) {
            for (int i = 0; i < CoopShmBridge.MAX_MEMBERS; i++) {
                if (snap.members[i].online) activeCount++;
            }
        }
        if (hasHud && lastChatSeq < 0L) lastChatSeq = snap.chatTotalSeq;
        long unreadChat = (hasHud && (!menuOpen || activeTab != 0) && snap.chatTotalSeq > lastChatSeq)
                ? (snap.chatTotalSeq - lastChatSeq) : 0L;

        CoopShmBridge.Member nearestRemote = null;
        CoopShmBridge.Member downedAlly = null;
        if (hasHud && snap.connState == CoopShmBridge.CONN_CONNECTED) {
            for (int i = 0; i < CoopShmBridge.MAX_MEMBERS; i++) {
                CoopShmBridge.Member m = snap.members[i];
                if (!m.online) continue;
                boolean isLoc = (snap.localPlayerId != 0 && m.playerId == snap.localPlayerId)
                        || (snap.localSlot >= 0 && snap.localSlot < CoopShmBridge.MAX_MEMBERS && m.slot == snap.localSlot);
                if (isLoc) continue;
                if (m.hasDistance() && (nearestRemote == null || m.distanceM < nearestRemote.distanceM)) {
                    nearestRemote = m;
                }
                if (!snap.localDowned && m.downed) {
                    if (snap.reviveTargetId != 0L && m.playerId == snap.reviveTargetId) {
                        downedAlly = m;
                    } else if (downedAlly == null || (m.hasDistance() && (!downedAlly.hasDistance() || m.distanceM < downedAlly.distanceM))) {
                        downedAlly = m;
                    }
                }
            }
        }
        if (downedAlly == null) {
            reviveQuickTargetId = 0L;
            reviveQuickBtn.setVisibility(View.GONE);
        } else {
            reviveQuickTargetId = downedAlly.playerId;
            String dName = downedAlly.name.isEmpty() ? ("P" + (downedAlly.slot + 1)) : downedAlly.name;
            reviveQuickBtn.setVisibility(View.VISIBLE);
            if (snap.reviveTargetId == downedAlly.playerId) {
                reviveQuickBtn.setText("\u271A " + dName + " \u2026 " + snap.reviveProgressPct + "%");
            } else {
                String loc = "";
                if (downedAlly.hasDistance()) {
                    String arr = downedAlly.bearingArrow();
                    loc = arr.isEmpty() ? (" (" + downedAlly.distanceM + "m)") : (" (" + arr + " " + downedAlly.distanceM + "m)");
                }
                reviveQuickBtn.setText(tr("\u271A " + dName + " wiederbeleben" + loc, "\u271A Revive " + dName + loc));
            }
        }

        if (hasHud && snap.connState == CoopShmBridge.CONN_CONNECTED) {
            StringBuilder badge = new StringBuilder("\u25C7 CO-OP ");
            badge.append(Math.max(1, activeCount)).append("/4");
            if (nearestRemote != null && nearestRemote.hasDistance()) {
                String arr = nearestRemote.bearingArrow();
                badge.append(" \u00B7 ");
                if (!arr.isEmpty()) badge.append(arr).append(' ');
                badge.append(nearestRemote.distanceM).append('m');
            }
            if (anySpeaking) badge.append(" \uD83C\uDF99");
            else if (ve != null && ve.isMuted() && curVoiceMode != Se64ConfigStore.VoiceMode.OFF) badge.append(" \uD83D\uDD07");
            if (unreadChat > 0L) badge.append(" \uD83D\uDCAC").append(unreadChat);
            handleBtn.setText(badge.toString());
            handleBtn.setBackground(Se64SkyrimTheme.medallionBg(density, anySpeaking || unreadChat > 0L));
        } else {
            handleBtn.setText("\u25C7 CO-OP ...");
            handleBtn.setBackground(Se64SkyrimTheme.medallionBg(density, false));
        }
        updateHandleAlpha(anySpeaking || unreadChat > 0L);

        if (!menuOpen) return;
        refreshVoiceQuickBar();
        if (activeTab == 2) {
            refreshToolsUi();
            return;
        }
        if (activeTab != 0) return;

        if (!hasHud) {
            coopStatusText.setText(tr("VERBINDE MIT SERVER...", "CONNECTING TO SERVER..."));
            return;
        }
        String st = snap.connState == CoopShmBridge.CONN_CONNECTED ? tr("VERBUNDEN", "CONNECTED")
                : snap.connState == CoopShmBridge.CONN_CONNECTING ? tr("VERBINDE...", "CONNECTING...")
                : snap.connState == CoopShmBridge.CONN_ERROR ? tr("FEHLER", "ERROR") : "OFFLINE";
        String world = snap.worldName.isEmpty() ? "tamriel" : snap.worldName;
        StringBuilder statusSb = new StringBuilder();
        statusSb.append(String.format(Locale.US, "%s  \u00B7  %s  \u00B7  %d/4", st, world, Math.max(1, activeCount)));
        if (snap.connState == CoopShmBridge.CONN_CONNECTED) {
            if (snap.rttMs > 0) statusSb.append("  \u00B7  ").append(snap.rttMs).append(" ms");
            if (snap.localSlot >= 0 && snap.localSlot < CoopShmBridge.MAX_MEMBERS) {
                statusSb.append("  \u00B7  P").append(snap.localSlot + 1);
            }
            if (snap.snapshotRev > 0) {
                statusSb.append("  \u00B7  Rev ").append(snap.snapshotRev);
            }
        }
        long nowHostMs = System.currentTimeMillis();
        if (cachedServerHost.isEmpty() || nowHostMs - cachedServerHostAtMs > 5000L) {
            cachedServerHostAtMs = nowHostMs;
            CoopSidecarManager.CoopConfig cc = CoopSidecarManager.readCoopConfig(runDir);
            CoopSidecarManager.ParsedInvite pi = CoopSidecarManager.parseInviteUri(cc.inviteUri);
            cachedServerHost = (pi != null) ? (pi.host + ":" + pi.port) : "";
        }
        if (!cachedServerHost.isEmpty()) {
            statusSb.append("\n\uD83D\uDD12 TLS 1.3  \u00B7  ").append(cachedServerHost);
        }
        if (snap.pendingGrants > 0) statusSb.append(tr("\nBeute: +", "\nLoot: +")).append(snap.pendingGrants);
        if (!snap.errorText.isEmpty()) statusSb.append("\n").append(snap.errorText);
        coopStatusText.setText(statusSb.toString());
        if (coopFollowBtn != null) {
            boolean showFollow = (snap.joinOfferActive || snap.leashActive) && !snap.isLocalAuthority();
            coopFollowBtn.setVisibility(showFollow ? View.VISIBLE : View.GONE);
            if (showFollow) {
                coopFollowBtn.setText(!snap.joinOfferLeadName.isEmpty()
                        ? ("\u21AA " + snap.joinOfferLeadName.toUpperCase(Locale.US) + tr(" FOLGEN", " — FOLLOW"))
                        : tr("\u21AA GRUPPE FOLGEN", "\u21AA FOLLOW GROUP"));
            }
        }
        if (coopSaveCkptBtn != null) {
            boolean showCkpt = snap.connState == CoopShmBridge.CONN_CONNECTED && snap.isLocalAuthority();
            coopSaveCkptBtn.setVisibility(showCkpt ? View.VISIBLE : View.GONE);
            if (showCkpt) {
                coopSaveCkptBtn.setText(tr("WELT-CHECKPOINT SPEICHERN (AUTO 5 MIN)", "SAVE WORLD CHECKPOINT (AUTO 5 MIN)"));
            }
        }

        /* Build compact signature so we only rebuild player cards when telemetry/voice changes */
        StringBuilder sig = new StringBuilder();
        for (int i = 0; i < CoopShmBridge.MAX_MEMBERS; i++) {
            CoopShmBridge.Member m = snap.members[i];
            if (!m.online) continue;
            boolean spk = ve != null && (
                    (m.slot == snap.localSlot && ve.isLocalTransmitting())
                    || (m.slot != snap.localSlot && ve.isSlotSpeaking(m.slot)));
            boolean sm = ve != null && ve.isSlotMuted(m.slot);
            int sv = ve != null ? ve.getSlotVolumePct(m.slot) : 100;
            sig.append(m.slot).append(':').append(m.name).append(':').append(m.healthPct)
                    .append(':').append(m.bearingOctant).append(':').append(m.distanceM).append(':').append(m.statusFlags)
                    .append(':').append(m.downed ? 1 : 0).append(':').append(snap.reviveTargetId == m.playerId ? snap.reviveProgressPct : -1).append(':').append(spk ? 1 : 0)
                    .append(':').append(sm ? 1 : 0).append(':').append(sv).append('|');
        }
        String newSig = sig.toString();
        if (!newSig.equals(lastPartyRenderSig)) {
            lastPartyRenderSig = newSig;
            renderPartyCards(ve);
        }

        if (snap.chatTotalSeq != lastChatSeq) {
            lastChatSeq = snap.chatTotalSeq;
            coopChatLines.removeAllViews();
            if (snap.chatCount == 0) {
                TextView empty = new TextView(getContext());
                empty.setText(tr("Noch keine Nachrichten.", "No messages yet."));
                empty.setTextColor(Se64SkyrimTheme.TEXT_MUTED);
                empty.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10.5f);
                coopChatLines.addView(empty);
            } else {
                for (int i = 0; i < snap.chatCount && i < CoopShmBridge.CHAT_RING; i++) {
                    CoopShmBridge.ChatMessage cm = snap.chatRing[i];
                    if (cm == null || cm.text == null || cm.text.isEmpty()) continue;
                    TextView line = new TextView(getContext());
                    String who = (cm.senderName == null || cm.senderName.isEmpty()) ? "System" : cm.senderName;
                    line.setText(who + ": " + cm.text);
                    line.setTextColor(Se64SkyrimTheme.TEXT_PRIMARY);
                    line.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10.5f);
                    coopChatLines.addView(line);
                }
                coopChatScroll.post(() -> coopChatScroll.fullScroll(View.FOCUS_DOWN));
            }
        }
    }

    private void renderPartyCards(Se64VoiceEngine ve) {
        coopPartyBox.removeAllViews();
        int shown = 0;
        for (int i = 0; i < CoopShmBridge.MAX_MEMBERS; i++) {
            CoopShmBridge.Member m = snap.members[i];
            if (!m.online) continue;
            shown++;
            final int slot = m.slot;
            boolean isLocal = (snap.localPlayerId != 0 && m.playerId == snap.localPlayerId)
                    || (snap.localSlot >= 0 && snap.localSlot < CoopShmBridge.MAX_MEMBERS && m.slot == snap.localSlot);
            boolean speaking = ve != null && (isLocal ? ve.isLocalTransmitting() : ve.isSlotSpeaking(slot));

            LinearLayout card = new LinearLayout(getContext());
            card.setOrientation(LinearLayout.VERTICAL);
            card.setPadding(dp(8), dp(6), dp(8), dp(6));
            card.setBackground(Se64SkyrimTheme.insetBg(
                    density, speaking ? 0xFF4CD980 : Se64SkyrimTheme.BORDER_DIM));

            /* Top line: name + speaking icon + HP bar */
            LinearLayout topRow = new LinearLayout(getContext());
            topRow.setOrientation(LinearLayout.HORIZONTAL);
            topRow.setGravity(Gravity.CENTER_VERTICAL);

            String role = m.role == CoopShmBridge.ROLE_AUTHORITY ? " \u2605" : "";
            String youTag = isLocal ? tr(" (Du)", " (You)") : "";
            String spkTag = speaking ? " \uD83C\uDF99" : "";
            TextView nameTv = new TextView(getContext());
            nameTv.setText("P" + (slot + 1) + " " + (m.name.isEmpty() ? tr("Spieler ", "Player ") + (i + 1) : m.name)
                    + youTag + role + spkTag);
            nameTv.setTextColor(speaking ? 0xFF7CF5A8 : (isLocal ? Se64SkyrimTheme.TEXT_GOLD : Se64SkyrimTheme.TEXT_BRIGHT));
            nameTv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11f);
            nameTv.setTypeface(null, (isLocal || speaking) ? Typeface.BOLD : Typeface.NORMAL);
            nameTv.setSingleLine(true);
            nameTv.setEllipsize(TextUtils.TruncateAt.END);
            topRow.addView(nameTv, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));

            int hp = (m.hasTelemetry() && m.healthPct != CoopShmBridge.HP_UNKNOWN)
                    ? Math.max(0, Math.min(100, m.healthPct)) : 100;
            FrameLayout barFrame = new FrameLayout(getContext());
            barFrame.setBackground(Se64SkyrimTheme.insetBg(density, Se64SkyrimTheme.BORDER_IRON));
            View barFill = new View(getContext());
            barFill.setBackgroundColor(m.downed ? 0xFF702222 : 0xFF9C2B2B);
            barFrame.addView(barFill, new FrameLayout.LayoutParams(
                    Math.max(1, Math.round(dp(56) * (hp / 100f))), dp(6)));
            LinearLayout.LayoutParams bLp = new LinearLayout.LayoutParams(dp(58), dp(8));
            bLp.leftMargin = dp(6);
            topRow.addView(barFrame, bLp);
            card.addView(topRow, matchWrap());

            /* Detail line: HP / distance / state */
            StringBuilder detail = new StringBuilder();
            if (m.downed) detail.append(tr("\u2620 Am Boden", "\u2620 Downed"));
            else if (m.hasTelemetry() && m.healthPct != CoopShmBridge.HP_UNKNOWN) detail.append("HP ").append(hp).append('%');
            else detail.append("Online");
            if (m.rttMs > 0) detail.append(" \u00B7 ").append(m.rttMs).append(" ms");
            if (!isLocal) {
                if (m.hasDistance()) {
                    String arr = m.bearingArrow();
                    detail.append(" \u00B7 ");
                    if (!arr.isEmpty()) detail.append(arr).append(' ');
                    detail.append(m.distanceM).append(" m");
                }
                else if (m.hasTelemetry() && !m.sameCell()) detail.append(m.inInterior() ? tr(" \u00B7 Innen", " \u00B7 Interior") : tr(" \u00B7 Fern", " \u00B7 Far"));
            }
            if (m.sneaking()) detail.append(tr(" \u00B7 Fl\u00FCstert", " \u00B7 Whisper"));
            if (m.inDialogue()) detail.append(tr(" \u00B7 Dialog", " \u00B7 Dialogue"));

            TextView detailTv = new TextView(getContext());
            detailTv.setText(detail.toString());
            detailTv.setTextColor(m.downed ? Se64SkyrimTheme.STATUS_ERR : Se64SkyrimTheme.TEXT_MUTED);
            detailTv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 9.8f);
            card.addView(detailTv, topLp(2));

            if (!isLocal && !snap.localDowned && m.playerId != 0L) {
                final long targetPid = m.playerId;
                final String pName = m.name.isEmpty() ? ("P" + (slot + 1)) : m.name;
                LinearLayout actRow = new LinearLayout(getContext());
                actRow.setOrientation(LinearLayout.HORIZONTAL);
                actRow.setGravity(Gravity.CENTER_VERTICAL);

                Button tpBtn = makeCompactBtn(getContext(),
                        tr("\u2316 Zu " + pName, "\u2316 To " + pName));
                tpBtn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 9.5f);
                tpBtn.setTextColor(Se64SkyrimTheme.TEXT_GOLD);
                tpBtn.setOnClickListener(v -> {
                    if (shm.sendTeleportToPlayer(targetPid)) {
                        tpBtn.setText(tr("\u2316 Teleport...", "\u2316 Teleporting..."));
                        setMenuOpen(false);
                    }
                });
                actRow.addView(tpBtn, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));

                if (m.downed) {
                    Button revBtn = makeCompactBtn(getContext(),
                            (snap.reviveTargetId == targetPid)
                                    ? ("\u271A " + snap.reviveProgressPct + "%")
                                    : tr("\u271A WIEDERBELEBEN", "\u271A REVIVE"));
                    revBtn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 9.5f);
                    revBtn.setTextColor(0xFFE8FFF0);
                    revBtn.setBackground(Se64SkyrimTheme.insetBg(density, 0xFF6BE89C));
                    revBtn.setOnClickListener(v -> {
                        if (shm.sendReviveAlly(targetPid)) {
                            revBtn.setText(tr("\u271A ...", "\u271A ..."));
                        }
                    });
                    LinearLayout.LayoutParams rLp = new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
                    rLp.leftMargin = dp(4);
                    actRow.addView(revBtn, rLp);
                }
                card.addView(actRow, topLp(4));
            }

            /* Per-player Mute & Volume controls for remote teammates (kills same-room echo!) */
            if (!isLocal && ve != null && slot >= 0 && slot < Se64VoiceEngine.MAX_SLOTS) {
                LinearLayout audioRow = new LinearLayout(getContext());
                audioRow.setOrientation(LinearLayout.HORIZONTAL);
                audioRow.setGravity(Gravity.CENTER_VERTICAL);

                boolean slotMuted = ve.isSlotMuted(slot);
                int slotVol = ve.getSlotVolumePct(slot);
                Button muteBtn = makeCompactBtn(getContext(), slotMuted ? tr("\uD83D\uDD07 Stumm", "\uD83D\uDD07 Muted") : "\uD83D\uDD0A " + slotVol + "%");
                muteBtn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 9.5f);
                styleToggle(muteBtn, !slotMuted);
                muteBtn.setOnClickListener(v -> {
                    ve.toggleSlotMute(slot);
                    lastPartyRenderSig = "";
                    refreshLiveState();
                });
                audioRow.addView(muteBtn, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));

                Button minusBtn = makeCompactBtn(getContext(), "\u2212");
                minusBtn.setOnClickListener(v -> {
                    ve.adjustSlotVolumePct(slot, -25);
                    lastPartyRenderSig = "";
                    refreshLiveState();
                });
                LinearLayout.LayoutParams mLp = new LinearLayout.LayoutParams(
                        LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT);
                mLp.leftMargin = dp(4);
                audioRow.addView(minusBtn, mLp);

                Button plusBtn = makeCompactBtn(getContext(), "+");
                plusBtn.setOnClickListener(v -> {
                    ve.adjustSlotVolumePct(slot, +25);
                    lastPartyRenderSig = "";
                    refreshLiveState();
                });
                LinearLayout.LayoutParams pLp = new LinearLayout.LayoutParams(
                        LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT);
                pLp.leftMargin = dp(4);
                audioRow.addView(plusBtn, pLp);

                card.addView(audioRow, topLp(4));
            }

            /* Player-to-player Item Trade action for remote teammates */
            if (!isLocal && m.playerId > 0L) {
                final long targetPid = m.playerId;
                final String targetName = m.name.isEmpty() ? ("P" + (slot + 1)) : m.name;
                Button tradeBtn = Se64SkyrimTheme.makePrimaryButton(getContext(), density,
                        tr("\u21C4 Item geben", "\u21C4 Give Item"));
                tradeBtn.setMinimumHeight(dp(28));
                tradeBtn.setMinHeight(dp(28));
                tradeBtn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10f);
                tradeBtn.setPadding(dp(8), dp(2), dp(8), dp(2));
                tradeBtn.setOnClickListener(v -> openTradeItemDialog(targetPid, targetName));
                card.addView(tradeBtn, topLp(4));
            }

            LinearLayout.LayoutParams rlp = matchWrap();
            if (coopPartyBox.getChildCount() > 0) rlp.topMargin = dp(4);
            coopPartyBox.addView(card, rlp);
        }
        if (shown == 0) {
            TextView empty = new TextView(getContext());
            empty.setText(tr("Warte auf Mitspieler...", "Waiting for teammates..."));
            empty.setTextColor(Se64SkyrimTheme.TEXT_MUTED);
            empty.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10.5f);
            empty.setPadding(dp(4), dp(4), dp(4), dp(4));
            coopPartyBox.addView(empty);
        }
    }

    private static final class TradeInvItem {
        final int formId;
        final int count;
        final String name;
        TradeInvItem(int formId, int count, String name) {
            this.formId = formId;
            this.count = count;
            this.name = name;
        }
    }

    private List<TradeInvItem> readLocalTradeInventory() {
        List<TradeInvItem> out = new ArrayList<>();
        File invFile = new File(runDir, "coop-inv.json");
        if (!invFile.isFile() || invFile.length() <= 0L || invFile.length() > 131072L) {
            return out;
        }
        try (FileInputStream fis = new FileInputStream(invFile)) {
            byte[] data = new byte[(int) invFile.length()];
            int off = 0;
            while (off < data.length) {
                int r = fis.read(data, off, data.length - off);
                if (r <= 0) break;
                off += r;
            }
            JSONObject root = new JSONObject(new String(data, 0, off, StandardCharsets.UTF_8));
            JSONArray arr = root.optJSONArray("items");
            if (arr != null) {
                for (int i = 0; i < arr.length(); i++) {
                    JSONObject o = arr.optJSONObject(i);
                    if (o == null) continue;
                    String fidHex = o.optString("fid", "");
                    int cnt = o.optInt("cnt", 0);
                    String nm = o.optString("name", "").trim();
                    if (fidHex.isEmpty() || cnt <= 0 || nm.isEmpty()) continue;
                    int fid = (int) Long.parseLong(fidHex, 16);
                    if (fid != 0) out.add(new TradeInvItem(fid, cnt, nm));
                }
            }
        } catch (Throwable t) {
            Log.w(TAG, "readLocalTradeInventory failed: " + t.getMessage());
        }
        Collections.sort(out, (a, b) -> {
            if (a.formId == 0x0000000f && b.formId != 0x0000000f) return -1;
            if (b.formId == 0x0000000f && a.formId != 0x0000000f) return 1;
            return a.name.compareToIgnoreCase(b.name);
        });
        return out;
    }

    private void openTradeItemDialog(long targetPid, String targetName) {
        Context ctx = getContext();
        List<TradeInvItem> items = readLocalTradeInventory();
        if (items.isEmpty()) {
            Toast.makeText(ctx,
                    tr("Inventar noch nicht geladen \u2014 kurz im Spiel warten.",
                       "Inventory not loaded yet \u2014 wait a moment in-game."),
                    Toast.LENGTH_SHORT).show();
            return;
        }
        LinearLayout box = new LinearLayout(ctx);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setPadding(dp(12), dp(8), dp(12), dp(8));
        box.setBackgroundColor(0xFF101318);

        ScrollView sv = new ScrollView(ctx);
        LinearLayout list = new LinearLayout(ctx);
        list.setOrientation(LinearLayout.VERTICAL);
        sv.addView(list);
        box.addView(sv, new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, dp(260)));

        AlertDialog dlg = new AlertDialog.Builder(ctx)
                .setTitle(tr("\u21C4 Item geben an ", "\u21C4 Give Item to ") + targetName)
                .setView(box)
                .setNegativeButton(tr("Abbrechen", "Cancel"), null)
                .create();

        for (TradeInvItem item : items) {
            Button row = Se64SkyrimTheme.makeSecondaryButton(ctx, density,
                    item.name + "  (x" + item.count + ")");
            row.setGravity(Gravity.START | Gravity.CENTER_VERTICAL);
            row.setMinimumHeight(dp(34));
            row.setMinHeight(dp(34));
            row.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11.5f);
            row.setPadding(dp(10), dp(4), dp(10), dp(4));
            row.setOnClickListener(v -> {
                dlg.dismiss();
                if (item.count == 1) {
                    sendTradeItemNow(targetPid, targetName, item, 1);
                } else {
                    openTradeQtyDialog(targetPid, targetName, item);
                }
            });
            LinearLayout.LayoutParams rlp = matchWrap();
            rlp.topMargin = dp(4);
            list.addView(row, rlp);
        }
        dlg.show();
    }

    private void openTradeQtyDialog(long targetPid, String targetName, TradeInvItem item) {
        Context ctx = getContext();
        List<Integer> qtys = new ArrayList<>();
        qtys.add(1);
        if (item.count >= 5) qtys.add(5);
        if (item.count >= 10) qtys.add(10);
        if (item.count >= 25) qtys.add(25);
        if (!qtys.contains(item.count)) qtys.add(item.count);

        String[] labels = new String[qtys.size()];
        for (int i = 0; i < qtys.size(); i++) {
            int q = qtys.get(i);
            labels[i] = (q == item.count)
                    ? (q + "x  (" + tr("Alle", "All") + ")")
                    : (q + "x");
        }
        new AlertDialog.Builder(ctx)
                .setTitle(item.name + "  \u2192  " + targetName)
                .setItems(labels, (d, which) -> sendTradeItemNow(targetPid, targetName, item, qtys.get(which)))
                .setNegativeButton(tr("Abbrechen", "Cancel"), null)
                .show();
    }

    private void sendTradeItemNow(long targetPid, String targetName, TradeInvItem item, int qty) {
        if (shm.sendGiveItem(targetPid, item.formId, qty, item.name)) {
            Toast.makeText(getContext(),
                    "\u21C4 " + qty + "x " + item.name + " \u2192 " + targetName,
                    Toast.LENGTH_SHORT).show();
        }
    }

    /** Handles Gamepad navigation while the Side-Drawer is open. */
    boolean handleGamepadKey(KeyEvent ev) {
        if (!menuOpen) return false;
        int code = ev.getKeyCode();
        if (ev.getAction() == KeyEvent.ACTION_DOWN) {
            if (code == KeyEvent.KEYCODE_BUTTON_B || code == KeyEvent.KEYCODE_BACK || code == KeyEvent.KEYCODE_ESCAPE) {
                setMenuOpen(false);
                return true;
            }
            if (code == KeyEvent.KEYCODE_BUTTON_L1) {
                selectTab((activeTab + 2) % 3);
                return true;
            }
            if (code == KeyEvent.KEYCODE_BUTTON_R1) {
                selectTab((activeTab + 1) % 3);
                return true;
            }
            if (code == KeyEvent.KEYCODE_BUTTON_A || code == KeyEvent.KEYCODE_DPAD_CENTER) {
                View f = drawerPanel.findFocus();
                if (f != null) {
                    f.performClick();
                    return true;
                }
            }
            if (code == KeyEvent.KEYCODE_DPAD_UP || code == KeyEvent.KEYCODE_DPAD_DOWN
                    || code == KeyEvent.KEYCODE_DPAD_LEFT || code == KeyEvent.KEYCODE_DPAD_RIGHT) {
                int dir = (code == KeyEvent.KEYCODE_DPAD_UP) ? View.FOCUS_UP
                        : (code == KeyEvent.KEYCODE_DPAD_DOWN) ? View.FOCUS_DOWN
                        : (code == KeyEvent.KEYCODE_DPAD_LEFT) ? View.FOCUS_LEFT : View.FOCUS_RIGHT;
                View cur = drawerPanel.findFocus();
                View next = cur != null ? cur.focusSearch(dir) : tabBtns[activeTab];
                if (next != null && isDescendant(drawerPanel, next)) {
                    next.requestFocus();
                } else {
                    tabBtns[activeTab].requestFocus();
                }
                return true;
            }
        }
        return code == KeyEvent.KEYCODE_BUTTON_A || code == KeyEvent.KEYCODE_BUTTON_B
                || code == KeyEvent.KEYCODE_BUTTON_L1 || code == KeyEvent.KEYCODE_BUTTON_R1
                || code == KeyEvent.KEYCODE_DPAD_UP || code == KeyEvent.KEYCODE_DPAD_DOWN
                || code == KeyEvent.KEYCODE_DPAD_LEFT || code == KeyEvent.KEYCODE_DPAD_RIGHT;
    }

    private static boolean isDescendant(View root, View v) {
        View cur = v;
        while (cur != null) {
            if (cur == root) return true;
            if (cur.getParent() instanceof View) cur = (View) cur.getParent();
            else break;
        }
        return false;
    }

    void onMicPermissionResult() {
        refreshVoiceQuickBar();
        if (menuOpen && activeTab == 1) refreshControlsUi();
    }

    void openToTab(int tabIdx) {
        selectTab(tabIdx);
        setMenuOpen(true);
    }

    void toggleMenu() { setMenuOpen(!menuOpen); }

    void setMenuOpen(boolean open) {
        if (menuOpen == open && drawerPanel.getVisibility() == (open ? View.VISIBLE : View.GONE)) {
            return;
        }
        menuOpen = open;
        scrimView.setVisibility(open ? View.VISIBLE : View.GONE);
        if (open) {
            drawerPanel.setVisibility(View.VISIBLE);
            drawerPanel.setTranslationX(-drawerWidthPx);
            drawerPanel.animate().translationX(0f).setDuration(150).start();
            handleBtn.setAlpha(0.88f);
            if (activeTab == 0) populateCoopForm();
            else if (activeTab == 1) refreshControlsUi();
            else refreshToolsUi();
            refreshVoiceQuickBar();
            drawerPanel.post(() -> tabBtns[activeTab].requestFocus());
        } else {
            drawerPanel.animate().translationX(-drawerWidthPx).setDuration(130)
                    .withEndAction(() -> {
                        if (!menuOpen) drawerPanel.setVisibility(View.GONE);
                    }).start();
            lastHandlePulseMs = System.currentTimeMillis();
            updateHandleAlpha(false);
        }
    }

    boolean isMenuOpen() { return menuOpen; }

    void setActive(boolean nowActive) {
        active = nowActive;
        handler.removeCallbacks(pollTask);
        if (attached && active) handler.post(pollTask);
    }

    @Override protected void onAttachedToWindow() {
        super.onAttachedToWindow();
        attached = true;
        if (active) handler.post(pollTask);
    }

    @Override protected void onDetachedFromWindow() {
        attached = false;
        handler.removeCallbacks(pollTask);
        super.onDetachedFromWindow();
    }

    @Override public void close() {
        handler.removeCallbacks(pollTask);
        shm.close();
    }

    private LinearLayout.LayoutParams matchWrap() {
        return new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
    }

    private LinearLayout.LayoutParams topLp(int topDp) {
        LinearLayout.LayoutParams lp = matchWrap();
        lp.topMargin = dp(topDp);
        return lp;
    }

    private int dp(int v) { return Math.round(v * density); }
}

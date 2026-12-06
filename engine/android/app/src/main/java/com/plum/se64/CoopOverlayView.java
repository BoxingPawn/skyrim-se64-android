package com.plum.se64;

import android.app.AlertDialog;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Context;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.os.Handler;
import android.os.Looper;
import android.text.InputType;
import android.text.SpannableStringBuilder;
import android.text.Spanned;
import android.text.TextUtils;
import android.text.style.ForegroundColorSpan;
import android.text.style.StyleSpan;
import android.util.Log;
import android.util.TypedValue;
import android.view.DisplayCutout;
import android.view.Gravity;
import android.view.View;
import android.view.WindowInsets;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputMethodManager;
import android.widget.Button;
import android.widget.CheckBox;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import java.io.File;
import java.io.IOException;

/**
 * Touch-friendly native Android Co-op HUD & Baldur's Gate 3 Shared Dialogue overlay.
 *
 * <p>ONLY instantiated when {@code <runDir>/se64.coop} is present (zero solo overhead).
 * Polls {@code <runDir>/coop-hud.shm} at 10 Hz via {@link CoopShmBridge} and sends touch actions
 * into {@code <runDir>/coop-cmd.shm}. Non-interactive background areas pass touches cleanly through
 * to {@link Se64TouchControls} and {@code SDLSurface}.
 */
final class CoopOverlayView extends FrameLayout {
    private static final String TAG = "se64-coop-ui";
    private static final long POLL_INTERVAL_MS = 100L; /* 10 Hz */

    /* Palette aligned with Se64SkyrimTheme (Nordic obsidian, forged iron & antique brass) */
    private static final int COL_BG_CARD = Se64SkyrimTheme.BG_SURFACE;
    private static final int COL_BG_DRAWER = 0xF00A0B0E;
    private static final int COL_BG_DLG = 0xEB0A0B0E;
    private static final int COL_BORDER_GOLD = Se64SkyrimTheme.BORDER_GOLD;
    private static final int COL_BORDER_SLATE = Se64SkyrimTheme.BORDER_IRON;
    private static final int COL_TEXT_PRIMARY = Se64SkyrimTheme.TEXT_BRIGHT;
    private static final int COL_TEXT_MUTED = Se64SkyrimTheme.TEXT_MUTED;
    private static final int COL_TEXT_GOLD = Se64SkyrimTheme.TEXT_GOLD;
    private static final int COL_HP_GOOD = Se64SkyrimTheme.STATUS_OK;
    private static final int COL_HP_WARN = Se64SkyrimTheme.STATUS_WARN;
    private static final int COL_HP_CRIT = Se64SkyrimTheme.STATUS_ERR;
    private static final int COL_STATUS_CONN = Se64SkyrimTheme.STATUS_OK;
    private static final int COL_STATUS_WAIT = Se64SkyrimTheme.STATUS_WARN;
    private static final int COL_STATUS_ERR = Se64SkyrimTheme.STATUS_ERR;

    interface Host {
        void onCoopEnabled();
        void onCoopDisabled();
    }

    private final File runDir;
    private final File socketDir;
    private final Host host;
    private final CoopShmBridge shm;
    private final CoopShmBridge.HudSnapshot snap = new CoopShmBridge.HudSnapshot();
    private final Handler handler = new Handler(Looper.getMainLooper());
    private final float density;
    private final boolean de;

    private String tr(String deText, String enText) {
        return de ? deText : enText;
    }

    private boolean attached;
    private boolean active;
    private boolean chatOpen;
    private boolean menuOpen;
    /* Wave 25: Default ON — Skyrim natively renders notifications, partner crosshair names, A/E revive & MessageBoxMenu. */
    private boolean nativeUiMode = true;
    private long lastSeenChatSeq;
    private long lastRenderedHudSeq = -1L;

    /* Top-right compact cluster: chat toggle + roster pill + quick-join + downed + popovers */
    private final LinearLayout topRightBox;
    private final TextView rosterPill;
    private final TextView chatToggleBtn;
    private final TextView dlgQuickJoinPill;
    private final TextView followGroupPill;
    private final TextView reviveAllyBtn;
    private long reviveAllyTargetId = 0L;
    private final LinearLayout downedRow;
    private final TextView downedPill;
    private final TextView giveUpBtn;

    /* Co-op Menü / Status Popover (toggled by tapping Roster Pill) */
    private final LinearLayout menuPopover;
    private final TextView menuSummaryText;
    private final LinearLayout menuMembersBox;
    private final TextView saveCheckpointBtn;

    /* Top-center leash warning pill & trade toast pill */
    private final TextView leashPill;
    private final TextView tradeToastPill;
    private long lastTradeToastSeq = -1L;
    private final Runnable hideTradeToastTask = new Runnable() {
        @Override public void run() {
            if (tradeToastPill != null) tradeToastPill.setVisibility(View.GONE);
        }
    };

    /* Collapsible chat drawer */
    private final LinearLayout chatDrawer;
    private final LinearLayout chatLinesBox;
    private final ScrollView chatScroll;
    private final EditText chatInput;

    /* Bottom-center BG3 shared dialogue panel */
    private final LinearLayout dlgPanel;
    private final TextView dlgHeaderText;
    private final TextView dlgListenBtn;
    private final TextView dlgSubtitleText;
    private final ScrollView dlgChoicesScroll;
    private final LinearLayout dlgChoicesBox;
    private final TextView dlgSpeakerVotesText;

    private final Runnable pollTask = new Runnable() {
        @Override
        public void run() {
            if (!attached || !active) return;
            if (shm.readHud(snap)) {
                if (snap.seq != lastRenderedHudSeq || lastRenderedHudSeq < 0L) {
                    lastRenderedHudSeq = snap.seq;
                    renderSnapshot(snap);
                }
            }
            handler.postDelayed(this, POLL_INTERVAL_MS);
        }
    };

    CoopOverlayView(Context context, File runDir, File socketDir, Host host) {
        super(context);
        this.runDir = runDir;
        this.socketDir = socketDir != null ? socketDir : runDir;
        this.host = host;
        this.shm = new CoopShmBridge(runDir);
        this.density = getResources().getDisplayMetrics().density;
        this.de = Se64I18n.isGerman(context);

        setFocusable(false);
        setClickable(false);

        /* --- 1. Top-Center Leash Warning Pill --- */
        leashPill = new TextView(context);
        leashPill.setTextColor(0xFFFFE4B5);
        leashPill.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13f);
        leashPill.setTypeface(Typeface.create("sans-serif-medium", Typeface.BOLD));
        leashPill.setPadding(dp(14), dp(7), dp(14), dp(7));
        leashPill.setBackground(pillBg(0xE04A1C12, 0xFFE8A848, 12));
        leashPill.setVisibility(View.GONE);
        LayoutParams leashLp = new LayoutParams(LayoutParams.WRAP_CONTENT, LayoutParams.WRAP_CONTENT);
        leashLp.gravity = Gravity.TOP | Gravity.CENTER_HORIZONTAL;
        leashLp.topMargin = dp(10);
        addView(leashPill, leashLp);

        /* --- 1b. Top-Center Trade Confirmation Toast Pill (auto-hides after 4.5s) --- */
        tradeToastPill = new TextView(context);
        tradeToastPill.setTextColor(0xFFFFF3CC);
        tradeToastPill.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13f);
        tradeToastPill.setTypeface(Typeface.SERIF, Typeface.BOLD);
        tradeToastPill.setPadding(dp(16), dp(7), dp(16), dp(7));
        tradeToastPill.setBackground(pillBg(0xE81A241E, COL_BORDER_GOLD, 12));
        tradeToastPill.setVisibility(View.GONE);
        LayoutParams toastLp = new LayoutParams(LayoutParams.WRAP_CONTENT, LayoutParams.WRAP_CONTENT);
        toastLp.gravity = Gravity.TOP | Gravity.CENTER_HORIZONTAL;
        toastLp.topMargin = dp(36);
        addView(tradeToastPill, toastLp);

        /* --- 2. Top-Right Party Roster Pill + Chat Toggle + Quick-Join + Downed + Popovers --- */
        /* CRITICAL LAYOUT INVARIANT: topRightBox uses WRAP_CONTENT inside FrameLayout (widthMode=AT_MOST).
         * Every direct child MUST have explicit WRAP_CONTENT or fixed dp width (NEVER default MATCH_PARENT
         * from LinearLayout.generateDefaultLayoutParams()), otherwise AOSP LinearLayout.measureVertical()
         * collapses maxWidth to alternativeMaxWidth=0 whenever any sibling is WRAP_CONTENT with 0 width! */
        topRightBox = new LinearLayout(context);
        topRightBox.setOrientation(LinearLayout.VERTICAL);
        topRightBox.setGravity(Gravity.END);
        LayoutParams trLp = new LayoutParams(LayoutParams.WRAP_CONTENT, LayoutParams.WRAP_CONTENT);
        trLp.gravity = Gravity.TOP | Gravity.END;
        trLp.topMargin = dp(10);
        trLp.rightMargin = dp(12);
        addView(topRightBox, trLp);

        LinearLayout topRow = new LinearLayout(context);
        topRow.setOrientation(LinearLayout.HORIZONTAL);
        topRow.setGravity(Gravity.TOP | Gravity.END);
        /* Co-op status, party roster & chat now live inside Se64InGameMenuOverlay (Tab 0: MEHRSPIELER)
         * so nothing permanently blocks the top-right gameplay screen. Only transient gameplay alerts
         * (BG3 quick-join, downed/bleedout, leash warning, shared dialogue) appear when active. */
        topRow.setVisibility(View.GONE);
        LinearLayout.LayoutParams topRowLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        topRowLp.gravity = Gravity.END;
        topRightBox.addView(topRow, topRowLp);

        chatToggleBtn = new TextView(context);
        chatToggleBtn.setText("Chat");
        chatToggleBtn.setTextColor(COL_TEXT_PRIMARY);
        chatToggleBtn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f);
        chatToggleBtn.setTypeface(Typeface.create("sans-serif-medium", Typeface.BOLD));
        chatToggleBtn.setGravity(Gravity.CENTER);
        chatToggleBtn.setMinHeight(dp(34));
        chatToggleBtn.setPadding(dp(11), dp(6), dp(11), dp(6));
        chatToggleBtn.setBackground(pillBg(0xD8181D29, COL_BORDER_SLATE, 10));
        chatToggleBtn.setOnClickListener(v -> toggleChatDrawer());
        LinearLayout.LayoutParams chatBtnLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        chatBtnLp.rightMargin = dp(6);
        topRow.addView(chatToggleBtn, chatBtnLp);

        rosterPill = new TextView(context);
        rosterPill.setTextColor(COL_TEXT_PRIMARY);
        rosterPill.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11.5f);
        rosterPill.setLineSpacing(dp(2), 1f);
        rosterPill.setMinHeight(dp(34));
        rosterPill.setPadding(dp(11), dp(6), dp(11), dp(6));
        rosterPill.setBackground(pillBg(COL_BG_CARD, COL_BORDER_GOLD, 10));
        rosterPill.setOnClickListener(v -> toggleMenuPopover());
        rosterPill.setOnLongClickListener(v -> {
            closePopovers();
            showSetupDialog(getContext(), runDir, socketDir, host, shm);
            return true;
        });
        LinearLayout.LayoutParams rosterLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        topRow.addView(rosterPill, rosterLp);

        /* BG3 "Zuhören" Quick-Join Pill (shown when teammate is in dialogue and local player hid panel) */
        dlgQuickJoinPill = new TextView(context);
        dlgQuickJoinPill.setTextColor(0xFFFFF0C8);
        dlgQuickJoinPill.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12.5f);
        dlgQuickJoinPill.setTypeface(Typeface.create("sans-serif-medium", Typeface.BOLD));
        dlgQuickJoinPill.setGravity(Gravity.CENTER);
        dlgQuickJoinPill.setMinHeight(dp(34));
        dlgQuickJoinPill.setPadding(dp(12), dp(6), dp(12), dp(6));
        dlgQuickJoinPill.setBackground(pillBg(0xEE3C2B10, 0xFFE6C882, 10));
        dlgQuickJoinPill.setVisibility(View.GONE);
        dlgQuickJoinPill.setOnClickListener(v -> {
            if (shm.sendBg3ListenToggle(true)) {
                dlgQuickJoinPill.setText(tr("Zuh\u00F6ren...", "Listening..."));
            }
        });
        LinearLayout.LayoutParams quickJoinLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        quickJoinLp.gravity = Gravity.END;
        quickJoinLp.topMargin = dp(6);
        topRightBox.addView(dlgQuickJoinPill, quickJoinLp);

        /* Load-Door / Leash "Gruppe folgen" Action Pill (shown on JoinGroupOffer or Leash) */
        followGroupPill = new TextView(context);
        followGroupPill.setTextColor(0xFFFFF3CC);
        followGroupPill.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12.5f);
        followGroupPill.setTypeface(Typeface.create("sans-serif-medium", Typeface.BOLD));
        followGroupPill.setGravity(Gravity.CENTER);
        followGroupPill.setMinHeight(dp(34));
        followGroupPill.setPadding(dp(12), dp(6), dp(12), dp(6));
        followGroupPill.setBackground(pillBg(0xEE223B26, 0xFFE6C882, 10));
        followGroupPill.setVisibility(View.GONE);
        followGroupPill.setOnClickListener(v -> {
            if (shm.sendFollowGroup()) {
                followGroupPill.setText(tr("Folge Gruppe...", "Following Group..."));
            }
        });
        LinearLayout.LayoutParams followLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        followLp.gravity = Gravity.END;
        followLp.topMargin = dp(6);
        topRightBox.addView(followGroupPill, followLp);

        /* Interactive Ally Revive Pill (shown whenever a remote teammate is downed) */
        reviveAllyBtn = new TextView(context);
        reviveAllyBtn.setTextColor(0xFFE8FFF0);
        reviveAllyBtn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12.5f);
        reviveAllyBtn.setTypeface(Typeface.create("sans-serif-medium", Typeface.BOLD));
        reviveAllyBtn.setGravity(Gravity.CENTER);
        reviveAllyBtn.setMinHeight(dp(36));
        reviveAllyBtn.setPadding(dp(12), dp(6), dp(12), dp(6));
        reviveAllyBtn.setBackground(pillBg(0xEE18472A, 0xFF6BE89C, 10));
        reviveAllyBtn.setVisibility(View.GONE);
        reviveAllyBtn.setOnClickListener(v -> {
            if (reviveAllyTargetId != 0L && shm.sendReviveAlly(reviveAllyTargetId)) {
                reviveAllyBtn.setText(tr("\u271A Belebe wieder...", "\u271A Reviving..."));
            }
        });
        LinearLayout.LayoutParams revLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        revLp.gravity = Gravity.END;
        revLp.topMargin = dp(6);
        topRightBox.addView(reviveAllyBtn, revLp);

        /* Downed / Bleedout row (GONE unless local player is downed) */
        downedRow = new LinearLayout(context);
        downedRow.setOrientation(LinearLayout.HORIZONTAL);
        downedRow.setGravity(Gravity.END | Gravity.CENTER_VERTICAL);
        downedRow.setVisibility(View.GONE);
        LinearLayout.LayoutParams downedRowLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        downedRowLp.gravity = Gravity.END;
        downedRowLp.topMargin = dp(5);
        topRightBox.addView(downedRow, downedRowLp);

        downedPill = new TextView(context);
        downedPill.setTextColor(Color.WHITE);
        downedPill.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f);
        downedPill.setTypeface(Typeface.create("sans-serif-medium", Typeface.BOLD));
        downedPill.setPadding(dp(10), dp(6), dp(10), dp(6));
        downedPill.setBackground(pillBg(0xE68B1A1A, 0xFFFF6B6B, 10));
        downedPill.setVisibility(View.GONE);
        downedRow.addView(downedPill, new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT));

        giveUpBtn = new TextView(context);
        giveUpBtn.setText(tr("Aufgeben", "Give Up"));
        giveUpBtn.setTextColor(0xFFFFEAEA);
        giveUpBtn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f);
        giveUpBtn.setTypeface(Typeface.create("sans-serif-medium", Typeface.BOLD));
        giveUpBtn.setPadding(dp(10), dp(6), dp(10), dp(6));
        giveUpBtn.setBackground(pillBg(0xE6551414, 0xFFFF9E9E, 10));
        giveUpBtn.setVisibility(View.GONE);
        giveUpBtn.setOnClickListener(v -> {
            if (shm.sendGiveUp()) {
                giveUpBtn.setText(tr("Gesendet...", "Sent..."));
            }
        });
        LinearLayout.LayoutParams giveUpLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        giveUpLp.leftMargin = dp(6);
        downedRow.addView(giveUpBtn, giveUpLp);

        /* --- 2b. Clean "Co-op Menü" / Status Popover (toggled by tapping Roster Pill) --- */
        menuPopover = new LinearLayout(context);
        menuPopover.setOrientation(LinearLayout.VERTICAL);
        menuPopover.setPadding(dp(12), dp(10), dp(12), dp(10));
        menuPopover.setBackground(pillBg(0xF0141722, COL_BORDER_GOLD, 12));
        menuPopover.setClickable(true);
        menuPopover.setVisibility(View.GONE);
        LinearLayout.LayoutParams menuLp = new LinearLayout.LayoutParams(
                dp(312), LinearLayout.LayoutParams.WRAP_CONTENT);
        menuLp.gravity = Gravity.END;
        menuLp.topMargin = dp(6);
        topRightBox.addView(menuPopover, menuLp);

        LinearLayout menuHeaderRow = new LinearLayout(context);
        menuHeaderRow.setOrientation(LinearLayout.HORIZONTAL);
        menuHeaderRow.setGravity(Gravity.CENTER_VERTICAL);
        menuPopover.addView(menuHeaderRow, new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT));

        TextView menuTitle = new TextView(context);
        menuTitle.setText(tr("Co-op Men\u00FC", "Co-op Menu"));
        menuTitle.setTextColor(COL_TEXT_GOLD);
        menuTitle.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13.5f);
        menuTitle.setTypeface(Typeface.create("sans-serif-medium", Typeface.BOLD));
        menuHeaderRow.addView(menuTitle, new LinearLayout.LayoutParams(
                0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));

        TextView menuCloseBtn = new TextView(context);
        menuCloseBtn.setText("✕");
        menuCloseBtn.setTextColor(COL_TEXT_MUTED);
        menuCloseBtn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13f);
        menuCloseBtn.setPadding(dp(8), dp(2), dp(4), dp(2));
        menuCloseBtn.setOnClickListener(v -> setMenuOpen(false));
        menuHeaderRow.addView(menuCloseBtn, new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT));

        menuSummaryText = new TextView(context);
        menuSummaryText.setTextColor(COL_TEXT_MUTED);
        menuSummaryText.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11.5f);
        menuSummaryText.setPadding(0, dp(4), 0, dp(6));
        menuPopover.addView(menuSummaryText, new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT));

        View menuDivider = new View(context);
        menuDivider.setBackgroundColor(0x449E824C);
        menuPopover.addView(menuDivider, new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, Math.max(1, dp(1))));

        menuMembersBox = new LinearLayout(context);
        menuMembersBox.setOrientation(LinearLayout.VERTICAL);
        menuMembersBox.setPadding(0, dp(6), 0, dp(6));
        menuPopover.addView(menuMembersBox, new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT));

        LinearLayout menuActionsRow = new LinearLayout(context);
        menuActionsRow.setOrientation(LinearLayout.VERTICAL);
        menuPopover.addView(menuActionsRow, new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT));

        TextView inviteActionBtn = new TextView(context);
        inviteActionBtn.setText(tr("Co-op Einladung einf\u00FCgen", "Paste Co-op Invite"));
        inviteActionBtn.setTextColor(COL_TEXT_PRIMARY);
        inviteActionBtn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12.5f);
        inviteActionBtn.setTypeface(Typeface.create("sans-serif-medium", Typeface.BOLD));
        inviteActionBtn.setGravity(Gravity.CENTER);
        inviteActionBtn.setMinHeight(dp(36));
        inviteActionBtn.setPadding(dp(10), dp(7), dp(10), dp(7));
        inviteActionBtn.setBackground(pillBg(0xDD252B3B, COL_BORDER_GOLD, 8));
        inviteActionBtn.setOnClickListener(v -> {
            setMenuOpen(false);
            showSetupDialog(getContext(), runDir, socketDir, host, shm);
        });
        LinearLayout.LayoutParams inviteActLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        inviteActLp.topMargin = dp(4);
        menuActionsRow.addView(inviteActionBtn, inviteActLp);

        saveCheckpointBtn = new TextView(context);
        saveCheckpointBtn.setText(tr("Welt-Checkpoint speichern", "Save World Checkpoint"));
        saveCheckpointBtn.setTextColor(0xFFFFF3CC);
        saveCheckpointBtn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12.5f);
        saveCheckpointBtn.setTypeface(Typeface.create("sans-serif-medium", Typeface.BOLD));
        saveCheckpointBtn.setGravity(Gravity.CENTER);
        saveCheckpointBtn.setMinHeight(dp(36));
        saveCheckpointBtn.setPadding(dp(10), dp(7), dp(10), dp(7));
        saveCheckpointBtn.setBackground(pillBg(0xDD1F3424, COL_BORDER_GOLD, 8));
        saveCheckpointBtn.setVisibility(View.GONE);
        saveCheckpointBtn.setOnClickListener(v -> {
            if (shm.sendSaveCheckpoint()) {
                saveCheckpointBtn.setText(tr("Speichere Checkpoint...", "Saving Checkpoint..."));
            }
        });
        LinearLayout.LayoutParams ckptActLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        ckptActLp.topMargin = dp(6);
        menuActionsRow.addView(saveCheckpointBtn, ckptActLp);

        TextView leaveActionBtn = new TextView(context);
        leaveActionBtn.setText(tr("Co-op verlassen", "Leave Co-op"));
        leaveActionBtn.setTextColor(0xFFFFD4D4);
        leaveActionBtn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12.5f);
        leaveActionBtn.setTypeface(Typeface.create("sans-serif-medium", Typeface.BOLD));
        leaveActionBtn.setGravity(Gravity.CENTER);
        leaveActionBtn.setMinHeight(dp(36));
        leaveActionBtn.setPadding(dp(10), dp(7), dp(10), dp(7));
        leaveActionBtn.setBackground(pillBg(0xDD4C1A1D, 0xCCFF7B7B, 8));
        leaveActionBtn.setOnClickListener(v -> confirmLeaveCoop());
        LinearLayout.LayoutParams leaveActLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        leaveActLp.topMargin = dp(6);
        menuActionsRow.addView(leaveActionBtn, leaveActLp);

        /* --- 3. Collapsible Chat Drawer (below top-right cluster) --- */
        chatDrawer = new LinearLayout(context);
        chatDrawer.setOrientation(LinearLayout.VERTICAL);
        chatDrawer.setPadding(dp(10), dp(8), dp(10), dp(8));
        chatDrawer.setBackground(pillBg(COL_BG_DRAWER, COL_BORDER_SLATE, 12));
        chatDrawer.setClickable(true);
        chatDrawer.setVisibility(View.GONE);
        LinearLayout.LayoutParams drawerLp = new LinearLayout.LayoutParams(
                dp(312), LinearLayout.LayoutParams.WRAP_CONTENT);
        drawerLp.gravity = Gravity.END;
        drawerLp.topMargin = dp(6);
        topRightBox.addView(chatDrawer, drawerLp);

        chatScroll = new ScrollView(context);
        chatLinesBox = new LinearLayout(context);
        chatLinesBox.setOrientation(LinearLayout.VERTICAL);
        chatScroll.addView(chatLinesBox);
        chatDrawer.addView(chatScroll, new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, dp(136)));

        LinearLayout inputRow = new LinearLayout(context);
        inputRow.setOrientation(LinearLayout.HORIZONTAL);
        inputRow.setGravity(Gravity.CENTER_VERTICAL);
        LinearLayout.LayoutParams inputRowLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        inputRowLp.topMargin = dp(6);
        chatDrawer.addView(inputRow, inputRowLp);

        chatInput = new EditText(context);
        chatInput.setHint(tr("Nachricht...", "Message..."));
        chatInput.setHintTextColor(0x88CCCCCC);
        chatInput.setTextColor(Color.WHITE);
        chatInput.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13f);
        chatInput.setSingleLine(true);
        chatInput.setImeOptions(EditorInfo.IME_ACTION_SEND | EditorInfo.IME_FLAG_NO_EXTRACT_UI);
        chatInput.setBackground(pillBg(0xCC222836, 0x669AA8BE, 8));
        chatInput.setPadding(dp(8), dp(6), dp(8), dp(6));
        chatInput.setOnEditorActionListener((v, actionId, event) -> {
            if (actionId == EditorInfo.IME_ACTION_SEND) {
                submitChat();
                return true;
            }
            return false;
        });
        inputRow.addView(chatInput, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));

        TextView sendBtn = new TextView(context);
        sendBtn.setText(tr("Senden", "Send"));
        sendBtn.setTextColor(0xFF141218);
        sendBtn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12.5f);
        sendBtn.setTypeface(Typeface.create("sans-serif-medium", Typeface.BOLD));
        sendBtn.setPadding(dp(10), dp(7), dp(10), dp(7));
        sendBtn.setBackground(pillBg(0xFFE0C07A, 0xFFFFE2A0, 8));
        sendBtn.setOnClickListener(v -> submitChat());
        LinearLayout.LayoutParams sendLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        sendLp.leftMargin = dp(6);
        inputRow.addView(sendBtn, sendLp);

        /* --- 4. Bottom-Center Baldur's Gate 3 Shared Dialogue Panel --- */
        dlgPanel = new LinearLayout(context);
        dlgPanel.setOrientation(LinearLayout.VERTICAL);
        dlgPanel.setPadding(dp(14), dp(10), dp(14), dp(10));
        dlgPanel.setBackground(pillBg(COL_BG_DLG, COL_BORDER_GOLD, 12));
        dlgPanel.setClickable(true);
        dlgPanel.setVisibility(View.GONE);
        int panelWidth = Math.min(dp(540), (int) (getResources().getDisplayMetrics().widthPixels * 0.72f));
        LayoutParams dlgLp = new LayoutParams(Math.max(dp(300), panelWidth), LayoutParams.WRAP_CONTENT);
        dlgLp.gravity = Gravity.BOTTOM | Gravity.CENTER_HORIZONTAL;
        dlgLp.bottomMargin = dp(12);
        addView(dlgPanel, dlgLp);

        LinearLayout dlgHeaderRow = new LinearLayout(context);
        dlgHeaderRow.setOrientation(LinearLayout.HORIZONTAL);
        dlgHeaderRow.setGravity(Gravity.CENTER_VERTICAL);
        dlgPanel.addView(dlgHeaderRow, new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT));

        dlgHeaderText = new TextView(context);
        dlgHeaderText.setTextColor(COL_TEXT_GOLD);
        dlgHeaderText.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12.5f);
        dlgHeaderText.setTypeface(Typeface.create("sans-serif-medium", Typeface.BOLD));
        dlgHeaderText.setSingleLine(true);
        dlgHeaderText.setEllipsize(TextUtils.TruncateAt.END);
        dlgHeaderRow.addView(dlgHeaderText, new LinearLayout.LayoutParams(
                0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));

        dlgListenBtn = new TextView(context);
        dlgListenBtn.setText(tr("Ausblenden", "Hide"));
        dlgListenBtn.setTextColor(0xFFF2E9D8);
        dlgListenBtn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11.5f);
        dlgListenBtn.setTypeface(Typeface.create("sans-serif-medium", Typeface.BOLD));
        dlgListenBtn.setPadding(dp(10), dp(5), dp(10), dp(5));
        dlgListenBtn.setBackground(pillBg(0xCC2A2430, 0xAA9E824C, 8));
        dlgListenBtn.setOnClickListener(v -> shm.sendBg3ListenToggle(!snap.dlgIsListening));
        LinearLayout.LayoutParams listenLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        listenLp.leftMargin = dp(8);
        dlgHeaderRow.addView(dlgListenBtn, listenLp);

        dlgSpeakerVotesText = new TextView(context);
        dlgSpeakerVotesText.setTextColor(0xFFE6D6A8);
        dlgSpeakerVotesText.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12.5f);
        dlgSpeakerVotesText.setPadding(0, dp(4), 0, 0);
        dlgSpeakerVotesText.setVisibility(View.GONE);
        dlgPanel.addView(dlgSpeakerVotesText);

        dlgSubtitleText = new TextView(context);
        dlgSubtitleText.setTextColor(COL_TEXT_PRIMARY);
        dlgSubtitleText.setTextSize(TypedValue.COMPLEX_UNIT_SP, 14f);
        dlgSubtitleText.setPadding(0, dp(6), 0, dp(6));
        dlgPanel.addView(dlgSubtitleText);

        dlgChoicesScroll = new ScrollView(context);
        dlgChoicesBox = new LinearLayout(context);
        dlgChoicesBox.setOrientation(LinearLayout.VERTICAL);
        dlgChoicesScroll.addView(dlgChoicesBox);
        dlgPanel.addView(dlgChoicesScroll, new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, dp(148)));

        /* Respect display cutouts (camera holes / rounded handheld corners) cleanly */
        setOnApplyWindowInsetsListener((v, insets) -> {
            int safeTop = 0;
            int safeRight = 0;
            DisplayCutout cutout = insets.getDisplayCutout();
            if (cutout != null) {
                safeTop = cutout.getSafeInsetTop();
                safeRight = cutout.getSafeInsetRight();
            }
            LayoutParams lp = (LayoutParams) topRightBox.getLayoutParams();
            int wantTop = dp(10) + safeTop;
            int wantRight = dp(12) + safeRight;
            if (lp.topMargin != wantTop || lp.rightMargin != wantRight) {
                lp.topMargin = wantTop;
                lp.rightMargin = wantRight;
                topRightBox.setLayoutParams(lp);
            }
            return insets;
        });

        /* Render initial connecting state immediately so the top-right pill is visible from frame 1 */
        snap.connState = CoopShmBridge.CONN_CONNECTING;
        renderRoster(snap);
        renderChat(snap);
    }

    @Override
    protected void onAttachedToWindow() {
        super.onAttachedToWindow();
        applyNativeUiVisibility();
        attached = true;
        requestApplyInsets();
        if (active) startPolling();
    }

    @Override
    protected void onDetachedFromWindow() {
        attached = false;
        stopPolling();
        super.onDetachedFromWindow();
    }

    void setNativeUiMode(boolean enabled) {
        if (this.nativeUiMode == enabled) return;
        this.nativeUiMode = enabled;
        if (enabled) {
            closePopovers();
            if (tradeToastPill != null) tradeToastPill.setVisibility(View.GONE);
        }
        applyNativeUiVisibility();
    }

    boolean isNativeUiMode() {
        return nativeUiMode;
    }

    boolean sendOpenNativeMenu() {
        return shm != null && shm.sendOpenNativeMenu();
    }

    boolean sendInteractPartner() {
        return shm != null && shm.sendInteractPartner();
    }

    private void applyNativeUiVisibility() {
        int vis = nativeUiMode ? View.GONE : View.VISIBLE;
        if (rosterPill != null) rosterPill.setVisibility(vis);
        if (chatToggleBtn != null) chatToggleBtn.setVisibility(vis);
        if (nativeUiMode) {
            if (followGroupPill != null) followGroupPill.setVisibility(View.GONE);
            if (reviveAllyBtn != null) reviveAllyBtn.setVisibility(View.GONE);
            if (dlgQuickJoinPill != null) dlgQuickJoinPill.setVisibility(View.GONE);
            if (tradeToastPill != null) tradeToastPill.setVisibility(View.GONE);
            if (menuPopover != null) menuPopover.setVisibility(View.GONE);
        }
    }

    void setActive(boolean value) {
        if (active == value) return;
        active = value;
        if (active && attached) startPolling();
        else stopPolling();
    }

    void close() {
        active = false;
        stopPolling();
        shm.close();
    }

    private void startPolling() {
        handler.removeCallbacks(pollTask);
        handler.post(pollTask);
    }

    private void stopPolling() {
        handler.removeCallbacks(pollTask);
    }

    private void closePopovers() {
        setMenuOpen(false);
        if (chatOpen) toggleChatDrawer();
    }

    private void toggleMenuPopover() {
        setMenuOpen(!menuOpen);
    }

    private void setMenuOpen(boolean open) {
        menuOpen = open;
        if (menuOpen && chatOpen) {
            chatOpen = false;
            chatDrawer.setVisibility(View.GONE);
            hideSoftKeyboard(chatInput);
            updateChatBadge(snap);
        }
        menuPopover.setVisibility(menuOpen ? View.VISIBLE : View.GONE);
        if (menuOpen) {
            renderMenuPopover(snap);
        }
        renderRoster(snap);
    }

    private void toggleChatDrawer() {
        chatOpen = !chatOpen;
        if (chatOpen && menuOpen) {
            menuOpen = false;
            menuPopover.setVisibility(View.GONE);
            renderRoster(snap);
        }
        chatDrawer.setVisibility(chatOpen ? View.VISIBLE : View.GONE);
        if (chatOpen) {
            lastSeenChatSeq = snap.chatTotalSeq;
            updateChatBadge(snap);
            chatScroll.post(() -> chatScroll.fullScroll(View.FOCUS_DOWN));
        } else {
            chatInput.clearFocus();
            hideSoftKeyboard(chatInput);
            updateChatBadge(snap);
        }
    }

    private void submitChat() {
        String msg = chatInput.getText().toString().trim();
        if (!msg.isEmpty()) {
            shm.sendChat(msg);
            chatInput.setText("");
        }
        chatInput.clearFocus();
        hideSoftKeyboard(chatInput);
    }

    private void confirmLeaveCoop() {
        setMenuOpen(false);
        new AlertDialog.Builder(getContext())
                .setTitle(tr("Co-op verlassen?", "Leave Co-op?"))
                .setMessage(tr("Die aktuelle Co-op Sitzung wird beendet und Solo-Modus wieder aktiviert.",
                        "The current Co-op session will end and Solo mode will be re-enabled."))
                .setPositiveButton(tr("Verlassen", "Leave"), (dialog, which) -> {
                    shm.sendLeaveCoop();
                    CoopSidecarManager.disableCoop(runDir);
                    if (host != null) host.onCoopDisabled();
                    dialog.dismiss();
                })
                .setNegativeButton(tr("Abbrechen", "Cancel"), (dialog, which) -> dialog.dismiss())
                .show();
    }

    private void hideSoftKeyboard(View view) {
        try {
            InputMethodManager imm = (InputMethodManager) getContext().getSystemService(Context.INPUT_METHOD_SERVICE);
            if (imm != null) imm.hideSoftInputFromWindow(view.getWindowToken(), 0);
        } catch (Throwable ignore) {}
    }

    private void renderSnapshot(CoopShmBridge.HudSnapshot s) {
        if (!nativeUiMode) {
            renderRoster(s);
            renderChat(s);
            if (menuOpen) {
                renderMenuPopover(s);
            }
        } else {
            applyNativeUiVisibility();
        }
        renderLeash(s);
        renderDowned(s);
        renderDialogue(s);
    }

    private static void appendSpan(SpannableStringBuilder sb, String text, int color, boolean bold) {
        int start = sb.length();
        sb.append(text);
        int end = sb.length();
        sb.setSpan(new ForegroundColorSpan(color), start, end, Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
        if (bold) {
            sb.setSpan(new StyleSpan(Typeface.BOLD), start, end, Spanned.SPAN_EXCLUSIVE_EXCLUSIVE);
        }
    }

    private static int hpColor(int hpPct, boolean downed) {
        if (downed || hpPct <= 25) return COL_HP_CRIT;
        if (hpPct < 60) return COL_HP_WARN;
        return COL_HP_GOOD;
    }

    private static int rttColor(int rttMs) {
        if (rttMs >= 150) return COL_HP_CRIT;
        if (rttMs >= 75) return COL_HP_WARN;
        return COL_HP_GOOD;
    }

    private static boolean isMemberBg3Speaker(CoopShmBridge.HudSnapshot s, CoopShmBridge.Member m) {
        if (m.inDialogue()) return true;
        if (!s.dlgActive) return false;
        if (s.dlgIsSpeaker) {
            return (s.localPlayerId != 0 && m.playerId == s.localPlayerId)
                    || (s.localSlot >= 0 && m.slot == s.localSlot);
        }
        return !s.dlgSpeakerName.isEmpty() && s.dlgSpeakerName.equals(m.name);
    }

    private void renderRoster(CoopShmBridge.HudSnapshot s) {
        SpannableStringBuilder sb = new SpannableStringBuilder();
        switch (s.connState) {
            case CoopShmBridge.CONN_CONNECTED:
                appendSpan(sb, "\u25CF ", COL_STATUS_CONN, true);
                appendSpan(sb, "CO-OP", COL_TEXT_GOLD, true);
                if (!s.worldName.isEmpty()) {
                    appendSpan(sb, " \u00B7 " + s.worldName, COL_TEXT_MUTED, false);
                }
                if (s.rttMs > 0) {
                    appendSpan(sb, " \u00B7 ", COL_TEXT_MUTED, false);
                    appendSpan(sb, s.rttMs + "ms", rttColor(s.rttMs), true);
                }
                break;
            case CoopShmBridge.CONN_CONNECTING:
                appendSpan(sb, "\u25CF ", COL_STATUS_WAIT, true);
                appendSpan(sb, tr("CO-OP \u00B7 Verbinde...", "CO-OP \u00B7 Connecting..."), COL_TEXT_PRIMARY, true);
                break;
            case CoopShmBridge.CONN_ERROR:
                appendSpan(sb, "\u25CF ", COL_STATUS_ERR, true);
                appendSpan(sb, tr("CO-OP \u00B7 Fehler", "CO-OP \u00B7 Error"), COL_HP_CRIT, true);
                if (!s.errorText.isEmpty()) {
                    appendSpan(sb, ": " + s.errorText, COL_TEXT_MUTED, false);
                }
                break;
            default:
                appendSpan(sb, "\u25CF ", COL_TEXT_MUTED, true);
                appendSpan(sb, tr("CO-OP \u00B7 Bereit", "CO-OP \u00B7 Ready"), COL_TEXT_PRIMARY, true);
                break;
        }
        if (s.pendingGrants > 0) {
            appendSpan(sb, " [+" + s.pendingGrants + "]", COL_TEXT_GOLD, true);
        }
        appendSpan(sb, menuOpen ? " \u25B4" : " \u25BE", COL_TEXT_MUTED, false);

        for (int i = 0; i < CoopShmBridge.MAX_MEMBERS; i++) {
            CoopShmBridge.Member m = s.members[i];
            if (!m.online) continue;
            boolean isLocal = (s.localPlayerId != 0 && m.playerId == s.localPlayerId)
                    || (s.localSlot >= 0 && s.localSlot < CoopShmBridge.MAX_MEMBERS && m.slot == s.localSlot);
            boolean speaking = isMemberBg3Speaker(s, m);

            sb.append('\n');
            if (m.downed) {
                appendSpan(sb, "\u2620 ", COL_HP_CRIT, true);
            } else if (m.hasTelemetry() && m.healthPct != CoopShmBridge.HP_UNKNOWN) {
                appendSpan(sb, "\u25CF ", hpColor(m.healthPct, false), true);
            } else {
                appendSpan(sb, "\u25CF ", COL_STATUS_CONN, true);
            }

            if (speaking) {
                appendSpan(sb, "\uD83C\uDF99 ", COL_TEXT_GOLD, false);
            }

            String displayName = m.name.isEmpty() ? ("P" + (m.slot + 1)) : m.name;
            appendSpan(sb, displayName, isLocal ? Color.WHITE : COL_TEXT_PRIMARY, isLocal);

            if (m.role == CoopShmBridge.ROLE_AUTHORITY) {
                appendSpan(sb, " \u2605", COL_TEXT_GOLD, true);
            }

            if (m.downed) {
                appendSpan(sb, isLocal ? tr(" [AM BODEN]", " [DOWNED]") : " [REVIVE]", COL_HP_CRIT, true);
            } else if (m.hasTelemetry() && m.healthPct != CoopShmBridge.HP_UNKNOWN) {
                appendSpan(sb, " " + m.healthPct + "%", hpColor(m.healthPct, false), true);
            }

            if (!isLocal) {
                if (m.hasDistance()) {
                    String arr = m.bearingArrow();
                    String dirDist = arr.isEmpty() ? (" \u00B7 " + m.distanceM + "m") : (" \u00B7 " + arr + " " + m.distanceM + "m");
                    appendSpan(sb, dirDist, arr.isEmpty() ? COL_TEXT_MUTED : COL_TEXT_GOLD, false);
                } else if (m.hasTelemetry() && !m.sameCell()) {
                    appendSpan(sb, m.inInterior()
                            ? tr(" \u00B7 Innenraum", " \u00B7 Interior")
                            : tr(" \u00B7 Andere Zelle", " \u00B7 Other Cell"),
                            COL_TEXT_MUTED, false);
                } else if (m.rttMs > 0) {
                    appendSpan(sb, " \u00B7 " + m.rttMs + "ms", COL_TEXT_MUTED, false);
                }
            }
        }
        rosterPill.setText(sb);
    }

    private void renderMenuPopover(CoopShmBridge.HudSnapshot s) {
        String stateStr;
        switch (s.connState) {
            case CoopShmBridge.CONN_CONNECTED: stateStr = tr("Verbunden", "Connected"); break;
            case CoopShmBridge.CONN_CONNECTING: stateStr = tr("Verbinde...", "Connecting..."); break;
            case CoopShmBridge.CONN_ERROR: stateStr = tr("Fehler", "Error"); break;
            default: stateStr = tr("Bereit", "Ready"); break;
        }
        StringBuilder sum = new StringBuilder();
        sum.append("Status: ").append(stateStr);
        if (!s.worldName.isEmpty()) sum.append(tr(" \u00B7 Welt: ", " \u00B7 World: ")).append(s.worldName);
        if (s.connState == CoopShmBridge.CONN_CONNECTED) {
            sum.append("\nPing: ").append(s.rttMs).append(" ms");
            if (s.localSlot >= 0 && s.localSlot < CoopShmBridge.MAX_MEMBERS) {
                sum.append(" \u00B7 Slot P").append(s.localSlot + 1);
            }
            sum.append(tr(" \u00B7 Spieler: ", " \u00B7 Players: ")).append(s.onlineCount).append("/4");
        }
        if (s.pendingGrants > 0) {
            sum.append(tr("\nAusstehende Beute: +", "\nPending Loot: +")).append(s.pendingGrants);
        }
        if (s.snapshotRev > 0) {
            sum.append("\nCheckpoint Rev ").append(s.snapshotRev);
        }
        if (!s.errorText.isEmpty()) {
            sum.append(tr("\nHinweis: ", "\nNote: ")).append(s.errorText);
        }
        menuSummaryText.setText(sum.toString());
        boolean canSaveCkpt = s.connState == CoopShmBridge.CONN_CONNECTED && s.isLocalAuthority();
        saveCheckpointBtn.setVisibility(canSaveCkpt ? View.VISIBLE : View.GONE);
        if (canSaveCkpt) {
            saveCheckpointBtn.setText(tr("Welt-Checkpoint speichern", "Save World Checkpoint"));
        }

        menuMembersBox.removeAllViews();
        int shown = 0;
        for (int i = 0; i < CoopShmBridge.MAX_MEMBERS; i++) {
            CoopShmBridge.Member m = s.members[i];
            if (!m.online) continue;
            shown++;
            boolean isLocal = (s.localPlayerId != 0 && m.playerId == s.localPlayerId)
                    || (s.localSlot >= 0 && s.localSlot < CoopShmBridge.MAX_MEMBERS && m.slot == s.localSlot);

            SpannableStringBuilder line = new SpannableStringBuilder();
            String name = m.name.isEmpty() ? (tr("Spieler ", "Player ") + (m.slot + 1)) : m.name;
            appendSpan(line, "P" + (m.slot + 1) + " " + name,
                    isLocal ? Color.WHITE : COL_TEXT_PRIMARY, true);
            if (isLocal) {
                appendSpan(line, tr(" (Du)", " (You)"), COL_TEXT_GOLD, false);
            }
            if (m.role == CoopShmBridge.ROLE_AUTHORITY) {
                appendSpan(line, " \u2605 Host", COL_TEXT_GOLD, false);
            } else if (m.role == CoopShmBridge.ROLE_WORLDHOST) {
                appendSpan(line, " [World-Host]", COL_TEXT_MUTED, false);
            }

            line.append('\n');
            if (m.downed) {
                appendSpan(line, tr("\u2620 Am Boden", "\u2620 Downed"), COL_HP_CRIT, true);
            } else if (m.hasTelemetry() && m.healthPct != CoopShmBridge.HP_UNKNOWN) {
                appendSpan(line, "HP " + m.healthPct + "%", hpColor(m.healthPct, false), true);
            } else {
                appendSpan(line, "Online", COL_STATUS_CONN, false);
            }
            if (m.rttMs > 0) {
                appendSpan(line, " \u00B7 " + m.rttMs + "ms", rttColor(m.rttMs), false);
            }
            if (!isLocal) {
                if (m.hasDistance()) {
                    String arr = m.bearingArrow();
                    String pfx = arr.isEmpty() ? " \u00B7 " : (" \u00B7 " + arr + " ");
                    appendSpan(line, pfx + m.distanceM + tr("m entfernt", "m away"), COL_TEXT_MUTED, false);
                } else if (m.hasTelemetry() && !m.sameCell()) {
                    appendSpan(line, m.inInterior()
                            ? tr(" \u00B7 Innenraum", " \u00B7 Interior")
                            : tr(" \u00B7 Andere Zelle", " \u00B7 Other Cell"),
                            COL_TEXT_MUTED, false);
                }
            }
            if (isMemberBg3Speaker(s, m)) {
                appendSpan(line, tr(" \u00B7 \uD83C\uDF99 Im Gespr\u00E4ch", " \u00B7 \uD83C\uDF99 In Dialogue"), COL_TEXT_GOLD, false);
            }
            if (m.weaponDrawn()) {
                appendSpan(line, tr(" \u00B7 Waffe bereit", " \u00B7 Weapon Drawn"), 0xFFE8B474, false);
            }
            if (m.sneaking()) {
                appendSpan(line, tr(" \u00B7 Schleicht", " \u00B7 Sneaking"), COL_TEXT_MUTED, false);
            }

            TextView row = new TextView(getContext());
            row.setText(line);
            row.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f);
            row.setLineSpacing(dp(1), 1f);
            row.setPadding(dp(8), dp(6), dp(8), dp(6));
            row.setBackground(pillBg(0xAA1D2230, 0x448E9CB4, 8));
            LinearLayout.LayoutParams rlp = new LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
            if (shown > 1) rlp.topMargin = dp(5);
            menuMembersBox.addView(row, rlp);
        }
        if (shown == 0) {
            TextView empty = new TextView(getContext());
            empty.setText(tr("Warte auf Mitspieler...", "Waiting for players..."));
            empty.setTextColor(COL_TEXT_MUTED);
            empty.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f);
            empty.setPadding(dp(4), dp(4), dp(4), dp(4));
            menuMembersBox.addView(empty);
        }
    }

    private void renderLeash(CoopShmBridge.HudSnapshot s) {
        if (!s.leashActive) {
            leashPill.setVisibility(View.GONE);
        } else {
            leashPill.setVisibility(View.VISIBLE);
            if (s.leashFrozenView) {
                leashPill.setText(tr("Ansicht eingefroren \u2014 warte auf Gruppe",
                        "View frozen \u2014 waiting for party"));
            } else {
                leashPill.setText(tr("Au\u00DFerhalb der Gruppe: ", "Outside party range: ") + s.leashWarningSeconds + "s");
            }
        }
        boolean showFollow = (s.joinOfferActive || s.leashActive) && !s.isLocalAuthority();
        if (!showFollow) {
            followGroupPill.setVisibility(View.GONE);
        } else {
            followGroupPill.setVisibility(View.VISIBLE);
            if (!s.joinOfferLeadName.isEmpty()) {
                followGroupPill.setText("\u21AA " + s.joinOfferLeadName + tr(" folgen", " — Follow"));
            } else {
                followGroupPill.setText(tr("\u21AA Gruppe folgen", "\u21AA Follow Group"));
            }
        }
    }

    private void renderDowned(CoopShmBridge.HudSnapshot s) {
        if (!s.localDowned) {
            downedRow.setVisibility(View.GONE);
            downedPill.setVisibility(View.GONE);
            giveUpBtn.setVisibility(View.GONE);
        } else {
            downedRow.setVisibility(View.VISIBLE);
            downedPill.setVisibility(View.VISIBLE);
            giveUpBtn.setVisibility(View.VISIBLE);
            downedPill.setText(tr("\u2620 AM BODEN ", "\u2620 DOWNED ") + s.bleedoutSecondsLeft + "s");
            giveUpBtn.setText(tr("Aufgeben", "Give Up"));
        }
        /* Find any downed remote ally so local player can tap once to channel a 3s revive. */
        CoopShmBridge.Member downedAlly = null;
        if (!s.localDowned && s.connState == CoopShmBridge.CONN_CONNECTED) {
            for (int i = 0; i < CoopShmBridge.MAX_MEMBERS; i++) {
                CoopShmBridge.Member m = s.members[i];
                if (!m.online || !m.downed) continue;
                boolean isLocal = (s.localPlayerId != 0 && m.playerId == s.localPlayerId)
                        || (s.localSlot >= 0 && s.localSlot < CoopShmBridge.MAX_MEMBERS && m.slot == s.localSlot);
                if (isLocal) continue;
                if (s.reviveTargetId != 0L && m.playerId == s.reviveTargetId) {
                    downedAlly = m;
                    break;
                }
                if (downedAlly == null || (m.hasDistance() && (!downedAlly.hasDistance() || m.distanceM < downedAlly.distanceM))) {
                    downedAlly = m;
                }
            }
        }
        if (downedAlly == null) {
            reviveAllyTargetId = 0L;
            reviveAllyBtn.setVisibility(View.GONE);
        } else {
            reviveAllyTargetId = downedAlly.playerId;
            String dName = downedAlly.name.isEmpty() ? ("P" + (downedAlly.slot + 1)) : downedAlly.name;
            reviveAllyBtn.setVisibility(View.GONE); /* Owned by Se64InGameMenuOverlay top-center pill */
            if (s.reviveTargetId == downedAlly.playerId) {
                reviveAllyBtn.setBackground(pillBg(0xEE1F6138, 0xFFFFE082, 10));
                reviveAllyBtn.setText("\u271A " + dName + " \u2026 " + s.reviveProgressPct + "%");
            } else {
                reviveAllyBtn.setBackground(pillBg(0xEE18472A, 0xFF6BE89C, 10));
                String loc = "";
                if (downedAlly.hasDistance()) {
                    String arr = downedAlly.bearingArrow();
                    loc = arr.isEmpty() ? (" (" + downedAlly.distanceM + "m)") : (" (" + arr + " " + downedAlly.distanceM + "m)");
                }
                reviveAllyBtn.setText(tr("\u271A " + dName + " wiederbeleben" + loc,
                        "\u271A Revive " + dName + loc));
            }
        }
    }

    private void renderChat(CoopShmBridge.HudSnapshot s) {
        if (chatOpen) {
            lastSeenChatSeq = s.chatTotalSeq;
        }
        /* Surface newest trade confirmation (prefix ⇄) as a crisp 4.5s top-center toast. */
        if (lastTradeToastSeq < 0L) {
            lastTradeToastSeq = s.chatTotalSeq;
        } else if (s.chatTotalSeq > lastTradeToastSeq && s.chatCount > 0) {
            for (int i = 0; i < s.chatCount && i < CoopShmBridge.CHAT_RING; i++) {
                CoopShmBridge.ChatMessage cm = s.chatRing[i];
                if (cm != null && cm.seq > lastTradeToastSeq && cm.text != null && cm.text.startsWith("\u21C4")) {
                    tradeToastPill.setText(cm.text);
                    tradeToastPill.setVisibility(View.VISIBLE);
                    handler.removeCallbacks(hideTradeToastTask);
                    handler.postDelayed(hideTradeToastTask, 4500L);
                }
            }
            lastTradeToastSeq = s.chatTotalSeq;
        }
        updateChatBadge(s);
        chatLinesBox.removeAllViews();
        int rendered = 0;
        for (int i = 0; i < s.chatCount && i < CoopShmBridge.CHAT_RING; i++) {
            CoopShmBridge.ChatMessage m = s.chatRing[i];
            if (m.seq == 0) continue;
            rendered++;
            TextView tv = new TextView(getContext());
            SpannableStringBuilder line = new SpannableStringBuilder();
            String who = m.senderName.isEmpty() ? ("P" + m.senderId) : m.senderName;
            appendSpan(line, who + ": ", COL_TEXT_GOLD, true);
            appendSpan(line, m.text, COL_TEXT_PRIMARY, false);
            tv.setText(line);
            tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f);
            tv.setPadding(0, dp(2), 0, dp(2));
            chatLinesBox.addView(tv);
        }
        if (rendered == 0) {
            TextView empty = new TextView(getContext());
            empty.setText(tr("Noch keine Nachrichten...", "No messages yet..."));
            empty.setTextColor(COL_TEXT_MUTED);
            empty.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f);
            empty.setPadding(0, dp(4), 0, dp(4));
            chatLinesBox.addView(empty);
        }
        if (chatOpen) {
            chatScroll.post(() -> chatScroll.fullScroll(View.FOCUS_DOWN));
        }
    }

    private void updateChatBadge(CoopShmBridge.HudSnapshot s) {
        long unread = s.chatTotalSeq > lastSeenChatSeq ? (s.chatTotalSeq - lastSeenChatSeq) : 0;
        if (unread > 0 && !chatOpen) {
            chatToggleBtn.setText("Chat \u00B7 " + unread);
            chatToggleBtn.setTextColor(0xFFFFF2CC);
            chatToggleBtn.setBackground(pillBg(0xEE5B3A12, 0xFFE6C882, 10));
        } else {
            chatToggleBtn.setText(chatOpen ? "Chat \u25B4" : "Chat");
            chatToggleBtn.setTextColor(COL_TEXT_PRIMARY);
            chatToggleBtn.setBackground(pillBg(0xD8181D29, COL_BORDER_SLATE, 10));
        }
    }

    private void renderDialogue(CoopShmBridge.HudSnapshot s) {
        if (!s.dlgActive) {
            dlgPanel.setVisibility(View.GONE);
            dlgQuickJoinPill.setVisibility(View.GONE);
            return;
        }
        String speaker = s.dlgSpeakerName.isEmpty() ? tr("Spieler 1", "Player 1") : s.dlgSpeakerName;
        String npc = s.dlgNpcName.isEmpty() ? "NPC" : s.dlgNpcName;

        if (s.dlgIsSpeaker) {
            dlgQuickJoinPill.setVisibility(View.GONE);
            /* Speaker mode: compact vote badge strip so Skyrim's native DialogueMenu stays unobstructed */
            StringBuilder votes = new StringBuilder();
            for (int i = 0; i < s.dlgChoiceCount && i < CoopShmBridge.MAX_CHOICES; i++) {
                int mask = s.dlgChoices[i].voteMask;
                if (mask == 0) continue;
                if (votes.length() > 0) votes.append("   ");
                votes.append('#').append(i + 1).append(' ').append(formatVoteBadges(mask));
            }
            if (votes.length() == 0) {
                dlgPanel.setVisibility(View.GONE);
                return;
            }
            dlgPanel.setVisibility(View.VISIBLE);
            dlgHeaderText.setText(tr("Gruppen-Vorschl\u00E4ge (", "Party Suggestions (") + npc + ")");
            dlgListenBtn.setVisibility(View.GONE);
            dlgSubtitleText.setVisibility(View.GONE);
            dlgChoicesScroll.setVisibility(View.GONE);
            dlgSpeakerVotesText.setVisibility(View.VISIBLE);
            dlgSpeakerVotesText.setText(votes.toString());
            return;
        }

        /* Listener dismissed/hidden -> hide full bottom panel and show compact gold Quick-Join pill */
        if (!s.dlgIsListening) {
            dlgPanel.setVisibility(View.GONE);
            String label = !s.dlgNpcName.isEmpty() ? s.dlgNpcName : speaker;
            dlgQuickJoinPill.setText(tr("\uD83C\uDF99 Zuh\u00F6ren (", "\uD83C\uDF99 Listen (") + label + ")");
            dlgQuickJoinPill.setVisibility(View.VISIBLE);
            return;
        }

        /* Active Listener mode (Baldur's Gate 3 shared dialogue card) */
        dlgQuickJoinPill.setVisibility(View.GONE);
        dlgPanel.setVisibility(View.VISIBLE);
        dlgSpeakerVotesText.setVisibility(View.GONE);
        dlgListenBtn.setVisibility(View.VISIBLE);
        dlgListenBtn.setText(tr("Ausblenden", "Hide"));
        dlgHeaderText.setText(de
                ? ("[Zuh\u00F6ren] " + speaker + " spricht mit " + npc)
                : ("[Listening] " + speaker + " speaking with " + npc));

        if (!s.dlgSubtitle.isEmpty()) {
            dlgSubtitleText.setVisibility(View.VISIBLE);
            dlgSubtitleText.setText(s.dlgSubtitle);
        } else {
            dlgSubtitleText.setVisibility(View.GONE);
        }

        dlgChoicesBox.removeAllViews();
        if (s.dlgChoiceCount > 0) {
            dlgChoicesScroll.setVisibility(View.VISIBLE);
            final long sessionId = s.dlgSessionId;
            for (int i = 0; i < s.dlgChoiceCount && i < CoopShmBridge.MAX_CHOICES; i++) {
                final int idx = i;
                CoopShmBridge.DialogueChoice ch = s.dlgChoices[i];
                TextView card = new TextView(getContext());
                String badges = formatVoteBadges(ch.voteMask);
                String prefix = (i + 1) + ". ";
                String label = badges.isEmpty() ? (prefix + ch.prompt) : (prefix + ch.prompt + "  " + badges);
                card.setText(label);
                card.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13f);
                card.setTextColor(ch.saidBefore ? 0xFFA59C8C : COL_TEXT_PRIMARY);
                card.setPadding(dp(12), dp(9), dp(12), dp(9));
                card.setMinHeight(dp(40));
                card.setGravity(Gravity.CENTER_VERTICAL);
                boolean picked = (s.dlgPickedIdx == i);
                boolean myVote = (s.localSlot >= 0 && s.localSlot < 4)
                        && ((ch.voteMask & (1 << s.localSlot)) != 0);
                int bg = picked ? 0xDD274A2E : (myVote ? 0xDD3A3120 : 0xCC221E28);
                int stroke = picked ? 0xFF7BE08E : (myVote ? COL_TEXT_GOLD : 0x668C7B5A);
                card.setBackground(pillBg(bg, stroke, 8));
                card.setOnClickListener(v -> shm.sendBg3Vote(idx, sessionId));
                LinearLayout.LayoutParams cardLp = new LinearLayout.LayoutParams(
                        LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
                if (i > 0) cardLp.topMargin = dp(5);
                dlgChoicesBox.addView(card, cardLp);
            }
        } else {
            dlgChoicesScroll.setVisibility(View.GONE);
        }
    }

    static String formatVoteBadges(int voteMask) {
        if ((voteMask & 0x0F) == 0) return "";
        StringBuilder sb = new StringBuilder();
        for (int slot = 0; slot < 4; slot++) {
            if ((voteMask & (1 << slot)) != 0) {
                if (sb.length() > 0) sb.append(' ');
                sb.append("[P").append(slot + 1).append(']');
            }
        }
        return sb.toString();
    }

    /**
     * Zero-ADB Co-op Setup / Invite Paste Dialog.
     * Can be opened from the Co-op Menü popover, via long-press on the Roster Pill, or from {@link Se64Activity}.
     */
    static void showSetupDialog(final Context context, final File runDir, final File socketDir,
                                final Host host, final CoopShmBridge existingShm) {
        final boolean de = Se64I18n.isGerman(context);
        CoopSidecarManager.CoopConfig existing = CoopSidecarManager.readCoopConfig(runDir);
        float d = context.getResources().getDisplayMetrics().density;
        int pad = Math.round(14 * d);

        LinearLayout root = new LinearLayout(context);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setPadding(pad, pad, pad, pad);

        final TextView errorView = new TextView(context);
        errorView.setTextColor(COL_HP_CRIT);
        errorView.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12.5f);
        errorView.setVisibility(View.GONE);
        root.addView(errorView);

        TextView uriLabel = new TextView(context);
        uriLabel.setText("Invite URI (se64coop://...)");
        root.addView(uriLabel);

        final EditText uriEdit = new EditText(context);
        uriEdit.setHint("se64coop://host:27500/token?fp=<64-hex>&w=tamriel");
        uriEdit.setText(existing.inviteUri);
        uriEdit.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_URI);
        uriEdit.setSingleLine(false);
        uriEdit.setMaxLines(3);
        root.addView(uriEdit);

        Button pasteBtn = new Button(context);
        pasteBtn.setText(Se64I18n.tr(de, "Aus Zwischenablage einf\u00FCgen", "Paste from Clipboard"));
        pasteBtn.setOnClickListener(v -> {
            try {
                ClipboardManager cm = (ClipboardManager) context.getSystemService(Context.CLIPBOARD_SERVICE);
                if (cm != null && cm.hasPrimaryClip()) {
                    ClipData clip = cm.getPrimaryClip();
                    if (clip != null && clip.getItemCount() > 0) {
                        CharSequence cs = clip.getItemAt(0).coerceToText(context);
                        if (cs != null) uriEdit.setText(cs.toString().trim());
                    }
                }
            } catch (Throwable ignore) {}
        });
        root.addView(pasteBtn);

        TextView nameLabel = new TextView(context);
        nameLabel.setText(Se64I18n.tr(de, "Spielername (max 24 Zeichen)", "Player Name (max 24 chars)"));
        root.addView(nameLabel);

        final EditText nameEdit = new EditText(context);
        nameEdit.setHint("Dovahkiin");
        nameEdit.setText(existing.displayName);
        nameEdit.setSingleLine(true);
        root.addView(nameEdit);

        final CheckBox activeActorsCheck = new CheckBox(context);
        activeActorsCheck.setText(Se64I18n.tr(de,
                "Volle Actor-Synchronisation (aus f\u00FCr Retroid LOD)",
                "Full Actor Sync (off for low-end LOD)"));
        activeActorsCheck.setChecked(existing.activeActors);
        root.addView(activeActorsCheck);

        AlertDialog.Builder builder = new AlertDialog.Builder(context)
                .setTitle(Se64I18n.tr(de, "SE64 Co-op Einrichtung", "SE64 Co-op Setup"))
                .setView(root)
                .setPositiveButton(Se64I18n.tr(de, "Speichern & Aktivieren", "Save & Enable"), null)
                .setNeutralButton(Se64I18n.tr(de, "Abbrechen", "Cancel"), (dialog, which) -> dialog.dismiss());

        if (CoopSidecarManager.isCoopEnabled(runDir)) {
            builder.setNegativeButton(Se64I18n.tr(de, "Co-op deaktivieren", "Disable Co-op"), (dialog, which) -> {
                if (existingShm != null) existingShm.sendLeaveCoop();
                CoopSidecarManager.disableCoop(runDir);
                if (host != null) host.onCoopDisabled();
                dialog.dismiss();
            });
        }

        final AlertDialog dialog = builder.create();
        dialog.setOnShowListener(di -> {
            Button saveBtn = dialog.getButton(AlertDialog.BUTTON_POSITIVE);
            saveBtn.setOnClickListener(v -> {
                String uri = uriEdit.getText().toString().trim();
                String err = CoopSidecarManager.validateInviteUri(uri);
                if (err != null) {
                    errorView.setText(err);
                    errorView.setVisibility(View.VISIBLE);
                    return;
                }
                try {
                    CoopSidecarManager.writeCoopConfig(
                            runDir, socketDir, uri, nameEdit.getText().toString(), activeActorsCheck.isChecked());
                    Se64ConfigStore.rememberRecentCoopServer(runDir, uri);
                    if (host != null) host.onCoopEnabled();
                    dialog.dismiss();
                } catch (IOException | IllegalArgumentException e) {
                    Log.w(TAG, "writeCoopConfig failed: " + e.getMessage());
                    errorView.setText(Se64I18n.tr(de, "Fehler beim Speichern: ", "Save failed: ") + e.getMessage());
                    errorView.setVisibility(View.VISIBLE);
                }
            });
        });
        dialog.show();
    }

    private android.graphics.drawable.Drawable pillBg(int fillColor, int strokeColor, int radiusDp) {
        return Se64SkyrimTheme.panelBg(density, fillColor, strokeColor, radiusDp >= 12);
    }

    private int dp(int value) {
        return Math.round(value * density);
    }
}

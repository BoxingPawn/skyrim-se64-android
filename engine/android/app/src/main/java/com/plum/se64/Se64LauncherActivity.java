package com.plum.se64;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.StateListDrawable;
import android.net.Uri;
import android.os.Bundle;
import android.text.Editable;
import android.text.InputType;
import android.text.TextUtils;
import android.text.TextWatcher;
import android.util.Log;
import android.util.StateSet;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.View;
import android.view.ViewGroup;
import android.widget.AdapterView;
import android.widget.ArrayAdapter;
import android.widget.Button;
import android.widget.CheckBox;
import android.widget.CompoundButton;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.ScrollView;
import android.widget.Spinner;
import android.widget.TextView;

import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.Locale;
import java.util.concurrent.atomic.AtomicBoolean;

/**
 * Skyrim SE64 Startup Launcher & Options Menu running cleanly in {@code :launcher} before the
 * native game starts. Pure {@code android.* + java.*} (zero AndroidX, zero JNI).
 */
public class Se64LauncherActivity extends Activity {
    private static final String TAG = "se64-launcher";
    private static final String PREFS_NAME = "se64_launcher";
    private static final String KEY_RECENT_SERVERS = "recent_servers";
    private static final String KEY_GOG_TREE_URI = "saf_gog_tree_uri";
    private static final String KEY_STEAM_TREE_URI = "saf_steam_tree_uri";
    private static final int REQUEST_MOD_FILES = 0x6401;
    private static final int REQUEST_GOG_TREE = 0x6402;
    private static final int REQUEST_STEAM_TREE = 0x6403;
    private static final int REQUEST_MOD_FOLDER = 0x6404;
    private static final int REQUEST_MODPACK_FOLDER = 0x6405;

    /* Unified Skyrim SE obsidian, forged-iron & antique-brass palette */
    private static final int COL_BG_ROOT = Se64SkyrimTheme.BG_VOID;
    private static final int COL_BG_HEADER = Se64SkyrimTheme.BG_SURFACE;
    private static final int COL_BG_CARD = Se64SkyrimTheme.BG_PANEL_SOLID;
    private static final int COL_BG_ITEM = Se64SkyrimTheme.BG_INSET;
    private static final int COL_BG_BTN = Se64SkyrimTheme.BG_BTN;
    private static final int COL_BG_GOLD = Se64SkyrimTheme.BG_PRIMARY;
    private static final int COL_BG_COOP = Se64SkyrimTheme.BG_BTN;
    private static final int COL_BORDER_SLATE = Se64SkyrimTheme.BORDER_IRON;
    private static final int COL_BORDER_GOLD = Se64SkyrimTheme.BORDER_GOLD;
    private static final int COL_TEXT_PRIMARY = Se64SkyrimTheme.TEXT_BRIGHT;
    private static final int COL_TEXT_MUTED = Se64SkyrimTheme.TEXT_MUTED;
    private static final int COL_TEXT_GOLD = Se64SkyrimTheme.TEXT_GOLD;
    private static final int COL_OK = Se64SkyrimTheme.STATUS_OK;
    private static final int COL_WARN = Se64SkyrimTheme.STATUS_WARN;
    private static final int COL_ERR = Se64SkyrimTheme.STATUS_ERR;

    private float density;
    private File runDir;
    private File profileDir;
    private boolean suppressUiEvents;
    private int activeTab = 0;

    /* Loaded live state */
    private Se64ConfigStore.LanguageState langState = new Se64ConfigStore.LanguageState();
    private List<String> availableVoices = new ArrayList<>();
    private Se64ConfigStore.GraphicsConfig gfxConfig = new Se64ConfigStore.GraphicsConfig();
    private Se64ConfigStore.UiConfig uiConfig = new Se64ConfigStore.UiConfig();
    private CoopSidecarManager.CoopConfig coopConfig = new CoopSidecarManager.CoopConfig();
    private Se64VortexModTabController modTabController;
    private final List<String> recentServers = new ArrayList<>();
    private boolean linkVoiceToText = true;
    private int savedGamesCount;
    private boolean gameDataReady;
    private Se64GameBuilder.RuntimeStatus runtimeStatus = new Se64GameBuilder.RuntimeStatus();
    private Uri gogTreeUri;
    private Uri steamTreeUri;
    private final AtomicBoolean buildCancelFlag = new AtomicBoolean(false);
    private volatile boolean buildRunning;

    /* Header & footer */
    private TextView hdrTitleText;
    private TextView hdrMetaText;
    private TextView hdrDataBadge;
    private TextView hdrAeBadge;
    private TextView hdrLangBadge;
    private TextView hdrGfxBadge;
    private TextView hdrModsBadge;
    private TextView hdrSavesBadge;
    private TextView footerStatusText;

    /* Tabs & pages */
    private final Button[] tabButtons = new Button[5];
    private final View[] tabPages = new View[5];

    /* Tab 0: Start & Sprache */
    private Spinner textLangSpinner;
    private Spinner voiceSpinner;
    private CheckBox linkVoiceCheck;
    private CheckBox dlgSubtitlesCheck;
    private CheckBox genSubtitlesCheck;
    private CheckBox aeQuickCheck;
    private TextView summaryCardText;
    private Button quickCoopBtn;

    /* Tab 1: Optionen (Grafik, Leistung & Touch-Steuerung) */
    private Spinner qualitySpinner;
    private TextView qualityHintText;
    private TextView renderScaleLabel;
    private android.widget.SeekBar renderScaleSeek;
    private CheckBox fsrCheck;
    private Spinner fsrSharpSpinner;
    private Spinner colorGradeSpinner;
    private Spinner fpsCapSpinner;
    private Spinner hzSpinner;
    private CheckBox thermalStepdownCheck;
    private CheckBox perfBoostCheck;
    private Spinner timedAutosaveSpinner;
    private Spinner touchModeSpinner;
    private Spinner touchOpacitySpinner;
    private CheckBox touchAdaptiveCheck;
    private CheckBox fix1pCheck;
    private CheckBox shadowCadenceCheck;
    private CheckBox engineFixesCheck;

    private static final int[] AUTOSAVE_OPTIONS = {0, 3, 5, 10, 15};
    private static final String[] AUTOSAVE_LABELS_DE = {
            "Aus", "Alle 3 Minuten", "Alle 5 Minuten", "Alle 10 Minuten", "Alle 15 Minuten"
    };
    private static final String[] AUTOSAVE_LABELS_EN = {
            "Off", "Every 3 minutes", "Every 5 minutes", "Every 10 minutes", "Every 15 minutes"
    };

    private static final int[] TOUCH_OPACITY_OPTIONS = {35, 55, 75};
    private static final String[] TOUCH_OPACITY_LABELS_DE = {
            "Dezent (35%)",
            "Standard (55%)",
            "Deutlich (75%)"
    };
    private static final String[] TOUCH_OPACITY_LABELS_EN = {
            "Subtle (35%)",
            "Standard (55%)",
            "Clear (75%)"
    };

    /* Tab 2: Co-op & Server */
    private EditText coopUriEdit;
    private TextView coopValidateText;
    private EditText coopNameEdit;
    private CheckBox coopActiveActorsCheck;
    private LinearLayout recentServersBox;
    private TextView coopModParityText;

    /* Tab 3: Vortex-Style Mod Manager */

    /* Tab 4: Spieldaten & Anniversary Edition */
    private TextView runtimeStatusText;
    private TextView gogFolderLabel;
    private TextView steamFolderLabel;
    private ProgressBar builderProgressBar;
    private TextView builderLogText;
    private Button buildStartBtn;
    private Button buildCancelBtn;
    private TextView aeStatusBanner;
    private CheckBox aeEnableCheck;

    private static final int[] FPS_OPTIONS = {30, 40, 60, 0};
    private static final String[] FPS_LABELS_DE = {
            "30 FPS (Max. Akku / leise)",
            "40 FPS (Cool - Empfohlen)",
            "60 FPS",
            "Unbegrenzt (ohne Limit)"
    };
    private static final String[] FPS_LABELS_EN = {
            "30 FPS (Max Battery / Quiet)",
            "40 FPS (Cool - Recommended)",
            "60 FPS",
            "Uncapped (No Limit)"
    };
    private static final String[] SHARP_OPTIONS = {"0.0", "0.2", "0.5"};
    private static final String[] SHARP_LABELS_DE = {
            "0.0 (Maximale Sch\u00E4rfe)",
            "0.2 (Standard - Empfohlen)",
            "0.5 (Weich)"
    };
    private static final String[] SHARP_LABELS_EN = {
            "0.0 (Maximum Sharpness)",
            "0.2 (Standard - Recommended)",
            "0.5 (Soft)"
    };

    private boolean uiBuiltGerman;

    private boolean isDe() {
        return Se64I18n.isGerman(this);
    }

    private String tr(String de, String en) {
        return Se64I18n.tr(isDe(), de, en);
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        uiBuiltGerman = isDe();
        density = getResources().getDisplayMetrics().density;

        File filesDir = getFilesDir();
        File obbRoot = getObbDir();
        runDir = obbRoot == null ? new File(filesDir, "run") : new File(obbRoot, "run");
        try {
            profileDir = Se64PlayerProfile.prepare(filesDir, "default");
        } catch (IOException e) {
            Log.e(TAG, "profile prepare failed", e);
            profileDir = new File(filesDir, "profiles/default");
        }

        loadRecentServers();
        loadSavedTreeUris();
        suppressUiEvents = true;
        buildUi();
        if (getWindow() != null && getWindow().getDecorView() != null) {
            getWindow().getDecorView().post(this::applyImmersiveSafe);
        }
        reloadFromDisk();
        inspectSavedSafFoldersAsync();
    }

    private void applyImmersiveSafe() {
        try {
            if (getWindow() != null && getWindow().getDecorView() != null) {
                Se64Immersive.apply(Se64Immersive.forWindow(getWindow()));
            }
        } catch (Throwable t) {
            Log.w(TAG, "immersive apply skipped: " + t.getMessage());
        }
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) applyImmersiveSafe();
    }

    @Override
    protected void onResume() {
        super.onResume();
        if (isDe() != uiBuiltGerman) {
            recreate();
            return;
        }
        applyImmersiveSafe();
        reloadFromDisk();
    }

    @Override
    public void onConfigurationChanged(android.content.res.Configuration newConfig) {
        super.onConfigurationChanged(newConfig);
        if (isDe() != uiBuiltGerman) {
            recreate();
        }
    }

    @Override
    public boolean onKeyDown(int keyCode, KeyEvent event) {
        if (keyCode == KeyEvent.KEYCODE_BUTTON_L1) {
            selectTab((activeTab + 4) % 5);
            return true;
        }
        if (keyCode == KeyEvent.KEYCODE_BUTTON_R1) {
            selectTab((activeTab + 1) % 5);
            return true;
        }
        return super.onKeyDown(keyCode, event);
    }

    /* ==================== UI Construction ==================== */

    private void buildUi() {
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setBackgroundColor(COL_BG_ROOT);
        root.setPadding(dp(12), dp(8), dp(12), dp(8));

        /* 1. Skyrim Header (restrained serif masthead + clean metadata strip, no bubbly pill wall) */
        LinearLayout header = new LinearLayout(this);
        header.setOrientation(LinearLayout.HORIZONTAL);
        header.setGravity(Gravity.CENTER_VERTICAL);
        header.setPadding(dp(8), dp(4), dp(8), dp(4));

        LinearLayout titleCol = new LinearLayout(this);
        titleCol.setOrientation(LinearLayout.VERTICAL);
        hdrTitleText = new TextView(this);
        hdrTitleText.setText("SKYRIM SPECIAL EDITION");
        hdrTitleText.setTypeface(Typeface.SERIF, Typeface.BOLD);
        hdrTitleText.setTextColor(COL_TEXT_PRIMARY);
        hdrTitleText.setTextSize(TypedValue.COMPLEX_UNIT_SP, 16f);
        hdrTitleText.setLetterSpacing(0.12f);
        titleCol.addView(hdrTitleText);

        TextView subtitle = new TextView(this);
        subtitle.setText("THE ELDER SCROLLS V");
        subtitle.setTypeface(Typeface.SERIF, Typeface.NORMAL);
        subtitle.setTextColor(COL_TEXT_GOLD);
        subtitle.setTextSize(TypedValue.COMPLEX_UNIT_SP, 9.5f);
        subtitle.setLetterSpacing(0.18f);
        titleCol.addView(subtitle);

        LinearLayout.LayoutParams titleLp = new LinearLayout.LayoutParams(
                0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
        header.addView(titleCol, titleLp);

        hdrMetaText = new TextView(this);
        hdrMetaText.setTextColor(COL_TEXT_MUTED);
        hdrMetaText.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11f);
        hdrMetaText.setGravity(Gravity.END | Gravity.CENTER_VERTICAL);
        hdrMetaText.setSingleLine(true);
        hdrMetaText.setEllipsize(TextUtils.TruncateAt.END);
        header.addView(hdrMetaText);
        root.addView(header);
        root.addView(Se64SkyrimTheme.makeDivider(this, density, true));

        /* 2. Skyrim Underline Navigation Bar */
        LinearLayout tabRow = new LinearLayout(this);
        tabRow.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams tabRowLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        tabRowLp.topMargin = dp(2);
        String[] tabNames = {
                tr("START", "PLAY"),
                tr("OPTIONEN", "OPTIONS"),
                tr("MEHRSPIELER", "MULTIPLAYER"),
                "MODS",
                tr("SPIELDATEN", "GAME DATA")
        };
        for (int i = 0; i < 5; i++) {
            final int idx = i;
            Button btn = new Button(this);
            btn.setText(tabNames[i]);
            btn.setAllCaps(false);
            btn.setSingleLine(true);
            btn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11.5f);
            btn.setTypeface(Typeface.SERIF, Typeface.BOLD);
            btn.setLetterSpacing(0.10f);
            btn.setMinimumHeight(dp(34));
            btn.setMinHeight(dp(34));
            btn.setPadding(dp(8), dp(2), dp(8), dp(4));
            btn.setFocusable(true);
            btn.setOnClickListener(v -> selectTab(idx));
            LinearLayout.LayoutParams bLp = new LinearLayout.LayoutParams(
                    0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
            if (i > 0) bLp.leftMargin = dp(4);
            tabRow.addView(btn, bLp);
            tabButtons[i] = btn;
        }
        root.addView(tabRow, tabRowLp);

        /* 3. Content Area */
        FrameLayout contentFrame = new FrameLayout(this);
        LinearLayout.LayoutParams cfLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, 0, 1f);
        cfLp.topMargin = dp(8);
        tabPages[0] = buildStartLangPage();
        tabPages[1] = buildGraphicsPage();
        tabPages[2] = buildCoopPage();
        tabPages[3] = buildModsPage();
        tabPages[4] = buildDataAePage();
        for (int i = 0; i < 5; i++) {
            contentFrame.addView(tabPages[i], new FrameLayout.LayoutParams(
                    FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT));
        }
        root.addView(contentFrame, cfLp);

        /* 4. Slim Skyrim Footer Bar */
        LinearLayout footer = new LinearLayout(this);
        footer.setOrientation(LinearLayout.HORIZONTAL);
        footer.setGravity(Gravity.CENTER_VERTICAL);
        footer.setBackground(Se64SkyrimTheme.panelBg(density, COL_BG_HEADER, Se64SkyrimTheme.BORDER_DIM, false));
        footer.setPadding(dp(10), dp(5), dp(10), dp(5));
        LinearLayout.LayoutParams footLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        footLp.topMargin = dp(7);

        footerStatusText = new TextView(this);
        footerStatusText.setTextColor(COL_TEXT_MUTED);
        footerStatusText.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11f);
        footerStatusText.setSingleLine(true);
        footerStatusText.setEllipsize(TextUtils.TruncateAt.END);
        footer.addView(footerStatusText, new LinearLayout.LayoutParams(
                0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));

        Button saveBtn = Se64SkyrimTheme.makeSecondaryButton(this, density, tr("Speichern", "Save"));
        saveBtn.setOnClickListener(v -> {
            if (applyAllConfigToDisk(null)) {
                setStatus(tr("Einstellungen gespeichert.", "Settings saved."), COL_OK);
            }
        });
        footer.addView(saveBtn, btnMarginLeft(0));

        Button playFooterBtn = Se64SkyrimTheme.makePrimaryButton(this, density, tr("SPIELEN", "PLAY"));
        playFooterBtn.setOnClickListener(v -> launchGameSolo());
        footer.addView(playFooterBtn, btnMarginLeft(8));

        root.addView(footer, footLp);
        setContentView(root);
        selectTab(0);
    }

    private View buildStartLangPage() {
        ScrollView scroll = new ScrollView(this);
        scroll.setFillViewport(true);
        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);

        /* Left card: Language & Edition */
        LinearLayout leftCard = makeCard();
        leftCard.addView(makeSectionTitle(tr("Sprache & Edition", "Language & Edition")));
        leftCard.addView(Se64SkyrimTheme.makeDivider(this, density, false));

        leftCard.addView(makeFieldLabel(tr("Textsprache", "Text Language")));
        textLangSpinner = makeSpinner();
        List<String> langLabels = new ArrayList<>();
        for (Se64ConfigStore.LanguageSpec l : Se64ConfigStore.LanguageSpec.values()) {
            langLabels.add(l.label);
        }
        setSpinnerItems(textLangSpinner, langLabels);
        textLangSpinner.setOnItemSelectedListener(new AdapterView.OnItemSelectedListener() {
            @Override public void onItemSelected(AdapterView<?> p, View v, int pos, long id) {
                if (suppressUiEvents) return;
                Se64ConfigStore.LanguageSpec spec = Se64ConfigStore.LanguageSpec.values()[pos];
                if (linkVoiceToText) {
                    int vi = availableVoices.indexOf(spec.defaultVoice);
                    if (vi >= 0 && voiceSpinner != null) {
                        suppressUiEvents = true;
                        voiceSpinner.setSelection(vi);
                        suppressUiEvents = false;
                    }
                }
                refreshHeaderBadgesAndSummary();
            }
            @Override public void onNothingSelected(AdapterView<?> p) {}
        });
        leftCard.addView(textLangSpinner);

        linkVoiceCheck = makeCheckbox(tr("Sprachausgabe an Textsprache koppeln", "Match voiceover to text language"));
        linkVoiceCheck.setChecked(true);
        linkVoiceCheck.setOnCheckedChangeListener((btn, checked) -> {
            linkVoiceToText = checked;
            if (!suppressUiEvents && checked && textLangSpinner != null) {
                Se64ConfigStore.LanguageSpec spec =
                        Se64ConfigStore.LanguageSpec.values()[textLangSpinner.getSelectedItemPosition()];
                int vi = availableVoices.indexOf(spec.defaultVoice);
                if (vi >= 0) voiceSpinner.setSelection(vi);
            }
        });
        leftCard.addView(linkVoiceCheck, topMargin(4));

        leftCard.addView(makeFieldLabel(tr("Sprachausgabe", "Voiceover")), topMargin(4));
        voiceSpinner = makeSpinner();
        voiceSpinner.setOnItemSelectedListener(new AdapterView.OnItemSelectedListener() {
            @Override public void onItemSelected(AdapterView<?> p, View v, int pos, long id) {
                if (!suppressUiEvents) refreshHeaderBadgesAndSummary();
            }
            @Override public void onNothingSelected(AdapterView<?> p) {}
        });
        leftCard.addView(voiceSpinner);

        dlgSubtitlesCheck = makeCheckbox(tr("Dialog-Untertitel", "Dialogue Subtitles"));
        genSubtitlesCheck = makeCheckbox(tr("Allgemeine Untertitel", "General Subtitles"));
        aeQuickCheck = makeCheckbox(tr("Anniversary Edition (70 Creation-Club-Inhalte)", "Anniversary Edition (70 Creation Club items)"));
        aeQuickCheck.setOnCheckedChangeListener((b, c) -> {
            if (!suppressUiEvents) onAeToggleRequested(c);
        });
        leftCard.addView(dlgSubtitlesCheck, topMargin(4));
        leftCard.addView(genSubtitlesCheck, topMargin(1));
        leftCard.addView(aeQuickCheck, topMargin(4));

        LinearLayout.LayoutParams leftLp = new LinearLayout.LayoutParams(
                0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
        row.addView(leftCard, leftLp);

        /* Right card: Overview & Play */
        LinearLayout rightCard = makeCard();
        rightCard.addView(makeSectionTitle(tr("\u00DCbersicht", "Overview")));
        rightCard.addView(Se64SkyrimTheme.makeDivider(this, density, false));

        summaryCardText = new TextView(this);
        summaryCardText.setTextColor(COL_TEXT_PRIMARY);
        summaryCardText.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f);
        summaryCardText.setLineSpacing(dp(4), 1f);
        rightCard.addView(summaryCardText, new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, 0, 1f));

        Button bigSolo = Se64SkyrimTheme.makePrimaryButton(this, density, tr("SPIELEN", "PLAY"));
        bigSolo.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13.5f);
        bigSolo.setMinimumHeight(dp(44));
        bigSolo.setMinHeight(dp(44));
        bigSolo.setOnClickListener(v -> launchGameSolo());
        rightCard.addView(bigSolo, topMargin(10));

        quickCoopBtn = Se64SkyrimTheme.makeSecondaryButton(this, density, tr("MEHRSPIELER EINRICHTEN", "SET UP MULTIPLAYER"));
        quickCoopBtn.setTypeface(Typeface.SERIF, Typeface.BOLD);
        quickCoopBtn.setLetterSpacing(0.06f);
        quickCoopBtn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f);
        quickCoopBtn.setMinimumHeight(dp(38));
        quickCoopBtn.setMinHeight(dp(38));
        quickCoopBtn.setOnClickListener(v -> launchGameCoopFromAnywhere());
        rightCard.addView(quickCoopBtn, topMargin(6));

        TextView inGameCoopHint = new TextView(this);
        inGameCoopHint.setText(tr(
                "Mehrspieler & Touch-Layout sind jederzeit auch im Spiel \u00FCber \u25C7 MEN\u00DC erreichbar.",
                "Multiplayer & Touch Layout are also available in-game anytime via \u25C7 MENU."));
        inGameCoopHint.setTextColor(COL_TEXT_MUTED);
        inGameCoopHint.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10.5f);
        rightCard.addView(inGameCoopHint, topMargin(6));

        LinearLayout.LayoutParams rightLp = new LinearLayout.LayoutParams(
                0, LinearLayout.LayoutParams.MATCH_PARENT, 1f);
        rightLp.leftMargin = dp(10);
        row.addView(rightCard, rightLp);

        scroll.addView(row);
        return scroll;
    }

    private View buildGraphicsPage() {
        ScrollView scroll = new ScrollView(this);
        scroll.setFillViewport(true);
        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);

        /* Left card: Quality, Resolution & FSR */
        boolean de = isDe();
        LinearLayout left = makeCard();
        left.addView(makeSectionTitle(tr("Grafik & Aufl\u00F6sung", "Graphics & Resolution")));
        left.addView(Se64SkyrimTheme.makeDivider(this, density, false));

        left.addView(makeFieldLabel(tr("Grafik-Qualit\u00E4t", "Graphics Quality")));
        qualitySpinner = makeSpinner();
        List<String> qLabels = new ArrayList<>();
        for (Se64ConfigStore.QualityPreset q : Se64ConfigStore.QualityPreset.values()) {
            qLabels.add(q.label(de));
        }
        setSpinnerItems(qualitySpinner, qLabels);
        qualityHintText = new TextView(this);
        qualityHintText.setTextColor(COL_TEXT_MUTED);
        qualityHintText.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11f);
        qualitySpinner.setOnItemSelectedListener(new AdapterView.OnItemSelectedListener() {
            @Override public void onItemSelected(AdapterView<?> p, View v, int pos, long id) {
                Se64ConfigStore.QualityPreset q = Se64ConfigStore.QualityPreset.values()[pos];
                qualityHintText.setText(q.summary(isDe()));
                if (!suppressUiEvents) refreshHeaderBadgesAndSummary();
            }
            @Override public void onNothingSelected(AdapterView<?> p) {}
        });
        left.addView(qualitySpinner);
        left.addView(qualityHintText, topMargin(4));

        renderScaleLabel = makeFieldLabel(tr("Render-Skala: 80 % (1536x864 -> 1080p)", "Render Scale: 80 % (1536x864 -> 1080p)"));
        left.addView(renderScaleLabel, topMargin(8));
        renderScaleSeek = new android.widget.SeekBar(this);
        renderScaleSeek.setMax(10); /* 0..10 => 50%..100% in 5% steps */
        renderScaleSeek.setProgress(6); /* 80% default */
        renderScaleSeek.setOnSeekBarChangeListener(new android.widget.SeekBar.OnSeekBarChangeListener() {
            @Override public void onProgressChanged(android.widget.SeekBar sb, int prog, boolean fromUser) {
                int pct = 50 + prog * 5;
                boolean is100 = pct >= 100;
                updateRenderScaleLabel(pct);
                if (fsrCheck != null) fsrCheck.setEnabled(!is100);
                if (fsrSharpSpinner != null) {
                    fsrSharpSpinner.setEnabled(!is100 && fsrCheck != null && fsrCheck.isChecked());
                }
                if (!suppressUiEvents) refreshHeaderBadgesAndSummary();
            }
            @Override public void onStartTrackingTouch(android.widget.SeekBar sb) {}
            @Override public void onStopTrackingTouch(android.widget.SeekBar sb) {}
        });
        left.addView(renderScaleSeek);

        fsrCheck = makeCheckbox("AMD FSR 1.0 Upscaling (1080p)");
        fsrCheck.setOnCheckedChangeListener((b, c) -> {
            int pct = renderScaleSeek != null ? (50 + renderScaleSeek.getProgress() * 5) : 80;
            boolean is100 = pct >= 100;
            if (fsrSharpSpinner != null) fsrSharpSpinner.setEnabled(!is100 && c);
            if (!suppressUiEvents) refreshHeaderBadgesAndSummary();
        });
        left.addView(fsrCheck, topMargin(6));

        left.addView(makeFieldLabel(tr("FSR-Sch\u00E4rfe", "FSR Sharpness")), topMargin(4));
        fsrSharpSpinner = makeSpinner();
        List<String> sharpItems = new ArrayList<>();
        Collections.addAll(sharpItems, de ? SHARP_LABELS_DE : SHARP_LABELS_EN);
        setSpinnerItems(fsrSharpSpinner, sharpItems);
        left.addView(fsrSharpSpinner);

        left.addView(makeFieldLabel(tr("Farbstil (ENB-Look, 0 FPS Kosten)", "Color Style (ENB Look, 0 FPS Cost)")), topMargin(8));
        colorGradeSpinner = makeSpinner();
        List<String> cgItems = new ArrayList<>();
        Collections.addAll(cgItems, Se64PerfCtlBridge.colorLabels(de));
        setSpinnerItems(colorGradeSpinner, cgItems);
        colorGradeSpinner.setOnItemSelectedListener(new AdapterView.OnItemSelectedListener() {
            @Override public void onItemSelected(AdapterView<?> p, View v, int pos, long id) {
                if (!suppressUiEvents) refreshHeaderBadgesAndSummary();
            }
            @Override public void onNothingSelected(AdapterView<?> p) {}
        });
        left.addView(colorGradeSpinner);

        row.addView(left, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));

        /* Right card: Performance, Touch Controller & Engine Fixes */
        LinearLayout right = makeCard();
        right.addView(makeSectionTitle(tr("Leistung & Steuerung", "Performance & Controls")));
        right.addView(Se64SkyrimTheme.makeDivider(this, density, false));

        right.addView(makeFieldLabel(tr("Bildrate (FPS-Limit)", "Frame Rate (FPS Cap)")));
        fpsCapSpinner = makeSpinner();
        List<String> fpsList = new ArrayList<>();
        Collections.addAll(fpsList, de ? FPS_LABELS_DE : FPS_LABELS_EN);
        setSpinnerItems(fpsCapSpinner, fpsList);
        fpsCapSpinner.setOnItemSelectedListener(new AdapterView.OnItemSelectedListener() {
            @Override public void onItemSelected(AdapterView<?> p, View v, int pos, long id) {
                if (!suppressUiEvents) refreshHeaderBadgesAndSummary();
            }
            @Override public void onNothingSelected(AdapterView<?> p) {}
        });
        right.addView(fpsCapSpinner);

        right.addView(makeFieldLabel(tr("Bildwiederholrate", "Refresh Rate")), topMargin(6));
        hzSpinner = makeSpinner();
        List<String> hzList = new ArrayList<>();
        hzList.add(tr("120 Hz (Empfohlen)", "120 Hz (Recommended)"));
        hzList.add("60 Hz");
        setSpinnerItems(hzSpinner, hzList);
        right.addView(hzSpinner);

        right.addView(makeFieldLabel(tr("Touch-Controller-Layout", "Touch Controller Layout")), topMargin(8));
        touchModeSpinner = makeSpinner();
        List<String> tmList = new ArrayList<>();
        for (Se64ConfigStore.TouchMode m : Se64ConfigStore.TouchMode.values()) tmList.add(m.label(de));
        setSpinnerItems(touchModeSpinner, tmList);
        touchModeSpinner.setOnItemSelectedListener(new AdapterView.OnItemSelectedListener() {
            @Override public void onItemSelected(AdapterView<?> p, View v, int pos, long id) {
                if (suppressUiEvents) return;
                boolean off = Se64ConfigStore.TouchMode.values()[pos] == Se64ConfigStore.TouchMode.OFF;
                if (touchOpacitySpinner != null) touchOpacitySpinner.setEnabled(!off);
                if (touchAdaptiveCheck != null) touchAdaptiveCheck.setEnabled(!off);
                refreshHeaderBadgesAndSummary();
            }
            @Override public void onNothingSelected(AdapterView<?> p) {}
        });
        right.addView(touchModeSpinner);

        right.addView(makeFieldLabel(tr("Touch-Deckkraft", "Touch Opacity")), topMargin(6));
        touchOpacitySpinner = makeSpinner();
        List<String> opList = new ArrayList<>();
        Collections.addAll(opList, de ? TOUCH_OPACITY_LABELS_DE : TOUCH_OPACITY_LABELS_EN);
        setSpinnerItems(touchOpacitySpinner, opList);
        right.addView(touchOpacitySpinner);

        touchAdaptiveCheck = makeCheckbox(tr(
                "Situationsangepasstes Touch-Layout (Men\u00FC / Erkunden / Kampf)",
                "Context-Adaptive Touch Layout (Menu / Explore / Combat)"));
        touchAdaptiveCheck.setOnCheckedChangeListener((b, c) -> {
            if (!suppressUiEvents) refreshHeaderBadgesAndSummary();
        });
        right.addView(touchAdaptiveCheck, topMargin(4));

        right.addView(makeFieldLabel(tr("Auto-Speichern (Im Spiel)", "Auto-Save (In-Game)")), topMargin(6));
        timedAutosaveSpinner = makeSpinner();
        List<String> asList = new ArrayList<>();
        Collections.addAll(asList, de ? AUTOSAVE_LABELS_DE : AUTOSAVE_LABELS_EN);
        setSpinnerItems(timedAutosaveSpinner, asList);
        right.addView(timedAutosaveSpinner);

        thermalStepdownCheck = makeCheckbox(tr(
                "Thermal Step-Down (60 -> 40 -> 30 FPS bei Hitze)",
                "Thermal Step-Down (60 -> 40 -> 30 FPS under heat)"));
        perfBoostCheck = makeCheckbox("ADPF-Boost & Fast-Core-Pinning");
        fix1pCheck = makeCheckbox(tr("Egoperspektive-Tiefenfix (Adreno)", "First-Person Depth Fix (Adreno)"));
        shadowCadenceCheck = makeCheckbox(tr("Schatten-Kadenz (experimentell)", "Shadow Cadence (experimental)"));
        engineFixesCheck = makeCheckbox(tr("Engine- & Stabilit\u00E4ts-Fixes", "Engine & Stability Fixes"));
        right.addView(thermalStepdownCheck, topMargin(6));
        right.addView(perfBoostCheck, topMargin(2));
        right.addView(fix1pCheck, topMargin(2));
        right.addView(shadowCadenceCheck, topMargin(2));
        right.addView(engineFixesCheck, topMargin(2));

        LinearLayout.LayoutParams rLp = new LinearLayout.LayoutParams(
                0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
        rLp.leftMargin = dp(10);
        row.addView(right, rLp);

        scroll.addView(row);
        return scroll;
    }

    private View buildCoopPage() {
        ScrollView scroll = new ScrollView(this);
        scroll.setFillViewport(true);
        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);

        /* Left card: Server Invite & Player */
        LinearLayout left = makeCard();
        left.addView(makeSectionTitle(tr("Co-op Server beitreten", "Join Co-op Server")));

        left.addView(makeFieldLabel("Server Invite-URI (se64coop://...)"));
        coopUriEdit = makeEditText("se64coop://host:27500/token?fp=<64-hex>&w=tamriel");
        coopUriEdit.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_URI);
        coopUriEdit.setMaxLines(2);
        coopUriEdit.addTextChangedListener(new TextWatcher() {
            @Override public void beforeTextChanged(CharSequence s, int start, int count, int after) {}
            @Override public void onTextChanged(CharSequence s, int start, int before, int count) {}
            @Override public void afterTextChanged(Editable s) {
                if (!suppressUiEvents) updateCoopValidationBanner();
            }
        });
        left.addView(coopUriEdit);

        LinearLayout uriBtns = new LinearLayout(this);
        uriBtns.setOrientation(LinearLayout.HORIZONTAL);
        Button pasteBtn = makeButton(tr("Einf\u00FCgen", "Paste"), COL_BG_BTN, COL_BORDER_SLATE);
        pasteBtn.setOnClickListener(v -> pasteClipboardIntoUri());
        Button clearBtn = makeButton(tr("Leeren", "Clear"), COL_BG_BTN, COL_BORDER_SLATE);
        clearBtn.setOnClickListener(v -> coopUriEdit.setText(""));
        uriBtns.addView(pasteBtn, btnMarginLeft(0));
        uriBtns.addView(clearBtn, btnMarginLeft(6));
        left.addView(uriBtns, topMargin(6));

        coopValidateText = new TextView(this);
        coopValidateText.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11.5f);
        coopValidateText.setPadding(dp(8), dp(6), dp(8), dp(6));
        left.addView(coopValidateText, topMargin(6));

        left.addView(makeFieldLabel(tr("Spielername (max. 24 Zeichen)", "Player Name (max. 24 chars)")), topMargin(6));
        coopNameEdit = makeEditText("Dovahkiin");
        coopNameEdit.setSingleLine(true);
        left.addView(coopNameEdit);

        coopActiveActorsCheck = makeCheckbox(tr(
                "Mitspieler-Animationen, Ausr\u00FCstung & Aussehen syncen",
                "Sync teammate animations, equipment & appearance"));
        left.addView(coopActiveActorsCheck, topMargin(6));

        LinearLayout actionRow = new LinearLayout(this);
        actionRow.setOrientation(LinearLayout.HORIZONTAL);
        Button saveCoopBtn = Se64SkyrimTheme.makeSecondaryButton(this, density, tr("Co-op speichern", "Save Co-op"));
        saveCoopBtn.setOnClickListener(v -> saveCoopOnly());
        Button joinCoopBtn = Se64SkyrimTheme.makePrimaryButton(this, density, tr("BEITRETEN & STARTEN", "JOIN & PLAY"));
        joinCoopBtn.setOnClickListener(v -> launchGameCoopExplicit());
        actionRow.addView(saveCoopBtn, btnMarginLeft(0));
        actionRow.addView(joinCoopBtn, btnMarginLeft(8));
        left.addView(actionRow, topMargin(8));

        row.addView(left, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1.1f));

        /* Right card: Saved Servers & Mod-Parity Hint */
        LinearLayout right = makeCard();
        right.addView(makeSectionTitle(tr("Gespeicherte Server & Mod-Parit\u00E4t", "Saved Servers & Mod Parity")));

        recentServersBox = new LinearLayout(this);
        recentServersBox.setOrientation(LinearLayout.VERTICAL);
        right.addView(recentServersBox);

        coopModParityText = new TextView(this);
        coopModParityText.setTextColor(COL_TEXT_MUTED);
        coopModParityText.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11.5f);
        coopModParityText.setBackground(boxBg(COL_BG_ITEM, COL_BORDER_SLATE, 6, 1));
        coopModParityText.setPadding(dp(8), dp(8), dp(8), dp(8));
        right.addView(coopModParityText, topMargin(8));

        LinearLayout.LayoutParams rLp = new LinearLayout.LayoutParams(
                0, LinearLayout.LayoutParams.WRAP_CONTENT, 0.9f);
        rLp.leftMargin = dp(8);
        row.addView(right, rLp);

        scroll.addView(row);
        return scroll;
    }

    private View buildModsPage() {
        modTabController = new Se64VortexModTabController(this, runDir, new Se64VortexModTabController.HostCallbacks() {
            @Override public void onModsStateChanged() {
                if (!suppressUiEvents) refreshHeaderBadgesAndSummary();
            }
            @Override public void onStatus(String msg, int color) {
                setStatus(msg, color);
            }
            @Override public void onPickModFiles() {
                launchModPicker();
            }
            @Override public void onPickModFolder() {
                pickTreeFolder(REQUEST_MOD_FOLDER);
            }
            @Override public void onPickModpackFolder() {
                pickTreeFolder(REQUEST_MODPACK_FOLDER);
            }
            @Override public void onJumpToDataAeTab() {
                selectTab(4);
            }
            @Override public void onCopyCompatHash(String hash) {
                copyModHashToClipboard(hash);
            }
            @Override public InputStream openBundledCoopEsp() throws IOException {
                return getAssets().open("SE64Coop.esp");
            }
        });
        return modTabController.buildView();
    }

    private View buildDataAePage() {
        ScrollView scroll = new ScrollView(this);
        scroll.setFillViewport(true);
        LinearLayout row = new LinearLayout(this);
        row.setOrientation(LinearLayout.HORIZONTAL);

        /* Left card: In-App Spieldaten-Builder */
        LinearLayout left = makeCard();
        left.addView(makeSectionTitle(tr("In-App Spieldaten-Builder", "In-App Game Data Builder")));

        runtimeStatusText = new TextView(this);
        runtimeStatusText.setTextColor(COL_TEXT_PRIMARY);
        runtimeStatusText.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11.5f);
        runtimeStatusText.setBackground(boxBg(COL_BG_ITEM, COL_BORDER_SLATE, 6, 1));
        runtimeStatusText.setPadding(dp(8), dp(6), dp(8), dp(6));
        left.addView(runtimeStatusText);

        LinearLayout gogRow = new LinearLayout(this);
        gogRow.setOrientation(LinearLayout.HORIZONTAL);
        gogRow.setGravity(Gravity.CENTER_VERTICAL);
        Button pickGogBtn = makeButton(tr("GOG-Ordner (SE 1.6.1179)", "GOG Folder (SE 1.6.1179)"), COL_BG_BTN, COL_BORDER_SLATE);
        pickGogBtn.setOnClickListener(v -> pickTreeFolder(REQUEST_GOG_TREE));
        gogRow.addView(pickGogBtn, btnMarginLeft(0));
        gogFolderLabel = new TextView(this);
        gogFolderLabel.setText(tr("Nicht ausgewaehlt", "Not selected"));
        gogFolderLabel.setTextColor(COL_TEXT_MUTED);
        gogFolderLabel.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11f);
        gogFolderLabel.setPadding(dp(8), 0, 0, 0);
        gogRow.addView(gogFolderLabel, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));
        left.addView(gogRow, topMargin(8));

        LinearLayout steamRow = new LinearLayout(this);
        steamRow.setOrientation(LinearLayout.HORIZONTAL);
        steamRow.setGravity(Gravity.CENTER_VERTICAL);
        Button pickSteamBtn = makeButton(tr("Steam AE-Ordner (70 CC/DE)", "Steam AE Folder (70 CC)"), COL_BG_BTN, COL_BORDER_SLATE);
        pickSteamBtn.setOnClickListener(v -> pickTreeFolder(REQUEST_STEAM_TREE));
        steamRow.addView(pickSteamBtn, btnMarginLeft(0));
        steamFolderLabel = new TextView(this);
        steamFolderLabel.setText(tr("Optional / nicht gewaehlt", "Optional / not selected"));
        steamFolderLabel.setTextColor(COL_TEXT_MUTED);
        steamFolderLabel.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11f);
        steamFolderLabel.setPadding(dp(8), 0, 0, 0);
        steamRow.addView(steamFolderLabel, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));
        left.addView(steamRow, topMargin(6));

        LinearLayout actRow = new LinearLayout(this);
        actRow.setOrientation(LinearLayout.HORIZONTAL);
        buildStartBtn = makeButton(tr("In der App bauen / pr\u00FCfen", "Build / Verify in App"), COL_BG_GOLD, COL_BORDER_GOLD);
        buildStartBtn.setOnClickListener(v -> startInAppBuild());
        buildCancelBtn = makeButton(tr("Abbrechen", "Cancel"), COL_BG_BTN, COL_BORDER_SLATE);
        buildCancelBtn.setEnabled(false);
        buildCancelBtn.setOnClickListener(v -> {
            buildCancelFlag.set(true);
            setStatus(tr("Abbruch angefordert...", "Cancellation requested..."), COL_WARN);
        });
        Button rescanBtn = makeButton(tr("Status neu pr\u00FCfen", "Rescan Status"), COL_BG_BTN, COL_BORDER_SLATE);
        rescanBtn.setOnClickListener(v -> {
            reloadFromDisk();
            inspectSavedSafFoldersAsync();
            setStatus(tr("Laufzeitstatus aktualisiert.", "Runtime status refreshed."), COL_TEXT_MUTED);
        });
        actRow.addView(buildStartBtn, btnMarginLeft(0));
        actRow.addView(buildCancelBtn, btnMarginLeft(6));
        actRow.addView(rescanBtn, btnMarginLeft(6));
        left.addView(actRow, topMargin(8));

        builderProgressBar = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
        builderProgressBar.setMax(100);
        builderProgressBar.setProgress(0);
        left.addView(builderProgressBar, topMargin(6));

        builderLogText = new TextView(this);
        builderLogText.setText(tr(
                "Waehle deinen GOG-Skyrim-SE-Ordner (und optional den Steam-AE-Ordner) zum Bauen in der App.",
                "Select your GOG Skyrim SE folder (and optionally Steam AE folder) to build in-app."));
        builderLogText.setTextColor(COL_TEXT_MUTED);
        builderLogText.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11f);
        left.addView(builderLogText, topMargin(4));

        row.addView(left, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1.1f));

        /* Right card: Anniversary Edition Toggle */
        LinearLayout right = makeCard();
        right.addView(makeSectionTitle("Anniversary Edition (Creation Club)"));

        aeStatusBanner = new TextView(this);
        aeStatusBanner.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f);
        aeStatusBanner.setPadding(dp(8), dp(8), dp(8), dp(8));
        right.addView(aeStatusBanner);

        aeEnableCheck = makeCheckbox(tr(
                "Anniversary Edition aktivieren (70 Zusatz-Inhalte)",
                "Enable Anniversary Edition (70 Creation Club items)"));
        aeEnableCheck.setOnCheckedChangeListener((b, c) -> {
            if (!suppressUiEvents) onAeToggleRequested(c);
        });
        right.addView(aeEnableCheck, topMargin(10));

        TextView aeHint = new TextView(this);
        aeHint.setText(tr(
                "Hinweise:\n"
                        + "\u2022 Schaltet alle 70 AE-Upgrade-Plugins + BSAs (140 Dateien) atomar zwischen Game/Data/ und Game/AE-Disabled/ um.\n"
                        + "\u2022 Game/Skyrim.ccc (2035 B) und deine Spielst\u00E4nde (Saves/*.ess) bleiben immer unver\u00E4ndert.\n"
                        + "\u2022 Die 4 kostenlosen SE-Inhalte (Angeln, Heilige & Verf\u00FChrer, Kuriosit\u00E4ten, \u00DCberlebensmodus) bleiben aktiv.\n"
                        + "\u2022 F\u00FCr Game-image.bin ist GOG 1.6.1179 (SkyrimSE.exe + __redist/DirectX) n\u00F6tig; Steam AE liefert die 70 AE-Mods, Deutsch-Stimmen und optional Data-Fallback.",
                "Notes:\n"
                        + "\u2022 Atomically toggles all 70 AE upgrade plugins + BSAs (140 files) between Game/Data/ and Game/AE-Disabled/.\n"
                        + "\u2022 Game/Skyrim.ccc (2035 B) and your saves (Saves/*.ess) are never modified.\n"
                        + "\u2022 The 4 free SE creations (Fishing, Saints & Seducers, Rare Curios, Survival Mode) remain active.\n"
                        + "\u2022 GOG 1.6.1179 (SkyrimSE.exe + __redist/DirectX) is required for Game-image.bin; Steam AE provides the 70 AE items and optional Data fallback."));
        aeHint.setTextColor(COL_TEXT_MUTED);
        aeHint.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11f);
        aeHint.setLineSpacing(dp(2), 1f);
        right.addView(aeHint, topMargin(10));

        LinearLayout.LayoutParams rLp = new LinearLayout.LayoutParams(
                0, LinearLayout.LayoutParams.WRAP_CONTENT, 0.9f);
        rLp.leftMargin = dp(8);
        row.addView(right, rLp);

        scroll.addView(row);
        return scroll;
    }

    /* ==================== State Load / Bind / Save / Launch ==================== */

    private void reloadFromDisk() {
        suppressUiEvents = true;
        try {
            runtimeStatus = Se64GameBuilder.inspectRuntime(runDir);
            gameDataReady = Se64ConfigStore.isGameDataReady(runDir);
            savedGamesCount = Se64ConfigStore.countSaves(profileDir);
            availableVoices = Se64ConfigStore.detectAvailableVoices(runDir);
            langState = Se64ConfigStore.readLanguageState(runDir, profileDir);
            gfxConfig = Se64ConfigStore.readGraphics(runDir);
            uiConfig = Se64ConfigStore.readUiConfig(runDir);
            coopConfig = CoopSidecarManager.readCoopConfig(runDir);
            loadRecentServers();
            if (modTabController != null) {
                modTabController.reloadFromDisk();
            }

            /* Language tab */
            List<String> voiceLabels = new ArrayList<>();
            for (String vc : availableVoices) voiceLabels.add(Se64ConfigStore.voiceDisplayName(vc));
            setSpinnerItems(voiceSpinner, voiceLabels);

            Se64ConfigStore.LanguageSpec[] langs = Se64ConfigStore.LanguageSpec.values();
            int langIdx = 0;
            for (int i = 0; i < langs.length; i++) {
                if (langs[i] == langState.textLang) {
                    langIdx = i;
                    break;
                }
            }
            textLangSpinner.setSelection(langIdx);

            int voiceIdx = availableVoices.indexOf(langState.voiceCode);
            if (voiceIdx < 0) voiceIdx = 0;
            voiceSpinner.setSelection(voiceIdx);
            linkVoiceToText = langState.voiceCode.equals(langState.textLang.defaultVoice);
            linkVoiceCheck.setChecked(linkVoiceToText);
            dlgSubtitlesCheck.setChecked(gfxConfig.dialogueSubtitles);
            genSubtitlesCheck.setChecked(gfxConfig.generalSubtitles);

            /* Graphics tab */
            qualitySpinner.setSelection(gfxConfig.quality.ordinal());
            qualityHintText.setText(gfxConfig.quality.summary(isDe()));
            int scalePct = gfxConfig.effectiveScalePct();
            if (renderScaleSeek != null) renderScaleSeek.setProgress(Math.max(0, Math.min(10, (scalePct - 50) / 5)));
            updateRenderScaleLabel(scalePct);
            boolean is1080 = scalePct >= 100;
            fsrCheck.setChecked(gfxConfig.fsrEnabled && !is1080);
            fsrCheck.setEnabled(!is1080);

            int sharpIdx = 1;
            for (int i = 0; i < SHARP_OPTIONS.length; i++) {
                if (SHARP_OPTIONS[i].equals(gfxConfig.fsrSharp)) { sharpIdx = i; break; }
            }
            fsrSharpSpinner.setSelection(sharpIdx);
            fsrSharpSpinner.setEnabled(!is1080 && fsrCheck.isChecked());
            if (colorGradeSpinner != null) {
                colorGradeSpinner.setSelection(Math.max(0, Math.min(3, gfxConfig.colorGrade)));
            }

            int fpsIdx = 1;
            for (int i = 0; i < FPS_OPTIONS.length; i++) {
                if (FPS_OPTIONS[i] == gfxConfig.fpsCap) { fpsIdx = i; break; }
            }
            fpsCapSpinner.setSelection(fpsIdx);
            hzSpinner.setSelection(gfxConfig.displayHz == 60 ? 1 : 0);
            if (touchModeSpinner != null) {
                touchModeSpinner.setSelection(uiConfig.touchMode.ordinal());
            }
            if (touchOpacitySpinner != null) {
                int opIdx = 1;
                int bestDiff = Integer.MAX_VALUE;
                for (int i = 0; i < TOUCH_OPACITY_OPTIONS.length; i++) {
                    int diff = Math.abs(TOUCH_OPACITY_OPTIONS[i] - uiConfig.touchOpacity);
                    if (diff < bestDiff) { bestDiff = diff; opIdx = i; }
                }
                touchOpacitySpinner.setSelection(opIdx);
                touchOpacitySpinner.setEnabled(uiConfig.touchMode != Se64ConfigStore.TouchMode.OFF);
            }
            if (touchAdaptiveCheck != null) {
                touchAdaptiveCheck.setChecked(uiConfig.touchContextAdaptive);
                touchAdaptiveCheck.setEnabled(uiConfig.touchMode != Se64ConfigStore.TouchMode.OFF);
            }
            if (timedAutosaveSpinner != null) {
                int asIdx = 0;
                for (int i = 0; i < AUTOSAVE_OPTIONS.length; i++) {
                    if (AUTOSAVE_OPTIONS[i] == uiConfig.timedAutosaveMin) { asIdx = i; break; }
                }
                timedAutosaveSpinner.setSelection(asIdx);
            }
            if (thermalStepdownCheck != null) thermalStepdownCheck.setChecked(gfxConfig.thermalStepdown);
            if (perfBoostCheck != null) perfBoostCheck.setChecked(gfxConfig.perfBoost);
            fix1pCheck.setChecked(gfxConfig.fix1pHands);
            shadowCadenceCheck.setChecked(gfxConfig.shadowCadence);
            engineFixesCheck.setChecked(gfxConfig.engFixes && gfxConfig.ctdFixes);

            /* Co-op tab */
            String fallbackUri = !coopConfig.inviteUri.isEmpty()
                    ? coopConfig.inviteUri
                    : (recentServers.isEmpty() ? "" : recentServers.get(0));
            coopUriEdit.setText(fallbackUri);
            String fallbackName = !coopConfig.displayName.isEmpty()
                    ? coopConfig.displayName
                    : getSharedPreferences(PREFS_NAME, MODE_PRIVATE).getString("player_name", "Dovahkiin");
            coopNameEdit.setText(fallbackName);
            coopActiveActorsCheck.setChecked(coopConfig.activeActors);
            updateCoopValidationBanner();
            renderRecentServers();

            /* Mods & Data/AE */
            renderDataAeState();
            refreshHeaderBadgesAndSummary();
            setStatus(runtimeStatus.isLaunchReady()
                    ? tr("Bereit.", "Ready.")
                    : tr("Spieldaten unvollstaendig (Tab 'Spieldaten').", "Game data incomplete (see 'Game Data' tab)."),
                    runtimeStatus.isLaunchReady() ? COL_TEXT_MUTED : COL_WARN);
        } finally {
            suppressUiEvents = false;
        }
    }

    private void updateRenderScaleLabel(int pct) {
        if (renderScaleLabel == null) return;
        int w = Se64ConfigStore.scaleWidth(pct);
        int h = Se64ConfigStore.scaleHeight(pct);
        renderScaleLabel.setText(pct >= 100
                ? tr("Render-Skala: 100 % (1920x1080 Nativ)", "Render Scale: 100 % (1920x1080 Native)")
                : tr("Render-Skala: ", "Render Scale: ") + pct + " % (" + w + "x" + h + " -> 1080p)");
    }

    private Se64ConfigStore.GraphicsConfig readUiGraphics() {
        Se64ConfigStore.GraphicsConfig cfg = new Se64ConfigStore.GraphicsConfig();
        if (qualitySpinner != null && qualitySpinner.getSelectedItemPosition() >= 0) {
            cfg.quality = Se64ConfigStore.QualityPreset.values()[qualitySpinner.getSelectedItemPosition()];
        }
        int pct = renderScaleSeek != null ? (50 + renderScaleSeek.getProgress() * 5) : 80;
        cfg.renderScalePct = pct;
        cfg.resolution = Se64ConfigStore.ResolutionPreset.fromSize(
                Se64ConfigStore.scaleWidth(pct), Se64ConfigStore.scaleHeight(pct));
        cfg.fsrEnabled = fsrCheck != null && fsrCheck.isChecked() && pct < 100;
        if (fsrSharpSpinner != null && fsrSharpSpinner.getSelectedItemPosition() >= 0) {
            cfg.fsrSharp = SHARP_OPTIONS[fsrSharpSpinner.getSelectedItemPosition()];
        }
        if (colorGradeSpinner != null && colorGradeSpinner.getSelectedItemPosition() >= 0) {
            cfg.colorGrade = colorGradeSpinner.getSelectedItemPosition();
        }
        if (fpsCapSpinner != null && fpsCapSpinner.getSelectedItemPosition() >= 0) {
            cfg.fpsCap = FPS_OPTIONS[fpsCapSpinner.getSelectedItemPosition()];
        }
        if (hzSpinner != null) {
            cfg.displayHz = hzSpinner.getSelectedItemPosition() == 1 ? 60 : 120;
        }
        cfg.thermalStepdown = thermalStepdownCheck == null || thermalStepdownCheck.isChecked();
        cfg.perfBoost = perfBoostCheck == null || perfBoostCheck.isChecked();
        cfg.fix1pHands = fix1pCheck == null || fix1pCheck.isChecked();
        cfg.shadowCadence = shadowCadenceCheck != null && shadowCadenceCheck.isChecked();
        boolean eng = engineFixesCheck == null || engineFixesCheck.isChecked();
        cfg.engFixes = eng;
        cfg.ctdFixes = eng;
        cfg.dialogueSubtitles = dlgSubtitlesCheck != null && dlgSubtitlesCheck.isChecked();
        cfg.generalSubtitles = genSubtitlesCheck != null && genSubtitlesCheck.isChecked();
        return cfg;
    }

    private Se64ConfigStore.LanguageSpec readUiLanguage() {
        if (textLangSpinner == null || textLangSpinner.getSelectedItemPosition() < 0) {
            return Se64ConfigStore.LanguageSpec.ENGLISH;
        }
        return Se64ConfigStore.LanguageSpec.values()[textLangSpinner.getSelectedItemPosition()];
    }

    private String readUiVoiceCode() {
        if (voiceSpinner != null) {
            int idx = voiceSpinner.getSelectedItemPosition();
            if (idx >= 0 && idx < availableVoices.size()) return availableVoices.get(idx);
        }
        return readUiLanguage().defaultVoice;
    }

    private Se64ConfigStore.UiConfig readUiTouchConfig() {
        Se64ConfigStore.UiConfig u = Se64ConfigStore.readUiConfig(runDir);
        if (touchModeSpinner != null && touchModeSpinner.getSelectedItemPosition() >= 0) {
            u.touchMode = Se64ConfigStore.TouchMode.values()[touchModeSpinner.getSelectedItemPosition()];
        }
        if (touchOpacitySpinner != null && touchOpacitySpinner.getSelectedItemPosition() >= 0) {
            u.touchOpacity = TOUCH_OPACITY_OPTIONS[touchOpacitySpinner.getSelectedItemPosition()];
        }
        u.touchContextAdaptive = touchAdaptiveCheck == null || touchAdaptiveCheck.isChecked();
        if (timedAutosaveSpinner != null && timedAutosaveSpinner.getSelectedItemPosition() >= 0) {
            u.timedAutosaveMin = AUTOSAVE_OPTIONS[timedAutosaveSpinner.getSelectedItemPosition()];
        }
        return u;
    }

    private boolean applyAllConfigToDisk(Boolean coOpActiveActorsOverride) {
        try {
            Se64ConfigStore.GraphicsConfig cfg = readUiGraphics();
            Se64ConfigStore.UiConfig uCfg = readUiTouchConfig();
            Se64ConfigStore.LanguageSpec lang = readUiLanguage();
            String voice = readUiVoiceCode();

            Se64ConfigStore.applyGraphics(runDir, cfg, coOpActiveActorsOverride);
            Se64ConfigStore.writeUiConfig(runDir, uCfg);
            Se64ConfigStore.syncAnniversaryPrefs(runDir, profileDir);
            boolean patchedIni = Se64ConfigStore.applyLanguage(runDir, profileDir, lang.iniValue, voice);
            if (modTabController != null) {
                modTabController.saveCurrentOverlayState();
            }

            String pname = coopNameEdit.getText().toString().trim();
            if (!pname.isEmpty()) {
                getSharedPreferences(PREFS_NAME, MODE_PRIVATE).edit().putString("player_name", pname).apply();
            }
            if (!patchedIni) {
                Log.w(TAG, "source-file INI not yet present (first boot will provision it)");
            }
            refreshHeaderBadgesAndSummary();
            return true;
        } catch (Exception e) {
            Log.e(TAG, "applyAllConfigToDisk failed", e);
            setStatus(tr("Fehler beim Speichern: ", "Save failed: ") + e.getMessage(), COL_ERR);
            return false;
        }
    }

    private void launchGameSolo() {
        runtimeStatus = Se64GameBuilder.inspectRuntime(runDir);
        if (!runtimeStatus.isLaunchReady()) {
            selectTab(4);
            setStatus(tr("Bitte zuerst Spieldaten im Tab 'Spieldaten' bauen/pr\u00FCfen.",
                    "Please build/verify game data in the 'Game Data' tab first."), COL_WARN);
            return;
        }
        CoopSidecarManager.disableCoop(runDir);
        if (!applyAllConfigToDisk(null)) return;
        Runnable go = () -> startActivity(new Intent(this, Se64Activity.class));
        if (modTabController != null) {
            modTabController.ensureReadyAndDeployForLaunch(go);
        } else {
            go.run();
        }
    }

    private void launchGameCoopFromAnywhere() {
        String uri = coopUriEdit.getText().toString().trim();
        if (uri.isEmpty() || CoopSidecarManager.validateInviteUri(uri) != null) {
            selectTab(2);
            setStatus(tr("Bitte zuerst eine g\u00FCltige Co-op Invite-URI einf\u00FCgen.",
                    "Please paste a valid Co-op Invite URI first."), COL_WARN);
            return;
        }
        launchGameCoopExplicit();
    }

    private boolean saveCoopOnly() {
        String uri = coopUriEdit.getText().toString().trim();
        String err = CoopSidecarManager.validateInviteUri(uri);
        if (err != null) {
            updateCoopValidationBanner();
            setStatus(err, COL_ERR);
            return false;
        }
        try {
            boolean activeActors = coopActiveActorsCheck.isChecked();
            CoopSidecarManager.writeCoopConfig(
                    runDir, getFilesDir(), uri, coopNameEdit.getText().toString(), activeActors);
            if (modTabController != null) {
                modTabController.installAndEnableCoopEsp();
            } else {
                try (InputStream espIn = getAssets().open("SE64Coop.esp")) {
                    Se64ModManager.ensureCoopEspInstalled(espIn, runDir, true);
                } catch (IOException espErr) {
                    Log.w(TAG, "bundled SE64Coop.esp install warn: " + espErr.getMessage());
                }
            }
            rememberRecentServer(uri);
            renderRecentServers();
            applyAllConfigToDisk(activeActors);
            setStatus(tr("Co-op Server & SE64Coop.esp aktiviert.", "Co-op Server & SE64Coop.esp enabled."), COL_OK);
            return true;
        } catch (Exception e) {
            Log.e(TAG, "saveCoopOnly failed", e);
            setStatus(tr("Co-op Fehler: ", "Co-op error: ") + e.getMessage(), COL_ERR);
            return false;
        }
    }

    private void launchGameCoopExplicit() {
        runtimeStatus = Se64GameBuilder.inspectRuntime(runDir);
        if (!runtimeStatus.isLaunchReady()) {
            selectTab(4);
            setStatus(tr("Bitte zuerst Spieldaten im Tab 'Spieldaten' bauen/pr\u00FCfen.",
                    "Please build/verify game data in the 'Game Data' tab first."), COL_WARN);
            return;
        }
        if (!saveCoopOnly()) return;
        Runnable go = () -> startActivity(new Intent(this, Se64Activity.class));
        if (modTabController != null) {
            modTabController.ensureReadyAndDeployForLaunch(go);
        } else {
            go.run();
        }
    }

    /* ==================== Helpers: Tabs, Badges, Mods, Recent Servers ==================== */

    private void selectTab(int idx) {
        activeTab = idx;
        for (int i = 0; i < 5; i++) {
            tabPages[i].setVisibility(i == idx ? View.VISIBLE : View.GONE);
            boolean sel = (i == idx);
            tabButtons[i].setBackground(Se64SkyrimTheme.navTabBg(density, sel));
            tabButtons[i].setTextColor(sel ? COL_TEXT_PRIMARY : COL_TEXT_MUTED);
        }
    }

    private void refreshHeaderBadgesAndSummary() {
        Se64ConfigStore.LanguageSpec lang = readUiLanguage();
        String voice = readUiVoiceCode();
        Se64ConfigStore.GraphicsConfig cfg = readUiGraphics();
        Se64ConfigStore.UiConfig uCfg = readUiTouchConfig();
        Se64GameBuilder.AeStatus ae = runtimeStatus != null ? runtimeStatus.ae : new Se64GameBuilder.AeStatus();

        boolean aeActive = ae.isInstalled() && ae.activePlugins > 0;
        if (hdrTitleText != null) {
            hdrTitleText.setText(aeActive ? "SKYRIM ANNIVERSARY EDITION" : "SKYRIM SPECIAL EDITION");
            hdrTitleText.setTextColor(aeActive ? COL_TEXT_GOLD : COL_TEXT_PRIMARY);
        }

        int activeModsCount = modTabController != null ? modTabController.getEnabledModCount() : 0;
        int activePluginsCount = modTabController != null ? modTabController.getEnabledPluginCount() : 0;
        int hardWarnings = modTabController != null ? modTabController.getHardWarningCount() : 0;
        boolean modsDirty = modTabController != null && modTabController.needsDeploy();
        String fullHash = modTabController != null ? modTabController.getCompatHash() : "vanilla";
        boolean coopEspOk = modTabController != null && modTabController.isCoopEspEnabled();

        boolean de = isDe();
        if (hdrMetaText != null) {
            boolean dataOk = runtimeStatus != null && runtimeStatus.isLaunchReady();
            StringBuilder meta = new StringBuilder();
            meta.append(dataOk ? (aeActive ? "AE " + ae.activePlugins + "/70" : "SE") : tr("Setup offen", "Setup needed"));
            meta.append("  \u00B7  ").append(lang.defaultVoice.toUpperCase(Locale.ROOT))
                    .append('/').append(voice.toUpperCase(Locale.ROOT));
            meta.append("  \u00B7  ").append(cfg.renderHeight()).append("p ")
                    .append(cfg.fpsCap > 0 ? cfg.fpsCap + " FPS" : "Max FPS");
            if (activeModsCount > 0) {
                meta.append("  \u00B7  ").append(activeModsCount).append(" Mods / ").append(activePluginsCount).append("P");
            }
            meta.append("  \u00B7  ").append(savedGamesCount).append(tr(" Spielst\u00E4nde", " Saves"));
            hdrMetaText.setText(meta.toString());
            hdrMetaText.setTextColor(!dataOk ? COL_WARN : COL_TEXT_MUTED);
        }

        String shortHash = fullHash.length() >= 12 ? fullHash.substring(0, 12) : fullHash;
        String coopLine;
        String uri = coopUriEdit != null ? coopUriEdit.getText().toString().trim() : "";
        CoopSidecarManager.ParsedInvite pi = CoopSidecarManager.parseInviteUri(uri);
        if (pi != null) {
            coopLine = pi.host + ":" + pi.port + " (" + (pi.world.isEmpty() ? "tamriel" : pi.world) + ")";
            if (quickCoopBtn != null) quickCoopBtn.setText(tr("MEHRSPIELER: ", "MULTIPLAYER: ") + pi.host + ":" + pi.port);
        } else {
            coopLine = tr("Solo (im Spiel jederzeit \u00FCber \u25C7 MEN\u00DC verbindbar)",
                    "Solo (join anytime in-game via \u25C7 MENU)");
            if (quickCoopBtn != null) quickCoopBtn.setText(tr("MEHRSPIELER EINRICHTEN", "SET UP MULTIPLAYER"));
        }

        if (summaryCardText != null) {
            String aeLine;
            if (!ae.isInstalled()) aeLine = "Special Edition";
            else if (ae.isEnabled() && !ae.isMixed()) aeLine = "Anniversary Edition (" + ae.activePlugins + tr("/70 Inhalte aktiv)", "/70 items active)");
            else if (ae.isMixed()) aeLine = "Anniversary Edition (" + ae.activePlugins + tr(" aktiv / ", " active / ") + ae.disabledPlugins + tr(" aus)", " off)");
            else aeLine = tr("Special Edition (AE deaktiviert)", "Special Edition (AE disabled)");
            String[] cgShort = Se64PerfCtlBridge.colorShortLabels(de);
            summaryCardText.setText(
                    "Edition:  " + aeLine + "\n"
                            + tr("Sprache:  ", "Language:  ") + lang.label + " / " + Se64ConfigStore.voiceDisplayName(voice) + "\n"
                            + tr("Grafik:  ", "Graphics:  ") + cfg.quality.label(de) + " \u00B7 " + cfg.effectiveScalePct() + "% (" + cfg.renderWxh() + ")"
                            + (cfg.fsrEnabled ? " FSR" : "")
                            + (cfg.colorGrade > 0 ? " \u00B7 " + cgShort[cfg.colorGrade] : "") + "\n"
                            + tr("Bildrate:  ", "Frame Rate:  ") + (cfg.fpsCap > 0 ? cfg.fpsCap + " FPS" : tr("Unbegrenzt", "Uncapped"))
                            + " @ " + cfg.displayHz + " Hz\n"
                            + "Touch-Layout:  " + uCfg.touchMode.label(de)
                            + (uCfg.touchMode != Se64ConfigStore.TouchMode.OFF && uCfg.touchContextAdaptive ? tr(" (Situationsangepasst)", " (Context-Adaptive)") : "") + "\n"
                            + "Mods:  " + activeModsCount + tr(" Pakete / ", " packages / ") + activePluginsCount + " Plugins"
                            + (modsDirty ? tr(" (Deploy ausstehend)", " (Deploy pending)") : "") + "\n"
                            + tr("Mehrspieler:  ", "Multiplayer:  ") + coopLine);
        }

        if (coopModParityText != null) {
            coopModParityText.setText(tr(
                    "Co-op Mod-Kompatibilit\u00E4t (Server + Clients):\n"
                            + "\u2022 Reine Textur-/Sound-Replacer ohne Plugin sind lokal.\n"
                            + "\u2022 .esp/.esm/.esl Mods m\u00FCssen auf Server & allen Clients identisch und in derselben Load-Order aktiv sein (FormID- & plugin_compat_hash-Pr\u00FCfung).\n"
                            + "Aktiver Mod-Hash: " + shortHash
                            + "  |  SE64Coop.esp: " + (coopEspOk ? "Aktiv" : "Fehlt/Inaktiv"),
                    "Co-op Mod Compatibility (Server + Clients):\n"
                            + "\u2022 Pure texture/sound replacers without plugins are local.\n"
                            + "\u2022 .esp/.esm/.esl mods must match identically and in the same load order on server & all clients (FormID & plugin_compat_hash check).\n"
                            + "Active Mod Hash: " + shortHash
                            + "  |  SE64Coop.esp: " + (coopEspOk ? "Active" : "Missing/Inactive")));
        }
    }

    private void updateCoopValidationBanner() {
        String uri = coopUriEdit.getText().toString().trim();
        if (uri.isEmpty()) {
            coopValidateText.setText(tr("Hinweis: Invite-URI vom Co-op-Server hier einf\u00FCgen.",
                    "Tip: Paste the Invite URI from your Co-op server here."));
            coopValidateText.setTextColor(COL_TEXT_MUTED);
            coopValidateText.setBackground(boxBg(COL_BG_ITEM, COL_BORDER_SLATE, 6, 1));
        } else {
            String err = CoopSidecarManager.validateInviteUri(uri);
            if (err == null) {
                CoopSidecarManager.ParsedInvite p = CoopSidecarManager.parseInviteUri(uri);
                String w = p.world.isEmpty() ? "tamriel" : p.world;
                coopValidateText.setText(tr("\u2713 G\u00FCltig \u2014 ", "\u2713 Valid \u2014 ") + p.host + ":" + p.port
                        + tr(" \u00B7 Welt: ", " \u00B7 World: ") + w + " \u00B7 TLS: " + p.fp.substring(0, 12) + "...");
                coopValidateText.setTextColor(COL_OK);
                coopValidateText.setBackground(boxBg(0xFF142A1E, 0xFF5EE084, 6, 1));
            } else {
                coopValidateText.setText("\u26A0 " + err);
                coopValidateText.setTextColor(COL_ERR);
                coopValidateText.setBackground(boxBg(0xFF2E1518, COL_ERR, 6, 1));
            }
        }
        refreshHeaderBadgesAndSummary();
    }

    private void launchModPicker() {
        try {
            Intent pick = new Intent(Intent.ACTION_OPEN_DOCUMENT);
            pick.addCategory(Intent.CATEGORY_OPENABLE);
            pick.setType("*/*");
            pick.putExtra(Intent.EXTRA_ALLOW_MULTIPLE, true);
            startActivityForResult(pick, REQUEST_MOD_FILES);
        } catch (Exception e) {
            setStatus(tr("Dateiauswahl nicht verf\u00FCgbar: ", "File picker unavailable: ") + e.getMessage(), COL_ERR);
        }
    }

    private void pickTreeFolder(int requestCode) {
        try {
            Intent pick = new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE);
            pick.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_GRANT_PERSISTABLE_URI_PERMISSION);
            startActivityForResult(pick, requestCode);
        } catch (Exception e) {
            setStatus(tr("Ordnerauswahl nicht verf\u00FCgbar: ", "Folder picker unavailable: ") + e.getMessage(), COL_ERR);
        }
    }

    private void loadSavedTreeUris() {
        SharedPreferences sp = getSharedPreferences(PREFS_NAME, MODE_PRIVATE);
        String g = sp.getString(KEY_GOG_TREE_URI, "");
        String s = sp.getString(KEY_STEAM_TREE_URI, "");
        gogTreeUri = g.isEmpty() ? null : Uri.parse(g);
        steamTreeUri = s.isEmpty() ? null : Uri.parse(s);
    }

    private void inspectSavedSafFoldersAsync() {
        final Uri gUri = gogTreeUri;
        final Uri sUri = steamTreeUri;
        if (gUri == null && sUri == null) return;
        new Thread(() -> {
            final Se64SafGameBuilder.FolderInspection gInfo =
                    gUri != null ? Se64SafGameBuilder.inspectSafFolder(this, gUri) : null;
            final Se64SafGameBuilder.FolderInspection sInfo =
                    sUri != null ? Se64SafGameBuilder.inspectSafFolder(this, sUri) : null;
            runOnUiThread(() -> {
                if (gogFolderLabel != null) {
                    if (gInfo == null) {
                        gogFolderLabel.setText(tr("Nicht gewaehlt", "Not selected"));
                        gogFolderLabel.setTextColor(COL_TEXT_MUTED);
                    } else {
                        gogFolderLabel.setText(gInfo.summary);
                        gogFolderLabel.setTextColor(gInfo.readable ? (gInfo.isGogExeSize ? COL_OK : COL_WARN) : COL_ERR);
                    }
                }
                if (steamFolderLabel != null) {
                    if (sInfo == null) {
                        steamFolderLabel.setText(tr("Optional / nicht gewaehlt", "Optional / not selected"));
                        steamFolderLabel.setTextColor(COL_TEXT_MUTED);
                    } else {
                        steamFolderLabel.setText(sInfo.summary);
                        steamFolderLabel.setTextColor(sInfo.readable ? (sInfo.aePluginCount > 0 ? COL_OK : COL_WARN) : COL_ERR);
                    }
                }
            });
        }, "se64-saf-inspect").start();
    }

    private void renderDataAeState() {
        Se64GameBuilder.RuntimeStatus rt = runtimeStatus != null ? runtimeStatus : new Se64GameBuilder.RuntimeStatus();
        Se64GameBuilder.AeStatus ae = rt.ae != null ? rt.ae : new Se64GameBuilder.AeStatus();
        if (runtimeStatusText != null) {
            runtimeStatusText.setText(
                    (rt.hasGameImage ? "\u2713" : "\u2717") + " Game-image.bin (58.9 MB GOG 1.6.1179)\n"
                            + (rt.hasGameInput ? "\u2713" : "\u2717") + " Game-input.bin (48 B)\n"
                            + (rt.hasRedistD3dx ? "\u2713" : "\u2717") + " redist-d3dx9_42.image\n"
                            + (rt.hasRedistX3d ? "\u2713" : "\u2717") + " redist-x3daudio1_7.image\n"
                            + (rt.hasSourceIni ? "\u2713" : "\u2717") + " source-file.bin (1859 B)\n"
                            + (rt.skyrimCccValid ? "\u2713" : "\u2717") + " Game/Skyrim.ccc (2035 B)\n"
                            + (rt.hasCoreData ? "\u2713" : "\u2717") + " Game/Data/ (" + rt.coreEsmCount + tr("/5 Basis-ESMs, ", "/5 Base ESMs, ")
                            + rt.freeCcCount + "/5 Free-CC, " + rt.dataFileCount + tr(" Dateien)", " files)"));
        }
        boolean aeInstalled = ae.isInstalled();
        boolean aeOn = ae.isEnabled() && !ae.isMixed();
        if (aeStatusBanner != null) {
            if (!aeInstalled) {
                aeStatusBanner.setText(tr(
                        "Anniversary Edition: Nicht installiert (0/70 Zusatz-Inhalte)\nW\u00E4hle einen Steam-AE-Ordner zum Importieren.",
                        "Anniversary Edition: Not installed (0/70 items)\nSelect a Steam AE folder to import."));
                aeStatusBanner.setTextColor(COL_TEXT_MUTED);
                aeStatusBanner.setBackground(boxBg(COL_BG_ITEM, COL_BORDER_SLATE, 6, 1));
            } else if (ae.isMixed()) {
                aeStatusBanner.setText(tr("\u26A0 Gemischt: ", "\u26A0 Mixed: ") + ae.activePlugins + tr("/70 aktiv, ", "/70 active, ")
                        + ae.disabledPlugins + tr("/70 deaktiviert (", "/70 disabled (") + ae.activeBsas + "+" + ae.disabledBsas + " BSAs)");
                aeStatusBanner.setTextColor(COL_WARN);
                aeStatusBanner.setBackground(boxBg(0xFF2B2314, COL_WARN, 6, 1));
            } else if (aeOn) {
                aeStatusBanner.setText(tr("\u2713 Anniversary Edition AKTIV \u2014 ", "\u2713 Anniversary Edition ACTIVE \u2014 ")
                        + ae.activePlugins + "/70 Plugins & " + ae.activeBsas + "/70 BSAs in Game/Data/");
                aeStatusBanner.setTextColor(COL_OK);
                aeStatusBanner.setBackground(boxBg(0xFF142A1E, COL_OK, 6, 1));
            } else {
                aeStatusBanner.setText(tr("Anniversary Edition DEAKTIVIERT \u2014 ", "Anniversary Edition DISABLED \u2014 ")
                        + ae.disabledPlugins + "/70 Plugins & " + ae.disabledBsas + "/70 BSAs in AE-Disabled/");
                aeStatusBanner.setTextColor(COL_WARN);
                aeStatusBanner.setBackground(boxBg(0xFF242117, COL_WARN, 6, 1));
            }
        }
        boolean prevSup = suppressUiEvents;
        suppressUiEvents = true;
        try {
            if (aeEnableCheck != null) {
                aeEnableCheck.setEnabled(aeInstalled);
                aeEnableCheck.setChecked(aeInstalled && aeOn);
            }
            if (aeQuickCheck != null) {
                aeQuickCheck.setEnabled(aeInstalled);
                aeQuickCheck.setChecked(aeInstalled && aeOn);
            }
        } finally {
            suppressUiEvents = prevSup;
        }
    }

    private void onAeToggleRequested(boolean enable) {
        if (buildRunning) {
            setStatus(tr("Bitte warten, Spieldaten-Build l\u00E4uft gerade.", "Please wait, game data build is running."), COL_WARN);
            renderDataAeState();
            return;
        }
        if (runtimeStatus == null || !runtimeStatus.ae.isInstalled()) {
            renderDataAeState();
            setStatus(tr("Keine AE-Inhalte installiert (erst im Tab 'Spieldaten' importieren).",
                    "No AE content installed (import in 'Game Data' tab first)."), COL_WARN);
            return;
        }
        try {
            Se64GameBuilder.AeToggleResult res = Se64GameBuilder.setAnniversaryEnabled(runDir, enable);
            Se64ConfigStore.syncAnniversaryPrefs(runDir, profileDir);
            runtimeStatus = Se64GameBuilder.inspectRuntime(runDir);
            availableVoices = Se64ConfigStore.detectAvailableVoices(runDir);
            renderDataAeState();
            if (modTabController != null) modTabController.reloadFromDisk();
            refreshHeaderBadgesAndSummary();
            setStatus(enable
                    ? tr("Anniversary Edition aktiviert (" + res.movedFiles + " Dateien -> Game/Data, Skyrim.ccc unver\u00E4ndert).",
                         "Anniversary Edition enabled (" + res.movedFiles + " files -> Game/Data, Skyrim.ccc unchanged).")
                    : tr("Anniversary Edition deaktiviert (" + res.movedFiles + " Dateien -> AE-Disabled, Saves & Skyrim.ccc unver\u00E4ndert).",
                         "Anniversary Edition disabled (" + res.movedFiles + " files -> AE-Disabled, saves & Skyrim.ccc unchanged)."),
                    COL_OK);
        } catch (Exception e) {
            Log.e(TAG, "onAeToggleRequested failed", e);
            renderDataAeState();
            setStatus(tr("AE-Umschaltung fehlgeschlagen: ", "AE toggle failed: ") + e.getMessage(), COL_ERR);
        }
    }

    private void startInAppBuild() {
        if (buildRunning) return;
        if (gogTreeUri == null && steamTreeUri == null) {
            setStatus(tr("Bitte zuerst mindestens einen GOG- oder Steam-AE-Ordner ausw\u00E4hlen.",
                    "Please select at least a GOG or Steam AE folder first."), COL_WARN);
            return;
        }
        buildRunning = true;
        buildCancelFlag.set(false);
        if (buildStartBtn != null) buildStartBtn.setEnabled(false);
        if (buildCancelBtn != null) buildCancelBtn.setEnabled(true);
        if (builderProgressBar != null) builderProgressBar.setProgress(0);
        final boolean desiredAe = !runtimeStatus.ae.isInstalled() || runtimeStatus.ae.isEnabled();
        final Uri gUri = gogTreeUri;
        final Uri sUri = steamTreeUri;

        new Thread(() -> {
            try {
                Se64GameBuilder.BuildSummary sum = Se64SafGameBuilder.buildFromSaf(
                        getApplicationContext(), gUri, sUri, runDir, desiredAe, buildCancelFlag,
                        (pct, line) -> runOnUiThread(() -> {
                            if (builderProgressBar != null) builderProgressBar.setProgress(pct);
                            if (builderLogText != null) builderLogText.setText(line);
                            setStatus(line, COL_TEXT_GOLD);
                        }));
                runOnUiThread(() -> {
                    buildRunning = false;
                    if (buildStartBtn != null) buildStartBtn.setEnabled(true);
                    if (buildCancelBtn != null) buildCancelBtn.setEnabled(false);
                    reloadFromDisk();
                    String doneMsg = String.format(Locale.US,
                            "Build OK: Basis +%d (skip %d) · AE +%d (skip %d)%s",
                            sum.dataFilesCopied, sum.dataFilesSkipped,
                            sum.aeFilesImported, sum.aeFilesSkipped,
                            sum.usedSteamDataFallback ? " · [Steam Data Fallback]" : "");
                    if (builderLogText != null) builderLogText.setText(doneMsg);
                    setStatus(doneMsg, COL_OK);
                });
            } catch (Exception e) {
                Log.e(TAG, "startInAppBuild failed", e);
                runOnUiThread(() -> {
                    buildRunning = false;
                    if (buildStartBtn != null) buildStartBtn.setEnabled(true);
                    if (buildCancelBtn != null) buildCancelBtn.setEnabled(false);
                    reloadFromDisk();
                    String err = tr("Build fehlgeschlagen: ", "Build failed: ") + e.getMessage();
                    if (builderLogText != null) builderLogText.setText(err);
                    setStatus(err, COL_ERR);
                });
            }
        }, "se64-builder").start();
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (requestCode == REQUEST_GOG_TREE || requestCode == REQUEST_STEAM_TREE) {
            if (resultCode != Activity.RESULT_OK || data == null || data.getData() == null) return;
            Uri tree = data.getData();
            try {
                getContentResolver().takePersistableUriPermission(tree, Intent.FLAG_GRANT_READ_URI_PERMISSION);
            } catch (SecurityException ignore) {}
            if (requestCode == REQUEST_GOG_TREE) {
                gogTreeUri = tree;
                getSharedPreferences(PREFS_NAME, MODE_PRIVATE).edit()
                        .putString(KEY_GOG_TREE_URI, tree.toString()).apply();
            } else {
                steamTreeUri = tree;
                getSharedPreferences(PREFS_NAME, MODE_PRIVATE).edit()
                        .putString(KEY_STEAM_TREE_URI, tree.toString()).apply();
            }
            inspectSavedSafFoldersAsync();
            setStatus(tr("Ordner gew\u00E4hlt \u2014 tippe auf 'In der App bauen / pr\u00FCfen'.",
                    "Folder selected \u2014 tap 'Build / Verify in App'."), COL_OK);
            return;
        }
        if (requestCode == REQUEST_MOD_FOLDER || requestCode == REQUEST_MODPACK_FOLDER) {
            if (resultCode != Activity.RESULT_OK || data == null || data.getData() == null) return;
            Uri tree = data.getData();
            try {
                getContentResolver().takePersistableUriPermission(tree, Intent.FLAG_GRANT_READ_URI_PERMISSION);
            } catch (SecurityException ignore) {}
            if (modTabController != null) {
                if (requestCode == REQUEST_MODPACK_FOLDER) {
                    modTabController.importModpackFolder(tree);
                } else {
                    modTabController.importSafFolder(tree);
                }
            }
            return;
        }
        if (requestCode != REQUEST_MOD_FILES || resultCode != Activity.RESULT_OK || data == null) return;
        final List<Uri> uris = new ArrayList<>();
        ClipData clip = data.getClipData();
        if (clip != null) {
            for (int i = 0; i < clip.getItemCount(); i++) {
                Uri u = clip.getItemAt(i).getUri();
                if (u != null) uris.add(u);
            }
        } else if (data.getData() != null) {
            uris.add(data.getData());
        }
        if (uris.isEmpty()) return;
        if (modTabController != null) {
            modTabController.importSafFiles(uris);
        }
    }

    private void pasteClipboardIntoUri() {
        try {
            ClipboardManager cm = (ClipboardManager) getSystemService(Context.CLIPBOARD_SERVICE);
            if (cm != null && cm.hasPrimaryClip()) {
                ClipData clip = cm.getPrimaryClip();
                if (clip != null && clip.getItemCount() > 0) {
                    CharSequence cs = clip.getItemAt(0).coerceToText(this);
                    if (cs != null) coopUriEdit.setText(cs.toString().trim());
                }
            }
        } catch (Throwable ignore) {}
    }

    private void copyModHashToClipboard(String hash) {
        try {
            ClipboardManager cm = (ClipboardManager) getSystemService(Context.CLIPBOARD_SERVICE);
            if (cm != null) {
                cm.setPrimaryClip(ClipData.newPlainText("SE64 Mod Hash", hash));
                setStatus(tr("Mod-Order-Hash kopiert: ", "Mod order hash copied: ") + hash, COL_OK);
            }
        } catch (Throwable ignore) {}
    }

    private void loadRecentServers() {
        recentServers.clear();
        for (String s : Se64ConfigStore.readRecentCoopServers(runDir)) {
            if (!recentServers.contains(s)) recentServers.add(s);
        }
        String raw = getSharedPreferences(PREFS_NAME, MODE_PRIVATE).getString(KEY_RECENT_SERVERS, "");
        for (String line : raw.split("\\n")) {
            String s = line.trim();
            if (!s.isEmpty() && !recentServers.contains(s) && recentServers.size() < 8) recentServers.add(s);
        }
    }

    private void rememberRecentServer(String uri) {
        recentServers.remove(uri);
        recentServers.add(0, uri);
        while (recentServers.size() > 8) recentServers.remove(recentServers.size() - 1);
        getSharedPreferences(PREFS_NAME, MODE_PRIVATE)
                .edit().putString(KEY_RECENT_SERVERS, TextUtils.join("\n", recentServers)).apply();
        try {
            Se64ConfigStore.saveRecentCoopServers(runDir, recentServers);
        } catch (IOException ignore) {}
    }

    private void renderRecentServers() {
        recentServersBox.removeAllViews();
        if (recentServers.isEmpty()) {
            TextView tv = new TextView(this);
            tv.setText(tr("Noch keine gespeicherten Server.", "No saved servers yet."));
            tv.setTextColor(COL_TEXT_MUTED);
            tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11.5f);
            recentServersBox.addView(tv);
            return;
        }
        for (int i = 0; i < recentServers.size(); i++) {
            final String uri = recentServers.get(i);
            CoopSidecarManager.ParsedInvite p = CoopSidecarManager.parseInviteUri(uri);
            String label = p != null
                    ? p.host + ":" + p.port + " (" + (p.world.isEmpty() ? "tamriel" : p.world) + ")"
                    : uri;
            LinearLayout row = new LinearLayout(this);
            row.setOrientation(LinearLayout.HORIZONTAL);
            row.setGravity(Gravity.CENTER_VERTICAL);
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
            if (i > 0) lp.topMargin = dp(4);

            Button pick = makeButton(label, COL_BG_ITEM, COL_BORDER_SLATE);
            pick.setGravity(Gravity.START | Gravity.CENTER_VERTICAL);
            pick.setSingleLine(true);
            pick.setEllipsize(TextUtils.TruncateAt.END);
            pick.setOnClickListener(v -> {
                coopUriEdit.setText(uri);
                setStatus(tr("Server geladen: ", "Server loaded: ") + label, COL_TEXT_GOLD);
            });
            row.addView(pick, new LinearLayout.LayoutParams(0, dp(36), 1f));

            Button del = makeSmallIconBtn("\u2715", true);
            del.setTextColor(COL_ERR);
            del.setOnClickListener(v -> {
                recentServers.remove(uri);
                getSharedPreferences(PREFS_NAME, MODE_PRIVATE)
                        .edit().putString(KEY_RECENT_SERVERS, TextUtils.join("\n", recentServers)).apply();
                try { Se64ConfigStore.saveRecentCoopServers(runDir, recentServers); } catch (IOException ignore) {}
                renderRecentServers();
            });
            row.addView(del, btnMarginLeft(4));
            recentServersBox.addView(row, lp);
        }
    }

    /* ==================== Styled Primitive Builders ==================== */

    private void setStatus(String msg, int color) {
        if (footerStatusText != null) {
            footerStatusText.setText(msg);
            footerStatusText.setTextColor(color);
        }
    }

    private TextView makeBadge() {
        TextView tv = new TextView(this);
        tv.setTextColor(COL_TEXT_PRIMARY);
        tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11f);
        tv.setTypeface(Typeface.DEFAULT_BOLD);
        tv.setPadding(dp(8), dp(4), dp(8), dp(4));
        tv.setBackground(boxBg(COL_BG_ITEM, COL_BORDER_SLATE, 10, 1));
        return tv;
    }

    private LinearLayout.LayoutParams badgeLp(int leftDp) {
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        if (leftDp > 0) lp.leftMargin = dp(leftDp);
        return lp;
    }

    private LinearLayout makeCard() {
        LinearLayout ll = new LinearLayout(this);
        ll.setOrientation(LinearLayout.VERTICAL);
        ll.setBackground(Se64SkyrimTheme.panelBg(density, COL_BG_CARD, Se64SkyrimTheme.BORDER_IRON, true));
        ll.setPadding(dp(14), dp(10), dp(14), dp(12));
        return ll;
    }

    private TextView makeSectionTitle(String text) {
        return Se64SkyrimTheme.makeSectionHeader(this, density, text);
    }

    private TextView makeFieldLabel(String text) {
        return Se64SkyrimTheme.makeFieldLabel(this, density, text);
    }

    private Spinner makeSpinner() {
        return Se64SkyrimTheme.makeSpinner(this, density);
    }

    private void setSpinnerItems(Spinner sp, final List<String> items) {
        Se64SkyrimTheme.setSpinnerItems(this, density, sp, items);
    }

    private CheckBox makeCheckbox(String text) {
        return Se64SkyrimTheme.makeCheckBox(this, density, text);
    }

    private EditText makeEditText(String hint) {
        return Se64SkyrimTheme.makeEditText(this, density, hint);
    }

    private Button makeButton(String label, int fill, int border) {
        if (fill == COL_BG_GOLD || border == COL_BORDER_GOLD) {
            return Se64SkyrimTheme.makePrimaryButton(this, density, label);
        }
        return Se64SkyrimTheme.makeSecondaryButton(this, density, label);
    }

    private Button makeSmallIconBtn(String sym, boolean enabled) {
        Button b = Se64SkyrimTheme.makeSecondaryButton(this, density, sym);
        b.setEnabled(enabled);
        b.setTextColor(enabled ? COL_TEXT_PRIMARY : Se64SkyrimTheme.BORDER_DIM);
        b.setPadding(dp(6), dp(2), dp(6), dp(2));
        b.setMinimumWidth(dp(34));
        b.setMinWidth(dp(34));
        b.setMinimumHeight(dp(32));
        b.setMinHeight(dp(32));
        b.setFocusable(enabled);
        return b;
    }

    private LinearLayout.LayoutParams btnMarginLeft(int leftDp) {
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        if (leftDp > 0) lp.leftMargin = dp(leftDp);
        return lp;
    }

    private LinearLayout.LayoutParams topMargin(int topDp) {
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        lp.topMargin = dp(topDp);
        return lp;
    }

    private android.graphics.drawable.Drawable boxBg(int fill, int border, int radiusDp, int strokeDp) {
        return Se64SkyrimTheme.panelBg(density, fill, border, radiusDp >= 8);
    }

    private android.graphics.drawable.Drawable focusableBg(int fill, int border, int radiusDp) {
        return Se64SkyrimTheme.buttonBg(density, fill,
                fill == COL_BG_GOLD ? Se64SkyrimTheme.BG_PRIMARY_HI : Se64SkyrimTheme.BG_BTN_PRESS,
                border, COL_BORDER_GOLD, fill == COL_BG_GOLD);
    }

    private int dp(int v) {
        return Math.round(v * density);
    }
}

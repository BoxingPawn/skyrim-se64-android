package com.plum.se64;

import android.annotation.SuppressLint;
import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.View;
import android.webkit.JavascriptInterface;
import android.webkit.WebSettings;
import android.webkit.WebView;
import android.webkit.WebViewClient;
import android.widget.Button;
import android.widget.CheckBox;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.SeekBar;
import android.widget.TextView;

import java.io.Closeable;
import java.io.File;
import java.util.Locale;

/**
 * Opt-in native Android overlay for SKSE Menu Framework + imGui Icons + Prisma UI + Physique Wheel.
 *
 * <p>Only instantiated when at least one UI mod (SKSEMenuFramework, PrismaUI views, PhysiqueWheel,
 * or ImGuiIcons) is deployed in {@code <runDir>/Mods|Data}. Communicates lock-free with C11 SKSE
 * modules via {@link Se64SkseUiShmBridge} ({@code skse-ui.shm}) with ZERO extra JNI exports.
 */
final class Se64SkseOverlayView extends FrameLayout implements Closeable {
    private static final String TAG = "se64-skse-ui";
    private static final long POLL_MS = 120L;

    private static final int COL_BG_DARK = Se64SkyrimTheme.BG_SURFACE;
    private static final int COL_BORDER_GOLD = Se64SkyrimTheme.BORDER_GOLD;
    private static final int COL_TEXT = Se64SkyrimTheme.TEXT_PRIMARY;
    private static final int COL_MUTED = Se64SkyrimTheme.TEXT_MUTED;
    private static final int COL_GOLD = Se64SkyrimTheme.TEXT_GOLD;

    private final File runDir;
    private final Se64SkseUiShmBridge shm;
    private final Se64SkseUiShmBridge.Snapshot snap = new Se64SkseUiShmBridge.Snapshot();
    private final Handler handler = new Handler(Looper.getMainLooper());
    private final float density;

    private boolean active;
    private boolean attached;
    private boolean panelOpen;
    private boolean wheelOpen;
    private boolean updatingWidgets;
    private String loadedPrismaView = "";

    private final LinearLayout topLeftPills;
    private final TextView skseBtn;
    private final TextView wheelBtn;
    private final LinearLayout mcmPanel;
    private final TextView statsText;
    private final CheckBox cbFsmp;
    private final CheckBox cbFsmpWind;
    private final CheckBox cbCbpc;
    private final CheckBox cbMpf;
    private final CheckBox cbCnoMetric;
    private final CheckBox cbAwww;
    private final CheckBox cbEngFix;
    private final CheckBox cbPwWeight;
    private final SeekBar windSeek;
    private final SeekBar prioSeek;
    private final TextView windLabel;
    private final TextView prioLabel;
    private final LinearLayout prismaCard;
    private final WebView prismaWebView;
    private final TextView prismaTitle;

    private final Runnable pollTask = new Runnable() {
        @Override public void run() {
            if (!attached || !active) return;
            if (shm.readSnapshot(snap) && panelOpen) {
                refreshWidgets();
            }
            handler.postDelayed(this, POLL_MS);
        }
    };

    Se64SkseOverlayView(Context context, File runDir) {
        super(context);
        this.runDir = runDir;
        this.shm = new Se64SkseUiShmBridge(runDir);
        this.density = context.getResources().getDisplayMetrics().density;
        setClickable(false);
        setFocusable(false);

        /* Top-left pills hidden by default when unified Se64InGameMenuOverlay hosts SKSE */
        topLeftPills = new LinearLayout(context);
        topLeftPills.setOrientation(LinearLayout.VERTICAL);
        LayoutParams tlLp = new LayoutParams(LayoutParams.WRAP_CONTENT, LayoutParams.WRAP_CONTENT);
        tlLp.gravity = Gravity.CENTER;
        addView(topLeftPills, tlLp);

        LinearLayout pillRow = new LinearLayout(context);
        pillRow.setOrientation(LinearLayout.HORIZONTAL);
        pillRow.setVisibility(View.GONE);
        topLeftPills.addView(pillRow, new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT));

        skseBtn = makePill("SKSE");
        skseBtn.setOnClickListener(v -> togglePanel());
        pillRow.addView(skseBtn);

        wheelBtn = makePill("Physique");
        LinearLayout.LayoutParams wLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        wLp.leftMargin = dp(6);
        wheelBtn.setOnClickListener(v -> toggleWheel());
        pillRow.addView(wheelBtn, wLp);

        /* Mod Control Panel (SKSE Menu Framework native overlay — Skyrim-styled) */
        mcmPanel = new LinearLayout(context);
        mcmPanel.setOrientation(LinearLayout.VERTICAL);
        mcmPanel.setPadding(dp(14), dp(12), dp(14), dp(12));
        mcmPanel.setBackground(Se64SkyrimTheme.panelBg(density, Se64SkyrimTheme.BG_SURFACE, Se64SkyrimTheme.BORDER_SILVER, true));
        mcmPanel.setClickable(true);
        mcmPanel.setVisibility(View.GONE);
        LinearLayout.LayoutParams pLp = new LinearLayout.LayoutParams(dp(420), dp(420));
        topLeftPills.addView(mcmPanel, pLp);

        LinearLayout hdrRow = new LinearLayout(context);
        hdrRow.setOrientation(LinearLayout.HORIZONTAL);
        hdrRow.setGravity(Gravity.CENTER_VERTICAL);
        mcmPanel.addView(hdrRow, new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT));

        final boolean de = Se64I18n.isGerman(context);
        TextView titleTv = Se64SkyrimTheme.makeSectionHeader(context, density,
                Se64I18n.tr(de, "SKSE64 & PHYSIK", "SKSE64 & PHYSICS"));
        hdrRow.addView(titleTv, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));

        Button closeBtn = Se64SkyrimTheme.makeSecondaryButton(context, density,
                Se64I18n.tr(de, "Schlie\u00DFen", "Close"));
        closeBtn.setMinimumHeight(dp(30));
        closeBtn.setMinHeight(dp(30));
        closeBtn.setPadding(dp(10), dp(2), dp(10), dp(2));
        closeBtn.setOnClickListener(v -> setPanelOpen(false));
        hdrRow.addView(closeBtn);
        mcmPanel.addView(Se64SkyrimTheme.makeDivider(context, density, true));

        ScrollView scroll = new ScrollView(context);
        mcmPanel.addView(scroll, new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, 0, 1f));
        LinearLayout body = new LinearLayout(context);
        body.setOrientation(LinearLayout.VERTICAL);
        scroll.addView(body, new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.WRAP_CONTENT));

        statsText = new TextView(context);
        statsText.setTextColor(COL_MUTED);
        statsText.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11f);
        statsText.setPadding(0, dp(4), 0, dp(6));
        body.addView(statsText);

        cbFsmp = addSwitch(body, Se64I18n.tr(de, "FSMP / HDT-SMP Physik aktiv", "FSMP / HDT-SMP Physics active"),
                checked -> shm.sendToggle(Se64SkseUiShmBridge.TOG_FSMP_ENABLED, checked));
        cbFsmpWind = addSwitch(body, Se64I18n.tr(de, "FSMP Wind-Simulation", "FSMP Wind Simulation"),
                checked -> shm.sendToggle(Se64SkseUiShmBridge.TOG_FSMP_WIND, checked));
        cbCbpc = addSwitch(body, Se64I18n.tr(de, "CBPC Kollisions-Physik", "CBPC Collision Physics"),
                checked -> shm.sendToggle(Se64SkseUiShmBridge.TOG_CBPC_ENABLED, checked));
        cbMpf = addSwitch(body, "Modern Physique Framework (MPF)",
                checked -> shm.sendToggle(Se64SkseUiShmBridge.TOG_MPF_ENABLED, checked));
        cbCnoMetric = addSwitch(body, Se64I18n.tr(de, "Compass Navigation: Metrisch (m/km)", "Compass Navigation: Metric (m/km)"),
                checked -> shm.sendToggle(Se64SkseUiShmBridge.TOG_CNO_METRIC, checked));
        cbAwww = addSwitch(body, Se64I18n.tr(de, "Awww! Scene & Ausdruck", "Awww! Scene & Expressions"),
                checked -> shm.sendToggle(Se64SkseUiShmBridge.TOG_AWWW_ENABLED, checked));
        cbEngFix = addSwitch(body, "Engine Fixes (CTD/Save-Patches)",
                checked -> shm.sendToggle(Se64SkseUiShmBridge.TOG_ENGFIX_ALL, checked));
        cbPwWeight = addSwitch(body, Se64I18n.tr(de, "Physique Wheel -> Gewicht koppeln", "Physique Wheel -> Link Weight"),
                checked -> shm.sendToggle(Se64SkseUiShmBridge.TOG_PW_WEIGHT_LINK, checked));

        windLabel = new TextView(context);
        windLabel.setTextColor(COL_TEXT);
        windLabel.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11.5f);
        windLabel.setText(Se64I18n.tr(de, "FSMP Windst\u00E4rke: 1.0x", "FSMP Wind Strength: 1.0x"));
        body.addView(windLabel);
        windSeek = new SeekBar(context);
        windSeek.setMax(30);
        windSeek.setProgress(10);
        windSeek.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override public void onProgressChanged(SeekBar sb, int p, boolean fromUser) {
                float val = p * 0.1f;
                windLabel.setText(String.format(Locale.US,
                        Se64I18n.tr(de, "FSMP Windst\u00E4rke: %.1fx", "FSMP Wind Strength: %.1fx"), val));
                if (fromUser && !updatingWidgets) shm.sendFloat(Se64SkseUiShmBridge.PARAM_FSMP_WIND_STR, val);
            }
            @Override public void onStartTrackingTouch(SeekBar sb) {}
            @Override public void onStopTrackingTouch(SeekBar sb) {}
        });
        body.addView(windSeek);

        prioLabel = new TextView(context);
        prioLabel.setTextColor(COL_TEXT);
        prioLabel.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11.5f);
        prioLabel.setText("Skyrim Priority: 4 (High)");
        body.addView(prioLabel);
        prioSeek = new SeekBar(context);
        prioSeek.setMax(5);
        prioSeek.setProgress(4);
        prioSeek.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
            @Override public void onProgressChanged(SeekBar sb, int p, boolean fromUser) {
                prioLabel.setText("Skyrim Priority: " + p);
                if (fromUser && !updatingWidgets) shm.sendPriority(p);
            }
            @Override public void onStartTrackingTouch(SeekBar sb) {}
            @Override public void onStopTrackingTouch(SeekBar sb) {}
        });
        body.addView(prioSeek);

        LinearLayout actionRow = new LinearLayout(context);
        actionRow.setOrientation(LinearLayout.HORIZONTAL);
        actionRow.setPadding(0, dp(8), 0, 0);
        body.addView(actionRow);

        Button fsmpResetBtn = makeActionBtn("FSMP Reset");
        fsmpResetBtn.setOnClickListener(v -> shm.sendFsmpReset());
        actionRow.addView(fsmpResetBtn, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));

        Button diagBtn = makeActionBtn("Crash-Diag");
        diagBtn.setOnClickListener(v -> shm.sendWriteCrashDiag("UserOverlaySnapshot"));
        LinearLayout.LayoutParams dLp = new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
        dLp.leftMargin = dp(6);
        actionRow.addView(diagBtn, dLp);

        Button openPwBtn = makeActionBtn("Physique Wheel");
        openPwBtn.setOnClickListener(v -> { setPanelOpen(false); setWheelOpen(true); });
        LinearLayout.LayoutParams pwLp = new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
        pwLp.leftMargin = dp(6);
        actionRow.addView(openPwBtn, pwLp);

        /* Prisma UI WebView container (centered floating window styled in Skyrim obsidian) */
        prismaCard = new LinearLayout(context);
        prismaCard.setOrientation(LinearLayout.VERTICAL);
        prismaCard.setPadding(dp(12), dp(10), dp(12), dp(10));
        prismaCard.setBackground(Se64SkyrimTheme.panelBg(density, Se64SkyrimTheme.BG_SURFACE, Se64SkyrimTheme.BORDER_GOLD, true));
        prismaCard.setClickable(true);
        prismaCard.setVisibility(View.GONE);
        LayoutParams pcLp = new LayoutParams(dp(440), dp(460));
        pcLp.gravity = Gravity.CENTER;
        addView(prismaCard, pcLp);

        LinearLayout pHdr = new LinearLayout(context);
        pHdr.setOrientation(LinearLayout.HORIZONTAL);
        pHdr.setGravity(Gravity.CENTER_VERTICAL);
        prismaCard.addView(pHdr, new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT));

        prismaTitle = Se64SkyrimTheme.makeSectionHeader(context, density, "PHYSIQUE WHEEL");
        pHdr.addView(prismaTitle, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));

        Button pClose = Se64SkyrimTheme.makeSecondaryButton(context, density,
                Se64I18n.tr(de, "Schlie\u00DFen", "Close"));
        pClose.setMinimumHeight(dp(30));
        pClose.setMinHeight(dp(30));
        pClose.setPadding(dp(10), dp(2), dp(10), dp(2));
        pClose.setOnClickListener(v -> setWheelOpen(false));
        pHdr.addView(pClose);
        prismaCard.addView(Se64SkyrimTheme.makeDivider(context, density, true));

        prismaWebView = createPrismaWebView(context);
        LinearLayout.LayoutParams wvLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, 0, 1f);
        wvLp.topMargin = dp(6);
        prismaCard.addView(prismaWebView, wvLp);

        if (shm.readSnapshot(snap)) refreshWidgets();
    }

    @SuppressLint({"SetJavaScriptEnabled", "AddJavascriptInterface"})
    private WebView createPrismaWebView(Context context) {
        WebView wv = new WebView(context);
        wv.setBackgroundColor(Color.TRANSPARENT);
        WebSettings ws = wv.getSettings();
        ws.setJavaScriptEnabled(true);
        ws.setAllowFileAccess(true);
        ws.setDomStorageEnabled(true);
        ws.setAllowUniversalAccessFromFileURLs(false);
        ws.setAllowFileAccessFromFileURLs(true);
        wv.addJavascriptInterface(new PrismaJsBridge(), "_se64Prisma");
        wv.setWebViewClient(new WebViewClient() {
            @Override public void onPageFinished(WebView view, String url) {
                injectPrismaShim(view);
                if (shm.readSnapshot(snap)) {
                    String csv = Se64SkseUiShmBridge.formatPhysiqueCsv(snap.pwMorphs);
                    view.evaluateJavascript(
                            "if(window.restoreMorphs){window.restoreMorphs('" + csv + "');}", null);
                }
            }
        });
        return wv;
    }

    private void injectPrismaShim(WebView view) {
        String shim =
                "(function(){"
                + "if(!window.prismaUi){window.prismaUi={controls:{map:{gamePadType:0,contexts:[]},"
                + "refresh:function(){},getEventIdByButtonIndex:function(){return null;},"
                + "addEventListener:function(){},removeEventListener:function(){}}};}"
                + "window.onMorphsPreview=function(s){if(window._se64Prisma)window._se64Prisma.onMorphsPreview(String(s||''));};"
                + "window.onMorphsCommit=function(s){if(window._se64Prisma)window._se64Prisma.onMorphsCommit(String(s||''));};"
                + "})();";
        view.evaluateJavascript(shim, null);
    }

    private final class PrismaJsBridge {
        @JavascriptInterface
        public void onMorphsPreview(String csv) {
            float[] vals = Se64SkseUiShmBridge.parsePhysiqueCsv(csv);
            if (vals != null) shm.sendPhysiqueMorphs(vals, false);
        }

        @JavascriptInterface
        public void onMorphsCommit(String csv) {
            float[] vals = Se64SkseUiShmBridge.parsePhysiqueCsv(csv);
            if (vals != null) shm.sendPhysiqueMorphs(vals, true);
        }
    }

    private interface BoolCb {
        void onChanged(boolean checked);
    }

    private CheckBox addSwitch(LinearLayout parent, String label, final BoolCb cb) {
        CheckBox box = Se64SkyrimTheme.makeCheckBox(getContext(), density, label);
        box.setOnCheckedChangeListener((btn, isChecked) -> {
            if (!updatingWidgets && cb != null) cb.onChanged(isChecked);
        });
        parent.addView(box);
        return box;
    }

    private TextView makePill(String text) {
        TextView tv = new TextView(getContext());
        tv.setText(text);
        tv.setTextColor(COL_GOLD);
        tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11f);
        tv.setTypeface(Typeface.SERIF, Typeface.BOLD);
        tv.setPadding(dp(10), dp(4), dp(10), dp(4));
        tv.setBackground(Se64SkyrimTheme.medallionBg(density, false));
        return tv;
    }

    private Button makeActionBtn(String text) {
        Button b = Se64SkyrimTheme.makeSecondaryButton(getContext(), density, text);
        b.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11f);
        b.setPadding(dp(6), dp(4), dp(6), dp(4));
        return b;
    }

    private ImageView tryLoadImGuiIcon(Context ctx) {
        String[] candidates = new String[]{
                "Mods/Interface/ImGuiIcons/Icons/Settings.png",
                "Mods/Interface/ImGuiIcons/Icons/360_Start.png",
                "Mods/Interface/ImGuiIcons/Icons/0.png",
                "Data/Interface/ImGuiIcons/Icons/Settings.png"
        };
        for (String rel : candidates) {
            File f = new File(runDir, rel);
            if (f.isFile()) {
                Bitmap bmp = BitmapFactory.decodeFile(f.getAbsolutePath());
                if (bmp != null) {
                    ImageView iv = new ImageView(ctx);
                    iv.setImageBitmap(bmp);
                    return iv;
                }
            }
        }
        return null;
    }

    private GradientDrawable pillBg(int fill, int stroke, int radiusDp) {
        GradientDrawable gd = new GradientDrawable();
        gd.setColor(fill);
        gd.setStroke(Math.max(1, dp(1)), stroke);
        gd.setCornerRadius(dp(radiusDp));
        return gd;
    }

    private int dp(int v) {
        return Math.round(v * density);
    }

    private void refreshWidgets() {
        updatingWidgets = true;
        try {
            statsText.setText(String.format(Locale.US,
                    "AddrLib: %d | OAR: %d | MPF NPCs: %d | TRIs: %d | Icons: %d | Theme: %s\n%s",
                    snap.addrlibEntries, snap.oarRulesCount, snap.mpfActorsApplied,
                    snap.pwTriSets, snap.imguiIconsCount, snap.smfThemeName, snap.statusLine));
            cbFsmp.setChecked(snap.fsmpEnabled);
            cbFsmpWind.setChecked(snap.fsmpWindEnabled);
            cbCbpc.setChecked(snap.cbpcEnabled);
            cbMpf.setChecked(snap.mpfEnabled);
            cbCnoMetric.setChecked(snap.cnoMetric);
            cbAwww.setChecked(snap.awwwEnabled);
            cbEngFix.setChecked(snap.engfixAllOn);
            cbPwWeight.setChecked(snap.pwWeightLink);
            int wp = Math.max(0, Math.min(30, Math.round(snap.fsmpWindStrength * 10f)));
            windSeek.setProgress(wp);
            int pp = Math.max(0, Math.min(5, snap.priorityLevel));
            prioSeek.setProgress(pp);
        } finally {
            updatingWidgets = false;
        }
    }

    private void setPanelOpen(boolean open) {
        panelOpen = open;
        mcmPanel.setVisibility(open ? View.VISIBLE : View.GONE);
        if (open && shm.readSnapshot(snap)) refreshWidgets();
    }

    private void setWheelOpen(boolean open) {
        wheelOpen = open;
        if (open) {
            File html = resolvePrimaryPrismaViewFile();
            if (html != null && html.isFile()) {
                String url = "file://" + html.getAbsolutePath();
                if (!url.equals(loadedPrismaView)) {
                    loadedPrismaView = url;
                    prismaWebView.loadUrl(url);
                } else if (shm.readSnapshot(snap)) {
                    String csv = Se64SkseUiShmBridge.formatPhysiqueCsv(snap.pwMorphs);
                    prismaWebView.evaluateJavascript(
                            "if(window.restoreMorphs){window.restoreMorphs('" + csv + "');}", null);
                }
                prismaTitle.setText("Prisma UI — " + html.getParentFile().getName());
            } else {
                boolean de = Se64I18n.isGerman(getContext());
                prismaTitle.setText(Se64I18n.tr(de,
                        "Prisma UI (keine HTML-View installiert)",
                        "Prisma UI (no HTML view installed)"));
                prismaWebView.loadData(
                        "<html><body style='background:#141720;color:#e6c882;font-family:sans-serif;padding:16px'>"
                                + (de ? "<h3>Prisma UI bereit</h3><p>Keine PrismaUI/views/&lt;mod&gt;/index.html gefunden.</p>"
                                : "<h3>Prisma UI ready</h3><p>No PrismaUI/views/&lt;mod&gt;/index.html found.</p>")
                                + "</body></html>",
                        "text/html", "UTF-8");
            }
            prismaCard.setVisibility(View.VISIBLE);
        } else {
            prismaCard.setVisibility(View.GONE);
        }
    }

    private File resolvePrimaryPrismaViewFile() {
        String rel = snap.activePrismaView;
        if (rel != null && !rel.isEmpty()) {
            File candMods = new File(new File(runDir, "Mods"), rel);
            if (candMods.isFile()) return candMods;
            File candData = new File(new File(runDir, "Data"), rel);
            if (candData.isFile()) return candData;
        }
        String[] roots = new String[]{"Mods/PrismaUI/views", "Data/PrismaUI/views"};
        for (String r : roots) {
            File rdir = new File(runDir, r);
            File pref = new File(new File(rdir, "RleyBodyMorphs"), "index.html");
            if (pref.isFile()) return pref;
            File[] kids = rdir.listFiles();
            if (kids != null) {
                for (File k : kids) {
                    File idx = new File(k, "index.html");
                    if (idx.isFile()) return idx;
                }
            }
        }
        return null;
    }

    void togglePanel() { setPanelOpen(!panelOpen); }
    void toggleWheel() { setWheelOpen(!wheelOpen); }
    boolean isAnyOverlayOpen() { return panelOpen || wheelOpen; }
    void dismissOverlays() { setPanelOpen(false); setWheelOpen(false); }

    boolean handleKeyDown(int keyCode) {
        if (keyCode == KeyEvent.KEYCODE_F1) {
            togglePanel();
            return true;
        }
        return false;
    }

    void setActive(boolean nowActive) {
        this.active = nowActive;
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
        try { prismaWebView.destroy(); } catch (Throwable ignore) {}
        shm.close();
    }
}

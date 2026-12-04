package com.plum.se64;

import android.annotation.SuppressLint;
import android.app.Activity;
import android.app.Dialog;
import android.graphics.Bitmap;
import android.graphics.Typeface;
import android.graphics.drawable.ColorDrawable;
import android.os.Handler;
import android.os.Looper;
import android.text.InputType;
import android.text.TextUtils;
import android.util.DisplayMetrics;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.view.Window;
import android.webkit.CookieManager;
import android.webkit.WebChromeClient;
import android.webkit.WebResourceRequest;
import android.webkit.WebSettings;
import android.webkit.WebView;
import android.webkit.WebViewClient;
import android.widget.Button;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.ScrollView;
import android.widget.TextView;

import java.io.File;
import java.util.List;
import java.util.Locale;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.atomic.AtomicBoolean;

/**
 * Full-screen Skyrim-styled Nexus Mods Hub & Direct Downloader dialog.
 *
 * <p>Provides three integrated modes inside the Mod Manager:
 * <ol>
 *   <li><b>Discover (Catalog / API v1):</b> Curated SE64 essentials, Trending, New, Updated, plus
 *       direct Mod-ID / URL lookup with cover artwork and file lists.</li>
 *   <li><b>Nexus Browser (Built-in WebView):</b> Works for 100% of Free &amp; Premium Nexus accounts
 *       with zero API key required. Automatically intercepts both Slow/Manual downloads and
 *       {@code nxm://} Mod Manager Download links and feeds archives straight into the Vortex/FOMOD
 *       installer.</li>
 *   <li><b>Account / API Key:</b> Optional personal Nexus API key for 1-tap Premium downloads,
 *       Trending/Updated feeds, and mod update checks.</li>
 * </ol>
 */
final class Se64NexusModsDialog {

    interface DownloadCompleteCallback {
        void onArchiveDownloaded(File archiveFile, String displayName);
    }

    private final Activity activity;
    private final File runDir;
    private final float d;
    private final boolean de;
    private final DownloadCompleteCallback callback;
    private final Handler ui = new Handler(Looper.getMainLooper());
    private final ExecutorService netExec = Executors.newFixedThreadPool(3);
    private final AtomicBoolean closed = new AtomicBoolean(false);

    private Dialog dlg;
    private int activeMode = 0; // 0=Discover, 1=Browser, 2=Account
    private final Button[] modeBtns = new Button[3];
    private final View[] modeViews = new View[3];

    /* Discover UI */
    private EditText quickLookupEdit;
    private LinearLayout discoverList;
    private TextView discoverStatus;
    private final Button[] feedBtns = new Button[4];
    private int activeFeed = 0; // 0=Essentials, 1=Trending, 2=Updated, 3=New

    /* Built-in Nexus Browser UI */
    private WebView webView;
    private EditText urlBar;
    private ProgressBar webProgress;
    private TextView browserHint;
    private boolean webLoadedOnce;

    /* Account UI */
    private EditText apiKeyEdit;
    private TextView accountBadge;

    /* Live Download Progress Overlay */
    private LinearLayout downloadOverlay;
    private TextView dlTitle;
    private ProgressBar dlBar;
    private TextView dlMeta;
    private AtomicBoolean dlCancel;

    Se64NexusModsDialog(Activity activity, File runDir, DownloadCompleteCallback callback) {
        this.activity = activity;
        this.runDir = runDir;
        this.d = activity.getResources().getDisplayMetrics().density;
        this.de = Se64I18n.isGerman(activity);
        this.callback = callback;
    }

    private String tr(String deText, String enText) {
        return de ? deText : enText;
    }

    private int dp(int v) {
        return Math.round(v * d);
    }

    void show() {
        showInternal(null, 0);
    }

    /** Opens directly to a specific Nexus mod ID (e.g., from Mod Details). */
    void showModId(int modId) {
        showInternal(Se64NexusModsClient.WEB_BASE + "/mods/" + modId + "?tab=files", 1);
    }

    /** Handles an incoming {@code nxm://} URI directly. */
    void showAndHandleNxm(String nxmUri) {
        showInternal(null, 0);
        handleNxmUrl(nxmUri);
    }

    private void showInternal(String initialBrowserUrl, int initialMode) {
        DisplayMetrics dm = activity.getResources().getDisplayMetrics();
        dlg = new Dialog(activity);
        dlg.requestWindowFeature(Window.FEATURE_NO_TITLE);
        dlg.setCancelable(true);

        FrameLayout outer = new FrameLayout(activity);
        outer.setBackground(Se64SkyrimTheme.panelBg(d, Se64SkyrimTheme.BG_PANEL_SOLID, Se64SkyrimTheme.BORDER_GOLD, true));

        LinearLayout root = new LinearLayout(activity);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setPadding(dp(12), dp(10), dp(12), dp(10));

        /* Header bar: Title + Mode Tabs + Close */
        LinearLayout hdr = new LinearLayout(activity);
        hdr.setOrientation(LinearLayout.HORIZONTAL);
        hdr.setGravity(Gravity.CENTER_VERTICAL);

        TextView title = new TextView(activity);
        title.setText("\u2605 NEXUS MODS");
        title.setTextColor(Se64SkyrimTheme.TEXT_GOLD);
        title.setTypeface(Typeface.SERIF, Typeface.BOLD);
        title.setTextSize(TypedValue.COMPLEX_UNIT_SP, 14f);
        title.setLetterSpacing(0.08f);
        hdr.addView(title);

        String[] modeLabels = {
                tr("Entdecken", "Discover"),
                tr("Nexus Browser", "Nexus Browser"),
                tr("API-Key", "API Key")
        };
        for (int i = 0; i < 3; i++) {
            final int idx = i;
            Button b = makeBtn(modeLabels[i], false);
            b.setOnClickListener(v -> selectMode(idx));
            LinearLayout.LayoutParams lp = wrapLp(i == 0 ? 14 : 6);
            hdr.addView(b, lp);
            modeBtns[i] = b;
        }

        hdr.addView(new View(activity), new LinearLayout.LayoutParams(0, 1, 1f));

        Button closeBtn = makeBtn(tr("Schlie\u00DFen", "Close"), false);
        closeBtn.setOnClickListener(v -> dismissSafely());
        hdr.addView(closeBtn, wrapLp(6));
        root.addView(hdr);

        View sep = Se64SkyrimTheme.makeDivider(activity, d, true);
        LinearLayout.LayoutParams sepLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, dp(8));
        sepLp.topMargin = dp(4);
        sepLp.bottomMargin = dp(4);
        root.addView(sep, sepLp);

        /* Mode Stage */
        FrameLayout stage = new FrameLayout(activity);
        modeViews[0] = buildDiscoverPage();
        modeViews[1] = buildBrowserPage();
        modeViews[2] = buildAccountPage();
        for (int i = 0; i < 3; i++) {
            stage.addView(modeViews[i], new FrameLayout.LayoutParams(
                    FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT));
        }
        root.addView(stage, new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, 0, 1f));

        outer.addView(root, new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT));

        /* Download progress overlay (sits cleanly over the dialog during active transfers) */
        downloadOverlay = buildDownloadOverlay();
        outer.addView(downloadOverlay, new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT));

        dlg.setContentView(outer, new ViewGroup.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        dlg.setOnDismissListener(dialog -> cleanup());
        dlg.show();
        if (dlg.getWindow() != null) {
            dlg.getWindow().setBackgroundDrawable(new ColorDrawable(0x00000000));
            dlg.getWindow().setLayout(Math.round(dm.widthPixels * 0.95f), Math.round(dm.heightPixels * 0.92f));
        }

        selectMode(initialMode);
        if (initialBrowserUrl != null && webView != null) {
            webLoadedOnce = true;
            webView.loadUrl(initialBrowserUrl);
            if (urlBar != null) urlBar.setText(initialBrowserUrl);
        } else {
            loadDiscoverFeed(0);
        }
    }

    private void selectMode(int idx) {
        activeMode = idx;
        for (int i = 0; i < 3; i++) {
            boolean sel = (i == idx);
            modeViews[i].setVisibility(sel ? View.VISIBLE : View.GONE);
            modeBtns[i].setBackground(Se64SkyrimTheme.buttonBg(d,
                    sel ? Se64SkyrimTheme.BG_PRIMARY : Se64SkyrimTheme.BG_BTN,
                    Se64SkyrimTheme.BG_BTN_PRESS,
                    sel ? Se64SkyrimTheme.BORDER_GOLD : Se64SkyrimTheme.BORDER_IRON,
                    Se64SkyrimTheme.BORDER_GOLD, sel));
            modeBtns[i].setTextColor(sel ? Se64SkyrimTheme.TEXT_GOLD : Se64SkyrimTheme.TEXT_BRIGHT);
        }
        if (idx == 1 && !webLoadedOnce && webView != null) {
            webLoadedOnce = true;
            String startUrl = Se64NexusModsClient.WEB_BASE + "/mods/";
            webView.loadUrl(startUrl);
            if (urlBar != null) urlBar.setText(startUrl);
        }
    }

    /* ==================== Mode 0: Discover & Direct Mod Lookup ==================== */

    private View buildDiscoverPage() {
        LinearLayout col = new LinearLayout(activity);
        col.setOrientation(LinearLayout.VERTICAL);

        /* Top row: Feed pills + Quick Mod-ID / URL / Search box */
        LinearLayout top = new LinearLayout(activity);
        top.setOrientation(LinearLayout.HORIZONTAL);
        top.setGravity(Gravity.CENTER_VERTICAL);

        String[] feeds = {
                tr("\u2605 Empfohlen", "\u2605 Essentials"),
                "Trending",
                tr("Aktualisiert", "Updated"),
                tr("Neu", "New")
        };
        for (int i = 0; i < 4; i++) {
            final int fIdx = i;
            Button fb = makeBtn(feeds[i], i == 0);
            fb.setOnClickListener(v -> loadDiscoverFeed(fIdx));
            top.addView(fb, wrapLp(i == 0 ? 0 : 4));
            feedBtns[i] = fb;
        }

        quickLookupEdit = new EditText(activity);
        quickLookupEdit.setHint(tr("Mod-ID, Link oder Suchbegriff (z. B. 12604 / SkyUI)...",
                "Mod ID, Nexus URL, or search (e.g. 12604 / SkyUI)..."));
        quickLookupEdit.setHintTextColor(0xFF707C90);
        quickLookupEdit.setTextColor(Se64SkyrimTheme.TEXT_BRIGHT);
        quickLookupEdit.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11.5f);
        quickLookupEdit.setSingleLine(true);
        quickLookupEdit.setBackground(Se64SkyrimTheme.insetBg(d, Se64SkyrimTheme.BORDER_IRON));
        quickLookupEdit.setPadding(dp(8), dp(4), dp(8), dp(4));
        LinearLayout.LayoutParams qLp = new LinearLayout.LayoutParams(0, dp(35), 1f);
        qLp.leftMargin = dp(8);
        top.addView(quickLookupEdit, qLp);

        Button goBtn = makeBtn(tr("Suchen", "Go"), true);
        goBtn.setOnClickListener(v -> onQuickLookup());
        top.addView(goBtn, wrapLp(6));
        col.addView(top);

        discoverStatus = new TextView(activity);
        discoverStatus.setTextColor(Se64SkyrimTheme.TEXT_MUTED);
        discoverStatus.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10.8f);
        discoverStatus.setPadding(dp(2), dp(5), dp(2), dp(5));
        col.addView(discoverStatus);

        ScrollView sv = new ScrollView(activity);
        sv.setFillViewport(true);
        discoverList = new LinearLayout(activity);
        discoverList.setOrientation(LinearLayout.VERTICAL);
        sv.addView(discoverList);
        col.addView(sv, new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, 0, 1f));

        return col;
    }

    private void onQuickLookup() {
        String q = quickLookupEdit.getText().toString().trim();
        if (q.isEmpty()) return;
        int modId = Se64NexusModsClient.parseModId(q);
        if (modId > 0) {
            openModFilesSheet(modId, "Mod #" + modId);
            return;
        }
        // Full text search directly inside the built-in Nexus Browser!
        String searchUrl = Se64NexusModsClient.WEB_BASE + "/search/?gsearch="
                + android.net.Uri.encode(q) + "&gsearchtype=mods";
        selectMode(1);
        webLoadedOnce = true;
        if (webView != null) webView.loadUrl(searchUrl);
        if (urlBar != null) urlBar.setText(searchUrl);
    }

    private void loadDiscoverFeed(int feedIdx) {
        activeFeed = feedIdx;
        for (int i = 0; i < 4; i++) {
            boolean sel = (i == feedIdx);
            feedBtns[i].setBackground(Se64SkyrimTheme.buttonBg(d,
                    sel ? Se64SkyrimTheme.BG_PRIMARY : Se64SkyrimTheme.BG_BTN,
                    Se64SkyrimTheme.BG_BTN_PRESS,
                    sel ? Se64SkyrimTheme.BORDER_GOLD : Se64SkyrimTheme.BORDER_IRON,
                    Se64SkyrimTheme.BORDER_GOLD, sel));
            feedBtns[i].setTextColor(sel ? Se64SkyrimTheme.TEXT_GOLD : Se64SkyrimTheme.TEXT_BRIGHT);
        }

        if (feedIdx == 0) {
            discoverStatus.setText(tr(
                    "SE64-gepr\u00FCfte Basis-Mods \u2014 tippe auf einen Mod f\u00FCr Direkt-Download (Premium) oder In-App-Browser-Download (Free).",
                    "SE64-verified essentials \u2014 tap any mod for Direct Download (Premium) or In-App Browser Download (Free)."));
            renderModCards(Se64NexusModsClient.curatedEssentials(de));
            return;
        }

        final String apiKey = Se64NexusModsClient.loadApiKey(activity);
        if (apiKey.isEmpty()) {
            discoverStatus.setText(tr(
                    "F\u00FCr Live-Feeds (Trending / Neu / Aktualisiert) bitte deinen kostenlosen Nexus API-Key hinterlegen \u2014 oder einfach den Tab \u201ENexus Browser\u201C ohne API-Key nutzen!",
                    "For live Trending/New/Updated feeds, add your free Nexus API Key \u2014 or switch to 'Nexus Browser' (no API key needed)!"));
            discoverList.removeAllViews();
            LinearLayout cta = new LinearLayout(activity);
            cta.setOrientation(LinearLayout.HORIZONTAL);
            cta.setPadding(dp(8), dp(12), dp(8), dp(12));
            Button openBrowserBtn = makeBtn(tr("Nexus Browser \u00F6ffnen (ohne API-Key)", "Open Nexus Browser (No Key)"), true);
            openBrowserBtn.setOnClickListener(v -> selectMode(1));
            Button addKeyBtn = makeBtn(tr("API-Key eintragen", "Set API Key"), false);
            addKeyBtn.setOnClickListener(v -> selectMode(2));
            cta.addView(openBrowserBtn, wrapLp(0));
            cta.addView(addKeyBtn, wrapLp(8));
            discoverList.addView(cta);
            return;
        }

        final String endpoint = feedIdx == 1 ? "trending" : (feedIdx == 2 ? "latest_updated" : "latest_added");
        discoverStatus.setText(tr("Lade Nexus Mods (", "Loading Nexus Mods (") + endpoint + ")...");
        discoverList.removeAllViews();
        netExec.execute(() -> {
            try {
                final List<Se64NexusModsClient.ModCard> cards = Se64NexusModsClient.fetchFeed(apiKey, endpoint);
                ui.post(() -> {
                    if (closed.get()) return;
                    discoverStatus.setText(cards.size() + tr(" Mods von Nexus Mods geladen.", " mods loaded from Nexus Mods."));
                    renderModCards(cards);
                });
            } catch (Exception e) {
                ui.post(() -> {
                    if (closed.get()) return;
                    discoverStatus.setText(tr("Nexus-Fehler: ", "Nexus error: ") + e.getMessage());
                });
            }
        });
    }

    private void renderModCards(List<Se64NexusModsClient.ModCard> cards) {
        discoverList.removeAllViews();
        for (final Se64NexusModsClient.ModCard mc : cards) {
            LinearLayout row = new LinearLayout(activity);
            row.setOrientation(LinearLayout.HORIZONTAL);
            row.setGravity(Gravity.CENTER_VERTICAL);
            row.setBackground(Se64SkyrimTheme.panelBg(d, Se64SkyrimTheme.BG_INSET, Se64SkyrimTheme.BORDER_IRON, false));
            row.setPadding(dp(8), dp(7), dp(10), dp(7));
            row.setFocusable(true);
            row.setClickable(true);
            Se64SkyrimTheme.attachTactileFeedback(row, 0.985f, 1.0f);

            if (!mc.pictureUrl.isEmpty()) {
                final ImageView thumb = new ImageView(activity);
                thumb.setScaleType(ImageView.ScaleType.CENTER_CROP);
                thumb.setBackgroundColor(0xFF0C0F14);
                LinearLayout.LayoutParams tlp = new LinearLayout.LayoutParams(dp(96), dp(54));
                tlp.rightMargin = dp(10);
                row.addView(thumb, tlp);
                netExec.execute(() -> {
                    final Bitmap bmp = Se64NexusModsClient.fetchThumbnail(mc.pictureUrl);
                    if (bmp != null && !closed.get()) {
                        ui.post(() -> thumb.setImageBitmap(bmp));
                    }
                });
            }

            LinearLayout info = new LinearLayout(activity);
            info.setOrientation(LinearLayout.VERTICAL);

            TextView title = new TextView(activity);
            title.setText(mc.name + (mc.version.isEmpty() ? "" : "  v" + mc.version));
            title.setTextColor(Se64SkyrimTheme.TEXT_BRIGHT);
            title.setTypeface(Typeface.DEFAULT_BOLD);
            title.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12.2f);
            title.setSingleLine(true);
            title.setEllipsize(TextUtils.TruncateAt.END);
            info.addView(title);

            if (!mc.summary.isEmpty()) {
                TextView sum = new TextView(activity);
                sum.setText(mc.summary);
                sum.setTextColor(Se64SkyrimTheme.TEXT_MUTED);
                sum.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10.6f);
                sum.setMaxLines(2);
                sum.setEllipsize(TextUtils.TruncateAt.END);
                info.addView(sum);
            }

            StringBuilder metaSb = new StringBuilder("#").append(mc.modId);
            if (!mc.author.isEmpty()) metaSb.append("  \u00B7  ").append(mc.author);
            if (mc.endorsements > 0) metaSb.append("  \u00B7  \u2605 ").append(mc.endorsements);
            if (!mc.tag.isEmpty()) metaSb.append("  \u00B7  [").append(mc.tag).append(']');
            TextView meta = new TextView(activity);
            meta.setText(metaSb.toString());
            meta.setTextColor(Se64SkyrimTheme.TEXT_GOLD);
            meta.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10f);
            info.addView(meta);

            row.addView(info, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));

            Button filesBtn = makeBtn(tr("Dateien \u25B8", "Files \u25B8"), true);
            filesBtn.setOnClickListener(v -> openModFilesSheet(mc.modId, mc.name));
            row.addView(filesBtn, wrapLp(8));
            row.setOnClickListener(v -> openModFilesSheet(mc.modId, mc.name));

            LinearLayout.LayoutParams rlp = new LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
            rlp.bottomMargin = dp(5);
            discoverList.addView(row, rlp);
        }
    }

    private void openModFilesSheet(final int modId, final String fallbackTitle) {
        final String apiKey = Se64NexusModsClient.loadApiKey(activity);
        if (apiKey.isEmpty()) {
            // Zero API key -> open the mod's Files tab straight inside our built-in Nexus Browser!
            String url = Se64NexusModsClient.WEB_BASE + "/mods/" + modId + "?tab=files";
            selectMode(1);
            webLoadedOnce = true;
            if (webView != null) webView.loadUrl(url);
            if (urlBar != null) urlBar.setText(url);
            return;
        }

        final Dialog fdlg = new Dialog(activity);
        fdlg.requestWindowFeature(Window.FEATURE_NO_TITLE);
        DisplayMetrics dm = activity.getResources().getDisplayMetrics();

        LinearLayout box = new LinearLayout(activity);
        box.setOrientation(LinearLayout.VERTICAL);
        box.setBackground(Se64SkyrimTheme.panelBg(d, Se64SkyrimTheme.BG_PANEL_SOLID, Se64SkyrimTheme.BORDER_GOLD, true));
        box.setPadding(dp(12), dp(10), dp(12), dp(10));

        final TextView titleTv = new TextView(activity);
        titleTv.setText(fallbackTitle + "  (#" + modId + ")");
        titleTv.setTextColor(Se64SkyrimTheme.TEXT_GOLD);
        titleTv.setTypeface(Typeface.SERIF, Typeface.BOLD);
        titleTv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13.5f);
        box.addView(titleTv);

        final TextView statusTv = new TextView(activity);
        statusTv.setText(tr("Lade Dateiliste von Nexus Mods...", "Loading file list from Nexus Mods..."));
        statusTv.setTextColor(Se64SkyrimTheme.TEXT_MUTED);
        statusTv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11f);
        box.addView(statusTv);

        ScrollView sv = new ScrollView(activity);
        final LinearLayout list = new LinearLayout(activity);
        list.setOrientation(LinearLayout.VERTICAL);
        sv.addView(list);
        LinearLayout.LayoutParams svLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, 0, 1f);
        svLp.topMargin = dp(8);
        box.addView(sv, svLp);

        LinearLayout foot = new LinearLayout(activity);
        foot.setOrientation(LinearLayout.HORIZONTAL);
        foot.setGravity(Gravity.END);
        Button openInBrowser = makeBtn(tr("Im Nexus Browser \u00F6ffnen", "Open in Nexus Browser"), false);
        openInBrowser.setOnClickListener(v -> {
            fdlg.dismiss();
            String url = Se64NexusModsClient.WEB_BASE + "/mods/" + modId + "?tab=files";
            selectMode(1);
            webLoadedOnce = true;
            if (webView != null) webView.loadUrl(url);
            if (urlBar != null) urlBar.setText(url);
        });
        Button close = makeBtn(tr("Schlie\u00DFen", "Close"), false);
        close.setOnClickListener(v -> fdlg.dismiss());
        foot.addView(openInBrowser, wrapLp(0));
        foot.addView(close, wrapLp(6));
        LinearLayout.LayoutParams fLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        fLp.topMargin = dp(8);
        box.addView(foot, fLp);

        fdlg.setContentView(box, new ViewGroup.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        fdlg.show();
        if (fdlg.getWindow() != null) {
            fdlg.getWindow().setBackgroundDrawable(new ColorDrawable(0x00000000));
            fdlg.getWindow().setLayout(Math.round(dm.widthPixels * 0.86f), Math.round(dm.heightPixels * 0.82f));
        }

        final boolean isPremium = Se64NexusModsClient.cachedIsPremium(activity);
        netExec.execute(() -> {
            try {
                final Se64NexusModsClient.ModCard info = Se64NexusModsClient.fetchModInfo(apiKey, modId);
                final List<Se64NexusModsClient.ModFile> files = Se64NexusModsClient.fetchModFiles(apiKey, modId);
                ui.post(() -> {
                    if (!fdlg.isShowing()) return;
                    titleTv.setText(info.name + "  v" + info.version + "  (#" + modId + ")");
                    statusTv.setText(files.size() + tr(" Dateien verf\u00FCgbar", " files available")
                            + (isPremium ? "  \u00B7  Premium Direkt-Download aktiv"
                                         : tr("  \u00B7  Free-Konto: Download \u00FCber integrierten Nexus Browser",
                                              "  \u00B7  Free account: downloads via built-in Nexus Browser")));
                    list.removeAllViews();
                    for (final Se64NexusModsClient.ModFile mf : files) {
                        LinearLayout r = new LinearLayout(activity);
                        r.setOrientation(LinearLayout.HORIZONTAL);
                        r.setGravity(Gravity.CENTER_VERTICAL);
                        r.setBackground(Se64SkyrimTheme.panelBg(d, Se64SkyrimTheme.BG_INSET,
                                mf.isPrimary ? Se64SkyrimTheme.BORDER_GOLD : Se64SkyrimTheme.BORDER_IRON, false));
                        r.setPadding(dp(8), dp(6), dp(8), dp(6));

                        LinearLayout col = new LinearLayout(activity);
                        col.setOrientation(LinearLayout.VERTICAL);
                        TextView fn = new TextView(activity);
                        fn.setText("[" + mf.categoryName + "] " + mf.name);
                        fn.setTextColor(Se64SkyrimTheme.TEXT_BRIGHT);
                        fn.setTypeface(Typeface.DEFAULT_BOLD);
                        fn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11.8f);
                        col.addView(fn);

                        TextView fm = new TextView(activity);
                        fm.setText(mf.fileName + "  \u00B7  " + Se64NexusModsClient.formatSizeKb(mf.sizeKb)
                                + (mf.version.isEmpty() ? "" : "  \u00B7  v" + mf.version));
                        fm.setTextColor(Se64SkyrimTheme.TEXT_MUTED);
                        fm.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10.2f);
                        col.addView(fm);
                        r.addView(col, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));

                        Button dlBtn = makeBtn(isPremium
                                ? tr("\u2B07 Installieren", "\u2B07 Install")
                                : tr("Im Browser laden", "Download in Browser"), true);
                        dlBtn.setOnClickListener(v -> {
                            fdlg.dismiss();
                            if (isPremium) {
                                startApiDownload(modId, mf.fileId, mf.fileName, null, null);
                            } else {
                                String url = Se64NexusModsClient.WEB_BASE + "/mods/" + modId
                                        + "?tab=files&file_id=" + mf.fileId;
                                selectMode(1);
                                webLoadedOnce = true;
                                if (webView != null) webView.loadUrl(url);
                                if (urlBar != null) urlBar.setText(url);
                            }
                        });
                        r.addView(dlBtn, wrapLp(8));
                        LinearLayout.LayoutParams rlp = new LinearLayout.LayoutParams(
                                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
                        rlp.bottomMargin = dp(5);
                        list.addView(r, rlp);
                    }
                });
            } catch (Exception e) {
                ui.post(() -> {
                    if (fdlg.isShowing()) {
                        statusTv.setText(tr("Fehler: ", "Error: ") + e.getMessage());
                        statusTv.setTextColor(Se64SkyrimTheme.STATUS_ERR);
                    }
                });
            }
        });
    }

    /* ==================== Mode 1: Built-in Nexus Browser (Free & Premium) ==================== */

    @SuppressLint("SetJavaScriptEnabled")
    private View buildBrowserPage() {
        LinearLayout col = new LinearLayout(activity);
        col.setOrientation(LinearLayout.VERTICAL);

        LinearLayout nav = new LinearLayout(activity);
        nav.setOrientation(LinearLayout.HORIZONTAL);
        nav.setGravity(Gravity.CENTER_VERTICAL);

        Button backBtn = makeBtn("\u25C0", false);
        backBtn.setOnClickListener(v -> { if (webView != null && webView.canGoBack()) webView.goBack(); });
        Button fwdBtn = makeBtn("\u25B6", false);
        fwdBtn.setOnClickListener(v -> { if (webView != null && webView.canGoForward()) webView.goForward(); });
        Button homeBtn = makeBtn("Skyrim SE", false);
        homeBtn.setOnClickListener(v -> {
            if (webView != null) webView.loadUrl(Se64NexusModsClient.WEB_BASE + "/mods/");
        });
        Button reloadBtn = makeBtn("\u21BB", false);
        reloadBtn.setOnClickListener(v -> { if (webView != null) webView.reload(); });

        urlBar = new EditText(activity);
        urlBar.setHint("nexusmods.com/skyrimspecialedition/...");
        urlBar.setHintTextColor(0xFF707C90);
        urlBar.setTextColor(Se64SkyrimTheme.TEXT_BRIGHT);
        urlBar.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11f);
        urlBar.setSingleLine(true);
        urlBar.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_URI);
        urlBar.setBackground(Se64SkyrimTheme.insetBg(d, Se64SkyrimTheme.BORDER_IRON));
        urlBar.setPadding(dp(8), dp(4), dp(8), dp(4));

        Button goUrlBtn = makeBtn(tr("\u00D6ffnen", "Go"), true);
        goUrlBtn.setOnClickListener(v -> {
            String raw = urlBar.getText().toString().trim();
            if (raw.isEmpty() || webView == null) return;
            int id = Se64NexusModsClient.parseModId(raw);
            if (id > 0 && !raw.startsWith("http")) {
                webView.loadUrl(Se64NexusModsClient.WEB_BASE + "/mods/" + id + "?tab=files");
            } else if (!raw.startsWith("http://") && !raw.startsWith("https://")) {
                webView.loadUrl(Se64NexusModsClient.WEB_BASE + "/search/?gsearch="
                        + android.net.Uri.encode(raw) + "&gsearchtype=mods");
            } else {
                webView.loadUrl(raw);
            }
        });

        nav.addView(backBtn, wrapLp(0));
        nav.addView(fwdBtn, wrapLp(4));
        nav.addView(homeBtn, wrapLp(4));
        nav.addView(reloadBtn, wrapLp(4));
        LinearLayout.LayoutParams uLp = new LinearLayout.LayoutParams(0, dp(34), 1f);
        uLp.leftMargin = dp(6);
        nav.addView(urlBar, uLp);
        nav.addView(goUrlBtn, wrapLp(4));
        col.addView(nav);

        browserHint = new TextView(activity);
        browserHint.setText(tr(
                "Tipp: Auf Nexus einloggen und auf \u201EManual Download \u2192 Slow Download\u201C tippen \u2014 die App f\u00E4ngt das Archiv automatisch ab & startet den FOMOD-Installer!",
                "Tip: Sign in on Nexus and tap 'Manual Download \u2192 Slow Download' \u2014 the app automatically catches the archive & opens the FOMOD installer!"));
        browserHint.setTextColor(Se64SkyrimTheme.TEXT_GOLD);
        browserHint.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10.3f);
        browserHint.setPadding(dp(2), dp(4), dp(2), dp(4));
        col.addView(browserHint);

        webProgress = new ProgressBar(activity, null, android.R.attr.progressBarStyleHorizontal);
        Se64SkyrimTheme.styleProgressBar(webProgress, d);
        webProgress.setMax(100);
        webProgress.setVisibility(View.GONE);
        col.addView(webProgress, new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, dp(3)));

        webView = new WebView(activity);
        WebSettings ws = webView.getSettings();
        ws.setJavaScriptEnabled(true);
        ws.setDomStorageEnabled(true);
        ws.setDatabaseEnabled(true);
        ws.setUseWideViewPort(true);
        ws.setLoadWithOverviewMode(true);
        ws.setBuiltInZoomControls(true);
        ws.setDisplayZoomControls(false);
        CookieManager.getInstance().setAcceptCookie(true);
        CookieManager.getInstance().setAcceptThirdPartyCookies(webView, true);

        webView.setWebChromeClient(new WebChromeClient() {
            @Override public void onProgressChanged(WebView view, int newProgress) {
                if (webProgress == null) return;
                if (newProgress >= 100) {
                    webProgress.setVisibility(View.GONE);
                } else {
                    webProgress.setVisibility(View.VISIBLE);
                    webProgress.setProgress(newProgress);
                }
            }
        });

        webView.setWebViewClient(new WebViewClient() {
            @Override public boolean shouldOverrideUrlLoading(WebView view, WebResourceRequest request) {
                String u = request != null && request.getUrl() != null ? request.getUrl().toString() : "";
                if (u.toLowerCase(Locale.ROOT).startsWith("nxm://")) {
                    handleNxmUrl(u);
                    return true;
                }
                return false;
            }

            @Override public void onPageFinished(WebView view, String url) {
                if (urlBar != null && url != null) urlBar.setText(url);
            }
        });

        webView.setDownloadListener((url, userAgent, contentDisposition, mimetype, contentLength) -> {
            String cookies = CookieManager.getInstance().getCookie(url);
            startDirectUrlDownload(url, cookies, userAgent, null);
        });

        col.addView(webView, new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, 0, 1f));
        return col;
    }

    /* ==================== Mode 2: Account & Personal API Key ==================== */

    private View buildAccountPage() {
        ScrollView sv = new ScrollView(activity);
        LinearLayout col = new LinearLayout(activity);
        col.setOrientation(LinearLayout.VERTICAL);
        col.setPadding(dp(8), dp(8), dp(8), dp(8));

        TextView head = new TextView(activity);
        head.setText(tr("Nexus Mods Personal API-Key (optional)", "Nexus Mods Personal API Key (Optional)"));
        head.setTextColor(Se64SkyrimTheme.TEXT_GOLD);
        head.setTypeface(Typeface.SERIF, Typeface.BOLD);
        head.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13.5f);
        col.addView(head);

        TextView explain = new TextView(activity);
        explain.setText(tr(
                "\u2022 Kostenloses Konto: Du brauchst KEINEN API-Key f\u00FCr den integrierten Nexus Browser (Manual/Slow Download wird automatisch installiert). Mit API-Key funktionieren zus\u00E4tzlich Trending-/Update-Feeds & nxm:// Mod-Manager-Links.\n"
                + "\u2022 Premium-Konto: Mit API-Key laden Mods per 1-Klick direkt aus der App mit voller Geschwindigkeit.\n"
                + "\u2022 Dein Schl\u00FCssel bleibt ausschlie\u00DFlich lokal auf deinem Ger\u00E4t gespeichert.",
                "\u2022 Free account: You do NOT need an API key for the built-in Nexus Browser (Manual/Slow Download auto-installs). Adding a free API key unlocks live Trending/Updated feeds & nxm:// Mod Manager links.\n"
                + "\u2022 Premium account: Enables 1-tap full-speed direct downloads right from the catalog.\n"
                + "\u2022 Your key is stored strictly locally on your device."));
        explain.setTextColor(Se64SkyrimTheme.TEXT_MUTED);
        explain.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11.2f);
        explain.setLineSpacing(dp(2), 1f);
        LinearLayout.LayoutParams eLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        eLp.topMargin = dp(6);
        col.addView(explain, eLp);

        accountBadge = new TextView(activity);
        accountBadge.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11.5f);
        accountBadge.setPadding(dp(10), dp(8), dp(10), dp(8));
        LinearLayout.LayoutParams bLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        bLp.topMargin = dp(10);
        col.addView(accountBadge, bLp);
        refreshAccountBadge();

        apiKeyEdit = new EditText(activity);
        apiKeyEdit.setHint(tr("Nexus Personal API Key hier einf\u00FCgen...", "Paste your Nexus Personal API Key here..."));
        apiKeyEdit.setHintTextColor(0xFF707C90);
        apiKeyEdit.setTextColor(Se64SkyrimTheme.TEXT_BRIGHT);
        apiKeyEdit.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f);
        apiKeyEdit.setSingleLine(true);
        apiKeyEdit.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_PASSWORD);
        apiKeyEdit.setText(Se64NexusModsClient.loadApiKey(activity));
        apiKeyEdit.setBackground(Se64SkyrimTheme.insetBg(d, Se64SkyrimTheme.BORDER_IRON));
        apiKeyEdit.setPadding(dp(10), dp(8), dp(10), dp(8));
        LinearLayout.LayoutParams kLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        kLp.topMargin = dp(10);
        col.addView(apiKeyEdit, kLp);

        LinearLayout row = new LinearLayout(activity);
        row.setOrientation(LinearLayout.HORIZONTAL);
        Button saveBtn = makeBtn(tr("Pr\u00FCfen & Speichern", "Verify & Save"), true);
        saveBtn.setOnClickListener(v -> verifyAndSaveApiKey());
        Button openKeyPageBtn = makeBtn(tr("API-Key-Seite im Browser \u00F6ffnen", "Open API-Key Page in Browser"), false);
        openKeyPageBtn.setOnClickListener(v -> {
            selectMode(1);
            webLoadedOnce = true;
            if (webView != null) webView.loadUrl(Se64NexusModsClient.API_KEY_HELP_URL);
            if (urlBar != null) urlBar.setText(Se64NexusModsClient.API_KEY_HELP_URL);
        });
        Button clearBtn = makeBtn(tr("Entfernen", "Clear"), false);
        clearBtn.setOnClickListener(v -> {
            apiKeyEdit.setText("");
            Se64NexusModsClient.saveApiKey(activity, "", null);
            refreshAccountBadge();
        });
        row.addView(saveBtn, wrapLp(0));
        row.addView(openKeyPageBtn, wrapLp(8));
        row.addView(clearBtn, wrapLp(8));
        LinearLayout.LayoutParams rLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        rLp.topMargin = dp(10);
        col.addView(row, rLp);

        sv.addView(col);
        return sv;
    }

    private void refreshAccountBadge() {
        if (accountBadge == null) return;
        String k = Se64NexusModsClient.loadApiKey(activity);
        String u = Se64NexusModsClient.cachedUserName(activity);
        boolean prem = Se64NexusModsClient.cachedIsPremium(activity);
        if (k.isEmpty()) {
            accountBadge.setText(tr("Kein API-Key hinterlegt (Nexus Browser funktioniert trotzdem direkt!)",
                    "No API key configured (built-in Nexus Browser still works right away!)"));
            accountBadge.setTextColor(Se64SkyrimTheme.TEXT_MUTED);
            accountBadge.setBackground(Se64SkyrimTheme.panelBg(d, Se64SkyrimTheme.BG_INSET, Se64SkyrimTheme.BORDER_IRON, false));
        } else {
            accountBadge.setText(tr("\u2713 Verbunden als ", "\u2713 Connected as ")
                    + (u.isEmpty() ? "Nexus User" : u)
                    + (prem ? "  \u00B7  PREMIUM (1-Tap Direkt-Download)" : "  \u00B7  FREE (API-Feeds & nxm:// aktiv)"));
            accountBadge.setTextColor(Se64SkyrimTheme.STATUS_OK);
            accountBadge.setBackground(Se64SkyrimTheme.panelBg(d, 0xFF132219, Se64SkyrimTheme.STATUS_OK, false));
        }
    }

    private void verifyAndSaveApiKey() {
        final String key = apiKeyEdit.getText().toString().trim();
        if (key.isEmpty()) {
            Se64NexusModsClient.saveApiKey(activity, "", null);
            refreshAccountBadge();
            return;
        }
        accountBadge.setText(tr("Pr\u00FCfe API-Key bei Nexus Mods...", "Validating API key with Nexus Mods..."));
        accountBadge.setTextColor(Se64SkyrimTheme.TEXT_GOLD);
        netExec.execute(() -> {
            try {
                final Se64NexusModsClient.UserInfo u = Se64NexusModsClient.validateKey(key);
                Se64NexusModsClient.saveApiKey(activity, key, u);
                ui.post(() -> {
                    if (closed.get()) return;
                    refreshAccountBadge();
                });
            } catch (Exception e) {
                ui.post(() -> {
                    if (closed.get()) return;
                    accountBadge.setText(tr("Ung\u00FCltig: ", "Invalid: ") + e.getMessage());
                    accountBadge.setTextColor(Se64SkyrimTheme.STATUS_ERR);
                });
            }
        });
    }

    /* ==================== Download Execution & Progress Overlay ==================== */

    private LinearLayout buildDownloadOverlay() {
        LinearLayout ov = new LinearLayout(activity);
        ov.setOrientation(LinearLayout.VERTICAL);
        ov.setGravity(Gravity.CENTER);
        ov.setBackgroundColor(0xDC080A0F);
        ov.setVisibility(View.GONE);
        ov.setClickable(true);

        LinearLayout card = new LinearLayout(activity);
        card.setOrientation(LinearLayout.VERTICAL);
        card.setGravity(Gravity.CENTER_HORIZONTAL);
        card.setBackground(Se64SkyrimTheme.panelBg(d, Se64SkyrimTheme.BG_PANEL_SOLID, Se64SkyrimTheme.BORDER_GOLD, true));
        card.setPadding(dp(20), dp(16), dp(20), dp(16));

        dlTitle = new TextView(activity);
        dlTitle.setTextColor(Se64SkyrimTheme.TEXT_GOLD);
        dlTitle.setTypeface(Typeface.SERIF, Typeface.BOLD);
        dlTitle.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13.5f);
        card.addView(dlTitle);

        dlBar = new ProgressBar(activity, null, android.R.attr.progressBarStyleHorizontal);
        Se64SkyrimTheme.styleProgressBar(dlBar, d);
        dlBar.setMax(1000);
        LinearLayout.LayoutParams bp = new LinearLayout.LayoutParams(dp(320), dp(10));
        bp.topMargin = dp(10);
        bp.bottomMargin = dp(8);
        card.addView(dlBar, bp);

        dlMeta = new TextView(activity);
        dlMeta.setTextColor(Se64SkyrimTheme.TEXT_BRIGHT);
        dlMeta.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11.2f);
        card.addView(dlMeta);

        Button cancelBtn = makeBtn(tr("Abbrechen", "Cancel"), false);
        cancelBtn.setOnClickListener(v -> {
            if (dlCancel != null) dlCancel.set(true);
        });
        LinearLayout.LayoutParams cp = wrapLp(0);
        cp.topMargin = dp(10);
        card.addView(cancelBtn, cp);

        ov.addView(card, new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT));
        return ov;
    }

    private void handleNxmUrl(String raw) {
        final Se64NexusModsClient.NxmLink link = Se64NexusModsClient.parseNxmUri(raw);
        if (link == null) return;
        String apiKey = Se64NexusModsClient.loadApiKey(activity);
        if (apiKey.isEmpty()) {
            // Explain gently & keep them on the file page where Manual/Slow Download works with zero key
            if (browserHint != null) {
                browserHint.setText(tr(
                        "nxm:// ben\u00F6tigt deinen kostenlosen Nexus API-Key (Tab \u201EAPI-Key\u201C) \u2014 oder nutze hier direkt \u201EManual Download \u2192 Slow Download\u201C!",
                        "nxm:// requires your free Nexus API Key ('API Key' tab) \u2014 or simply tap 'Manual Download \u2192 Slow Download' right here!"));
            }
            return;
        }
        startApiDownload(link.modId, link.fileId, "nexus-" + link.modId + "-" + link.fileId + ".zip",
                link.key, link.expires);
    }

    private void startApiDownload(final int modId, final int fileId, final String suggestedName,
                                  final String nxmKey, final String nxmExpires) {
        final String apiKey = Se64NexusModsClient.loadApiKey(activity);
        showDownloadOverlay(tr("Verbinde mit Nexus Mods...", "Contacting Nexus Mods..."));
        final AtomicBoolean cancel = dlCancel;
        netExec.execute(() -> {
            try {
                String cdnUrl = Se64NexusModsClient.fetchDownloadUrl(apiKey, modId, fileId, nxmKey, nxmExpires);
                runArchiveTransfer(cdnUrl, null, null, suggestedName, cancel);
            } catch (Exception e) {
                ui.post(() -> showDownloadError(e.getMessage()));
            }
        });
    }

    private void startDirectUrlDownload(final String url, final String cookies,
                                        final String userAgent, final String suggestedName) {
        showDownloadOverlay(tr("Lade Mod-Archiv von Nexus Mods...", "Downloading mod archive from Nexus Mods..."));
        final AtomicBoolean cancel = dlCancel;
        netExec.execute(() -> {
            try {
                runArchiveTransfer(url, cookies, userAgent, suggestedName, cancel);
            } catch (Exception e) {
                ui.post(() -> showDownloadError(e.getMessage()));
            }
        });
    }

    private void runArchiveTransfer(String url, String cookies, String userAgent,
                                    String suggestedName, AtomicBoolean cancel) throws Exception {
        File dlDir = new File(runDir, "ModStaging/.nexus-downloads");
        final File out = Se64NexusModsClient.downloadArchive(
                url, cookies, userAgent, dlDir, suggestedName, cancel,
                (done, total, bps) -> ui.post(() -> {
                    if (closed.get()) return;
                    if (total > 0) {
                        dlBar.setIndeterminate(false);
                        dlBar.setProgress((int) Math.min(1000L, (done * 1000L) / total));
                        dlMeta.setText(String.format(Locale.US, "%.1f / %.1f MB  \u00B7  %.1f MB/s",
                                done / 1_000_000.0, total / 1_000_000.0, bps / 1_000_000.0));
                    } else {
                        dlBar.setIndeterminate(true);
                        dlMeta.setText(String.format(Locale.US, "%.1f MB  \u00B7  %.1f MB/s",
                                done / 1_000_000.0, bps / 1_000_000.0));
                    }
                }));
        ui.post(() -> {
            if (closed.get()) return;
            downloadOverlay.setVisibility(View.GONE);
            dismissSafely();
            if (callback != null) {
                callback.onArchiveDownloaded(out, out.getName());
            }
        });
    }

    private void showDownloadOverlay(String title) {
        dlCancel = new AtomicBoolean(false);
        dlTitle.setText(title);
        dlBar.setIndeterminate(true);
        dlBar.setProgress(0);
        dlMeta.setText("0.0 MB");
        downloadOverlay.setVisibility(View.VISIBLE);
    }

    private void showDownloadError(String msg) {
        if (closed.get()) return;
        downloadOverlay.setVisibility(View.GONE);
        if (browserHint != null) {
            browserHint.setText(tr("Download abgebrochen: ", "Download stopped: ") + msg);
            browserHint.setTextColor(Se64SkyrimTheme.STATUS_WARN);
        }
        if (discoverStatus != null) {
            discoverStatus.setText(tr("Download abgebrochen: ", "Download stopped: ") + msg);
            discoverStatus.setTextColor(Se64SkyrimTheme.STATUS_WARN);
        }
    }

    private void dismissSafely() {
        if (dlg != null && dlg.isShowing()) dlg.dismiss();
    }

    private void cleanup() {
        if (!closed.compareAndSet(false, true)) return;
        if (dlCancel != null) dlCancel.set(true);
        if (webView != null) {
            try {
                webView.stopLoading();
                webView.destroy();
            } catch (Throwable ignored) {}
            webView = null;
        }
        netExec.shutdownNow();
    }

    private Button makeBtn(String label, boolean primary) {
        Button b = primary
                ? Se64SkyrimTheme.makePrimaryButton(activity, d, label)
                : Se64SkyrimTheme.makeSecondaryButton(activity, d, label);
        b.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11f);
        b.setSingleLine(true);
        b.setPadding(dp(16), dp(4), dp(16), dp(4));
        b.setMinimumHeight(dp(34));
        b.setMinHeight(dp(34));
        return b;
    }

    private LinearLayout.LayoutParams wrapLp(int leftDp) {
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        if (leftDp > 0) lp.leftMargin = dp(leftDp);
        return lp;
    }
}

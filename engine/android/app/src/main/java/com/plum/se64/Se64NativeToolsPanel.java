package com.plum.se64;

import android.app.Activity;
import android.app.AlertDialog;
import android.graphics.Typeface;
import android.os.Handler;
import android.os.Looper;
import android.text.Editable;
import android.text.TextUtils;
import android.text.TextWatcher;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.widget.AdapterView;
import android.widget.ArrayAdapter;
import android.widget.Button;
import android.widget.CheckBox;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.ScrollView;
import android.widget.SeekBar;
import android.widget.Spinner;
import android.widget.TextView;

import java.io.File;
import java.io.FileOutputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Collections;
import java.util.IdentityHashMap;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;

/**
 * First-class natively embedded **BodySlide & Outfit Studio** and **FNIS Behavior Generator**
 * workspaces for the Mod Manager (no cramped modal popups, no Windows PC required).
 *
 * <p>BodySlide Studio adds interactive per-slider Low/High weight SeekBars, Zap checkboxes,
 * real BodySlide XML preset saving into {@code CalienteTools/BodySlide/SliderPresets/},
 * live search/group batch build, and inline build progress + NIF audit output.
 *
 * <p>FNIS embeds live skeleton/animation/AA/LE32 telemetry cards, detected pack browser,
 * Skyrim-styled patch toggles, and inline behavior generation progress + log console.
 */
final class Se64NativeToolsPanel {

    interface Host {
        Se64VortexCatalog.VortexState getState();
        boolean isBusy();
        void setBusy(boolean busy);
        void onStatus(String msg, int color);
        void onStateMutated();
        void onOpenNexusModId(int modId);
    }

    private final Activity activity;
    private final File runDir;
    private final float d;
    private final boolean de;
    private final Host host;
    private final Handler ui = new Handler(Looper.getMainLooper());

    /* Cached scans so switching tabs is instant; user can Rescan anytime */
    private Se64BodySlideBuilder.WorkspaceScan bsScan;
    private boolean bsScanning;
    private boolean[] bsSelected;
    private int bsPresetIdx;
    private int bsGroupIdx;
    private int bsStudioSetIdx;
    private String bsSearch = "";
    private boolean bsRecalcNormals = true;
    private final Map<String, Double> bsSmallOverrides = new LinkedHashMap<>();
    private final Map<String, Double> bsBigOverrides = new LinkedHashMap<>();
    private String bsLastLog = "";

    private Se64FnisGenerator.WorkspaceScan fnisScan;
    private boolean fnisScanning;
    private boolean fnisSkelArmFix = true;
    private boolean fnisAltAnims = true;
    private boolean fnisMotionData = true;
    private boolean fnisOptionsInitialized;
    private String fnisLastLog = "";

    Se64NativeToolsPanel(Activity activity, File runDir, float density, boolean german, Host host) {
        this.activity = activity;
        this.runDir = runDir;
        this.d = density;
        this.de = german;
        this.host = host;
    }

    private String tr(String deText, String enText) {
        return de ? deText : enText;
    }

    private int dp(int v) {
        return Math.round(v * d);
    }

    void invalidateScans() {
        bsScan = null;
        fnisScan = null;
    }

    /* ===================================================================== *
     * 1. NATIVE BODYSLIDE & OUTFIT STUDIO TAB                               *
     * ===================================================================== */

    void renderBodySlideTab(final LinearLayout container) {
        container.removeAllViews();

        if (bsScan == null) {
            if (!bsScanning) {
                triggerBodySlideScan(container);
            }
            addLoadingCard(container,
                    tr("BodySlide & Outfit Studio", "BodySlide & Outfit Studio"),
                    tr("Scanne CalienteTools/BodySlide (Presets, SliderSets, OSD-Morphs)...",
                       "Scanning CalienteTools/BodySlide (presets, slider sets, OSD morphs)..."));
            return;
        }

        if (bsScan.sliderSets.isEmpty()) {
            LinearLayout card = makePanel(Se64SkyrimTheme.BORDER_GOLD);
            TextView hTitle = new TextView(activity);
            hTitle.setText("BODYSLIDE & OUTFIT STUDIO");
            hTitle.setTextColor(Se64SkyrimTheme.TEXT_GOLD);
            hTitle.setTypeface(Typeface.SERIF, Typeface.BOLD);
            hTitle.setTextSize(TypedValue.COMPLEX_UNIT_SP, 14f);
            hTitle.setLetterSpacing(0.08f);
            card.addView(hTitle);

            TextView sub = new TextView(activity);
            sub.setText(tr(
                    "Integriertes Morph- & Batch-Build-Studio (100 % nativ auf Android, kein PC erforderlich).\n"
                            + "Unterst\u00FCtzt Low/High-Weight-Regler, Zap-Checkboxen, eigene XML-Presets und Batch-Mesh-Generierung.\n\n"
                            + "Noch keine CalienteTools/BodySlide-Dateien (.osp / SliderSets) in deinen aktiven Mods gefunden.\n"
                            + "Installiere CBBE, 3BA oder Outfit-Packs direkt \u00FCber Nexus Mods und tippe auf \u201E\u21BB Neu scannen\u201C:",
                    "Integrated Morph & Batch-Build Studio (100% native on Android, no PC required).\n"
                            + "Supports Low/High weight sliders, Zap checkboxes, custom XML presets, and batch mesh generation.\n\n"
                            + "No CalienteTools/BodySlide files (.osp / SliderSets) found in your enabled mods yet.\n"
                            + "Install CBBE, 3BA, or outfit packs directly via Nexus Mods and tap '\u21BB Rescan':"));
            sub.setTextColor(Se64SkyrimTheme.TEXT_BRIGHT);
            sub.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11.4f);
            sub.setPadding(0, dp(6), 0, dp(10));
            card.addView(sub);

            LinearLayout row = new LinearLayout(activity);
            row.setOrientation(LinearLayout.HORIZONTAL);
            Button bCbbe = makeBtn(tr("\u2605 CBBE (#198)", "\u2605 CBBE (#198)"), true);
            bCbbe.setOnClickListener(v -> host.onOpenNexusModId(198));
            Button b3ba = makeBtn(tr("\u2605 CBBE 3BA (#30174)", "\u2605 CBBE 3BA (#30174)"), false);
            b3ba.setOnClickListener(v -> host.onOpenNexusModId(30174));
            Button bStudio = makeBtn(tr("\u2605 BodySlide (#201)", "\u2605 BodySlide (#201)"), false);
            bStudio.setOnClickListener(v -> host.onOpenNexusModId(201));
            Button bScan = makeBtn(tr("\u21BB Neu scannen", "\u21BB Rescan"), false);
            bScan.setOnClickListener(v -> { bsScan = null; renderBodySlideTab(container); });
            row.addView(bCbbe);
            row.addView(b3ba, wrapLp(8));
            row.addView(bStudio, wrapLp(8));
            row.addView(bScan, wrapLp(8));
            card.addView(row);
            container.addView(card);
            return;
        }
        if (bsScan.presets.isEmpty()) {
            Se64BodySlideBuilder.SliderPreset zeroed = new Se64BodySlideBuilder.SliderPreset();
            zeroed.name = "Zeroed Sliders";
            bsScan.presets.add(zeroed);
        }

        final Se64BodySlideBuilder.WorkspaceScan scan = bsScan;
        final int totalSets = scan.sliderSets.size();
        if (bsSelected == null || bsSelected.length != totalSets) {
            bsSelected = new boolean[totalSets];
            List<Se64BodySlideBuilder.SliderSetDef> defs = Se64BodySlideBuilder.pickDefaultNonDuplicateSets(scan.sliderSets);
            Set<Se64BodySlideBuilder.SliderSetDef> defRef = Collections.newSetFromMap(new IdentityHashMap<>());
            defRef.addAll(defs);
            for (int i = 0; i < totalSets; i++) bsSelected[i] = defRef.contains(scan.sliderSets.get(i));
            bsPresetIdx = 0;
            for (int i = 0; i < scan.presets.size(); i++) {
                if ("CBBE Curvy".equalsIgnoreCase(scan.presets.get(i).name)) { bsPresetIdx = i; break; }
            }
            bsStudioSetIdx = 0;
            for (int i = 0; i < totalSets; i++) {
                if (scan.sliderSets.get(i).name.toLowerCase(Locale.ROOT).contains("cbbe body")) {
                    bsStudioSetIdx = i;
                    break;
                }
            }
            loadPresetIntoOverrides(scan.presets.get(bsPresetIdx));
        }

        /* Header summary + Rescan + Save Custom Preset + Big Build CTA */
        LinearLayout topCard = makePanel(Se64SkyrimTheme.BORDER_GOLD);
        LinearLayout hdrRow = new LinearLayout(activity);
        hdrRow.setOrientation(LinearLayout.HORIZONTAL);
        hdrRow.setGravity(Gravity.CENTER_VERTICAL);

        LinearLayout hdrCol = new LinearLayout(activity);
        hdrCol.setOrientation(LinearLayout.VERTICAL);
        TextView hTitle = new TextView(activity);
        hTitle.setText("BODYSLIDE & OUTFIT STUDIO");
        hTitle.setTextColor(Se64SkyrimTheme.TEXT_GOLD);
        hTitle.setTypeface(Typeface.SERIF, Typeface.BOLD);
        hTitle.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13.5f);
        hTitle.setLetterSpacing(0.08f);
        hdrCol.addView(hTitle);

        TextView hSub = new TextView(activity);
        hSub.setText(String.format(Locale.US,
                tr("%d Presets \u00B7 %d Gruppen \u00B7 %d Outfits/K\u00F6rper \u00B7 100 %% Nativ auf Android",
                   "%d Presets \u00B7 %d Groups \u00B7 %d Outfits/Bodies \u00B7 100%% Native on Android"),
                scan.presets.size(), scan.groupNames.size(), totalSets));
        hSub.setTextColor(Se64SkyrimTheme.TEXT_MUTED);
        hSub.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10.8f);
        hdrCol.addView(hSub);
        hdrRow.addView(hdrCol, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));

        Button rescanBtn = makeBtn(tr("\u21BB Scan", "\u21BB Scan"), false);
        rescanBtn.setOnClickListener(v -> { bsScan = null; renderBodySlideTab(container); });
        Button savePresetBtn = makeBtn(tr("Preset speichern", "Save Preset"), false);
        savePresetBtn.setOnClickListener(v -> promptSaveCustomPreset(container));
        Button buildBtn = makeBtn(tr("\u25B6 Batch Build", "\u25B6 Batch Build"), true);

        hdrRow.addView(rescanBtn, wrapLp(6));
        hdrRow.addView(savePresetBtn, wrapLp(6));
        hdrRow.addView(buildBtn, wrapLp(6));
        topCard.addView(hdrRow);

        final ProgressBar buildBar = new ProgressBar(activity, null, android.R.attr.progressBarStyleHorizontal);
        Se64SkyrimTheme.styleProgressBar(buildBar, d);
        buildBar.setMax(1000);
        buildBar.setVisibility(View.GONE);
        LinearLayout.LayoutParams bbLp = new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, dp(6));
        bbLp.topMargin = dp(8);
        topCard.addView(buildBar, bbLp);

        final TextView buildLogTv = new TextView(activity);
        buildLogTv.setTextColor(Se64SkyrimTheme.STATUS_OK);
        buildLogTv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10.8f);
        buildLogTv.setVisibility(bsLastLog.isEmpty() ? View.GONE : View.VISIBLE);
        buildLogTv.setText(bsLastLog);
        LinearLayout.LayoutParams blLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        blLp.topMargin = dp(4);
        topCard.addView(buildLogTv, blLp);
        container.addView(topCard);

        /* Two-Column Studio Workspace: Left = Interactive Sliders & Preset | Right = Outfit Batch Queue */
        LinearLayout split = new LinearLayout(activity);
        split.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams spLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        spLp.topMargin = dp(8);

        /* --- LEFT COLUMN: Interactive Slider Studio --- */
        LinearLayout leftCard = makePanel(Se64SkyrimTheme.BORDER_IRON);
        TextView lHead = new TextView(activity);
        lHead.setText(tr("PRESET & SLIDER-STUDIO", "PRESET & SLIDER STUDIO"));
        lHead.setTextColor(Se64SkyrimTheme.TEXT_GOLD);
        lHead.setTypeface(Typeface.SERIF, Typeface.BOLD);
        lHead.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11.5f);
        leftCard.addView(lHead);

        Spinner presetSp = makeSpinner();
        List<String> pNames = new ArrayList<>();
        for (Se64BodySlideBuilder.SliderPreset sp : scan.presets) pNames.add(sp.name);
        setSpinnerItems(presetSp, pNames);
        if (bsPresetIdx >= 0 && bsPresetIdx < pNames.size()) presetSp.setSelection(bsPresetIdx);
        LinearLayout.LayoutParams pSpLp = new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, dp(36));
        pSpLp.topMargin = dp(6);
        leftCard.addView(presetSp, pSpLp);

        Spinner studioSetSp = makeSpinner();
        List<String> setNames = new ArrayList<>();
        for (Se64BodySlideBuilder.SliderSetDef ss : scan.sliderSets) setNames.add(ss.name);
        setSpinnerItems(studioSetSp, setNames);
        if (bsStudioSetIdx >= 0 && bsStudioSetIdx < setNames.size()) studioSetSp.setSelection(bsStudioSetIdx);
        LinearLayout.LayoutParams sSpLp = new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, dp(36));
        sSpLp.topMargin = dp(6);
        leftCard.addView(studioSetSp, sSpLp);

        final LinearLayout slidersBox = new LinearLayout(activity);
        slidersBox.setOrientation(LinearLayout.VERTICAL);

        final Runnable rebuildSliders = () -> {
            slidersBox.removeAllViews();
            if (bsStudioSetIdx < 0 || bsStudioSetIdx >= scan.sliderSets.size()) return;
            Se64BodySlideBuilder.SliderSetDef activeSet = scan.sliderSets.get(bsStudioSetIdx);
            TextView info = new TextView(activity);
            info.setText(String.format(Locale.US,
                    tr("%d Shapes \u00B7 %d Slider \u00B7 Ziel: %s", "%d Shapes \u00B7 %d Sliders \u00B7 Output: %s"),
                    activeSet.shapesByTarget.size(), activeSet.sliders.size(), activeSet.outputFile));
            info.setTextColor(Se64SkyrimTheme.TEXT_MUTED);
            info.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10.2f);
            info.setPadding(0, dp(4), 0, dp(6));
            slidersBox.addView(info);

            int rendered = 0;
            for (final Se64BodySlideBuilder.SliderDef sd : activeSet.sliders) {
                if (sd.hidden) continue;
                rendered++;
                if (sd.zap) {
                    CheckBox zcb = new CheckBox(activity);
                    Se64SkyrimTheme.styleCheckBox(zcb, d);
                    zcb.setText("[Zap] " + sd.name);
                    zcb.setTextColor(Se64SkyrimTheme.TEXT_BRIGHT);
                    zcb.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11f);
                    double cur = bsBigOverrides.containsKey(sd.name) ? bsBigOverrides.get(sd.name) : sd.bigDefault;
                    zcb.setChecked(cur >= 0.5);
                    zcb.setOnCheckedChangeListener((b, chk) -> {
                        double v = chk ? 1.0 : 0.0;
                        bsSmallOverrides.put(sd.name, v);
                        bsBigOverrides.put(sd.name, v);
                    });
                    slidersBox.addView(zcb);
                } else {
                    LinearLayout sRow = new LinearLayout(activity);
                    sRow.setOrientation(LinearLayout.VERTICAL);
                    sRow.setPadding(0, dp(3), 0, dp(3));

                    double curVal = bsBigOverrides.containsKey(sd.name) ? bsBigOverrides.get(sd.name) : sd.bigDefault;
                    final int initPct = Math.max(0, Math.min(200, (int) Math.round(curVal * 100.0)));

                    LinearLayout lblRow = new LinearLayout(activity);
                    lblRow.setOrientation(LinearLayout.HORIZONTAL);
                    TextView nameTv = new TextView(activity);
                    nameTv.setText(sd.name);
                    nameTv.setTextColor(Se64SkyrimTheme.TEXT_BRIGHT);
                    nameTv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10.8f);
                    lblRow.addView(nameTv, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));

                    final TextView valTv = new TextView(activity);
                    valTv.setText(initPct + "%");
                    valTv.setTextColor(Se64SkyrimTheme.TEXT_GOLD);
                    valTv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10.8f);
                    lblRow.addView(valTv);
                    sRow.addView(lblRow);

                    SeekBar sb = new SeekBar(activity);
                    Se64SkyrimTheme.styleSeekBar(sb, d);
                    sb.setMax(200);
                    sb.setProgress(initPct);
                    sb.setOnSeekBarChangeListener(new SeekBar.OnSeekBarChangeListener() {
                        @Override public void onProgressChanged(SeekBar seekBar, int progress, boolean fromUser) {
                            valTv.setText(progress + "%");
                            if (fromUser) {
                                double frac = progress / 100.0;
                                bsBigOverrides.put(sd.name, frac);
                                bsSmallOverrides.put(sd.name, frac * 0.85);
                            }
                        }
                        @Override public void onStartTrackingTouch(SeekBar seekBar) {}
                        @Override public void onStopTrackingTouch(SeekBar seekBar) {}
                    });
                    sRow.addView(sb);
                    slidersBox.addView(sRow);
                }
                if (rendered >= 36) {
                    TextView more = new TextView(activity);
                    more.setText(tr("... und ", "... and ") + (activeSet.sliders.size() - rendered)
                            + tr(" weitere Slider (alle im Preset aktiv).", " more sliders (all applied from preset)."));
                    more.setTextColor(Se64SkyrimTheme.TEXT_MUTED);
                    more.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10f);
                    slidersBox.addView(more);
                    break;
                }
            }
        };

        presetSp.setOnItemSelectedListener(new AdapterView.OnItemSelectedListener() {
            @Override public void onItemSelected(AdapterView<?> p, View v, int pos, long id) {
                if (pos == bsPresetIdx) return;
                bsPresetIdx = pos;
                loadPresetIntoOverrides(scan.presets.get(pos));
                rebuildSliders.run();
            }
            @Override public void onNothingSelected(AdapterView<?> p) {}
        });
        studioSetSp.setOnItemSelectedListener(new AdapterView.OnItemSelectedListener() {
            @Override public void onItemSelected(AdapterView<?> p, View v, int pos, long id) {
                if (pos == bsStudioSetIdx) return;
                bsStudioSetIdx = pos;
                rebuildSliders.run();
            }
            @Override public void onNothingSelected(AdapterView<?> p) {}
        });

        ScrollView slidersScroll = new ScrollView(activity);
        slidersScroll.setBackground(Se64SkyrimTheme.insetBg(d, Se64SkyrimTheme.BORDER_IRON));
        slidersScroll.setPadding(dp(8), dp(4), dp(8), dp(4));
        slidersScroll.addView(slidersBox);
        LinearLayout.LayoutParams slLp = new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, dp(310));
        slLp.topMargin = dp(6);
        leftCard.addView(slidersScroll, slLp);
        rebuildSliders.run();

        /* --- RIGHT COLUMN: Batch Build Queue & Group Filter --- */
        LinearLayout rightCard = makePanel(Se64SkyrimTheme.BORDER_IRON);
        TextView rHead = new TextView(activity);
        rHead.setText(tr("OUTFIT- & K\u00D6RPER-BATCH-AUSWAHL", "OUTFIT & BODY BATCH QUEUE"));
        rHead.setTextColor(Se64SkyrimTheme.TEXT_GOLD);
        rHead.setTypeface(Typeface.SERIF, Typeface.BOLD);
        rHead.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11.5f);
        rightCard.addView(rHead);

        Spinner grpSp = makeSpinner();
        final List<String> grpItems = new ArrayList<>();
        grpItems.add(tr("Alle Gruppen", "All Groups"));
        grpItems.addAll(scan.groupNames);
        setSpinnerItems(grpSp, grpItems);
        if (bsGroupIdx >= 0 && bsGroupIdx < grpItems.size()) grpSp.setSelection(bsGroupIdx);
        LinearLayout.LayoutParams gLp = new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, dp(36));
        gLp.topMargin = dp(6);
        rightCard.addView(grpSp, gLp);

        EditText searchEd = new EditText(activity);
        searchEd.setHint(tr("Outfits filtern...", "Filter outfits..."));
        searchEd.setHintTextColor(0xFF707C90);
        searchEd.setTextColor(Se64SkyrimTheme.TEXT_BRIGHT);
        searchEd.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11.5f);
        searchEd.setSingleLine(true);
        searchEd.setText(bsSearch);
        searchEd.setBackground(Se64SkyrimTheme.insetBg(d, Se64SkyrimTheme.BORDER_IRON));
        searchEd.setPadding(dp(8), dp(4), dp(8), dp(4));
        LinearLayout.LayoutParams srLp = new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, dp(34));
        srLp.topMargin = dp(6);
        rightCard.addView(searchEd, srLp);

        final TextView countTv = new TextView(activity);
        countTv.setTextColor(Se64SkyrimTheme.STATUS_OK);
        countTv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10.8f);

        final List<Integer> visIndices = new ArrayList<>();
        final LinearLayout setsBox = new LinearLayout(activity);
        setsBox.setOrientation(LinearLayout.VERTICAL);

        final Runnable updateCount = () -> {
            int cnt = 0;
            for (boolean b : bsSelected) if (b) cnt++;
            countTv.setText(String.format(Locale.US, tr("%d / %d gew\u00E4hlt", "%d / %d selected"), cnt, totalSets));
        };

        final Runnable rebuildSets = () -> {
            setsBox.removeAllViews();
            visIndices.clear();
            String fGrp = (bsGroupIdx > 0 && bsGroupIdx < grpItems.size()) ? grpItems.get(bsGroupIdx) : null;
            String q = bsSearch.toLowerCase(Locale.ROOT);
            for (int i = 0; i < totalSets; i++) {
                final int idx = i;
                Se64BodySlideBuilder.SliderSetDef ss = scan.sliderSets.get(i);
                if (fGrp != null && !ss.groups.contains(fGrp)) continue;
                if (!q.isEmpty() && !ss.name.toLowerCase(Locale.ROOT).contains(q)
                        && !ss.outputFile.toLowerCase(Locale.ROOT).contains(q)) continue;
                visIndices.add(i);
                CheckBox cb = new CheckBox(activity);
                Se64SkyrimTheme.styleCheckBox(cb, d);
                cb.setText(ss.name + "  \u2192  " + ss.outputFile);
                cb.setTextColor(Se64SkyrimTheme.TEXT_BRIGHT);
                cb.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11f);
                cb.setChecked(bsSelected[idx]);
                cb.setOnCheckedChangeListener((b, chk) -> { bsSelected[idx] = chk; updateCount.run(); });
                setsBox.addView(cb);
            }
            updateCount.run();
        };

        grpSp.setOnItemSelectedListener(new AdapterView.OnItemSelectedListener() {
            @Override public void onItemSelected(AdapterView<?> p, View v, int pos, long id) {
                bsGroupIdx = pos;
                rebuildSets.run();
            }
            @Override public void onNothingSelected(AdapterView<?> p) {}
        });
        searchEd.addTextChangedListener(new TextWatcher() {
            @Override public void beforeTextChanged(CharSequence s, int a, int b, int c) {}
            @Override public void onTextChanged(CharSequence s, int a, int b, int c) {}
            @Override public void afterTextChanged(Editable s) {
                bsSearch = s == null ? "" : s.toString().trim();
                rebuildSets.run();
            }
        });

        LinearLayout qRow = new LinearLayout(activity);
        qRow.setOrientation(LinearLayout.HORIZONTAL);
        qRow.setGravity(Gravity.CENTER_VERTICAL);
        Button bAll = makeBtn(tr("Alle", "All"), false);
        bAll.setOnClickListener(v -> { for (int idx : visIndices) bsSelected[idx] = true; rebuildSets.run(); });
        Button bNone = makeBtn(tr("Keine", "None"), false);
        bNone.setOnClickListener(v -> { for (int idx : visIndices) bsSelected[idx] = false; rebuildSets.run(); });
        qRow.addView(bAll, wrapLp(0));
        qRow.addView(bNone, wrapLp(4));
        LinearLayout.LayoutParams cLp = new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
        cLp.leftMargin = dp(8);
        qRow.addView(countTv, cLp);
        LinearLayout.LayoutParams qrLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        qrLp.topMargin = dp(6);
        rightCard.addView(qRow, qrLp);

        Se64SkyrimTheme.ToggleRow normTog = new Se64SkyrimTheme.ToggleRow(activity, d,
                tr("Normalen & Tangenten neu berechnen", "Recalculate Normals & Tangents"), null);
        normTog.setChecked(bsRecalcNormals);
        normTog.setOnToggleListener(c -> bsRecalcNormals = c);
        rightCard.addView(normTog);

        ScrollView setsScroll = new ScrollView(activity);
        setsScroll.setBackground(Se64SkyrimTheme.insetBg(d, Se64SkyrimTheme.BORDER_IRON));
        setsScroll.setPadding(dp(6), dp(4), dp(6), dp(4));
        setsScroll.addView(setsBox);
        LinearLayout.LayoutParams ssLp = new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, dp(228));
        ssLp.topMargin = dp(4);
        rightCard.addView(setsScroll, ssLp);
        rebuildSets.run();

        split.addView(leftCard, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1.0f));
        LinearLayout.LayoutParams rCardLp = new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1.05f);
        rCardLp.leftMargin = dp(8);
        split.addView(rightCard, rCardLp);
        container.addView(split, spLp);

        buildBtn.setOnClickListener(v -> runBodySlideBatchBuild(scan, buildBar, buildLogTv));
    }

    private void loadPresetIntoOverrides(Se64BodySlideBuilder.SliderPreset preset) {
        bsSmallOverrides.clear();
        bsBigOverrides.clear();
        if (preset == null) return;
        bsSmallOverrides.putAll(preset.smallValues);
        bsBigOverrides.putAll(preset.bigValues);
    }

    private Se64BodySlideBuilder.SliderPreset buildEffectivePreset(Se64BodySlideBuilder.SliderPreset base) {
        Se64BodySlideBuilder.SliderPreset p = new Se64BodySlideBuilder.SliderPreset();
        p.name = base != null ? base.name : "Custom";
        p.set = base != null ? base.set : "";
        if (base != null) p.groups.addAll(base.groups);
        p.smallValues.putAll(bsSmallOverrides);
        p.bigValues.putAll(bsBigOverrides);
        return p;
    }

    private void promptSaveCustomPreset(final LinearLayout container) {
        if (bsScan == null || bsScan.presets.isEmpty()) return;
        final EditText ed = new EditText(activity);
        ed.setHint(tr("z. B. Mein_Odin_Preset", "e.g. My_Custom_Preset"));
        ed.setSingleLine(true);
        new AlertDialog.Builder(activity)
                .setTitle(tr("BodySlide-Preset (.xml) speichern", "Save BodySlide Preset (.xml)"))
                .setView(ed)
                .setPositiveButton(tr("Speichern", "Save"), (dlg, w) -> {
                    String name = ed.getText().toString().trim();
                    if (name.isEmpty()) return;
                    try {
                        File dir = new File(runDir, "Mods/CalienteTools/BodySlide/SliderPresets");
                        dir.mkdirs();
                        String safe = name.replaceAll("[^a-zA-Z0-9._-]", "_");
                        File out = new File(dir, safe + ".xml");
                        StringBuilder xml = new StringBuilder();
                        xml.append("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<SliderPresets>\n");
                        xml.append("  <Preset name=\"").append(xmlEsc(name)).append("\" set=\"CBBE Body\">\n");
                        xml.append("    <Group name=\"CBBE\"/>\n");
                        for (Map.Entry<String, Double> e : bsBigOverrides.entrySet()) {
                            int bigPct = (int) Math.round(e.getValue() * 100.0);
                            double sm = bsSmallOverrides.containsKey(e.getKey()) ? bsSmallOverrides.get(e.getKey()) : e.getValue();
                            int smPct = (int) Math.round(sm * 100.0);
                            xml.append("    <SetSlider name=\"").append(xmlEsc(e.getKey()))
                               .append("\" size=\"big\" value=\"").append(bigPct).append("\"/>\n");
                            xml.append("    <SetSlider name=\"").append(xmlEsc(e.getKey()))
                               .append("\" size=\"small\" value=\"").append(smPct).append("\"/>\n");
                        }
                        xml.append("  </Preset>\n</SliderPresets>\n");
                        try (FileOutputStream fos = new FileOutputStream(out)) {
                            fos.write(xml.toString().getBytes(StandardCharsets.UTF_8));
                        }
                        host.onStatus(tr("Preset gespeichert: ", "Preset saved: ") + out.getName(), Se64SkyrimTheme.STATUS_OK);
                        bsScan = null;
                        renderBodySlideTab(container);
                    } catch (Exception e) {
                        host.onStatus(tr("Preset-Fehler: ", "Preset error: ") + e.getMessage(), Se64SkyrimTheme.STATUS_ERR);
                    }
                })
                .setNegativeButton(tr("Abbrechen", "Cancel"), null)
                .show();
    }

    private void runBodySlideBatchBuild(final Se64BodySlideBuilder.WorkspaceScan scan,
                                        final ProgressBar bar, final TextView logTv) {
        if (host.isBusy()) return;
        final List<Se64BodySlideBuilder.SliderSetDef> chosen = new ArrayList<>();
        for (int i = 0; i < scan.sliderSets.size(); i++) {
            if (bsSelected != null && i < bsSelected.length && bsSelected[i]) {
                chosen.add(scan.sliderSets.get(i));
            }
        }
        if (chosen.isEmpty()) {
            host.onStatus(tr("Keine Outfits/Sets gew\u00E4hlt.", "No outfits/sets selected."), Se64SkyrimTheme.STATUS_WARN);
            return;
        }
        final Se64BodySlideBuilder.SliderPreset basePreset =
                (bsPresetIdx >= 0 && bsPresetIdx < scan.presets.size()) ? scan.presets.get(bsPresetIdx) : scan.presets.get(0);
        final Se64BodySlideBuilder.BuildOptions opts = new Se64BodySlideBuilder.BuildOptions();
        opts.preset = buildEffectivePreset(basePreset);
        opts.selectedSets.addAll(chosen);
        opts.recalcNormals = bsRecalcNormals;

        host.setBusy(true);
        bar.setVisibility(View.VISIBLE);
        bar.setProgress(0);
        logTv.setVisibility(View.VISIBLE);
        logTv.setTextColor(Se64SkyrimTheme.TEXT_GOLD);
        logTv.setText(tr("Baue Outfits & K\u00F6rper-NIFs...", "Building outfit & body NIFs..."));

        opts.progressCb = (done, tot, label) -> ui.post(() -> {
            bar.setProgress(tot > 0 ? Math.min(1000, ((done + 1) * 1000) / tot) : 0);
            logTv.setText(String.format(Locale.US, "BodySlide %d/%d: %s", done + 1, tot, label));
        });

        new Thread(() -> {
            try {
                final Se64BodySlideBuilder.BuildResult bres =
                        Se64BodySlideBuilder.buildIntoManagedMod(runDir, host.getState(), scan, opts);
                ui.post(() -> {
                    host.setBusy(false);
                    bar.setVisibility(View.GONE);
                    if (!bres.error.isEmpty()) {
                        bsLastLog = tr("Fehler: ", "Error: ") + bres.error;
                        logTv.setTextColor(Se64SkyrimTheme.STATUS_ERR);
                        logTv.setText(bsLastLog);
                        host.onStatus(bsLastLog, Se64SkyrimTheme.STATUS_ERR);
                        return;
                    }
                    bsLastLog = String.format(Locale.US,
                            tr("\u2713 Fertig (%s): %d Sets \u2192 %d NIFs (%d Shapes gemorpht, %d Zaps) direkt deployed!",
                               "\u2713 Done (%s): %d sets \u2192 %d NIFs (%d shapes morphed, %d zaps) auto-deployed!"),
                            opts.preset.name, bres.setsBuilt, bres.nifFilesWritten, bres.shapesMorphed, bres.shapesZapped);
                    logTv.setTextColor(Se64SkyrimTheme.STATUS_OK);
                    logTv.setText(bsLastLog);
                    host.onStatus(bsLastLog, Se64SkyrimTheme.STATUS_OK);
                    host.onStateMutated();
                });
            } catch (Exception e) {
                ui.post(() -> {
                    host.setBusy(false);
                    bar.setVisibility(View.GONE);
                    bsLastLog = tr("BodySlide Fehler: ", "BodySlide error: ") + e.getMessage();
                    logTv.setTextColor(Se64SkyrimTheme.STATUS_ERR);
                    logTv.setText(bsLastLog);
                    host.onStatus(bsLastLog, Se64SkyrimTheme.STATUS_ERR);
                });
            }
        }, "se64-bs-native-build").start();
    }

    private void triggerBodySlideScan(final LinearLayout container) {
        bsScanning = true;
        new Thread(() -> {
            final Se64BodySlideBuilder.WorkspaceScan s = Se64BodySlideBuilder.scanWorkspace(runDir);
            ui.post(() -> {
                bsScanning = false;
                bsScan = s;
                if (!activity.isFinishing() && !activity.isDestroyed()) {
                    renderBodySlideTab(container);
                }
            });
        }, "se64-bs-tab-scan").start();
    }

    /* ===================================================================== *
     * 2. NATIVE FNIS BEHAVIOR GENERATOR TAB                                 *
     * ===================================================================== */

    void renderFnisTab(final LinearLayout container) {
        container.removeAllViews();

        if (fnisScan == null) {
            if (!fnisScanning) triggerFnisScan(container);
            addLoadingCard(container,
                    tr("FNIS Behavior Generator", "FNIS Behavior Generator"),
                    tr("Scanne Skelette, FNIS_*_List.txt & Alternate Animations...",
                       "Scanning skeletons, FNIS_*_List.txt & Alternate Animations..."));
            return;
        }

        final Se64FnisGenerator.WorkspaceScan scan = fnisScan;
        if (!fnisOptionsInitialized) {
            fnisSkelArmFix = scan.detectedBoneCount > 99;
            fnisAltAnims = !scan.aaMods.isEmpty();
            fnisMotionData = true;
            fnisOptionsInitialized = true;
        }

        /* Header + Telemetry Strip + Generate CTA */
        LinearLayout topCard = makePanel(Se64SkyrimTheme.BORDER_GOLD);
        LinearLayout hdr = new LinearLayout(activity);
        hdr.setOrientation(LinearLayout.HORIZONTAL);
        hdr.setGravity(Gravity.CENTER_VERTICAL);

        LinearLayout hdrCol = new LinearLayout(activity);
        hdrCol.setOrientation(LinearLayout.VERTICAL);
        TextView title = new TextView(activity);
        title.setText("FNIS BEHAVIOR GENERATOR");
        title.setTextColor(Se64SkyrimTheme.TEXT_GOLD);
        title.setTypeface(Typeface.SERIF, Typeface.BOLD);
        title.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13.5f);
        title.setLetterSpacing(0.08f);
        hdrCol.addView(title);

        TextView sub = new TextView(activity);
        sub.setText(String.format(Locale.US,
                tr("%d Mods \u00B7 %d Custom-Animationen \u00B7 %d AA-Sets \u00B7 Skelett: %d Bones",
                   "%d Mods \u00B7 %d Custom Animations \u00B7 %d AA Sets \u00B7 Skeleton: %d Bones"),
                scan.fnisMods.size(), scan.totalCustomAnimations, scan.totalAaAnimations, scan.detectedBoneCount));
        sub.setTextColor(Se64SkyrimTheme.TEXT_MUTED);
        sub.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10.8f);
        hdrCol.addView(sub);
        hdr.addView(hdrCol, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));

        Button rescanBtn = makeBtn(tr("\u21BB Scan", "\u21BB Scan"), false);
        rescanBtn.setOnClickListener(v -> { fnisScan = null; renderFnisTab(container); });
        Button genBtn = makeBtn(tr("\u25B6 Behaviors generieren", "\u25B6 Generate Behaviors"), true);
        hdr.addView(rescanBtn, wrapLp(6));
        hdr.addView(genBtn, wrapLp(6));
        topCard.addView(hdr);

        final ProgressBar fnisBar = new ProgressBar(activity, null, android.R.attr.progressBarStyleHorizontal);
        Se64SkyrimTheme.styleProgressBar(fnisBar, d);
        fnisBar.setMax(1000);
        fnisBar.setVisibility(View.GONE);
        LinearLayout.LayoutParams fbLp = new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, dp(6));
        fbLp.topMargin = dp(8);
        topCard.addView(fnisBar, fbLp);

        final TextView fnisLogTv = new TextView(activity);
        fnisLogTv.setTextColor(Se64SkyrimTheme.STATUS_OK);
        fnisLogTv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10.8f);
        fnisLogTv.setVisibility(fnisLastLog.isEmpty() ? View.GONE : View.VISIBLE);
        fnisLogTv.setText(fnisLastLog);
        LinearLayout.LayoutParams flLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        flLp.topMargin = dp(4);
        topCard.addView(fnisLogTv, flLp);
        container.addView(topCard);

        /* Two-Column FNIS Workstation: Left = Detected Animation Packs | Right = Native Patches */
        LinearLayout split = new LinearLayout(activity);
        split.setOrientation(LinearLayout.HORIZONTAL);
        LinearLayout.LayoutParams spLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        spLp.topMargin = dp(8);

        LinearLayout leftCard = makePanel(Se64SkyrimTheme.BORDER_IRON);
        TextView lHead = new TextView(activity);
        lHead.setText(tr("ERKANNTE ANIMATIONS-PAKETE", "DETECTED ANIMATION PACKS"));
        lHead.setTextColor(Se64SkyrimTheme.TEXT_GOLD);
        lHead.setTypeface(Typeface.SERIF, Typeface.BOLD);
        lHead.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11.5f);
        leftCard.addView(lHead);

        LinearLayout packList = new LinearLayout(activity);
        packList.setOrientation(LinearLayout.VERTICAL);
        if (scan.fnisMods.isEmpty()) {
            LinearLayout emptyBox = new LinearLayout(activity);
            emptyBox.setOrientation(LinearLayout.VERTICAL);
            emptyBox.setBackground(Se64SkyrimTheme.insetBg(d, Se64SkyrimTheme.BORDER_IRON));
            emptyBox.setPadding(dp(10), dp(10), dp(10), dp(10));
            TextView et = new TextView(activity);
            et.setText(tr(
                    "Noch keine FNIS_*_List.txt Animations-Packs installiert.\n"
                            + "Du kannst SKELETON Arm Fix bereits jetzt f\u00FCr dein Skelett ausf\u00FChren oder XP32/FNIS direkt \u00FCber Nexus Mods laden:",
                    "No FNIS_*_List.txt animation packs installed yet.\n"
                            + "You can already run SKELETON Arm Fix for your skeleton or install XP32/FNIS directly via Nexus Mods:"));
            et.setTextColor(Se64SkyrimTheme.TEXT_MUTED);
            et.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10.8f);
            emptyBox.addView(et);

            LinearLayout qBtns = new LinearLayout(activity);
            qBtns.setOrientation(LinearLayout.HORIZONTAL);
            Button xpBtn = makeBtn("\u2605 XP32 / XPMSE (#1988)", true);
            xpBtn.setOnClickListener(v -> host.onOpenNexusModId(1988));
            Button fnBtn = makeBtn("\u2605 FNIS SE (#3038)", false);
            fnBtn.setOnClickListener(v -> host.onOpenNexusModId(3038));
            qBtns.addView(xpBtn);
            qBtns.addView(fnBtn, wrapLp(6));
            LinearLayout.LayoutParams qLp = new LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT);
            qLp.topMargin = dp(8);
            emptyBox.addView(qBtns, qLp);
            packList.addView(emptyBox);
        }
        for (Se64FnisGenerator.FnisModDef fm : scan.fnisMods) {
            LinearLayout r = new LinearLayout(activity);
            r.setOrientation(LinearLayout.VERTICAL);
            r.setBackground(Se64SkyrimTheme.insetBg(d, fm.le32ClipCount > 0 ? Se64SkyrimTheme.STATUS_WARN : Se64SkyrimTheme.BORDER_IRON));
            r.setPadding(dp(8), dp(6), dp(8), dp(6));

            TextView nm = new TextView(activity);
            nm.setText(fm.modName + (fm.version.isEmpty() ? "" : "  v" + fm.version));
            nm.setTextColor(Se64SkyrimTheme.TEXT_BRIGHT);
            nm.setTypeface(Typeface.DEFAULT_BOLD);
            nm.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11.5f);
            r.addView(nm);

            StringBuilder det = new StringBuilder();
            det.append(fm.entries.size()).append(" Animationen");
            if (fm.aaMod != null && !fm.aaMod.groupCounts.isEmpty()) {
                det.append("  \u00B7  ").append(fm.aaMod.groupCounts.size()).append(" AA-Gruppen");
            }
            if (fm.le32ClipCount > 0) {
                det.append("  \u00B7  \u26A0 ").append(fm.le32ClipCount).append(" LE-32 HKX");
            }
            TextView dt = new TextView(activity);
            dt.setText(det.toString());
            dt.setTextColor(fm.le32ClipCount > 0 ? Se64SkyrimTheme.STATUS_WARN : Se64SkyrimTheme.TEXT_MUTED);
            dt.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10.3f);
            r.addView(dt);

            LinearLayout.LayoutParams rlp = new LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
            rlp.topMargin = dp(4);
            packList.addView(r, rlp);
        }
        ScrollView packScroll = new ScrollView(activity);
        packScroll.addView(packList);
        LinearLayout.LayoutParams psLp = new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, dp(260));
        psLp.topMargin = dp(6);
        leftCard.addView(packScroll, psLp);

        LinearLayout rightCard = makePanel(Se64SkyrimTheme.BORDER_IRON);
        TextView rHead = new TextView(activity);
        rHead.setText(tr("PATCHES & HAVOK-OPTIONEN", "PATCHES & HAVOK OPTIONS"));
        rHead.setTextColor(Se64SkyrimTheme.TEXT_GOLD);
        rHead.setTypeface(Typeface.SERIF, Typeface.BOLD);
        rHead.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11.5f);
        rightCard.addView(rHead);

        Se64SkyrimTheme.ToggleRow skelTog = new Se64SkyrimTheme.ToggleRow(activity, d,
                "SKELETON Arm Fix",
                tr("Erweitert XPMSE/TBBP-Knochen auf " + Math.max(99, scan.detectedBoneCount) + " Bones",
                   "Expands XPMSE/TBBP skeleton to " + Math.max(99, scan.detectedBoneCount) + " bones"));
        skelTog.setChecked(fnisSkelArmFix);
        skelTog.setOnToggleListener(c -> fnisSkelArmFix = c);
        rightCard.addView(skelTog);

        Se64SkyrimTheme.ToggleRow aaTog = new Se64SkyrimTheme.ToggleRow(activity, d,
                "Alternate Animations (AA)",
                tr("Generiert XPMSE-AA-Behaviors & patcht FNIS_aa2.pex",
                   "Generates XPMSE AA behaviors & patches FNIS_aa2.pex"));
        aaTog.setChecked(fnisAltAnims);
        aaTog.setOnToggleListener(c -> fnisAltAnims = c);
        rightCard.addView(aaTog);

        Se64SkyrimTheme.ToggleRow mdTog = new Se64SkyrimTheme.ToggleRow(activity, d,
                "Motion Data (-md)",
                tr("Schreibt Root-Motion in animationdatasinglefile.txt",
                   "Writes root motion into animationdatasinglefile.txt"));
        mdTog.setChecked(fnisMotionData);
        mdTog.setOnToggleListener(c -> fnisMotionData = c);
        rightCard.addView(mdTog);

        TextView baseNote = new TextView(activity);
        baseNote.setText(scan.hasFnisBase
                ? tr("\u2713 FNIS-Basis-Dateien erkannt", "\u2713 FNIS base files detected")
                : (scan.hasBsaFallback
                        ? tr("\u2713 Nutzt Skyrim - Animations.bsa als Havok-Basis", "\u2713 Using Skyrim - Animations.bsa as Havok base")
                        : tr("\u26A0 Animations-Basis fehlt (Spieldaten pr\u00FCfen)", "\u26A0 Animations base missing (check Game Data)")));
        baseNote.setTextColor(scan.hasFnisBase || scan.hasBsaFallback ? Se64SkyrimTheme.STATUS_OK : Se64SkyrimTheme.STATUS_WARN);
        baseNote.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10.6f);
        baseNote.setPadding(0, dp(10), 0, 0);
        rightCard.addView(baseNote);

        split.addView(leftCard, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1.05f));
        LinearLayout.LayoutParams rcLp = new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 0.95f);
        rcLp.leftMargin = dp(8);
        split.addView(rightCard, rcLp);
        container.addView(split, spLp);

        genBtn.setOnClickListener(v -> runFnisGeneration(scan, fnisBar, fnisLogTv));
    }

    private void runFnisGeneration(final Se64FnisGenerator.WorkspaceScan scan,
                                   final ProgressBar bar, final TextView logTv) {
        if (host.isBusy()) return;
        Se64FnisGenerator.GenerateOptions opts = new Se64FnisGenerator.GenerateOptions();
        opts.skeletonArmFix = fnisSkelArmFix;
        opts.enableAlternateAnims = fnisAltAnims;
        opts.includeMotionData = fnisMotionData;

        host.setBusy(true);
        bar.setVisibility(View.VISIBLE);
        bar.setProgress(0);
        logTv.setVisibility(View.VISIBLE);
        logTv.setTextColor(Se64SkyrimTheme.TEXT_GOLD);
        logTv.setText(tr("Generiere Havok-Behaviors...", "Generating Havok behaviors..."));

        opts.progressCb = (done, tot, label) -> ui.post(() -> {
            bar.setProgress(tot > 0 ? Math.min(1000, ((done + 1) * 1000) / tot) : 0);
            logTv.setText(String.format(Locale.US, "FNIS %d/%d: %s", done + 1, tot, label));
        });

        new Thread(() -> {
            try {
                final Se64FnisGenerator.GenerateResult gres =
                        Se64FnisGenerator.generateIntoManagedMod(runDir, host.getState(), scan, opts);
                ui.post(() -> {
                    host.setBusy(false);
                    bar.setVisibility(View.GONE);
                    if (!gres.error.isEmpty()) {
                        fnisLastLog = tr("FNIS Fehler: ", "FNIS error: ") + gres.error;
                        logTv.setTextColor(Se64SkyrimTheme.STATUS_ERR);
                        logTv.setText(fnisLastLog);
                        host.onStatus(fnisLastLog, Se64SkyrimTheme.STATUS_ERR);
                        return;
                    }
                    fnisLastLog = String.format(Locale.US,
                            tr("\u2713 FNIS OK: %d Animationen, %d Behaviors, %d AA-Sets, %d Bones, %d PEX gepatcht & deployed!",
                               "\u2713 FNIS OK: %d animations, %d behaviors, %d AA sets, %d bones, %d PEX patched & deployed!"),
                            gres.animationsRegistered, gres.behaviorsWritten, gres.aaSetsGenerated,
                            gres.skeletonBonesApplied, gres.pexScriptsPatched);
                    logTv.setTextColor(Se64SkyrimTheme.STATUS_OK);
                    logTv.setText(fnisLastLog);
                    host.onStatus(fnisLastLog, Se64SkyrimTheme.STATUS_OK);
                    host.onStateMutated();
                });
            } catch (Exception e) {
                ui.post(() -> {
                    host.setBusy(false);
                    bar.setVisibility(View.GONE);
                    fnisLastLog = tr("FNIS Fehler: ", "FNIS error: ") + e.getMessage();
                    logTv.setTextColor(Se64SkyrimTheme.STATUS_ERR);
                    logTv.setText(fnisLastLog);
                    host.onStatus(fnisLastLog, Se64SkyrimTheme.STATUS_ERR);
                });
            }
        }, "se64-fnis-native-gen").start();
    }

    private void triggerFnisScan(final LinearLayout container) {
        fnisScanning = true;
        new Thread(() -> {
            final Se64FnisGenerator.WorkspaceScan s = Se64FnisGenerator.scanWorkspace(runDir, host.getState());
            ui.post(() -> {
                fnisScanning = false;
                fnisScan = s;
                if (!activity.isFinishing() && !activity.isDestroyed()) {
                    renderFnisTab(container);
                }
            });
        }, "se64-fnis-tab-scan").start();
    }

    /* ==================== Shared UI Helpers ==================== */

    private void addLoadingCard(LinearLayout container, String title, String msg) {
        LinearLayout c = makePanel(Se64SkyrimTheme.BORDER_GOLD);
        TextView t = new TextView(activity);
        t.setText(title);
        t.setTextColor(Se64SkyrimTheme.TEXT_GOLD);
        t.setTypeface(Typeface.SERIF, Typeface.BOLD);
        t.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13f);
        c.addView(t);
        TextView m = new TextView(activity);
        m.setText(msg);
        m.setTextColor(Se64SkyrimTheme.TEXT_MUTED);
        m.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11.2f);
        c.addView(m);
        container.addView(c);
    }

    private void addMissingToolOnboarding(LinearLayout container, String title, String msg,
                                          String nexusLabel, int nexusId, Runnable onRescan) {
        LinearLayout c = makePanel(Se64SkyrimTheme.BORDER_GOLD);
        TextView t = new TextView(activity);
        t.setText(title);
        t.setTextColor(Se64SkyrimTheme.TEXT_GOLD);
        t.setTypeface(Typeface.SERIF, Typeface.BOLD);
        t.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13.5f);
        c.addView(t);

        TextView m = new TextView(activity);
        m.setText(msg);
        m.setTextColor(Se64SkyrimTheme.TEXT_MUTED);
        m.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11.2f);
        m.setLineSpacing(dp(2), 1f);
        LinearLayout.LayoutParams mLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        mLp.topMargin = dp(6);
        c.addView(m, mLp);

        LinearLayout row = new LinearLayout(activity);
        row.setOrientation(LinearLayout.HORIZONTAL);
        Button nxBtn = makeBtn(nexusLabel, true);
        nxBtn.setOnClickListener(v -> host.onOpenNexusModId(nexusId));
        Button rsBtn = makeBtn(tr("\u21BB Neu scannen", "\u21BB Rescan"), false);
        rsBtn.setOnClickListener(v -> onRescan.run());
        row.addView(nxBtn, wrapLp(0));
        row.addView(rsBtn, wrapLp(8));
        LinearLayout.LayoutParams rLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        rLp.topMargin = dp(10);
        c.addView(row, rLp);
        container.addView(c);
    }

    private LinearLayout makePanel(int borderCol) {
        LinearLayout l = new LinearLayout(activity);
        l.setOrientation(LinearLayout.VERTICAL);
        l.setBackground(Se64SkyrimTheme.panelBg(d, Se64SkyrimTheme.BG_INSET, borderCol, false));
        l.setPadding(dp(10), dp(8), dp(10), dp(8));
        return l;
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

    private Spinner makeSpinner() {
        Spinner sp = new Spinner(activity);
        sp.setBackground(Se64SkyrimTheme.insetBg(d, Se64SkyrimTheme.BORDER_IRON));
        sp.setPadding(dp(8), dp(2), dp(8), dp(2));
        return sp;
    }

    private void setSpinnerItems(Spinner sp, List<String> items) {
        ArrayAdapter<String> ad = new ArrayAdapter<String>(activity, android.R.layout.simple_spinner_item, items) {
            @Override public View getView(int pos, View cv, android.view.ViewGroup parent) {
                TextView tv = (TextView) super.getView(pos, cv, parent);
                tv.setTextColor(Se64SkyrimTheme.TEXT_BRIGHT);
                tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11.5f);
                tv.setSingleLine(true);
                tv.setEllipsize(TextUtils.TruncateAt.END);
                return tv;
            }
            @Override public View getDropDownView(int pos, View cv, android.view.ViewGroup parent) {
                TextView tv = (TextView) super.getDropDownView(pos, cv, parent);
                tv.setTextColor(Se64SkyrimTheme.TEXT_BRIGHT);
                tv.setBackgroundColor(Se64SkyrimTheme.BG_PANEL_SOLID);
                tv.setPadding(dp(12), dp(10), dp(12), dp(10));
                tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f);
                return tv;
            }
        };
        sp.setAdapter(ad);
    }

    private LinearLayout.LayoutParams wrapLp(int leftDp) {
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        if (leftDp > 0) lp.leftMargin = dp(leftDp);
        return lp;
    }

    private static String xmlEsc(String s) {
        return s.replace("&", "&amp;").replace("\"", "&quot;").replace("<", "&lt;").replace(">", "&gt;");
    }
}

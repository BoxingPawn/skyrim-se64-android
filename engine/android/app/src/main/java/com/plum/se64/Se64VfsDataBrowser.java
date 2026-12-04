package com.plum.se64;

import android.app.Activity;
import android.app.AlertDialog;
import android.app.Dialog;
import android.graphics.Typeface;
import android.graphics.drawable.ColorDrawable;
import android.text.Editable;
import android.text.InputType;
import android.text.TextUtils;
import android.text.TextWatcher;
import android.util.DisplayMetrics;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.view.Window;
import android.widget.Button;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.ScrollView;
import android.widget.TextView;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Collections;
import java.util.Date;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.TreeMap;

/**
 * Mod Organizer 2 &amp; Vortex power-user utilities for {@link Se64VortexModTabController}:
 * <ol>
 *   <li><b>Virtual Data/ Tree Explorer:</b> Browse the exact merged virtual {@code Data/} directory
 *       across all enabled mods, inspect which mod provides every file, and see overridden conflicts.</li>
 *   <li><b>Load-Order Snapshot Backup &amp; Restore:</b> 1-tap timestamped backup/restore of
 *       {@code ModStaging/vortex_state.json} (mod order, enable state, conflict rules, plugin order).</li>
 *   <li><b>In-App Skyrim.ini &amp; SkyrimPrefs.ini Editor:</b> Direct INI editing without external tools.</li>
 * </ol>
 */
final class Se64VfsDataBrowser {

    private final Activity activity;
    private final File runDir;
    private final float d;
    private final boolean de;
    private String currentFolder = ""; // relative to Data/, e.g. "meshes/actors"
    private String vfsSearch = "";

    Se64VfsDataBrowser(Activity activity, File runDir, float density, boolean german) {
        this.activity = activity;
        this.runDir = runDir;
        this.d = density;
        this.de = german;
    }

    private String tr(String deText, String enText) {
        return de ? deText : enText;
    }

    private int dp(int v) {
        return Math.round(v * d);
    }

    /* ==================== 1. MO2-Style Virtual Data/ Tree Tab ==================== */

    void renderDataTreeTab(final LinearLayout container,
                           final Se64VortexCatalog.VortexState state,
                           final Se64VortexCatalog.DeploymentPlan plan) {
        container.removeAllViews();

        /* Header bar: Breadcrumb + Up + Live File Search */
        LinearLayout hdr = new LinearLayout(activity);
        hdr.setOrientation(LinearLayout.HORIZONTAL);
        hdr.setGravity(Gravity.CENTER_VERTICAL);
        hdr.setBackground(Se64SkyrimTheme.panelBg(d, Se64SkyrimTheme.BG_INSET, Se64SkyrimTheme.BORDER_GOLD, false));
        hdr.setPadding(dp(8), dp(6), dp(8), dp(6));

        Button upBtn = makeBtn(tr("\u2B06 Hoch", "\u2B06 Up"), false);
        upBtn.setEnabled(!currentFolder.isEmpty());
        upBtn.setOnClickListener(v -> {
            int slash = currentFolder.lastIndexOf('/');
            currentFolder = slash >= 0 ? currentFolder.substring(0, slash) : "";
            renderDataTreeTab(container, state, plan);
        });
        hdr.addView(upBtn);

        TextView crumb = new TextView(activity);
        crumb.setText("Data/" + currentFolder);
        crumb.setTextColor(Se64SkyrimTheme.TEXT_GOLD);
        crumb.setTypeface(Typeface.MONOSPACE, Typeface.BOLD);
        crumb.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11.2f);
        crumb.setSingleLine(true);
        crumb.setEllipsize(TextUtils.TruncateAt.START);
        LinearLayout.LayoutParams cLp = new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f);
        cLp.leftMargin = dp(8);
        hdr.addView(crumb, cLp);

        EditText searchEd = new EditText(activity);
        searchEd.setHint(tr("Datei suchen (z. B. .nif, .dds, .pex)...", "Search VFS file (e.g. .nif, .dds, .pex)..."));
        searchEd.setHintTextColor(0xFF707C90);
        searchEd.setTextColor(Se64SkyrimTheme.TEXT_BRIGHT);
        searchEd.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11f);
        searchEd.setSingleLine(true);
        searchEd.setText(vfsSearch);
        searchEd.setBackground(Se64SkyrimTheme.insetBg(d, Se64SkyrimTheme.BORDER_IRON));
        searchEd.setPadding(dp(8), dp(4), dp(8), dp(4));
        searchEd.addTextChangedListener(new TextWatcher() {
            @Override public void beforeTextChanged(CharSequence s, int a, int b, int c) {}
            @Override public void onTextChanged(CharSequence s, int a, int b, int c) {}
            @Override public void afterTextChanged(Editable s) {
                vfsSearch = s == null ? "" : s.toString().trim().toLowerCase(Locale.ROOT);
                populateDataEntries(container, state, plan);
            }
        });
        LinearLayout.LayoutParams sLp = new LinearLayout.LayoutParams(dp(230), dp(34));
        sLp.leftMargin = dp(8);
        hdr.addView(searchEd, sLp);

        container.addView(hdr);

        LinearLayout listHost = new LinearLayout(activity);
        listHost.setOrientation(LinearLayout.VERTICAL);
        listHost.setTag("vfs_entries");
        LinearLayout.LayoutParams lhLp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        lhLp.topMargin = dp(6);
        container.addView(listHost, lhLp);

        populateDataEntries(container, state, plan);
    }

    private void populateDataEntries(final LinearLayout container,
                                     final Se64VortexCatalog.VortexState state,
                                     final Se64VortexCatalog.DeploymentPlan plan) {
        View found = container.findViewWithTag("vfs_entries");
        if (!(found instanceof LinearLayout)) return;
        LinearLayout listHost = (LinearLayout) found;
        listHost.removeAllViews();

        // Build per-file provider list across enabled mods in active deployment order
        final Map<String, List<String>> providersByRelLower = new LinkedHashMap<>();
        final Map<String, String> relDisplayByLower = new LinkedHashMap<>();
        Se64VortexCatalog.ModProfile prof = state.activeProfile();
        for (String modId : prof.enabledModIds) {
            Se64VortexCatalog.ManagedMod mm = state.modsById.get(modId);
            if (mm == null) continue;
            for (Se64VortexCatalog.StagedFile sf : mm.files) {
                String rel = sf.relPath.replace('\\', '/');
                String low = rel.toLowerCase(Locale.ROOT);
                relDisplayByLower.put(low, rel);
                List<String> prov = providersByRelLower.get(low);
                if (prov == null) {
                    prov = new ArrayList<>(2);
                    providersByRelLower.put(low, prov);
                }
                prov.add(mm.name);
            }
        }

        if (providersByRelLower.isEmpty()) {
            TextView empty = new TextView(activity);
            empty.setText(tr("Keine virtuellen Mod-Dateien aktiv.", "No active virtual mod files."));
            empty.setTextColor(Se64SkyrimTheme.TEXT_MUTED);
            empty.setPadding(dp(8), dp(12), dp(8), dp(12));
            listHost.addView(empty);
            return;
        }

        if (!vfsSearch.isEmpty()) {
            int shown = 0;
            for (Map.Entry<String, List<String>> e : providersByRelLower.entrySet()) {
                if (!e.getKey().contains(vfsSearch)) continue;
                String rel = relDisplayByLower.get(e.getKey());
                List<String> prov = e.getValue();
                String winner = resolveWinnerName(e.getKey(), state, plan, prov);
                addVfsFileRow(listHost, rel, winner, prov);
                if (++shown >= 120) break;
            }
            if (shown == 0) {
                TextView none = new TextView(activity);
                none.setText(tr("Keine Treffer f\u00FCr: ", "No files matching: ") + vfsSearch);
                none.setTextColor(Se64SkyrimTheme.TEXT_MUTED);
                none.setPadding(dp(8), dp(10), dp(8), dp(10));
                listHost.addView(none);
            }
            return;
        }

        // Folder tree view for currentFolder
        String prefix = currentFolder.isEmpty() ? "" : (currentFolder.toLowerCase(Locale.ROOT) + "/");
        TreeMap<String, Integer> subFolders = new TreeMap<>(String.CASE_INSENSITIVE_ORDER);
        TreeMap<String, Integer> subConflicts = new TreeMap<>(String.CASE_INSENSITIVE_ORDER);
        TreeMap<String, String> filesHere = new TreeMap<>(String.CASE_INSENSITIVE_ORDER);

        for (Map.Entry<String, List<String>> e : providersByRelLower.entrySet()) {
            String low = e.getKey();
            if (!low.startsWith(prefix)) continue;
            String orig = relDisplayByLower.get(low);
            String tail = orig.substring(prefix.length());
            int slash = tail.indexOf('/');
            if (slash > 0) {
                String dirName = tail.substring(0, slash);
                Integer c = subFolders.get(dirName);
                subFolders.put(dirName, c == null ? 1 : c + 1);
                if (e.getValue().size() > 1) {
                    Integer cf = subConflicts.get(dirName);
                    subConflicts.put(dirName, cf == null ? 1 : cf + 1);
                }
            } else {
                filesHere.put(tail, low);
            }
        }

        for (Map.Entry<String, Integer> f : subFolders.entrySet()) {
            final String dirName = f.getKey();
            int count = f.getValue();
            int conf = subConflicts.containsKey(dirName) ? subConflicts.get(dirName) : 0;
            LinearLayout row = new LinearLayout(activity);
            row.setOrientation(LinearLayout.HORIZONTAL);
            row.setGravity(Gravity.CENTER_VERTICAL);
            row.setBackground(Se64SkyrimTheme.panelBg(d, Se64SkyrimTheme.BG_INSET,
                    conf > 0 ? Se64SkyrimTheme.BORDER_GOLD : Se64SkyrimTheme.BORDER_IRON, false));
            row.setPadding(dp(10), dp(7), dp(10), dp(7));
            row.setFocusable(true);
            row.setClickable(true);

            TextView tv = new TextView(activity);
            tv.setText("\uD83D\uDCC1  " + dirName + "/");
            tv.setTextColor(Se64SkyrimTheme.TEXT_GOLD);
            tv.setTypeface(Typeface.DEFAULT_BOLD);
            tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f);
            row.addView(tv, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));

            TextView meta = new TextView(activity);
            meta.setText(count + tr(" Dateien", " files") + (conf > 0 ? "  \u00B7  \u26A1 " + conf : ""));
            meta.setTextColor(conf > 0 ? Se64SkyrimTheme.STATUS_WARN : Se64SkyrimTheme.TEXT_MUTED);
            meta.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10.6f);
            row.addView(meta);

            row.setOnClickListener(v -> {
                currentFolder = currentFolder.isEmpty() ? dirName : (currentFolder + "/" + dirName);
                renderDataTreeTab(container, state, plan);
            });
            LinearLayout.LayoutParams rlp = new LinearLayout.LayoutParams(
                    LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
            rlp.bottomMargin = dp(4);
            listHost.addView(row, rlp);
        }

        int fileShown = 0;
        for (Map.Entry<String, String> fe : filesHere.entrySet()) {
            String low = fe.getValue();
            List<String> prov = providersByRelLower.get(low);
            String winner = resolveWinnerName(low, state, plan, prov);
            addVfsFileRow(listHost, fe.getKey(), winner, prov);
            if (++fileShown >= 150) break;
        }
    }

    private String resolveWinnerName(String relLower, Se64VortexCatalog.VortexState state,
                                     Se64VortexCatalog.DeploymentPlan plan, List<String> fallback) {
        if (plan != null && plan.fileWinnerModId != null) {
            String winId = plan.fileWinnerModId.get(relLower);
            if (winId != null) {
                Se64VortexCatalog.ManagedMod wm = state.modsById.get(winId);
                if (wm != null) return wm.name;
            }
        }
        return (fallback != null && !fallback.isEmpty()) ? fallback.get(fallback.size() - 1) : "?";
    }

    private void addVfsFileRow(LinearLayout host, String label, String winner, List<String> providers) {
        boolean conflict = providers != null && providers.size() > 1;
        LinearLayout row = new LinearLayout(activity);
        row.setOrientation(LinearLayout.HORIZONTAL);
        row.setGravity(Gravity.CENTER_VERTICAL);
        row.setBackground(Se64SkyrimTheme.panelBg(d, Se64SkyrimTheme.BG_INSET,
                conflict ? Se64SkyrimTheme.STATUS_WARN : Se64SkyrimTheme.BORDER_IRON, false));
        row.setPadding(dp(10), dp(6), dp(10), dp(6));

        TextView fn = new TextView(activity);
        fn.setText(label);
        fn.setTextColor(Se64SkyrimTheme.TEXT_BRIGHT);
        fn.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11.2f);
        fn.setSingleLine(true);
        fn.setEllipsize(TextUtils.TruncateAt.MIDDLE);
        row.addView(fn, new LinearLayout.LayoutParams(0, LinearLayout.LayoutParams.WRAP_CONTENT, 1f));

        TextView provTv = new TextView(activity);
        provTv.setText((conflict ? "\u26A1 " : "") + winner
                + (conflict ? " (+" + (providers.size() - 1) + ")" : ""));
        provTv.setTextColor(conflict ? Se64SkyrimTheme.STATUS_WARN : Se64SkyrimTheme.TEXT_GOLD);
        provTv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10.4f);
        provTv.setSingleLine(true);
        provTv.setEllipsize(TextUtils.TruncateAt.END);
        LinearLayout.LayoutParams plp = new LinearLayout.LayoutParams(dp(220), LinearLayout.LayoutParams.WRAP_CONTENT);
        plp.leftMargin = dp(8);
        row.addView(provTv, plp);

        if (conflict) {
            row.setOnClickListener(v -> {
                StringBuilder sb = new StringBuilder();
                sb.append(tr("Aktiver Gewinner:\n  \u2605 ", "Active Winner:\n  \u2605 ")).append(winner).append("\n\n");
                sb.append(tr("Alle Mods mit dieser Datei:\n", "All mods providing this file:\n"));
                for (String p : providers) sb.append("  \u2022 ").append(p).append('\n');
                new AlertDialog.Builder(activity)
                        .setTitle(label)
                        .setMessage(sb.toString())
                        .setPositiveButton("OK", null)
                        .show();
            });
        }

        LinearLayout.LayoutParams rlp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        rlp.bottomMargin = dp(3);
        host.addView(row, rlp);
    }

    /* ==================== 2. Load-Order Snapshot Backup & Restore ==================== */

    void showBackupRestoreDialog(final Runnable onRestored, final Se64VortexModTabController.HostCallbacks host) {
        final File backupDir = new File(runDir, "ModStaging/backups");
        backupDir.mkdirs();
        final File liveState = new File(runDir, "ModStaging/vortex_state.json");

        List<File> backups = new ArrayList<>();
        File[] list = backupDir.listFiles();
        if (list != null) {
            for (File f : list) {
                if (f.isFile() && f.getName().endsWith(".json")) backups.add(f);
            }
        }
        Collections.sort(backups, (a, b) -> Long.compare(b.lastModified(), a.lastModified()));

        List<String> labels = new ArrayList<>();
        labels.add(tr("\u2795 Neuen Load-Order-Snapshot jetzt sichern", "\u2795 Create New Load-Order Snapshot Now"));
        for (File bf : backups) {
            labels.add(tr("\u21BA Wiederherstellen: ", "\u21BA Restore: ") + bf.getName());
        }

        new AlertDialog.Builder(activity)
                .setTitle(tr("Load-Order Backup & Wiederherstellung", "Load-Order Backup & Restore"))
                .setItems(labels.toArray(new String[0]), (d, which) -> {
                    if (which == 0) {
                        try {
                            if (!liveState.isFile()) {
                                host.onStatus(tr("Noch kein Mod-Zustand zum Sichern vorhanden.", "No mod state to back up yet."), Se64SkyrimTheme.STATUS_WARN);
                                return;
                            }
                            String ts = new SimpleDateFormat("yyyy-MM-dd_HH-mm-ss", Locale.US).format(new Date());
                            File dst = new File(backupDir, "loadorder_" + ts + ".json");
                            copyFile(liveState, dst);
                            host.onStatus(tr("\u2713 Snapshot gesichert: ", "\u2713 Snapshot saved: ") + dst.getName(), Se64SkyrimTheme.STATUS_OK);
                        } catch (Exception e) {
                            host.onStatus(tr("Backup-Fehler: ", "Backup error: ") + e.getMessage(), Se64SkyrimTheme.STATUS_ERR);
                        }
                    } else {
                        File chosen = backups.get(which - 1);
                        try {
                            copyFile(chosen, liveState);
                            host.onStatus(tr("\u2713 Wiederhergestellt: ", "\u2713 Restored: ") + chosen.getName(), Se64SkyrimTheme.STATUS_OK);
                            if (onRestored != null) onRestored.run();
                        } catch (Exception e) {
                            host.onStatus(tr("Restore-Fehler: ", "Restore error: ") + e.getMessage(), Se64SkyrimTheme.STATUS_ERR);
                        }
                    }
                })
                .setNegativeButton(tr("Schlie\u00DFen", "Close"), null)
                .show();
    }

    /* ==================== 3. MO2-Style In-App INI Editor ==================== */

    void showIniEditorDialog(final Se64VortexModTabController.HostCallbacks host) {
        File profDocs = new File(activity.getFilesDir(), "profiles/default/Documents/My Games/Skyrim Special Edition GOG");
        final File ini1 = new File(profDocs, "Skyrim.INI");
        final File ini2 = new File(profDocs, "SkyrimPrefs.ini");
        final File[] activeFile = {ini1};

        DisplayMetrics dm = activity.getResources().getDisplayMetrics();
        final Dialog dlg = new Dialog(activity);
        dlg.requestWindowFeature(Window.FEATURE_NO_TITLE);

        LinearLayout root = new LinearLayout(activity);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setBackground(Se64SkyrimTheme.panelBg(d, Se64SkyrimTheme.BG_PANEL_SOLID, Se64SkyrimTheme.BORDER_GOLD, true));
        root.setPadding(dp(12), dp(10), dp(12), dp(10));

        LinearLayout top = new LinearLayout(activity);
        top.setOrientation(LinearLayout.HORIZONTAL);
        top.setGravity(Gravity.CENTER_VERTICAL);
        TextView title = new TextView(activity);
        title.setText("INI EDITOR");
        title.setTextColor(Se64SkyrimTheme.TEXT_GOLD);
        title.setTypeface(Typeface.SERIF, Typeface.BOLD);
        title.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13.5f);
        top.addView(title);

        final EditText editor = new EditText(activity);
        editor.setTextColor(Se64SkyrimTheme.TEXT_BRIGHT);
        editor.setTypeface(Typeface.MONOSPACE);
        editor.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11f);
        editor.setGravity(Gravity.TOP | Gravity.START);
        editor.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_MULTI_LINE | InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS);
        editor.setBackground(Se64SkyrimTheme.insetBg(d, Se64SkyrimTheme.BORDER_IRON));
        editor.setPadding(dp(8), dp(8), dp(8), dp(8));

        final Runnable loadCurrent = () -> {
            try {
                editor.setText(activeFile[0].isFile() ? readTextFile(activeFile[0]) : "");
            } catch (IOException e) {
                editor.setText("; " + e.getMessage());
            }
        };

        Button b1 = makeBtn("Skyrim.INI", true);
        Button b2 = makeBtn("SkyrimPrefs.ini", false);
        Runnable updateIniBtns = () -> {
            boolean is1 = activeFile[0] == ini1;
            b1.setBackground(is1 ? Se64SkyrimTheme.primaryBtnBg(d) : Se64SkyrimTheme.secondaryBtnBg(d));
            b1.setTextColor(is1 ? Se64SkyrimTheme.TEXT_GOLD : Se64SkyrimTheme.TEXT_BRIGHT);
            b2.setBackground(!is1 ? Se64SkyrimTheme.primaryBtnBg(d) : Se64SkyrimTheme.secondaryBtnBg(d));
            b2.setTextColor(!is1 ? Se64SkyrimTheme.TEXT_GOLD : Se64SkyrimTheme.TEXT_BRIGHT);
        };
        b1.setOnClickListener(v -> { activeFile[0] = ini1; updateIniBtns.run(); loadCurrent.run(); });
        b2.setOnClickListener(v -> { activeFile[0] = ini2; updateIniBtns.run(); loadCurrent.run(); });
        LinearLayout.LayoutParams lp1 = new LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        lp1.leftMargin = dp(12);
        top.addView(b1, lp1);
        LinearLayout.LayoutParams lp2 = new LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        lp2.leftMargin = dp(6);
        top.addView(b2, lp2);
        root.addView(top);

        ScrollView sv = new ScrollView(activity);
        sv.setFillViewport(true);
        sv.addView(editor, new ViewGroup.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        LinearLayout.LayoutParams svLp = new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, 0, 1f);
        svLp.topMargin = dp(8);
        root.addView(sv, svLp);

        LinearLayout foot = new LinearLayout(activity);
        foot.setOrientation(LinearLayout.HORIZONTAL);
        foot.setGravity(Gravity.END);
        Button cancelBtn = makeBtn(tr("Abbrechen", "Cancel"), false);
        cancelBtn.setOnClickListener(v -> dlg.dismiss());
        Button saveBtn = makeBtn(tr("Speichern", "Save"), true);
        saveBtn.setOnClickListener(v -> {
            try {
                if (activeFile[0].getParentFile() != null) activeFile[0].getParentFile().mkdirs();
                try (FileOutputStream fos = new FileOutputStream(activeFile[0])) {
                    fos.write(editor.getText().toString().getBytes(StandardCharsets.UTF_8));
                }
                host.onStatus(tr("\u2713 Gespeichert: ", "\u2713 Saved: ") + activeFile[0].getName(), Se64SkyrimTheme.STATUS_OK);
                dlg.dismiss();
            } catch (Exception e) {
                host.onStatus(tr("INI-Fehler: ", "INI error: ") + e.getMessage(), Se64SkyrimTheme.STATUS_ERR);
            }
        });
        foot.addView(cancelBtn);
        LinearLayout.LayoutParams svBLp = new LinearLayout.LayoutParams(LinearLayout.LayoutParams.WRAP_CONTENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        svBLp.leftMargin = dp(8);
        foot.addView(saveBtn, svBLp);
        LinearLayout.LayoutParams fLp = new LinearLayout.LayoutParams(LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        fLp.topMargin = dp(8);
        root.addView(foot, fLp);

        loadCurrent.run();
        dlg.setContentView(root, new ViewGroup.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        dlg.show();
        if (dlg.getWindow() != null) {
            dlg.getWindow().setBackgroundDrawable(new ColorDrawable(0x00000000));
            dlg.getWindow().setLayout(Math.round(dm.widthPixels * 0.90f), Math.round(dm.heightPixels * 0.86f));
        }
    }

    private Button makeBtn(String label, boolean primary) {
        Button b = primary
                ? Se64SkyrimTheme.makePrimaryButton(activity, d, label)
                : Se64SkyrimTheme.makeSecondaryButton(activity, d, label);
        b.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11f);
        b.setSingleLine(true);
        b.setPadding(dp(14), dp(4), dp(14), dp(4));
        b.setMinimumHeight(dp(34));
        b.setMinHeight(dp(34));
        return b;
    }

    private static void copyFile(File src, File dst) throws IOException {
        try (FileInputStream in = new FileInputStream(src);
             FileOutputStream out = new FileOutputStream(dst)) {
            byte[] buf = new byte[16384];
            int n;
            while ((n = in.read(buf)) != -1) out.write(buf, 0, n);
        }
    }

    private static String readTextFile(File f) throws IOException {
        try (FileInputStream in = new FileInputStream(f);
             ByteArrayOutputStream baos = new ByteArrayOutputStream()) {
            byte[] buf = new byte[8192];
            int n;
            while ((n = in.read(buf)) != -1) baos.write(buf, 0, n);
            return new String(baos.toByteArray(), StandardCharsets.UTF_8);
        }
    }
}

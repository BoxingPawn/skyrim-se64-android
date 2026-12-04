package com.plum.se64;

import android.animation.ValueAnimator;
import android.content.Context;
import android.content.res.ColorStateList;
import android.graphics.Canvas;
import android.graphics.ColorFilter;
import android.graphics.LinearGradient;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.PixelFormat;
import android.graphics.RadialGradient;
import android.graphics.Rect;
import android.graphics.RectF;
import android.graphics.Shader;
import android.graphics.Typeface;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.LayerDrawable;
import android.graphics.drawable.StateListDrawable;
import android.text.TextUtils;
import android.util.StateSet;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewGroup;
import android.view.animation.DecelerateInterpolator;
import android.widget.ArrayAdapter;
import android.widget.Button;
import android.widget.CheckBox;
import android.widget.EditText;
import android.widget.ImageView;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.SeekBar;
import android.widget.Spinner;
import android.widget.TextView;

import java.util.List;
import java.util.Locale;

/**
 * Unified Skyrim SE visual language (Nordic obsidian, forged iron hairlines, tapering diamond
 * dividers, tracked serif headers, tactile segmented controls, custom toggle switches & gold
 * sliders) shared across the Launcher, Mod Manager, In-Game Menu, Co-op HUD, and SKSE Panel.
 * Pure {@code android.*} (zero AndroidX, zero bitmaps).
 */
final class Se64SkyrimTheme {
    private Se64SkyrimTheme() {}

    /* Authentic Skyrim SE obsidian / pewter / weathered-parchment / antique-gold palette */
    static final int BG_VOID        = 0xFF07080B;
    static final int BG_RAIL        = 0xF20A0C10;
    static final int BG_SURFACE     = 0xEB0B0C0F;
    static final int BG_PANEL       = 0xEB101319;
    static final int BG_PANEL_SOLID = 0xFF101319;
    static final int BG_ELEVATED    = 0xFF161A22;
    static final int BG_INSET       = 0xFF090B0F;
    static final int BG_BTN         = 0xFF161A22;
    static final int BG_BTN_PRESS   = 0xFF242936;
    static final int BG_PRIMARY     = 0xFF2C2314;
    static final int BG_PRIMARY_HI  = 0xFF42341C;
    static final int BG_HERO_TOP    = 0xFF46361C;
    static final int BG_HERO_BOT    = 0xFF251D10;
    static final int BG_DANGER      = 0xFF261214;
    static final int BG_DANGER_HI   = 0xFF3C1A1D;
    static final int BG_WARN        = 0xFF211B10;

    static final int BORDER_SUBTLE  = 0xFF232730;
    static final int BORDER_DIM     = 0xFF32363E;
    static final int BORDER_IRON    = 0xFF565D68;
    static final int BORDER_SILVER  = 0xFFAEB4BC;
    static final int BORDER_GOLD    = 0xFFC5A45A;
    static final int BORDER_DANGER  = 0xFF9E4B4B;

    static final int TEXT_BRIGHT    = 0xFFF4F1EA;
    static final int TEXT_PRIMARY   = 0xFFDAD6CD;
    static final int TEXT_MUTED     = 0xFF8C929B;
    static final int TEXT_GOLD      = 0xFFE0C47F;

    static final int STATUS_OK      = 0xFF8CC08C;
    static final int STATUS_WARN    = 0xFFD9B266;
    static final int STATUS_ERR     = 0xFFD16E6E;

    /* Vector icon IDs */
    static final int ICON_PLAY    = 1;
    static final int ICON_OPTIONS = 2;
    static final int ICON_COOP    = 3;
    static final int ICON_MODS    = 4;
    static final int ICON_DATA    = 5;
    static final int ICON_CHEVRON = 6;

    static int dp(float density, int v) {
        return Math.round(v * density);
    }

    /** Atmospheric obsidian backdrop with soft antique-gold radial lighting and faint Nordic frame. */
    static Drawable backdropBg(float d) {
        return new SkyrimBackdropDrawable(d);
    }

    /** Sharp obsidian panel with forged-iron hairline frame and optional Skyrim corner diamonds. */
    static Drawable panelBg(float d, int fill, int border, boolean ornateCorners) {
        return new SkyrimPanelDrawable(d, fill, border, ornateCorners);
    }

    /** Subtle elevated hero panel with soft warm top glow and ornate Skyrim bevels. */
    static Drawable heroPanelBg(float d) {
        return new SkyrimHeroPanelDrawable(d);
    }

    /** Recessed input/field frame (crisp 1dp border, dark charcoal inset). */
    static Drawable insetBg(float d, int border) {
        return new SkyrimPanelDrawable(d, BG_INSET, border, false);
    }

    /** Interactive Skyrim button plate (sharp iron bevel + silver/gold focus & press state). */
    static Drawable buttonBg(float d, int fill, int fillPressed, int border, int borderFocus, boolean ornate) {
        StateListDrawable sld = new StateListDrawable();
        sld.addState(new int[]{android.R.attr.state_pressed},
                new SkyrimButtonDrawable(d, fillPressed, borderFocus, ornate));
        sld.addState(new int[]{android.R.attr.state_focused},
                new SkyrimButtonDrawable(d, fillPressed, BORDER_GOLD, ornate));
        sld.addState(StateSet.WILD_CARD,
                new SkyrimButtonDrawable(d, fill, border, ornate));
        return sld;
    }

    static Drawable primaryBtnBg(float d) {
        return buttonBg(d, BG_PRIMARY, BG_PRIMARY_HI, BORDER_GOLD, TEXT_GOLD, true);
    }

    static Drawable secondaryBtnBg(float d) {
        return buttonBg(d, BG_BTN, BG_BTN_PRESS, BORDER_IRON, BORDER_SILVER, false);
    }

    static Drawable dangerBtnBg(float d) {
        return buttonBg(d, BG_DANGER, BG_DANGER_HI, BORDER_DANGER, STATUS_ERR, false);
    }

    /** Skyrim underline navigation tab (bottom tapering rule + centered diamond when active). */
    static Drawable navTabBg(float d, boolean active) {
        StateListDrawable sld = new StateListDrawable();
        sld.addState(new int[]{android.R.attr.state_focused},
                new SkyrimTabDrawable(d, true, BORDER_GOLD));
        sld.addState(new int[]{android.R.attr.state_pressed},
                new SkyrimTabDrawable(d, true, BORDER_SILVER));
        sld.addState(StateSet.WILD_CARD,
                new SkyrimTabDrawable(d, active, active ? BORDER_GOLD : BORDER_DIM));
        return sld;
    }

    /** Left navigation rail destination plate (left gold bar + warm subtle wash when active). */
    static Drawable railItemBg(float d, boolean active) {
        StateListDrawable sld = new StateListDrawable();
        sld.addState(new int[]{android.R.attr.state_pressed},
                new SkyrimRailItemDrawable(d, true, true, TEXT_GOLD));
        sld.addState(new int[]{android.R.attr.state_focused},
                new SkyrimRailItemDrawable(d, active, true, BORDER_GOLD));
        sld.addState(StateSet.WILD_CARD,
                new SkyrimRailItemDrawable(d, active, false, active ? BORDER_GOLD : 0));
        return sld;
    }

    /** Subtle top-edge Nordic crest handle for the in-game Skyrim overlay menu. */
    static Drawable medallionBg(float d, boolean highlight) {
        return new SkyrimPanelDrawable(d, highlight ? 0xCC1E1A12 : 0xB0090A0D,
                highlight ? BORDER_GOLD : 0x998C929C, true);
    }

    /** Crisp custom vector icon drawable (zero bitmaps, resolution-independent). */
    static Drawable makeIcon(float d, int iconId, int color) {
        return new SkyrimIconDrawable(d, iconId, color);
    }

    /** Creates Skyrim's signature tapering horizontal silver-iron line with a centered diamond. */
    static View makeDivider(Context ctx, float d, boolean goldAccent) {
        SkyrimDividerView v = new SkyrimDividerView(ctx, d, goldAccent ? BORDER_GOLD : BORDER_IRON);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, Math.max(dp(d, 9), 9));
        v.setLayoutParams(lp);
        return v;
    }

    /** Compact Nordic geometric diamond crest for masthead branding. */
    static View makeCrestView(Context ctx, float d, int sizeDp) {
        SkyrimCrestView v = new SkyrimCrestView(ctx, d);
        v.setLayoutParams(new LinearLayout.LayoutParams(dp(d, sizeDp), dp(d, sizeDp)));
        return v;
    }

    static TextView makeSectionHeader(Context ctx, float d, String text) {
        TextView tv = new TextView(ctx);
        tv.setText(text.toUpperCase(Locale.ROOT));
        tv.setTextColor(TEXT_BRIGHT);
        tv.setTypeface(Typeface.SERIF, Typeface.BOLD);
        tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12.2f);
        tv.setLetterSpacing(0.11f);
        tv.setPadding(0, 0, 0, dp(d, 2));
        return tv;
    }

    static TextView makeFieldLabel(Context ctx, float d, String text) {
        TextView tv = new TextView(ctx);
        tv.setText(text);
        tv.setTextColor(TEXT_MUTED);
        tv.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
        tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11f);
        tv.setPadding(0, dp(d, 2), 0, dp(d, 4));
        return tv;
    }

    static Button makeHeroPlayButton(Context ctx, float d, String label) {
        StateListDrawable sld = new StateListDrawable();
        sld.addState(new int[]{android.R.attr.state_pressed},
                new SkyrimHeroButtonDrawable(d, 0xFF564222, 0xFF332612, TEXT_GOLD));
        sld.addState(new int[]{android.R.attr.state_focused},
                new SkyrimHeroButtonDrawable(d, 0xFF4F3D20, 0xFF2D2211, TEXT_GOLD));
        sld.addState(StateSet.WILD_CARD,
                new SkyrimHeroButtonDrawable(d, BG_HERO_TOP, BG_HERO_BOT, BORDER_GOLD));

        Button b = makeBaseButton(ctx, d, label, sld, TEXT_BRIGHT);
        b.setTypeface(Typeface.SERIF, Typeface.BOLD);
        b.setLetterSpacing(0.14f);
        b.setTextSize(TypedValue.COMPLEX_UNIT_SP, 14.5f);
        b.setPadding(dp(d, 22), dp(d, 10), dp(d, 22), dp(d, 10));
        b.setMinimumHeight(dp(d, 50));
        b.setMinHeight(dp(d, 50));
        attachTactileFeedback(b, 0.98f, 1.02f);
        return b;
    }

    static Button makePrimaryButton(Context ctx, float d, String label) {
        Button b = makeBaseButton(ctx, d, label, primaryBtnBg(d), TEXT_BRIGHT);
        b.setTypeface(Typeface.SERIF, Typeface.BOLD);
        b.setLetterSpacing(0.08f);
        attachTactileFeedback(b, 0.98f, 1.01f);
        return b;
    }

    static Button makeSecondaryButton(Context ctx, float d, String label) {
        Button b = makeBaseButton(ctx, d, label, secondaryBtnBg(d), TEXT_PRIMARY);
        attachTactileFeedback(b, 0.985f, 1.01f);
        return b;
    }

    static Button makeDangerButton(Context ctx, float d, String label) {
        Button b = makeBaseButton(ctx, d, label, dangerBtnBg(d), 0xFFE8C8C8);
        attachTactileFeedback(b, 0.985f, 1.01f);
        return b;
    }

    private static Button makeBaseButton(Context ctx, float d, String label, Drawable bg, int textColor) {
        Button b = new Button(ctx);
        b.setText(label);
        b.setAllCaps(false);
        b.setTextColor(textColor);
        b.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
        b.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f);
        b.setBackground(bg);
        b.setPadding(dp(d, 14), dp(d, 7), dp(d, 14), dp(d, 7));
        b.setMinimumHeight(dp(d, 38));
        b.setMinHeight(dp(d, 38));
        b.setFocusable(true);
        return b;
    }

    /** Subtle interruptible press/focus micro-scale feedback (console-grade responsiveness). */
    static void attachTactileFeedback(View v, float pressScale, float focusScale) {
        v.setOnTouchListener((view, ev) -> {
            if (!view.isEnabled()) return false;
            int act = ev.getActionMasked();
            if (act == MotionEvent.ACTION_DOWN) {
                view.animate().cancel();
                view.animate().scaleX(pressScale).scaleY(pressScale).setDuration(80)
                        .setInterpolator(new DecelerateInterpolator()).start();
            } else if (act == MotionEvent.ACTION_UP || act == MotionEvent.ACTION_CANCEL) {
                float target = view.isFocused() ? focusScale : 1.0f;
                view.animate().cancel();
                view.animate().scaleX(target).scaleY(target).setDuration(120)
                        .setInterpolator(new DecelerateInterpolator()).start();
            }
            return false;
        });
        v.setOnFocusChangeListener((view, hasFocus) -> {
            float target = hasFocus ? focusScale : 1.0f;
            view.animate().cancel();
            view.animate().scaleX(target).scaleY(target).setDuration(110)
                    .setInterpolator(new DecelerateInterpolator()).start();
        });
    }

    static void styleCheckBox(CheckBox cb, float d) {
        cb.setTextColor(TEXT_PRIMARY);
        cb.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f);
        cb.setFocusable(true);
        ColorStateList tint = new ColorStateList(
                new int[][]{
                        new int[]{android.R.attr.state_checked},
                        new int[]{-android.R.attr.state_enabled},
                        StateSet.WILD_CARD
                },
                new int[]{BORDER_GOLD, BORDER_DIM, BORDER_IRON}
        );
        cb.setButtonTintList(tint);
        StateListDrawable bg = new StateListDrawable();
        bg.addState(new int[]{android.R.attr.state_focused},
                new SkyrimPanelDrawable(d, 0x30C5A45A, BORDER_GOLD, false));
        bg.addState(StateSet.WILD_CARD, new SkyrimPanelDrawable(d, 0x00000000, 0x00000000, false));
        cb.setBackground(bg);
    }

    static CheckBox makeCheckBox(Context ctx, float d, String text) {
        CheckBox cb = new CheckBox(ctx);
        cb.setText(text);
        cb.setPadding(dp(d, 6), dp(d, 4), dp(d, 8), dp(d, 4));
        styleCheckBox(cb, d);
        return cb;
    }

    static EditText makeEditText(Context ctx, float d, String hint) {
        EditText et = new EditText(ctx);
        et.setHint(hint);
        et.setHintTextColor(0xFF686E78);
        et.setTextColor(TEXT_BRIGHT);
        et.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12.2f);
        StateListDrawable bg = new StateListDrawable();
        bg.addState(new int[]{android.R.attr.state_focused}, insetBg(d, BORDER_GOLD));
        bg.addState(StateSet.WILD_CARD, insetBg(d, BORDER_IRON));
        et.setBackground(bg);
        et.setPadding(dp(d, 11), dp(d, 8), dp(d, 11), dp(d, 8));
        et.setMinimumHeight(dp(d, 40));
        et.setFocusable(true);
        return et;
    }

    static Spinner makeSpinner(Context ctx, float d) {
        Spinner sp = new Spinner(ctx);
        StateListDrawable bg = new StateListDrawable();
        bg.addState(new int[]{android.R.attr.state_focused}, new SkyrimSpinnerDrawable(d, BORDER_GOLD, TEXT_GOLD));
        bg.addState(new int[]{android.R.attr.state_pressed}, new SkyrimSpinnerDrawable(d, BORDER_SILVER, TEXT_BRIGHT));
        bg.addState(StateSet.WILD_CARD, new SkyrimSpinnerDrawable(d, BORDER_IRON, TEXT_MUTED));
        sp.setBackground(bg);
        sp.setPadding(dp(d, 10), dp(d, 2), dp(d, 30), dp(d, 2));
        sp.setMinimumHeight(dp(d, 40));
        sp.setFocusable(true);
        return sp;
    }

    static void setSpinnerItems(Context ctx, float d, Spinner sp, List<String> items) {
        ArrayAdapter<String> ad = new ArrayAdapter<String>(ctx, android.R.layout.simple_spinner_item, items) {
            @Override public View getView(int pos, View convert, ViewGroup parent) {
                TextView tv = (TextView) super.getView(pos, convert, parent);
                tv.setTextColor(TEXT_BRIGHT);
                tv.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
                tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12.2f);
                tv.setSingleLine(true);
                tv.setEllipsize(TextUtils.TruncateAt.END);
                return tv;
            }
            @Override public View getDropDownView(int pos, View convert, ViewGroup parent) {
                TextView tv = (TextView) super.getDropDownView(pos, convert, parent);
                tv.setTextColor(TEXT_BRIGHT);
                tv.setBackgroundColor(BG_ELEVATED);
                tv.setPadding(dp(d, 14), dp(d, 11), dp(d, 14), dp(d, 11));
                tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12.5f);
                return tv;
            }
        };
        sp.setAdapter(ad);
    }

    /** Styles a SeekBar in forged-iron & burnished-gold with a custom Skyrim diamond thumb. */
    static void styleSeekBar(SeekBar sb, float d) {
        sb.setProgressDrawable(makeGoldBarDrawable(d));
        sb.setThumb(new SkyrimDiamondThumbDrawable(d));
        sb.setSplitTrack(false);
        sb.setThumbOffset(dp(d, 8));
        sb.setPadding(dp(d, 10), dp(d, 6), dp(d, 10), dp(d, 6));
        sb.setMinimumHeight(dp(d, 34));
    }

    /** Styles a horizontal ProgressBar in forged-iron & antique-gold. */
    static void styleProgressBar(ProgressBar pb, float d) {
        pb.setProgressDrawable(makeGoldBarDrawable(d));
        pb.setMinimumHeight(dp(d, 10));
    }

    private static LayerDrawable makeGoldBarDrawable(float d) {
        Drawable track = new SkyrimTrackDrawable(d, false);
        Drawable fill = new android.graphics.drawable.ClipDrawable(
                new SkyrimTrackDrawable(d, true), Gravity.START, android.graphics.drawable.ClipDrawable.HORIZONTAL);
        LayerDrawable ld = new LayerDrawable(new Drawable[]{track, fill});
        ld.setId(0, android.R.id.background);
        ld.setId(1, android.R.id.progress);
        return ld;
    }

    /* ==================== High-Craft Skyrim Interactive Components ==================== */

    /**
     * Left Navigation Rail item: gold active left-edge bar, vector icon, tracked serif title,
     * and optional right-side live badge (e.g. mod count or setup warning dot).
     */
    static final class NavRailItem extends LinearLayout {
        private final float d;
        private final int iconId;
        private final ImageView iconView;
        private final TextView labelView;
        private final TextView badgeView;
        private boolean active;
        private boolean glideManaged;

        NavRailItem(Context ctx, float d, int iconId, String label) {
            super(ctx);
            this.d = d;
            this.iconId = iconId;
            setOrientation(HORIZONTAL);
            setGravity(Gravity.CENTER_VERTICAL);
            setPadding(dp(d, 14), dp(d, 10), dp(d, 12), dp(d, 10));
            setMinimumHeight(dp(d, 46));
            setFocusable(true);
            setClickable(true);

            iconView = new ImageView(ctx);
            iconView.setScaleType(ImageView.ScaleType.FIT_CENTER);
            LinearLayout.LayoutParams icLp = new LinearLayout.LayoutParams(dp(d, 17), dp(d, 17));
            icLp.rightMargin = dp(d, 11);
            addView(iconView, icLp);

            labelView = new TextView(ctx);
            labelView.setText(label.toUpperCase(Locale.ROOT));
            labelView.setTypeface(Typeface.SERIF, Typeface.BOLD);
            labelView.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11.5f);
            labelView.setLetterSpacing(0.10f);
            labelView.setSingleLine(true);
            labelView.setEllipsize(TextUtils.TruncateAt.END);
            addView(labelView, new LinearLayout.LayoutParams(0, LayoutParams.WRAP_CONTENT, 1f));

            badgeView = new TextView(ctx);
            badgeView.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10f);
            badgeView.setTypeface(Typeface.create("sans-serif-medium", Typeface.BOLD));
            badgeView.setPadding(dp(d, 6), dp(d, 2), dp(d, 6), dp(d, 2));
            badgeView.setVisibility(GONE);
            addView(badgeView);

            setActive(false);
            attachTactileFeedback(this, 0.95f, 1.0f);
        }

        void setGlideManaged(boolean managed) {
            this.glideManaged = managed;
            setActive(this.active);
        }

        void setActive(boolean active) {
            this.active = active;
            if (glideManaged) {
                setBackgroundColor(0x00000000);
            } else {
                setBackground(railItemBg(d, active));
            }
            iconView.setImageDrawable(makeIcon(d, iconId, active ? TEXT_GOLD : TEXT_MUTED));
            labelView.setTextColor(active ? TEXT_BRIGHT : TEXT_MUTED);
        }

        void setBadge(String text, int color, int fill) {
            if (text == null || text.isEmpty()) {
                badgeView.setVisibility(GONE);
                return;
            }
            badgeView.setVisibility(VISIBLE);
            badgeView.setText(text);
            badgeView.setTextColor(color);
            badgeView.setBackground(panelBg(d, fill, (color & 0x00FFFFFF) | 0x88000000, false));
        }

        boolean isActive() {
            return active;
        }
    }

    /**
     * Tactile Skyrim Segmented Control: replaces clunky modal Spinners for 2–5 choices.
     * Supports 1-tap selection AND gamepad D-Pad navigation with crisp antique-gold active plate.
     */
    static final class SegmentedControl extends LinearLayout {
        interface OnSelectListener {
            void onSelected(int index);
        }

        private final float d;
        private final TextView[] cells;
        private int selectedIndex = 0;
        private OnSelectListener listener;

        SegmentedControl(Context ctx, float d, String[] labels) {
            super(ctx);
            this.d = d;
            setOrientation(HORIZONTAL);
            setBackground(panelBg(d, BG_INSET, BORDER_DIM, false));
            setPadding(dp(d, 2), dp(d, 2), dp(d, 2), dp(d, 2));
            cells = new TextView[labels.length];
            for (int i = 0; i < labels.length; i++) {
                final int idx = i;
                TextView tv = new TextView(ctx);
                tv.setText(labels[i]);
                tv.setGravity(Gravity.CENTER);
                tv.setSingleLine(true);
                tv.setEllipsize(TextUtils.TruncateAt.END);
                tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, labels.length >= 5 ? 10.6f : 11.4f);
                tv.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
                tv.setPadding(dp(d, 3), dp(d, 7), dp(d, 3), dp(d, 7));
                tv.setMinimumHeight(dp(d, 35));
                tv.setFocusable(true);
                tv.setClickable(true);
                tv.setOnClickListener(v -> {
                    if (!isEnabled()) return;
                    setSelectedIndex(idx, true);
                });
                LayoutParams lp = new LayoutParams(0, LayoutParams.WRAP_CONTENT, 1f);
                if (i > 0) lp.leftMargin = dp(d, 2);
                addView(tv, lp);
                cells[i] = tv;
            }
            refreshVisuals();
        }

        void setOnSelectListener(OnSelectListener l) {
            this.listener = l;
        }

        int getSelectedIndex() {
            return selectedIndex;
        }

        void setSelectedIndex(int idx, boolean notify) {
            if (idx < 0 || idx >= cells.length) return;
            boolean changed = idx != selectedIndex;
            selectedIndex = idx;
            refreshVisuals();
            if (notify && changed && listener != null) {
                listener.onSelected(idx);
            }
        }

        @Override
        public void setEnabled(boolean enabled) {
            super.setEnabled(enabled);
            setAlpha(enabled ? 1f : 0.42f);
            for (TextView c : cells) {
                c.setEnabled(enabled);
                c.setFocusable(enabled);
            }
        }

        private void refreshVisuals() {
            for (int i = 0; i < cells.length; i++) {
                boolean sel = (i == selectedIndex);
                TextView tv = cells[i];
                tv.setTextColor(sel ? TEXT_BRIGHT : TEXT_MUTED);
                tv.setTypeface(Typeface.create("sans-serif-medium", sel ? Typeface.BOLD : Typeface.NORMAL));
                StateListDrawable sld = new StateListDrawable();
                sld.addState(new int[]{android.R.attr.state_focused},
                        new SkyrimSegmentDrawable(d, sel ? BG_PRIMARY_HI : BG_BTN_PRESS, BORDER_GOLD, sel));
                sld.addState(new int[]{android.R.attr.state_pressed},
                        new SkyrimSegmentDrawable(d, BG_PRIMARY_HI, BORDER_SILVER, sel));
                sld.addState(StateSet.WILD_CARD,
                        new SkyrimSegmentDrawable(d, sel ? BG_PRIMARY : 0x00000000, sel ? BORDER_GOLD : 0x00000000, sel));
                tv.setBackground(sld);
            }
        }
    }

    /**
     * Full-row tactile Skyrim Toggle Switch (replaces raw CheckBox walls).
     * Animated obsidian/gold switch pill + clean label/subtitle + full-row touch & gamepad focus.
     */
    static final class ToggleRow extends LinearLayout {
        interface OnToggleListener {
            void onToggled(boolean checked);
        }

        private final SkyrimSwitchPill switchPill;
        private final TextView titleView;
        private final TextView subtitleView;
        private boolean checked;
        private OnToggleListener listener;

        ToggleRow(Context ctx, float d, String title, String subtitle) {
            super(ctx);
            setOrientation(HORIZONTAL);
            setGravity(Gravity.CENTER_VERTICAL);
            setPadding(dp(d, 10), dp(d, 7), dp(d, 10), dp(d, 7));
            setMinimumHeight(dp(d, subtitle == null ? 40 : 48));
            setFocusable(true);
            setClickable(true);

            StateListDrawable bg = new StateListDrawable();
            bg.addState(new int[]{android.R.attr.state_focused},
                    new SkyrimPanelDrawable(d, 0x26C5A45A, BORDER_GOLD, false));
            bg.addState(new int[]{android.R.attr.state_pressed},
                    new SkyrimPanelDrawable(d, 0x22FFFFFF, BORDER_IRON, false));
            bg.addState(StateSet.WILD_CARD,
                    new SkyrimPanelDrawable(d, 0x00000000, 0x00000000, false));
            setBackground(bg);

            LinearLayout textCol = new LinearLayout(ctx);
            textCol.setOrientation(VERTICAL);
            titleView = new TextView(ctx);
            titleView.setText(title);
            titleView.setTextColor(TEXT_PRIMARY);
            titleView.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
            titleView.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f);
            textCol.addView(titleView);

            if (subtitle != null && !subtitle.isEmpty()) {
                subtitleView = new TextView(ctx);
                subtitleView.setText(subtitle);
                subtitleView.setTextColor(TEXT_MUTED);
                subtitleView.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10.3f);
                textCol.addView(subtitleView);
            } else {
                subtitleView = null;
            }
            LayoutParams tLp = new LayoutParams(0, LayoutParams.WRAP_CONTENT, 1f);
            tLp.rightMargin = dp(d, 10);
            addView(textCol, tLp);

            switchPill = new SkyrimSwitchPill(ctx, d);
            addView(switchPill, new LayoutParams(dp(d, 42), dp(d, 22)));

            setOnClickListener(v -> {
                if (!isEnabled()) return;
                setChecked(!checked, true);
            });
            setOnKeyListener((v, keyCode, ev) -> {
                if (ev.getAction() == KeyEvent.ACTION_DOWN
                        && (keyCode == KeyEvent.KEYCODE_DPAD_CENTER || keyCode == KeyEvent.KEYCODE_ENTER
                        || keyCode == KeyEvent.KEYCODE_BUTTON_A)) {
                    if (isEnabled()) setChecked(!checked, true);
                    return true;
                }
                return false;
            });
        }

        void setOnToggleListener(OnToggleListener l) {
            this.listener = l;
        }

        boolean isChecked() {
            return checked;
        }

        void setChecked(boolean value) {
            setChecked(value, false);
        }

        void setChecked(boolean value, boolean notify) {
            boolean changed = this.checked != value;
            this.checked = value;
            switchPill.setChecked(value, notify);
            titleView.setTextColor(value ? TEXT_BRIGHT : TEXT_PRIMARY);
            if (notify && changed && listener != null) {
                listener.onToggled(value);
            }
        }

        @Override
        public void setEnabled(boolean enabled) {
            super.setEnabled(enabled);
            setAlpha(enabled ? 1f : 0.42f);
            setFocusable(enabled);
            setClickable(enabled);
        }
    }

    /** Clean scannable metric tile for the Start Dashboard. */
    static final class StatTile extends LinearLayout {
        private final TextView eyebrow;
        private final TextView value;
        private final TextView detail;

        StatTile(Context ctx, float d, String label) {
            super(ctx);
            setOrientation(VERTICAL);
            setPadding(dp(d, 12), dp(d, 9), dp(d, 12), dp(d, 9));
            setFocusable(true);
            setClickable(true);

            StateListDrawable bg = new StateListDrawable();
            bg.addState(new int[]{android.R.attr.state_focused},
                    new SkyrimPanelDrawable(d, BG_ELEVATED, BORDER_GOLD, false));
            bg.addState(new int[]{android.R.attr.state_pressed},
                    new SkyrimPanelDrawable(d, BG_BTN_PRESS, BORDER_SILVER, false));
            bg.addState(StateSet.WILD_CARD,
                    new SkyrimPanelDrawable(d, BG_PANEL, BORDER_SUBTLE, false));
            setBackground(bg);

            eyebrow = new TextView(ctx);
            eyebrow.setText(label.toUpperCase(Locale.ROOT));
            eyebrow.setTextColor(TEXT_MUTED);
            eyebrow.setTypeface(Typeface.SERIF, Typeface.BOLD);
            eyebrow.setTextSize(TypedValue.COMPLEX_UNIT_SP, 9.2f);
            eyebrow.setLetterSpacing(0.11f);
            eyebrow.setSingleLine(true);
            addView(eyebrow);

            value = new TextView(ctx);
            value.setTextColor(TEXT_BRIGHT);
            value.setTypeface(Typeface.create("sans-serif-medium", Typeface.BOLD));
            value.setTextSize(TypedValue.COMPLEX_UNIT_SP, 13f);
            value.setSingleLine(true);
            value.setEllipsize(TextUtils.TruncateAt.END);
            LayoutParams vLp = new LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.WRAP_CONTENT);
            vLp.topMargin = dp(d, 2);
            addView(value, vLp);

            detail = new TextView(ctx);
            detail.setTextColor(TEXT_MUTED);
            detail.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10.3f);
            detail.setSingleLine(true);
            detail.setEllipsize(TextUtils.TruncateAt.END);
            addView(detail);
            attachTactileFeedback(this, 0.985f, 1.01f);
        }

        void bind(String mainText, String subText, int valueColor) {
            value.setText(mainText);
            value.setTextColor(valueColor);
            detail.setText(subText == null ? "" : subText);
            detail.setVisibility(subText == null || subText.isEmpty() ? GONE : VISIBLE);
        }
    }

    /** Small tactile preset chip (e.g. 75%, 80% FSR, 100% Native). */
    static TextView makeQuickChip(Context ctx, float d, String label) {
        TextView tv = new TextView(ctx);
        tv.setText(label);
        tv.setTextColor(TEXT_PRIMARY);
        tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 10.6f);
        tv.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
        tv.setGravity(Gravity.CENTER);
        tv.setPadding(dp(d, 10), dp(d, 5), dp(d, 10), dp(d, 5));
        tv.setMinimumHeight(dp(d, 30));
        tv.setFocusable(true);
        tv.setClickable(true);
        setChipActive(tv, d, false);
        return tv;
    }

    static void setChipActive(TextView tv, float d, boolean active) {
        tv.setTextColor(active ? TEXT_GOLD : TEXT_MUTED);
        tv.setTypeface(Typeface.create("sans-serif-medium", active ? Typeface.BOLD : Typeface.NORMAL));
        StateListDrawable sld = new StateListDrawable();
        sld.addState(new int[]{android.R.attr.state_focused},
                new SkyrimPanelDrawable(d, BG_PRIMARY_HI, BORDER_GOLD, false));
        sld.addState(new int[]{android.R.attr.state_pressed},
                new SkyrimPanelDrawable(d, BG_BTN_PRESS, BORDER_SILVER, false));
        sld.addState(StateSet.WILD_CARD,
                new SkyrimPanelDrawable(d, active ? BG_PRIMARY : BG_INSET, active ? BORDER_GOLD : BORDER_DIM, false));
        tv.setBackground(sld);
    }

    /* ==================== Custom Skyrim Vector Drawables & Views ==================== */

    private static final class SkyrimBackdropDrawable extends Drawable {
        private final float d;
        private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);

        SkyrimBackdropDrawable(float d) {
            this.d = d;
        }

        @Override public void draw(Canvas canvas) {
            Rect b = getBounds();
            int w = b.width(), h = b.height();
            if (w <= 0 || h <= 0) return;

            /* Deep obsidian vertical base */
            paint.setStyle(Paint.Style.FILL);
            paint.setShader(new LinearGradient(0, 0, w * 0.35f, h,
                    0xFF0A0D12, BG_VOID, Shader.TileMode.CLAMP));
            canvas.drawRect(b, paint);

            /* Warm subtle antique-gold atmospheric mist behind upper-right hero stage */
            paint.setShader(new RadialGradient(w * 0.78f, h * 0.14f, Math.max(w, h) * 0.62f,
                    new int[]{0x1EC5A45A, 0x0B8C7340, 0x0007080B},
                    new float[]{0f, 0.45f, 1f}, Shader.TileMode.CLAMP));
            canvas.drawRect(b, paint);

            /* Subtle cool slate mist at bottom-left */
            paint.setShader(new RadialGradient(w * 0.12f, h * 0.92f, Math.max(w, h) * 0.45f,
                    new int[]{0x18344052, 0x0007080B},
                    new float[]{0f, 1f}, Shader.TileMode.CLAMP));
            canvas.drawRect(b, paint);
            paint.setShader(null);

            /* Faint Nordic geometric framing accents in outer corners */
            paint.setStyle(Paint.Style.STROKE);
            paint.setStrokeWidth(Math.max(1f, 0.8f * d));
            paint.setColor(0x18C5A45A);
            float m = 10f * d;
            float len = 22f * d;
            /* Top-right corner angle */
            canvas.drawLine(w - m - len, m, w - m, m, paint);
            canvas.drawLine(w - m, m, w - m, m + len, paint);
            /* Bottom-right corner angle */
            canvas.drawLine(w - m - len, h - m, w - m, h - m, paint);
            canvas.drawLine(w - m, h - m - len, w - m, h - m, paint);
        }

        @Override public void setAlpha(int alpha) { paint.setAlpha(alpha); }
        @Override public void setColorFilter(ColorFilter cf) { paint.setColorFilter(cf); }
        @Override public int getOpacity() { return PixelFormat.OPAQUE; }
    }

    private static final class SkyrimHeroPanelDrawable extends Drawable {
        private final float d;
        private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Path path = new Path();

        SkyrimHeroPanelDrawable(float d) {
            this.d = d;
        }

        @Override public void draw(Canvas canvas) {
            Rect b = getBounds();
            if (b.width() <= 0 || b.height() <= 0) return;
            float stroke = Math.max(1f, d);
            float l = b.left + stroke * 0.5f, t = b.top + stroke * 0.5f;
            float r = b.right - stroke * 0.5f, bt = b.bottom - stroke * 0.5f;
            float ch = Math.min(5f * d, Math.min(b.width(), b.height()) * 0.14f);

            path.reset();
            path.moveTo(l + ch, t);
            path.lineTo(r - ch, t);
            path.lineTo(r, t + ch);
            path.lineTo(r, bt - ch);
            path.lineTo(r - ch, bt);
            path.lineTo(l + ch, bt);
            path.lineTo(l, bt - ch);
            path.lineTo(l, t + ch);
            path.close();

            paint.setStyle(Paint.Style.FILL);
            paint.setShader(new LinearGradient(l, t, r, bt,
                    0xF2171B24, 0xF00D1016, Shader.TileMode.CLAMP));
            canvas.drawPath(path, paint);

            /* Warm subtle gold atmospheric bloom on the right behind the Play button */
            paint.setShader(new RadialGradient(r - b.width() * 0.18f, (t + bt) * 0.5f, b.width() * 0.45f,
                    0x26C5A45A, 0x00000000, Shader.TileMode.CLAMP));
            canvas.drawPath(path, paint);
            paint.setShader(null);

            /* Outer iron-gold frame */
            paint.setStyle(Paint.Style.STROKE);
            paint.setStrokeWidth(stroke);
            paint.setShader(new LinearGradient(l, t, r, bt,
                    BORDER_GOLD, BORDER_IRON, Shader.TileMode.CLAMP));
            canvas.drawPath(path, paint);
            paint.setShader(null);

            /* Subtle inner hairline + 4 antique-gold corner diamonds */
            float ins = 3.5f * d;
            paint.setColor(0x30C5A45A);
            paint.setStrokeWidth(Math.max(1f, 0.75f * d));
            canvas.drawRect(l + ins, t + ins, r - ins, bt - ins, paint);

            float dm = 2.5f * d;
            paint.setStyle(Paint.Style.FILL);
            paint.setColor(BORDER_GOLD);
            drawDiamond(canvas, l + ins, t + ins, dm, paint);
            drawDiamond(canvas, r - ins, t + ins, dm, paint);
            drawDiamond(canvas, l + ins, bt - ins, dm, paint);
            drawDiamond(canvas, r - ins, bt - ins, dm, paint);
        }

        @Override public void setAlpha(int alpha) { paint.setAlpha(alpha); }
        @Override public void setColorFilter(ColorFilter cf) { paint.setColorFilter(cf); }
        @Override public int getOpacity() { return PixelFormat.TRANSLUCENT; }
    }

    private static final class SkyrimHeroButtonDrawable extends Drawable {
        private final float d;
        private final int topCol;
        private final int botCol;
        private final int border;
        private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Path path = new Path();

        SkyrimHeroButtonDrawable(float d, int topCol, int botCol, int border) {
            this.d = d;
            this.topCol = topCol;
            this.botCol = botCol;
            this.border = border;
        }

        @Override public void draw(Canvas canvas) {
            Rect b = getBounds();
            if (b.width() <= 0 || b.height() <= 0) return;
            float stroke = Math.max(1.2f, 1.2f * d);
            float l = b.left + stroke * 0.5f, t = b.top + stroke * 0.5f;
            float r = b.right - stroke * 0.5f, bt = b.bottom - stroke * 0.5f;
            float ch = Math.min(4f * d, b.height() * 0.16f);

            path.reset();
            path.moveTo(l + ch, t);
            path.lineTo(r - ch, t);
            path.lineTo(r, t + ch);
            path.lineTo(r, bt - ch);
            path.lineTo(r - ch, bt);
            path.lineTo(l + ch, bt);
            path.lineTo(l, bt - ch);
            path.lineTo(l, t + ch);
            path.close();

            paint.setStyle(Paint.Style.FILL);
            paint.setShader(new LinearGradient(0, t, 0, bt, topCol, botCol, Shader.TileMode.CLAMP));
            canvas.drawPath(path, paint);
            paint.setShader(null);

            /* Top subtle specular sheen */
            paint.setColor(0x28F4E3B2);
            paint.setStrokeWidth(Math.max(1f, 0.9f * d));
            canvas.drawLine(l + ch + 2f * d, t + stroke, r - ch - 2f * d, t + stroke, paint);

            paint.setStyle(Paint.Style.STROKE);
            paint.setStrokeWidth(stroke);
            paint.setColor(border);
            canvas.drawPath(path, paint);

            float cy = (t + bt) * 0.5f;
            float dm = 3.2f * d;
            paint.setStyle(Paint.Style.FILL);
            paint.setColor(border);
            drawDiamond(canvas, l + 10f * d, cy, dm, paint);
            drawDiamond(canvas, r - 10f * d, cy, dm, paint);
        }

        @Override public void setAlpha(int alpha) { paint.setAlpha(alpha); }
        @Override public void setColorFilter(ColorFilter cf) { paint.setColorFilter(cf); }
        @Override public int getOpacity() { return PixelFormat.TRANSLUCENT; }
    }

    private static final class SkyrimRailItemDrawable extends Drawable {
        private final float d;
        private final boolean active;
        private final boolean focused;
        private final int accent;
        private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);

        SkyrimRailItemDrawable(float d, boolean active, boolean focused, int accent) {
            this.d = d;
            this.active = active;
            this.focused = focused;
            this.accent = accent;
        }

        @Override public void draw(Canvas canvas) {
            Rect b = getBounds();
            if (b.width() <= 0 || b.height() <= 0) return;

            if (active || focused) {
                paint.setStyle(Paint.Style.FILL);
                int leftCol = active ? 0x30C5A45A : 0x1CC5A45A;
                paint.setShader(new LinearGradient(b.left, 0, b.right, 0,
                        leftCol, 0x05C5A45A, Shader.TileMode.CLAMP));
                canvas.drawRect(b, paint);
                paint.setShader(null);
            }
            if (active && accent != 0) {
                paint.setStyle(Paint.Style.FILL);
                paint.setColor(accent);
                float barW = Math.max(2.5f, 2.6f * d);
                canvas.drawRect(b.left, b.top + 4f * d, b.left + barW, b.bottom - 4f * d, paint);
                drawDiamond(canvas, b.left + barW + 3f * d, (b.top + b.bottom) * 0.5f, 2.2f * d, paint);
            }
            if (focused) {
                paint.setStyle(Paint.Style.STROKE);
                paint.setStrokeWidth(Math.max(1f, 1.1f * d));
                paint.setColor(BORDER_GOLD);
                float ins = 0.6f * d;
                canvas.drawRect(b.left + ins, b.top + ins, b.right - ins, b.bottom - ins, paint);
            }
        }

        @Override public void setAlpha(int alpha) { paint.setAlpha(alpha); }
        @Override public void setColorFilter(ColorFilter cf) { paint.setColorFilter(cf); }
        @Override public int getOpacity() { return PixelFormat.TRANSLUCENT; }
    }

    private static final class SkyrimSegmentDrawable extends Drawable {
        private final float d;
        private final int fill;
        private final int border;
        private final boolean selected;
        private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);

        SkyrimSegmentDrawable(float d, int fill, int border, boolean selected) {
            this.d = d;
            this.fill = fill;
            this.border = border;
            this.selected = selected;
        }

        @Override public void draw(Canvas canvas) {
            Rect b = getBounds();
            if (b.width() <= 0 || b.height() <= 0) return;
            float stroke = Math.max(1f, d);
            float l = b.left + stroke * 0.5f, t = b.top + stroke * 0.5f;
            float r = b.right - stroke * 0.5f, bt = b.bottom - stroke * 0.5f;

            if ((fill >>> 24) != 0) {
                paint.setStyle(Paint.Style.FILL);
                if (selected) {
                    paint.setShader(new LinearGradient(0, t, 0, bt, lighten(fill, 0.10f), fill, Shader.TileMode.CLAMP));
                } else {
                    paint.setColor(fill);
                }
                canvas.drawRect(l, t, r, bt, paint);
                paint.setShader(null);
            }
            if ((border >>> 24) != 0) {
                paint.setStyle(Paint.Style.STROKE);
                paint.setStrokeWidth(stroke);
                paint.setColor(border);
                canvas.drawRect(l, t, r, bt, paint);
            }
        }

        @Override public void setAlpha(int alpha) { paint.setAlpha(alpha); }
        @Override public void setColorFilter(ColorFilter cf) { paint.setColorFilter(cf); }
        @Override public int getOpacity() { return PixelFormat.TRANSLUCENT; }
    }

    private static final class SkyrimSwitchPill extends View {
        private final float d;
        private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final RectF trackRect = new RectF();
        private float progress = 0f; /* 0 = off, 1 = on */
        private ValueAnimator anim;

        SkyrimSwitchPill(Context ctx, float d) {
            super(ctx);
            this.d = d;
        }

        void setChecked(boolean checked, boolean animate) {
            float target = checked ? 1f : 0f;
            if (anim != null) anim.cancel();
            if (!animate || !isAttachedToWindow()) {
                progress = target;
                invalidate();
                return;
            }
            anim = ValueAnimator.ofFloat(progress, target);
            anim.setDuration(150);
            anim.setInterpolator(new DecelerateInterpolator());
            anim.addUpdateListener(a -> {
                progress = (Float) a.getAnimatedValue();
                invalidate();
            });
            anim.start();
        }

        @Override protected void onDraw(Canvas canvas) {
            int w = getWidth(), h = getHeight();
            if (w <= 0 || h <= 0) return;
            float stroke = Math.max(1f, d);
            float r = h * 0.5f;
            trackRect.set(stroke * 0.5f, stroke * 0.5f, w - stroke * 0.5f, h - stroke * 0.5f);

            int fill = blendColor(BG_INSET, 0xFF3A2E18, progress);
            int border = blendColor(BORDER_IRON, BORDER_GOLD, progress);
            paint.setStyle(Paint.Style.FILL);
            paint.setColor(fill);
            canvas.drawRoundRect(trackRect, r, r, paint);

            paint.setStyle(Paint.Style.STROKE);
            paint.setStrokeWidth(stroke);
            paint.setColor(border);
            canvas.drawRoundRect(trackRect, r, r, paint);

            float pad = 3.2f * d;
            float thumbR = (h - pad * 2f) * 0.5f;
            float minX = pad + thumbR;
            float maxX = w - pad - thumbR;
            float cx = minX + (maxX - minX) * progress;
            float cy = h * 0.5f;

            paint.setStyle(Paint.Style.FILL);
            paint.setColor(blendColor(0xFF9EA5AF, TEXT_GOLD, progress));
            canvas.drawCircle(cx, cy, thumbR, paint);

            paint.setColor(blendColor(0xFF1A1E26, 0xFF2B2212, progress));
            drawDiamond(canvas, cx, cy, thumbR * 0.42f, paint);
        }
    }

    private static final class SkyrimSpinnerDrawable extends Drawable {
        private final float d;
        private final int border;
        private final int chevronColor;
        private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Path path = new Path();

        SkyrimSpinnerDrawable(float d, int border, int chevronColor) {
            this.d = d;
            this.border = border;
            this.chevronColor = chevronColor;
        }

        @Override public void draw(Canvas canvas) {
            Rect b = getBounds();
            if (b.width() <= 0 || b.height() <= 0) return;
            float stroke = Math.max(1f, d);
            float l = b.left + stroke * 0.5f, t = b.top + stroke * 0.5f;
            float r = b.right - stroke * 0.5f, bt = b.bottom - stroke * 0.5f;
            float ch = Math.min(2f * d, 3f);

            path.reset();
            path.moveTo(l + ch, t);
            path.lineTo(r - ch, t);
            path.lineTo(r, t + ch);
            path.lineTo(r, bt - ch);
            path.lineTo(r - ch, bt);
            path.lineTo(l + ch, bt);
            path.lineTo(l, bt - ch);
            path.lineTo(l, t + ch);
            path.close();

            paint.setStyle(Paint.Style.FILL);
            paint.setColor(BG_INSET);
            canvas.drawPath(path, paint);

            paint.setStyle(Paint.Style.STROKE);
            paint.setStrokeWidth(stroke);
            paint.setColor(border);
            canvas.drawPath(path, paint);

            /* Subtle right-aligned chevron indicator */
            float cx = r - 14f * d;
            float cy = (t + bt) * 0.5f;
            float cw = 4.2f * d;
            float chv = 2.6f * d;
            paint.setStrokeWidth(Math.max(1.3f, 1.4f * d));
            paint.setStrokeCap(Paint.Cap.ROUND);
            paint.setStrokeJoin(Paint.Join.ROUND);
            paint.setColor(chevronColor);
            canvas.drawLine(cx - cw, cy - chv * 0.5f, cx, cy + chv, paint);
            canvas.drawLine(cx, cy + chv, cx + cw, cy - chv * 0.5f, paint);
        }

        @Override public void setAlpha(int alpha) { paint.setAlpha(alpha); }
        @Override public void setColorFilter(ColorFilter cf) { paint.setColorFilter(cf); }
        @Override public int getOpacity() { return PixelFormat.TRANSLUCENT; }
    }

    private static final class SkyrimTrackDrawable extends Drawable {
        private final float d;
        private final boolean filled;
        private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final RectF rect = new RectF();

        SkyrimTrackDrawable(float d, boolean filled) {
            this.d = d;
            this.filled = filled;
        }

        @Override public void draw(Canvas canvas) {
            Rect b = getBounds();
            if (b.width() <= 0 || b.height() <= 0) return;
            float trackH = Math.max(5f, 5.2f * d);
            float cy = (b.top + b.bottom) * 0.5f;
            float t = cy - trackH * 0.5f;
            float bt = cy + trackH * 0.5f;
            float r = trackH * 0.5f;
            rect.set(b.left, t, b.right, bt);

            if (!filled) {
                paint.setStyle(Paint.Style.FILL);
                paint.setColor(0xFF1D212B);
                canvas.drawRoundRect(rect, r, r, paint);
                paint.setStyle(Paint.Style.STROKE);
                paint.setStrokeWidth(Math.max(1f, 0.8f * d));
                paint.setColor(BORDER_DIM);
                canvas.drawRoundRect(rect, r, r, paint);
            } else {
                paint.setStyle(Paint.Style.FILL);
                paint.setShader(new LinearGradient(b.left, 0, b.right, 0,
                        0xFF8C723C, TEXT_GOLD, Shader.TileMode.CLAMP));
                canvas.drawRoundRect(rect, r, r, paint);
                paint.setShader(null);
            }
        }

        @Override public void setAlpha(int alpha) { paint.setAlpha(alpha); }
        @Override public void setColorFilter(ColorFilter cf) { paint.setColorFilter(cf); }
        @Override public int getOpacity() { return PixelFormat.TRANSLUCENT; }
    }

    private static final class SkyrimDiamondThumbDrawable extends Drawable {
        private final float d;
        private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);

        SkyrimDiamondThumbDrawable(float d) {
            this.d = d;
        }

        @Override public int getIntrinsicWidth() { return Math.round(18f * d); }
        @Override public int getIntrinsicHeight() { return Math.round(18f * d); }

        @Override public void draw(Canvas canvas) {
            Rect b = getBounds();
            float cx = (b.left + b.right) * 0.5f;
            float cy = (b.top + b.bottom) * 0.5f;
            float r = Math.min(b.width(), b.height()) * 0.44f;

            paint.setStyle(Paint.Style.FILL);
            paint.setColor(TEXT_GOLD);
            drawDiamond(canvas, cx, cy, r, paint);

            paint.setStyle(Paint.Style.STROKE);
            paint.setStrokeWidth(Math.max(1.2f, 1.2f * d));
            paint.setColor(0xFF1A140A);
            drawHollowDiamond(canvas, cx, cy, r, paint);

            paint.setStyle(Paint.Style.FILL);
            paint.setColor(TEXT_BRIGHT);
            drawDiamond(canvas, cx, cy, r * 0.35f, paint);
        }

        @Override public void setAlpha(int alpha) { paint.setAlpha(alpha); }
        @Override public void setColorFilter(ColorFilter cf) { paint.setColorFilter(cf); }
        @Override public int getOpacity() { return PixelFormat.TRANSLUCENT; }
    }

    private static final class SkyrimIconDrawable extends Drawable {
        private final float d;
        private final int iconId;
        private final int color;
        private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Path path = new Path();

        SkyrimIconDrawable(float d, int iconId, int color) {
            this.d = d;
            this.iconId = iconId;
            this.color = color;
        }

        @Override public void draw(Canvas canvas) {
            Rect b = getBounds();
            float w = b.width(), h = b.height();
            if (w <= 0 || h <= 0) return;
            float cx = b.left + w * 0.5f;
            float cy = b.top + h * 0.5f;
            float r = Math.min(w, h) * 0.42f;
            paint.setColor(color);
            paint.setStrokeWidth(Math.max(1.3f, 1.45f * d));
            paint.setStrokeCap(Paint.Cap.ROUND);
            paint.setStrokeJoin(Paint.Join.ROUND);

            switch (iconId) {
                case ICON_PLAY: {
                    paint.setStyle(Paint.Style.STROKE);
                    drawHollowDiamond(canvas, cx, cy, r, paint);
                    paint.setStyle(Paint.Style.FILL);
                    path.reset();
                    path.moveTo(cx - r * 0.22f, cy - r * 0.34f);
                    path.lineTo(cx + r * 0.38f, cy);
                    path.lineTo(cx - r * 0.22f, cy + r * 0.34f);
                    path.close();
                    canvas.drawPath(path, paint);
                    break;
                }
                case ICON_OPTIONS: {
                    paint.setStyle(Paint.Style.STROKE);
                    float y1 = cy - r * 0.58f, y2 = cy, y3 = cy + r * 0.58f;
                    canvas.drawLine(cx - r, y1, cx + r, y1, paint);
                    canvas.drawLine(cx - r, y2, cx + r, y2, paint);
                    canvas.drawLine(cx - r, y3, cx + r, y3, paint);
                    paint.setStyle(Paint.Style.FILL);
                    canvas.drawCircle(cx - r * 0.35f, y1, r * 0.20f, paint);
                    canvas.drawCircle(cx + r * 0.35f, y2, r * 0.20f, paint);
                    canvas.drawCircle(cx - r * 0.10f, y3, r * 0.20f, paint);
                    break;
                }
                case ICON_COOP: {
                    paint.setStyle(Paint.Style.STROKE);
                    float cr = r * 0.48f;
                    canvas.drawCircle(cx - r * 0.34f, cy, cr, paint);
                    canvas.drawCircle(cx + r * 0.34f, cy, cr, paint);
                    break;
                }
                case ICON_MODS: {
                    paint.setStyle(Paint.Style.STROKE);
                    path.reset();
                    path.moveTo(cx, cy - r * 0.82f);
                    path.lineTo(cx + r * 0.90f, cy - r * 0.24f);
                    path.lineTo(cx, cy + r * 0.30f);
                    path.lineTo(cx - r * 0.90f, cy - r * 0.24f);
                    path.close();
                    canvas.drawPath(path, paint);
                    path.reset();
                    path.moveTo(cx - r * 0.82f, cy + r * 0.26f);
                    path.lineTo(cx, cy + r * 0.78f);
                    path.lineTo(cx + r * 0.82f, cy + r * 0.26f);
                    canvas.drawPath(path, paint);
                    break;
                }
                case ICON_DATA: {
                    paint.setStyle(Paint.Style.STROKE);
                    float rw = r * 0.82f, rh = r * 0.82f;
                    canvas.drawRect(cx - rw, cy - rh, cx + rw, cy + rh, paint);
                    canvas.drawLine(cx - rw, cy - rh * 0.15f, cx + rw, cy - rh * 0.15f, paint);
                    canvas.drawLine(cx - rw * 0.35f, cy + rh * 0.35f, cx + rw * 0.35f, cy + rh * 0.35f, paint);
                    break;
                }
                default: {
                    paint.setStyle(Paint.Style.STROKE);
                    drawHollowDiamond(canvas, cx, cy, r * 0.7f, paint);
                    break;
                }
            }
        }

        @Override public void setAlpha(int alpha) { paint.setAlpha(alpha); }
        @Override public void setColorFilter(ColorFilter cf) { paint.setColorFilter(cf); }
        @Override public int getOpacity() { return PixelFormat.TRANSLUCENT; }
    }

    private static final class SkyrimCrestView extends View {
        private final float d;
        private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Path path = new Path();

        SkyrimCrestView(Context ctx, float d) {
            super(ctx);
            this.d = d;
        }

        @Override protected void onDraw(Canvas canvas) {
            int w = getWidth(), h = getHeight();
            if (w <= 0 || h <= 0) return;
            float cx = w * 0.5f, cy = h * 0.5f;
            float rx = w * 0.38f, ry = h * 0.45f;

            /* Outer elongated Nordic crest diamond */
            path.reset();
            path.moveTo(cx, cy - ry);
            path.lineTo(cx + rx, cy);
            path.lineTo(cx, cy + ry);
            path.lineTo(cx - rx, cy);
            path.close();

            paint.setStyle(Paint.Style.FILL);
            paint.setShader(new LinearGradient(cx, cy - ry, cx, cy + ry,
                    0xFF3E311A, 0xFF19140C, Shader.TileMode.CLAMP));
            canvas.drawPath(path, paint);
            paint.setShader(null);

            paint.setStyle(Paint.Style.STROKE);
            paint.setStrokeWidth(Math.max(1.2f, 1.3f * d));
            paint.setColor(BORDER_GOLD);
            canvas.drawPath(path, paint);

            /* Inner mirrored chevron wings */
            paint.setStrokeWidth(Math.max(1f, 1.0f * d));
            paint.setColor(TEXT_GOLD);
            canvas.drawLine(cx, cy - ry * 0.65f, cx, cy + ry * 0.65f, paint);
            canvas.drawLine(cx - rx * 0.55f, cy - ry * 0.16f, cx, cy - ry * 0.46f, paint);
            canvas.drawLine(cx + rx * 0.55f, cy - ry * 0.16f, cx, cy - ry * 0.46f, paint);
            canvas.drawLine(cx - rx * 0.55f, cy + ry * 0.16f, cx, cy + ry * 0.46f, paint);
            canvas.drawLine(cx + rx * 0.55f, cy + ry * 0.16f, cx, cy + ry * 0.46f, paint);

            paint.setStyle(Paint.Style.FILL);
            paint.setColor(TEXT_BRIGHT);
            drawDiamond(canvas, cx, cy, Math.max(2f, 2.5f * d), paint);
        }
    }

    private static final class SkyrimPanelDrawable extends Drawable {
        private final float d;
        private final int fill;
        private final int border;
        private final boolean ornate;
        private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final Path path = new Path();

        SkyrimPanelDrawable(float d, int fill, int border, boolean ornate) {
            this.d = d;
            this.fill = fill;
            this.border = border;
            this.ornate = ornate;
        }

        @Override public void draw(Canvas canvas) {
            Rect b = getBounds();
            if (b.width() <= 0 || b.height() <= 0) return;
            float stroke = Math.max(1f, d);
            float inset = stroke * 0.5f;
            float l = b.left + inset, t = b.top + inset, r = b.right - inset, bt = b.bottom - inset;
            float ch = ornate ? Math.min(4f * d, Math.min(b.width(), b.height()) * 0.14f) : Math.min(2f * d, 3f);

            path.reset();
            path.moveTo(l + ch, t);
            path.lineTo(r - ch, t);
            path.lineTo(r, t + ch);
            path.lineTo(r, bt - ch);
            path.lineTo(r - ch, bt);
            path.lineTo(l + ch, bt);
            path.lineTo(l, bt - ch);
            path.lineTo(l, t + ch);
            path.close();

            if ((fill >>> 24) != 0) {
                paint.setStyle(Paint.Style.FILL);
                paint.setColor(fill);
                canvas.drawPath(path, paint);
            }
            if ((border >>> 24) != 0) {
                paint.setStyle(Paint.Style.STROKE);
                paint.setStrokeWidth(stroke);
                paint.setColor(border);
                canvas.drawPath(path, paint);

                if (ornate && b.width() > 36 * d && b.height() > 24 * d) {
                    /* Inner subtle iron line + corner diamond rivets */
                    float ins = 3f * d;
                    paint.setColor((border & 0x00FFFFFF) | 0x38000000);
                    paint.setStrokeWidth(Math.max(1f, 0.75f * d));
                    canvas.drawRect(l + ins, t + ins, r - ins, bt - ins, paint);

                    float dm = 2.2f * d;
                    paint.setStyle(Paint.Style.FILL);
                    paint.setColor(border);
                    drawDiamond(canvas, l + ins, t + ins, dm, paint);
                    drawDiamond(canvas, r - ins, t + ins, dm, paint);
                    drawDiamond(canvas, l + ins, bt - ins, dm, paint);
                    drawDiamond(canvas, r - ins, bt - ins, dm, paint);
                }
            }
        }

        @Override public void setAlpha(int alpha) { paint.setAlpha(alpha); }
        @Override public void setColorFilter(ColorFilter cf) { paint.setColorFilter(cf); }
        @Override public int getOpacity() { return PixelFormat.TRANSLUCENT; }
    }

    private static final class SkyrimButtonDrawable extends Drawable {
        private final float d;
        private final int fill;
        private final int border;
        private final boolean ornate;
        private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);

        SkyrimButtonDrawable(float d, int fill, int border, boolean ornate) {
            this.d = d;
            this.fill = fill;
            this.border = border;
            this.ornate = ornate;
        }

        @Override public void draw(Canvas canvas) {
            Rect b = getBounds();
            if (b.width() <= 0 || b.height() <= 0) return;
            float stroke = Math.max(1f, d);
            float l = b.left + stroke * 0.5f, t = b.top + stroke * 0.5f;
            float r = b.right - stroke * 0.5f, bt = b.bottom - stroke * 0.5f;

            paint.setStyle(Paint.Style.FILL);
            int topCol = lighten(fill, 0.12f);
            paint.setShader(new LinearGradient(0, t, 0, bt, topCol, fill, Shader.TileMode.CLAMP));
            canvas.drawRect(l, t, r, bt, paint);
            paint.setShader(null);

            paint.setStyle(Paint.Style.STROKE);
            paint.setStrokeWidth(stroke);
            paint.setColor(border);
            canvas.drawRect(l, t, r, bt, paint);

            if (ornate && b.width() > 48 * d) {
                float cy = (t + bt) * 0.5f;
                float dm = 2.6f * d;
                paint.setStyle(Paint.Style.FILL);
                paint.setColor(border);
                drawDiamond(canvas, l + 7f * d, cy, dm, paint);
                drawDiamond(canvas, r - 7f * d, cy, dm, paint);
            }
        }

        @Override public void setAlpha(int alpha) { paint.setAlpha(alpha); }
        @Override public void setColorFilter(ColorFilter cf) { paint.setColorFilter(cf); }
        @Override public int getOpacity() { return PixelFormat.TRANSLUCENT; }
    }

    private static final class SkyrimTabDrawable extends Drawable {
        private final float d;
        private final boolean active;
        private final int accent;
        private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);

        SkyrimTabDrawable(float d, boolean active, int accent) {
            this.d = d;
            this.active = active;
            this.accent = accent;
        }

        @Override public void draw(Canvas canvas) {
            Rect b = getBounds();
            if (b.width() <= 0 || b.height() <= 0) return;
            if (active) {
                paint.setStyle(Paint.Style.FILL);
                paint.setColor(0x28C5A45A);
                canvas.drawRect(b.left, b.top, b.right, b.bottom, paint);
            }
            float y = b.bottom - Math.max(1.5f, 1.5f * d);
            float cx = (b.left + b.right) * 0.5f;
            paint.setStyle(Paint.Style.STROKE);
            paint.setStrokeWidth(Math.max(1f, active ? 1.6f * d : 0.9f * d));
            paint.setColor(active ? accent : BORDER_DIM);
            float pad = active ? 4f * d : 8f * d;
            canvas.drawLine(b.left + pad, y, b.right - pad, y, paint);
            if (active) {
                paint.setStyle(Paint.Style.FILL);
                paint.setColor(accent);
                drawDiamond(canvas, cx, y, 2.8f * d, paint);
            }
        }

        @Override public void setAlpha(int alpha) { paint.setAlpha(alpha); }
        @Override public void setColorFilter(ColorFilter cf) { paint.setColorFilter(cf); }
        @Override public int getOpacity() { return PixelFormat.TRANSLUCENT; }
    }

    private static final class SkyrimDividerView extends View {
        private final float d;
        private final int color;
        private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);

        SkyrimDividerView(Context ctx, float d, int color) {
            super(ctx);
            this.d = d;
            this.color = color;
        }

        @Override protected void onDraw(Canvas canvas) {
            int w = getWidth(), h = getHeight();
            if (w <= 0 || h <= 0) return;
            float cy = h * 0.5f;
            float cx = w * 0.5f;
            float dm = 3.0f * d;
            int transparent = color & 0x00FFFFFF;
            paint.setStyle(Paint.Style.STROKE);
            paint.setStrokeWidth(Math.max(1f, 1.0f * d));
            paint.setShader(new LinearGradient(0, cy, cx - dm - 3f * d, cy,
                    transparent, color, Shader.TileMode.CLAMP));
            canvas.drawLine(0, cy, cx - dm - 3f * d, cy, paint);
            paint.setShader(new LinearGradient(cx + dm + 3f * d, cy, w, cy,
                    color, transparent, Shader.TileMode.CLAMP));
            canvas.drawLine(cx + dm + 3f * d, cy, w, cy, paint);
            paint.setShader(null);
            paint.setColor(color);
            drawHollowDiamond(canvas, cx, cy, dm, paint);
        }
    }

    static void drawDiamond(Canvas canvas, float cx, float cy, float r, Paint p) {
        Path dp = new Path();
        dp.moveTo(cx, cy - r);
        dp.lineTo(cx + r, cy);
        dp.lineTo(cx, cy + r);
        dp.lineTo(cx - r, cy);
        dp.close();
        canvas.drawPath(dp, p);
    }

    static void drawHollowDiamond(Canvas canvas, float cx, float cy, float r, Paint p) {
        Path dp = new Path();
        dp.moveTo(cx, cy - r);
        dp.lineTo(cx + r, cy);
        dp.lineTo(cx, cy + r);
        dp.lineTo(cx - r, cy);
        dp.close();
        canvas.drawPath(dp, p);
    }

    private static int lighten(int argb, float frac) {
        int a = (argb >>> 24) & 0xFF;
        int r = Math.min(255, ((argb >>> 16) & 0xFF) + Math.round(255 * frac));
        int g = Math.min(255, ((argb >>> 8) & 0xFF) + Math.round(255 * frac));
        int b = Math.min(255, (argb & 0xFF) + Math.round(255 * frac));
        return (a << 24) | (r << 16) | (g << 8) | b;
    }

    private static int blendColor(int c0, int c1, float t) {
        float clamped = Math.max(0f, Math.min(1f, t));
        int a = Math.round(((c0 >>> 24) & 0xFF) * (1f - clamped) + ((c1 >>> 24) & 0xFF) * clamped);
        int r = Math.round(((c0 >>> 16) & 0xFF) * (1f - clamped) + ((c1 >>> 16) & 0xFF) * clamped);
        int g = Math.round(((c0 >>> 8) & 0xFF) * (1f - clamped) + ((c1 >>> 8) & 0xFF) * clamped);
        int b = Math.round((c0 & 0xFF) * (1f - clamped) + (c1 & 0xFF) * clamped);
        return (a << 24) | (r << 16) | (g << 8) | b;
    }
}

package com.plum.se64;

import android.content.Context;
import android.content.res.ColorStateList;
import android.graphics.Canvas;
import android.graphics.ColorFilter;
import android.graphics.LinearGradient;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.PixelFormat;
import android.graphics.Rect;
import android.graphics.Shader;
import android.graphics.Typeface;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.StateListDrawable;
import android.util.StateSet;
import android.util.TypedValue;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.widget.ArrayAdapter;
import android.widget.Button;
import android.widget.CheckBox;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.Spinner;
import android.widget.TextView;

import java.util.List;

/**
 * Unified Skyrim SE visual language (Nordic obsidian, forged iron hairlines, tapering diamond
 * dividers, tracked serif headers) shared across the Launcher, Mod Manager, In-Game Menu, Co-op
 * HUD, and SKSE Panel. Pure {@code android.*} (zero AndroidX, zero bitmaps).
 */
final class Se64SkyrimTheme {
    private Se64SkyrimTheme() {}

    /* Authentic Skyrim SE obsidian / pewter / weathered-parchment / antique-gold palette */
    static final int BG_VOID        = 0xFF060709;
    static final int BG_SURFACE     = 0xEB0B0C0F;
    static final int BG_PANEL       = 0xE60E1014;
    static final int BG_PANEL_SOLID = 0xFF0E1014;
    static final int BG_INSET       = 0xFF08090C;
    static final int BG_BTN         = 0xFF15181E;
    static final int BG_BTN_PRESS   = 0xFF232730;
    static final int BG_PRIMARY     = 0xFF262015;
    static final int BG_PRIMARY_HI  = 0xFF3A2F1C;
    static final int BG_DANGER      = 0xFF261214;
    static final int BG_DANGER_HI   = 0xFF3C1A1D;
    static final int BG_WARN        = 0xFF211B10;

    static final int BORDER_DIM     = 0xFF32363E;
    static final int BORDER_IRON    = 0xFF5A606A;
    static final int BORDER_SILVER  = 0xFFAEB4BC;
    static final int BORDER_GOLD    = 0xFFC5A45A;
    static final int BORDER_DANGER  = 0xFF9E4B4B;

    static final int TEXT_BRIGHT    = 0xFFF2EFE8;
    static final int TEXT_PRIMARY   = 0xFFD9D5CC;
    static final int TEXT_MUTED     = 0xFF8C9096;
    static final int TEXT_GOLD      = 0xFFD8BC7A;

    static final int STATUS_OK      = 0xFF8FB88F;
    static final int STATUS_WARN    = 0xFFD6B066;
    static final int STATUS_ERR     = 0xFFC96B6B;

    static int dp(float density, int v) {
        return Math.round(v * density);
    }

    /** Sharp obsidian panel with forged-iron hairline frame and optional Skyrim corner diamonds. */
    static Drawable panelBg(float d, int fill, int border, boolean ornateCorners) {
        return new SkyrimPanelDrawable(d, fill, border, ornateCorners);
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

    /** Subtle top-edge Nordic crest handle for the in-game Skyrim overlay menu. */
    static Drawable medallionBg(float d, boolean highlight) {
        return new SkyrimPanelDrawable(d, highlight ? 0xCC1E1A12 : 0xB0090A0D,
                highlight ? BORDER_GOLD : 0x998C929C, true);
    }

    /** Creates Skyrim's signature tapering horizontal silver-iron line with a centered diamond. */
    static View makeDivider(Context ctx, float d, boolean goldAccent) {
        SkyrimDividerView v = new SkyrimDividerView(ctx, d, goldAccent ? BORDER_GOLD : BORDER_IRON);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, Math.max(dp(d, 9), 9));
        v.setLayoutParams(lp);
        return v;
    }

    static TextView makeSectionHeader(Context ctx, float d, String text) {
        TextView tv = new TextView(ctx);
        tv.setText(text.toUpperCase(java.util.Locale.ROOT));
        tv.setTextColor(TEXT_BRIGHT);
        tv.setTypeface(Typeface.SERIF, Typeface.BOLD);
        tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12.5f);
        tv.setLetterSpacing(0.10f);
        tv.setPadding(0, 0, 0, dp(d, 2));
        return tv;
    }

    static TextView makeFieldLabel(Context ctx, float d, String text) {
        TextView tv = new TextView(ctx);
        tv.setText(text);
        tv.setTextColor(TEXT_MUTED);
        tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 11f);
        tv.setPadding(0, dp(d, 2), 0, dp(d, 3));
        return tv;
    }

    static Button makePrimaryButton(Context ctx, float d, String label) {
        Button b = makeBaseButton(ctx, d, label, primaryBtnBg(d), TEXT_BRIGHT);
        b.setTypeface(Typeface.SERIF, Typeface.BOLD);
        b.setLetterSpacing(0.08f);
        return b;
    }

    static Button makeSecondaryButton(Context ctx, float d, String label) {
        return makeBaseButton(ctx, d, label, secondaryBtnBg(d), TEXT_PRIMARY);
    }

    static Button makeDangerButton(Context ctx, float d, String label) {
        return makeBaseButton(ctx, d, label, dangerBtnBg(d), 0xFFE8C8C8);
    }

    private static Button makeBaseButton(Context ctx, float d, String label, Drawable bg, int textColor) {
        Button b = new Button(ctx);
        b.setText(label);
        b.setAllCaps(false);
        b.setTextColor(textColor);
        b.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
        b.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f);
        b.setBackground(bg);
        b.setPadding(dp(d, 12), dp(d, 6), dp(d, 12), dp(d, 6));
        b.setMinimumHeight(dp(d, 35));
        b.setMinHeight(dp(d, 35));
        b.setFocusable(true);
        return b;
    }

    static CheckBox makeCheckBox(Context ctx, float d, String text) {
        CheckBox cb = new CheckBox(ctx);
        cb.setText(text);
        cb.setTextColor(TEXT_PRIMARY);
        cb.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f);
        cb.setPadding(dp(d, 6), dp(d, 4), dp(d, 8), dp(d, 4));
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
        return cb;
    }

    static EditText makeEditText(Context ctx, float d, String hint) {
        EditText et = new EditText(ctx);
        et.setHint(hint);
        et.setHintTextColor(0xFF666A72);
        et.setTextColor(TEXT_BRIGHT);
        et.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f);
        StateListDrawable bg = new StateListDrawable();
        bg.addState(new int[]{android.R.attr.state_focused}, insetBg(d, BORDER_GOLD));
        bg.addState(StateSet.WILD_CARD, insetBg(d, BORDER_IRON));
        et.setBackground(bg);
        et.setPadding(dp(d, 10), dp(d, 7), dp(d, 10), dp(d, 7));
        et.setFocusable(true);
        return et;
    }

    static Spinner makeSpinner(Context ctx, float d) {
        Spinner sp = new Spinner(ctx);
        StateListDrawable bg = new StateListDrawable();
        bg.addState(new int[]{android.R.attr.state_focused}, insetBg(d, BORDER_GOLD));
        bg.addState(StateSet.WILD_CARD, insetBg(d, BORDER_IRON));
        sp.setBackground(bg);
        sp.setPadding(dp(d, 8), dp(d, 2), dp(d, 8), dp(d, 2));
        sp.setMinimumHeight(dp(d, 36));
        sp.setFocusable(true);
        return sp;
    }

    static void setSpinnerItems(Context ctx, float d, Spinner sp, List<String> items) {
        ArrayAdapter<String> ad = new ArrayAdapter<String>(ctx, android.R.layout.simple_spinner_item, items) {
            @Override public View getView(int pos, View convert, ViewGroup parent) {
                TextView tv = (TextView) super.getView(pos, convert, parent);
                tv.setTextColor(TEXT_BRIGHT);
                tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12.5f);
                tv.setSingleLine(true);
                tv.setEllipsize(android.text.TextUtils.TruncateAt.END);
                return tv;
            }
            @Override public View getDropDownView(int pos, View convert, ViewGroup parent) {
                TextView tv = (TextView) super.getDropDownView(pos, convert, parent);
                tv.setTextColor(TEXT_BRIGHT);
                tv.setBackgroundColor(BG_PANEL_SOLID);
                tv.setPadding(dp(d, 12), dp(d, 10), dp(d, 12), dp(d, 10));
                tv.setTextSize(TypedValue.COMPLEX_UNIT_SP, 12.5f);
                return tv;
            }
        };
        sp.setAdapter(ad);
    }

    /* ==================== Custom Skyrim Vector Drawables ==================== */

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
                    paint.setColor((border & 0x00FFFFFF) | 0x44000000);
                    paint.setStrokeWidth(Math.max(1f, 0.75f * d));
                    canvas.drawRect(l + ins, t + ins, r - ins, bt - ins, paint);

                    float dm = 2.4f * d;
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
            int topCol = lighten(fill, 0.14f);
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
}

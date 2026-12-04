package com.plum.se64;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.Typeface;
import android.os.SystemClock;
import android.util.Log;
import android.view.HapticFeedbackConstants;
import android.view.MotionEvent;
import android.view.View;

import org.json.JSONArray;
import org.json.JSONObject;
import org.libsdl.app.SDLActivity;
import org.libsdl.app.TouchGamepad;

import java.io.File;
import java.io.FileOutputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.HashSet;
import java.util.Map;
import java.util.Set;

/** Native Android touch layer with full gamepad parity (both analog sticks
 * with deadzones, analog triggers, LB/RB/LT/RT, Start/Back, 8-way D-pad,
 * L3/R3 stick clicks and tap-vs-long-press on A/B/X/Y). Coordinates and radii
 * in touch-layout.json are normalized; stick/dpad/trigger math lives in
 * Se64TouchMap, mirrored by the C reference input/touch_overlay64.h. */
final class Se64TouchControls extends View {
    private static final String TAG = "se64-touch";
    private static final String PRESET = "tablet146-v2";
    /** Layout written by builds before the preset marker existed. A stored
     * file that is still byte-identical to it is migrated to PRESET. */
    private static final String LEGACY_DEFAULT = "{\n"
            + "  \"version\": 1, \"enabled\": true,\n"
            + "  \"controls\": [\n"
            + "    {\"id\":\"leftStick\",\"type\":\"stick\",\"x\":0.13,\"y\":0.77,\"radius\":0.12,\"axes\":[0,1]},\n"
            + "    {\"id\":\"rightStick\",\"type\":\"stick\",\"x\":0.87,\"y\":0.79,\"radius\":0.12,\"axes\":[2,3]},\n"
            + "    {\"id\":\"A\",\"type\":\"button\",\"key\":\"A\",\"x\":0.85,\"y\":0.49,\"radius\":0.052},\n"
            + "    {\"id\":\"B\",\"type\":\"button\",\"key\":\"B\",\"x\":0.93,\"y\":0.59,\"radius\":0.052},\n"
            + "    {\"id\":\"X\",\"type\":\"button\",\"key\":\"X\",\"x\":0.77,\"y\":0.59,\"radius\":0.052},\n"
            + "    {\"id\":\"Y\",\"type\":\"button\",\"key\":\"Y\",\"x\":0.85,\"y\":0.69,\"radius\":0.052},\n"
            + "    {\"id\":\"LB\",\"type\":\"button\",\"key\":\"LB\",\"x\":0.09,\"y\":0.12,\"radius\":0.052},\n"
            + "    {\"id\":\"RB\",\"type\":\"button\",\"key\":\"RB\",\"x\":0.91,\"y\":0.12,\"radius\":0.052},\n"
            + "    {\"id\":\"LT\",\"type\":\"trigger\",\"axis\":4,\"x\":0.21,\"y\":0.12,\"radius\":0.052},\n"
            + "    {\"id\":\"RT\",\"type\":\"trigger\",\"axis\":5,\"x\":0.79,\"y\":0.12,\"radius\":0.052},\n"
            + "    {\"id\":\"Back\",\"type\":\"button\",\"key\":\"BACK\",\"x\":0.43,\"y\":0.12,\"radius\":0.048},\n"
            + "    {\"id\":\"Start\",\"type\":\"button\",\"key\":\"START\",\"x\":0.57,\"y\":0.12,\"radius\":0.048}\n"
            + "  ]\n}\n";
    /** 14.6in 2960x1848 landscape tablet layout: sticks in the bottom corners,
     * face diamond upper right, D-pad upper left, shoulders top outer, so no
     * hit zone overlaps another and the compass (top centre) and the bottom
     * HUD bars stay clear. */
    private static final String DEFAULT_LAYOUT = "{\n"
            + "  \"version\": 1, \"preset\": \"" + PRESET + "\", \"enabled\": true,\n"
            + "  \"longPressMs\": 400, \"tapMs\": 220,\n"
            + "  \"controls\": [\n"
            + "    {\"id\":\"L3\",\"type\":\"button\",\"key\":\"L3\",\"x\":0.235,\"y\":0.905,\"radius\":0.036,\"longMs\":0},\n"
            + "    {\"id\":\"R3\",\"type\":\"button\",\"key\":\"R3\",\"x\":0.765,\"y\":0.905,\"radius\":0.036,\"longMs\":0},\n"
            + "    {\"id\":\"Back\",\"type\":\"button\",\"key\":\"BACK\",\"x\":0.300,\"y\":0.060,\"radius\":0.040,\"longMs\":0},\n"
            + "    {\"id\":\"Start\",\"type\":\"button\",\"key\":\"START\",\"x\":0.700,\"y\":0.060,\"radius\":0.040,\"longMs\":0},\n"
            + "    {\"id\":\"LB\",\"type\":\"button\",\"key\":\"LB\",\"x\":0.075,\"y\":0.115,\"radius\":0.042,\"longMs\":0},\n"
            + "    {\"id\":\"RB\",\"type\":\"button\",\"key\":\"RB\",\"x\":0.925,\"y\":0.115,\"radius\":0.042,\"longMs\":0},\n"
            + "    {\"id\":\"LT\",\"type\":\"trigger\",\"axis\":4,\"x\":0.175,\"y\":0.055,\"radius\":0.042},\n"
            + "    {\"id\":\"RT\",\"type\":\"trigger\",\"axis\":5,\"x\":0.825,\"y\":0.055,\"radius\":0.042},\n"
            + "    {\"id\":\"Dpad\",\"type\":\"dpad\",\"x\":0.105,\"y\":0.335,\"radius\":0.105,\"deadzone\":0.22},\n"
            + "    {\"id\":\"leftStick\",\"type\":\"stick\",\"x\":0.135,\"y\":0.76,\"radius\":0.105,\"axes\":[0,1],\"deadzone\":0.10,\"click\":\"L3\"},\n"
            + "    {\"id\":\"rightStick\",\"type\":\"stick\",\"x\":0.865,\"y\":0.76,\"radius\":0.105,\"axes\":[2,3],\"deadzone\":0.10,\"click\":\"R3\"},\n"
            + "    {\"id\":\"Y\",\"type\":\"button\",\"key\":\"Y\",\"x\":0.885,\"y\":0.225,\"radius\":0.040},\n"
            + "    {\"id\":\"X\",\"type\":\"button\",\"key\":\"X\",\"x\":0.800,\"y\":0.335,\"radius\":0.040},\n"
            + "    {\"id\":\"B\",\"type\":\"button\",\"key\":\"B\",\"x\":0.962,\"y\":0.335,\"radius\":0.040},\n"
            + "    {\"id\":\"A\",\"type\":\"button\",\"key\":\"A\",\"x\":0.885,\"y\":0.445,\"radius\":0.040}\n"
            + "  ]\n}\n";

    /** Radius multiplier at which a held button is considered left behind and
     * is released, including after a long hold. */
    private static final float LEAVE_SCALE = 1.75f;
    /** Pixels of downward drag that take a held trigger from full pull to zero. */
    private static final float TRIGGER_TRAVEL_SCALE = 0.30f;
    private static final long DEFAULT_LONG_PRESS_MS = 400, DEFAULT_TAP_MS = 220;
    /** Soft-keyboard toggle: below the D-pad, clear of every JSON control
     * (verified by host-check/check_layout_geometry.py). Added to every layout
     * unless the file sets "keyboardButton": false. */
    static final String KEYBOARD_ID = "KB";
    static final float KEYBOARD_X = .105f, KEYBOARD_Y = .565f, KEYBOARD_R = .036f;

    /** Receives a tap on the keyboard button; implemented by the activity. */
    interface KeyboardHost { void toggleKeyboard(); boolean keyboardShown(); }
    private KeyboardHost keyboardHost;
    void setKeyboardHost(KeyboardHost host) { keyboardHost = host; invalidate(); }

    private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Path tmpPath = new Path();
    private final ArrayList<Control> controls = new ArrayList<>();
    private final Map<Integer, Pointer> pointers = new HashMap<>();
    private final Set<String> pressed = new HashSet<>();
    private final float density;
    private final boolean enabled;
    private Se64ConfigStore.TouchMode touchMode = Se64ConfigStore.TouchMode.AUTO;
    private float opacity = 0.55f;
    private boolean contextAdaptive = true;
    private int gameContextFlags;
    private final Map<String, Float> controlAlphas = new HashMap<>();
    private long lastAnimUptimeMs;
    private boolean physicalGamepadPresent;
    private float unit;
    // The headless profile starts at 1920x1080; frame-ring dimensions replace
    // this as soon as the first native frame is available.
    private int frameWidth = 1920, frameHeight = 1080;
    private int inputGeneration;
    // Not a visible hit zone: unused right-half space acts as a floating
    // look stick after a drag. Visible controls keep precedence; taps/holds
    // retain their menu mouse behavior. One owner for both right-stick forms.
    private final Control lookControl = new Control("look", "look", 0, 0, .105f,
            0, 2, 3, .10f, 0, 0);
    private int mouseHeld;
    private final Map<Integer, Integer> keyHolds = new HashMap<>();

    void setGuestFrameSize(int width, int height) {
        if (width > 0 && height > 0) { frameWidth = width; frameHeight = height; }
    }

    private float clickSlop;
    private long longPressMs = DEFAULT_LONG_PRESS_MS;
    private long tapMs = DEFAULT_TAP_MS;

    private final File layoutFile;
    private boolean layoutEditMode;
    private Control editSelected;
    private Control editDragging;
    private float editDragOffX, editDragOffY;
    private Runnable onLayoutEditExit;

    Se64TouchControls(Context context, File layoutFile) {
        super(context);
        this.layoutFile = layoutFile;
        density = getResources().getDisplayMetrics().density;
        clickSlop = 14f * density;
        setLayerType(View.LAYER_TYPE_HARDWARE, null);
        Layout layout = loadLayout(layoutFile);
        enabled = layout.enabled;
        controls.addAll(layout.controls);
        setVisibility(enabled ? View.VISIBLE : View.GONE);
        setFocusable(false);
    }

    /** Interactive Touch-Layout-Editor (nt85): drag any control, resize with -/+, reset or save. */
    void setLayoutEditMode(boolean edit, Runnable onExit) {
        if (this.layoutEditMode == edit) return;
        this.layoutEditMode = edit;
        this.onLayoutEditExit = onExit;
        this.editDragging = null;
        this.editSelected = edit && !controls.isEmpty() ? controls.get(controls.size() - 1) : null;
        clearPointers();
        if (edit) {
            setVisibility(View.VISIBLE);
            if (unit <= 0 && getWidth() > 0 && getHeight() > 0) {
                unit = Math.min(getWidth(), getHeight());
            }
            bringToFront();
        } else {
            applyEffectiveVisibility();
        }
        invalidate();
    }

    boolean isLayoutEditMode() { return layoutEditMode; }

    private void saveCurrentLayoutToDisk() {
        if (layoutFile == null) return;
        try {
            JSONObject root = new JSONObject();
            root.put("version", 1);
            root.put("preset", "custom-v1");
            root.put("enabled", true);
            root.put("longPressMs", longPressMs);
            root.put("tapMs", tapMs);
            boolean hasKb = false;
            JSONArray arr = new JSONArray();
            for (Control c : controls) {
                if ("keyboard".equals(c.type)) { hasKb = true; continue; }
                JSONObject o = new JSONObject();
                o.put("id", c.id);
                o.put("type", c.type);
                o.put("x", Math.round(c.x * 1000.0) / 1000.0);
                o.put("y", Math.round(c.y * 1000.0) / 1000.0);
                o.put("radius", Math.round(c.radius * 1000.0) / 1000.0);
                if (c.deadzone > 0f) o.put("deadzone", Math.round(c.deadzone * 1000.0) / 1000.0);
                if (c.longMs >= 0) o.put("longMs", c.longMs);
                if ("stick".equals(c.type)) {
                    JSONArray ax = new JSONArray();
                    ax.put(c.axisX); ax.put(c.axisY);
                    o.put("axes", ax);
                    if (c.clickKey != 0) o.put("click", keyName(c.clickKey));
                } else if ("trigger".equals(c.type)) {
                    o.put("axis", c.axisX);
                } else if ("button".equals(c.type)) {
                    o.put("key", keyName(c.key));
                }
                arr.put(o);
            }
            root.put("keyboardButton", hasKb);
            root.put("controls", arr);
            byte[] bytes = (root.toString(2) + "\n").getBytes(StandardCharsets.UTF_8);
            Se64ConfigStore.atomicWrite(layoutFile, bytes);
        } catch (Exception e) {
            Log.w(TAG, "saveCurrentLayoutToDisk failed: " + e);
        }
    }

    private void resetLayoutToDefault() {
        Layout def = defaults();
        controls.clear();
        controls.addAll(def.controls);
        editSelected = controls.isEmpty() ? null : controls.get(controls.size() - 1);
        editDragging = null;
        if (layoutFile != null) {
            try {
                Se64ConfigStore.atomicWrite(layoutFile, DEFAULT_LAYOUT.getBytes(StandardCharsets.UTF_8));
            } catch (Exception ignore) {}
        }
        invalidate();
    }

    private static String keyName(int keycode) {
        switch (keycode) {
            case android.view.KeyEvent.KEYCODE_BUTTON_A: return "A";
            case android.view.KeyEvent.KEYCODE_BUTTON_B: return "B";
            case android.view.KeyEvent.KEYCODE_BUTTON_X: return "X";
            case android.view.KeyEvent.KEYCODE_BUTTON_Y: return "Y";
            case android.view.KeyEvent.KEYCODE_BUTTON_L1: return "LB";
            case android.view.KeyEvent.KEYCODE_BUTTON_R1: return "RB";
            case android.view.KeyEvent.KEYCODE_BUTTON_THUMBL: return "L3";
            case android.view.KeyEvent.KEYCODE_BUTTON_THUMBR: return "R3";
            case android.view.KeyEvent.KEYCODE_BUTTON_SELECT: return "BACK";
            case android.view.KeyEvent.KEYCODE_BUTTON_START: return "START";
            default: return "A";
        }
    }

    boolean touchEnabled() { return enabled && touchMode != Se64ConfigStore.TouchMode.OFF; }

    /* Graphics & mode control: OFF disables completely; AUTO hides whenever a physical
       gamepad is present or active; ON keeps the Skyrim-styled controls visible. */
    private boolean padHidden;

    void setTouchMode(Se64ConfigStore.TouchMode mode) {
        this.touchMode = mode != null ? mode : Se64ConfigStore.TouchMode.AUTO;
        applyEffectiveVisibility();
    }

    Se64ConfigStore.TouchMode getTouchMode() { return touchMode; }

    void setOpacityPercent(int pct) {
        int clamped = Math.max(25, Math.min(95, pct));
        this.opacity = clamped / 100f;
        invalidate();
    }

    int getOpacityPercent() { return Math.round(opacity * 100f); }

    void setContextAdaptive(boolean adaptive) {
        if (this.contextAdaptive == adaptive) return;
        this.contextAdaptive = adaptive;
        releaseInactiveControls();
        lastAnimUptimeMs = SystemClock.uptimeMillis();
        invalidate();
    }

    boolean isContextAdaptive() { return contextAdaptive; }

    void setGameContext(int ctxFlags) {
        if (this.gameContextFlags == ctxFlags) return;
        this.gameContextFlags = ctxFlags;
        releaseInactiveControls();
        lastAnimUptimeMs = SystemClock.uptimeMillis();
        invalidate();
    }

    int getGameContext() { return gameContextFlags; }

    private void releaseInactiveControls() {
        if (pointers.isEmpty()) return;
        for (Pointer p : new ArrayList<>(pointers.values())) {
            if (p.cancelled || p.control == null) continue;
            if (p.control == lookControl) {
                if (!allowLookDrag()) {
                    releaseControl(p, p.control);
                    p.cancelled = true;
                }
            } else if (targetWeight(p.control) <= 0.05f) {
                cancelLongPress(p);
                releaseControl(p, p.control);
                p.cancelled = true;
            }
        }
    }

    private boolean isCtxValid() {
        return contextAdaptive && (gameContextFlags & Se64SkseUiShmBridge.CTX_VALID) != 0;
    }

    private boolean allowLookDrag() {
        if (!isCtxValid()) return true;
        return (gameContextFlags & (Se64SkseUiShmBridge.CTX_IN_WORLD
                | Se64SkseUiShmBridge.CTX_MAP
                | Se64SkseUiShmBridge.CTX_TEXT_INPUT)) != 0;
    }

    private float targetWeight(Control c) {
        if (!isCtxValid()) return 1f;
        int f = gameContextFlags;
        String id = c.id;
        if ((f & Se64SkseUiShmBridge.CTX_MAIN_MENU) != 0) {
            return (id.equals("Dpad") || id.equals("A") || id.equals("B")) ? 1f : 0f;
        }
        if ((f & Se64SkseUiShmBridge.CTX_LOADING) != 0) return 0f;
        if ((f & Se64SkseUiShmBridge.CTX_DIALOGUE) != 0) {
            return (id.equals("Dpad") || id.equals("A") || id.equals("B")) ? 1f : 0f;
        }
        if ((f & Se64SkseUiShmBridge.CTX_LOCKPICK) != 0) {
            return (id.equals("leftStick") || id.equals("rightStick") || id.equals("B")) ? 1f : 0f;
        }
        if ((f & Se64SkseUiShmBridge.CTX_MAP) != 0) {
            if (id.equals("leftStick") || id.equals("rightStick")
                    || id.equals("LT") || id.equals("RT")
                    || id.equals("A") || id.equals("B") || id.equals("X") || id.equals("Y")) return 1f;
            if (id.equals("Dpad")) return 0.45f;
            return 0f;
        }
        if ((f & Se64SkseUiShmBridge.CTX_TEXT_INPUT) != 0) {
            /* RaceMenu / character creation & text-input menus need LT/RT (categories),
             * X (Done), Y (presets/options), LB/RB, rightStick (rotate character), plus Dpad/A/B/Tast. */
            if (id.equals(KEYBOARD_ID) || id.equals("Dpad")
                    || id.equals("A") || id.equals("B") || id.equals("X") || id.equals("Y")
                    || id.equals("LT") || id.equals("RT") || id.equals("LB") || id.equals("RB")) return 1f;
            if (id.equals("rightStick")) return 0.72f;
            return 0f;
        }
        if ((f & Se64SkseUiShmBridge.CTX_INVENTORY) != 0) {
            if (id.equals("Dpad") || id.equals("leftStick")
                    || id.equals("A") || id.equals("B") || id.equals("X") || id.equals("Y")
                    || id.equals("LB") || id.equals("RB") || id.equals("LT") || id.equals("RT")) return 1f;
            return 0f;
        }
        if ((f & Se64SkseUiShmBridge.CTX_IN_WORLD) != 0) {
            boolean combat = (f & Se64SkseUiShmBridge.CTX_WEAPON_DRAWN) != 0;
            boolean sneak = (f & Se64SkseUiShmBridge.CTX_SNEAKING) != 0;
            if (id.equals(KEYBOARD_ID)) return 0f;
            if (id.equals("LT") || id.equals("RT")) return combat ? 1f : 0.50f;
            if (id.equals("Back")) return combat ? 0f : 0.78f;
            if (id.equals("Start")) return 0.82f;
            if (id.equals("rightStick")) return 0.62f;
            if (id.equals("L3")) return sneak ? 1f : 0.85f;
            if (id.equals("R3")) return 0.80f;
            return 1f;
        }
        /* Unknown menu fallback: keep standard navigation clear */
        if (id.equals("Dpad") || id.equals("leftStick")
                || id.equals("A") || id.equals("B") || id.equals("X") || id.equals("Y")
                || id.equals("LB") || id.equals("RB") || id.equals("Start")) return 1f;
        return 0f;
    }

    private boolean isHighlightedControl(Control c) {
        if (!isCtxValid()) return false;
        int f = gameContextFlags;
        if ((f & Se64SkseUiShmBridge.CTX_TEXT_INPUT) != 0
                && (c.id.equals(KEYBOARD_ID) || c.id.equals("LT") || c.id.equals("RT") || c.id.equals("X"))) {
            return true;
        }
        if ((f & Se64SkseUiShmBridge.CTX_IN_WORLD) != 0) {
            if ((f & Se64SkseUiShmBridge.CTX_WEAPON_DRAWN) != 0
                    && (c.id.equals("LT") || c.id.equals("RT"))) return true;
            if ((f & Se64SkseUiShmBridge.CTX_SNEAKING) != 0 && c.id.equals("L3")) return true;
        }
        return false;
    }

    private String contextMicroLabel(Control c) {
        boolean de = Se64I18n.isGerman(getContext());
        int f = isCtxValid() ? gameContextFlags : 0;
        boolean textInput = (f & Se64SkseUiShmBridge.CTX_TEXT_INPUT) != 0;
        boolean mainOrInv = (f & (Se64SkseUiShmBridge.CTX_MAIN_MENU | Se64SkseUiShmBridge.CTX_INVENTORY
                | Se64SkseUiShmBridge.CTX_TEXT_INPUT)) != 0;
        boolean dialogue = (f & Se64SkseUiShmBridge.CTX_DIALOGUE) != 0;
        boolean map = (f & Se64SkseUiShmBridge.CTX_MAP) != 0;
        boolean lockpick = (f & Se64SkseUiShmBridge.CTX_LOCKPICK) != 0;
        boolean weapon = (f & Se64SkseUiShmBridge.CTX_WEAPON_DRAWN) != 0;
        boolean sneak = (f & Se64SkseUiShmBridge.CTX_SNEAKING) != 0;
        switch (c.id) {
            case "A":
                if (map) return de ? "Reisen" : "Travel";
                if (dialogue || mainOrInv) return de ? "W\u00E4hlen" : "Select";
                return de ? "Aktiv." : "Use";
            case "B":
                if (mainOrInv || dialogue || map || lockpick) return de ? "Zur\u00FCck" : "Back";
                return de ? "Men\u00FC" : "Menu";
            case "X":
                if (textInput) return de ? "Fertig" : "Done";
                if (map) return de ? "Lokal" : "Local";
                if (mainOrInv) return de ? "Aktion" : "Action";
                return weapon ? (de ? "Einst." : "Sheath") : (de ? "Waffe" : "Draw");
            case "Y":
                if (textInput) return "Option";
                if (map) return "Quest";
                if (mainOrInv) return de ? "Favorit" : "Fav";
                return de ? "Sprung" : "Jump";
            case "RT":
                if (textInput) return de ? "Kat. \u2192" : "Cat. \u2192";
                if (map) return "Zoom +";
                if (mainOrInv) return de ? "Rechts" : "Right";
                return de ? "Angriff" : "Attack";
            case "LT":
                if (textInput) return de ? "\u2190 Kat." : "\u2190 Cat.";
                if (map) return "Zoom -";
                if (mainOrInv) return de ? "Links" : "Left";
                return "Block";
            case "RB":
                return mainOrInv ? "Tab \u2192" : (de ? "Schrei" : "Shout");
            case "LB":
                return mainOrInv ? "\u2190 Tab" : "Sprint";
            case "L3":
                return sneak ? (de ? "Aktiv" : "Sneak") : (de ? "Schleich." : "Sneak");
            case "R3":
                return de ? "Ansicht" : "POV";
            case "Start":
                return "Pause";
            case "Back":
                return de ? "Warten" : "Wait";
            case KEYBOARD_ID:
                return de ? "Tast." : "Keys";
            case "leftStick":
                return lockpick ? (de ? "Dietrich" : "Pick") : (de ? "Gehen" : "Move");
            case "rightStick":
                if (textInput) return de ? "Drehen" : "Rotate";
                return lockpick ? (de ? "Schloss" : "Lock") : (de ? "Blick" : "Look");
            default:
                return c.id;
        }
    }

    void setPhysicalGamepadPresent(boolean present) {
        if (this.physicalGamepadPresent == present) return;
        this.physicalGamepadPresent = present;
        applyEffectiveVisibility();
    }

    boolean isPhysicalGamepadPresent() { return physicalGamepadPresent; }

    void setPadHidden(boolean hidden) {
        if (touchMode == Se64ConfigStore.TouchMode.ON && hidden) return;
        if (touchMode == Se64ConfigStore.TouchMode.OFF) {
            if (!padHidden) { padHidden = true; cancelTouchState(); }
            return;
        }
        if (touchMode == Se64ConfigStore.TouchMode.AUTO && physicalGamepadPresent && !hidden) {
            /* Keep virtual controller hidden when a real physical gamepad is attached. */
            return;
        }
        if (padHidden == hidden) return;
        padHidden = hidden;
        if (padHidden) cancelTouchState();
        invalidate();
    }

    private void applyEffectiveVisibility() {
        if (!enabled || touchMode == Se64ConfigStore.TouchMode.OFF) {
            padHidden = true;
            cancelTouchState();
            setVisibility(View.GONE);
            TouchGamepad.setEnabled(false);
            return;
        }
        setVisibility(View.VISIBLE);
        if (touchMode == Se64ConfigStore.TouchMode.ON) {
            padHidden = false;
            TouchGamepad.setEnabled(true);
        } else {
            /* AUTO: hide while a physical gamepad is connected */
            padHidden = physicalGamepadPresent;
            if (padHidden) cancelTouchState();
            TouchGamepad.setEnabled(!padHidden);
        }
        invalidate();
    }

    void cancelTouchState() {
        clearPointers();
        invalidate();
    }

    @Override protected void onSizeChanged(int w, int h, int oldw, int oldh) {
        if (oldw > 0 && oldh > 0 && (oldw != w || oldh != h)) cancelTouchState();
        unit = Math.min(w, h);
        clickSlop = Math.max(12f * density, unit * 0.018f);
    }

    private int scaleAlpha(int argb, float mult) {
        int a = (argb >>> 24) & 0xFF;
        int na = Math.max(0, Math.min(255, Math.round(a * mult)));
        return (na << 24) | (argb & 0x00FFFFFF);
    }

    @Override protected void onDraw(Canvas canvas) {
        super.onDraw(canvas);
        if (unit <= 0) {
            if (getWidth() > 0 && getHeight() > 0) unit = Math.min(getWidth(), getHeight());
            else return;
        }
        if (!layoutEditMode && (!enabled || padHidden || touchMode == Se64ConfigStore.TouchMode.OFF)) return;
        long now = SystemClock.uptimeMillis();
        float step = lastAnimUptimeMs == 0L ? 1f : Math.min(1f, Math.max(0.05f, (now - lastAnimUptimeMs) / 180f));
        lastAnimUptimeMs = now;
        boolean animating = false;
        for (Control c : controls) {
            float target = targetWeight(c);
            Float prev = controlAlphas.get(c.id);
            float cur = prev != null ? prev : target;
            if (Math.abs(cur - target) > 0.015f) {
                cur = cur < target ? Math.min(target, cur + step) : Math.max(target, cur - step);
                animating = true;
            } else {
                cur = target;
            }
            controlAlphas.put(c.id, cur);
            if (layoutEditMode) {
                drawControl(canvas, c, 1.0f);
                drawEditRing(canvas, c);
            } else if (cur > 0.02f) {
                drawControl(canvas, c, cur);
            }
        }
        if (layoutEditMode) {
            drawEditToolbar(canvas);
            return;
        }
        if (animating) postInvalidateOnAnimation();
        for (Pointer p : pointers.values()) if (p.control == lookControl && !p.cancelled && p.dragged) {
            float r = lookControl.radius * unit;
            float op = Math.min(1f, opacity + 0.15f);
            paint.setStyle(Paint.Style.STROKE);
            paint.setStrokeWidth(Math.max(1.2f * density, r * 0.025f));
            paint.setColor(scaleAlpha(0xA0AEB4BC, op));
            canvas.drawCircle(p.startX, p.startY, r, paint);
            paint.setStyle(Paint.Style.FILL);
            paint.setColor(scaleAlpha(0xCCD8BC7A, op));
            Se64SkyrimTheme.drawDiamond(canvas, p.startX + p.axisX * r * 0.62f,
                    p.startY + p.axisY * r * 0.62f, r * 0.22f, paint);
        }
    }

    private void drawControl(Canvas canvas, Control c, float weight) {
        float cx = c.x * getWidth(), cy = c.y * getHeight(), r = c.radius * unit;
        boolean down = pressed.contains(c.id)
                || (c.type.equals("keyboard") && keyboardHost != null && keyboardHost.keyboardShown());
        boolean hi = isHighlightedControl(c);
        float baseOp = down ? Math.min(1f, opacity + 0.36f) : (hi ? Math.min(1f, opacity + 0.16f) : opacity);
        float op = baseOp * weight;
        if (op <= 0.01f) return;
        if (c.type.equals("dpad")) { drawDpad(canvas, c, cx, cy, r, op); return; }
        if (c.type.equals("stick")) { drawStick(canvas, c, cx, cy, r, down, op); return; }

        boolean octagonal = c.type.equals("trigger") || c.type.equals("keyboard")
                || c.id.equals("LB") || c.id.equals("RB") || c.id.equals("Start") || c.id.equals("Back");

        if (octagonal) {
            buildOctagon(tmpPath, cx, cy, r);
        } else {
            tmpPath.reset();
            tmpPath.addCircle(cx, cy, r, Path.Direction.CW);
        }

        /* Smoked obsidian base (high legibility against bright sky & snow) */
        paint.setStyle(Paint.Style.FILL);
        int fillCol = down ? 0xE62E2416 : (hi ? 0xD8221B10 : 0xCC07090D);
        paint.setColor(scaleAlpha(fillCol, op));
        canvas.drawPath(tmpPath, paint);

        /* Clipped analog pull fill for LT/RT */
        if (c.type.equals("trigger")) {
            float pull = 0f;
            for (Pointer p : pointers.values()) if (!p.cancelled && p.control == c) { pull = p.pull; break; }
            if (pull > 0.01f) {
                canvas.save();
                canvas.clipPath(tmpPath);
                paint.setStyle(Paint.Style.FILL);
                paint.setColor(scaleAlpha(0xB8C5A45A, Math.min(1f, op + 0.15f)));
                canvas.drawRect(cx - r, cy + r - 2f * r * pull, cx + r, cy + r, paint);
                canvas.restore();
            }
        }

        /* Outer forged-iron / antique-gold hairline */
        paint.setStyle(Paint.Style.STROKE);
        paint.setStrokeWidth(Math.max(1.2f * density, r * (hi ? 0.052f : 0.042f)));
        paint.setColor(scaleAlpha(down ? 0xF5E0C686 : (hi ? 0xE8C8A963 : 0xCC9FA6B0), op));
        canvas.drawPath(tmpPath, paint);

        /* Delicate inner bezel ring */
        paint.setStrokeWidth(Math.max(0.8f * density, r * 0.020f));
        paint.setColor(scaleAlpha(down ? 0xA8D8BC7A : (hi ? 0x80C8A963 : 0x558A9098), op));
        if (octagonal) {
            buildOctagon(tmpPath, cx, cy, r * 0.84f);
            canvas.drawPath(tmpPath, paint);
        } else {
            canvas.drawCircle(cx, cy, r * 0.84f, paint);
        }

        int glyphColor = scaleAlpha(down ? 0xFFF8F2E6 : (hi ? 0xFFF0DCAC : 0xE8E2DDD4), op);
        int subColor = scaleAlpha(down ? 0xFFEAD49E : (hi ? 0xFFD8BC7A : 0xC4B8B4AA), op);
        String micro = contextMicroLabel(c);

        /* Face buttons (A/B/X/Y): Nordic diamond studs + crisp engraved letter + contextual micro-label */
        if (c.id.length() == 1 && "ABXY".indexOf(c.id.charAt(0)) >= 0) {
            paint.setStyle(Paint.Style.FILL);
            paint.setColor(scaleAlpha(down ? 0xEED8BC7A : 0x88AEB4BC, op));
            float dr = Math.max(1.6f * density, r * 0.068f);
            Se64SkyrimTheme.drawDiamond(canvas, cx, cy - r * 0.84f, dr, paint);
            Se64SkyrimTheme.drawDiamond(canvas, cx, cy + r * 0.84f, dr, paint);

            paint.setTypeface(Typeface.create(Typeface.SERIF, Typeface.BOLD));
            paint.setTextAlign(Paint.Align.CENTER);
            paint.setTextSize(Math.max(10f * density, r * 0.56f));
            paint.setColor(glyphColor);
            canvas.drawText(c.id, cx, cy + r * 0.06f, paint);

            paint.setTypeface(Typeface.create(Typeface.SANS_SERIF, Typeface.BOLD));
            paint.setTextSize(Math.max(7.2f * density, r * 0.24f));
            paint.setColor(subColor);
            canvas.drawText(micro, cx, cy + r * 0.48f, paint);
            return;
        }

        /* Action buttons & triggers: Skyrim vector icon + contextual micro-label */
        if (drawSkyrimActionIcon(canvas, c.id, cx, cy - r * 0.14f, r * 0.42f, glyphColor, hi || down)) {
            paint.setStyle(Paint.Style.FILL);
            paint.setTypeface(Typeface.create(Typeface.SANS_SERIF, Typeface.BOLD));
            paint.setTextAlign(Paint.Align.CENTER);
            paint.setTextSize(Math.max(7.0f * density, r * 0.245f));
            paint.setColor(subColor);
            canvas.drawText(micro, cx, cy + r * 0.54f, paint);
        } else {
            paint.setStyle(Paint.Style.FILL);
            paint.setTypeface(Typeface.create(Typeface.SERIF, Typeface.BOLD));
            paint.setTextAlign(Paint.Align.CENTER);
            paint.setTextSize(Math.max(9.5f * density, r * (c.id.length() > 2 ? 0.42f : 0.56f)));
            paint.setColor(glyphColor);
            canvas.drawText(c.id, cx, cy + paint.getTextSize() * 0.35f, paint);
        }
    }

    /** Draws intuitive Skyrim-native vector icons for triggers, shoulders, sneak, camera, wait & pause. */
    private boolean drawSkyrimActionIcon(Canvas canvas, String id, float cx, float cy, float s,
                                         int color, boolean accent) {
        float sw = Math.max(1.3f * density, s * 0.14f);
        paint.setColor(color);
        paint.setStrokeCap(Paint.Cap.ROUND);
        paint.setStrokeJoin(Paint.Join.ROUND);
        switch (id) {
            case "RT": { /* Nord sword (attack / right hand) */
                paint.setStyle(Paint.Style.STROKE);
                paint.setStrokeWidth(sw);
                canvas.drawLine(cx - s * 0.55f, cy + s * 0.55f, cx + s * 0.62f, cy - s * 0.62f, paint);
                canvas.drawLine(cx - s * 0.42f, cy + s * 0.02f, cx - s * 0.02f, cy + s * 0.42f, paint);
                paint.setStyle(Paint.Style.FILL);
                Se64SkyrimTheme.drawDiamond(canvas, cx - s * 0.56f, cy + s * 0.56f, sw * 0.9f, paint);
                return true;
            }
            case "LT": { /* Nordic heater shield (block / left hand) */
                tmpPath.reset();
                tmpPath.moveTo(cx, cy - s * 0.68f);
                tmpPath.lineTo(cx + s * 0.56f, cy - s * 0.44f);
                tmpPath.lineTo(cx + s * 0.48f, cy + s * 0.16f);
                tmpPath.lineTo(cx, cy + s * 0.72f);
                tmpPath.lineTo(cx - s * 0.48f, cy + s * 0.16f);
                tmpPath.lineTo(cx - s * 0.56f, cy - s * 0.44f);
                tmpPath.close();
                paint.setStyle(Paint.Style.STROKE);
                paint.setStrokeWidth(sw);
                canvas.drawPath(tmpPath, paint);
                canvas.drawLine(cx, cy - s * 0.48f, cx, cy + s * 0.48f, paint);
                return true;
            }
            case "RB": { /* Thu'um shout waves (3 expanding arcs) */
                paint.setStyle(Paint.Style.STROKE);
                paint.setStrokeWidth(sw);
                for (int i = 0; i < 3; i++) {
                    float rad = s * (0.26f + i * 0.24f);
                    canvas.drawArc(cx - s * 0.55f - rad, cy - rad,
                            cx - s * 0.55f + rad, cy + rad, -42f, 84f, false, paint);
                }
                paint.setStyle(Paint.Style.FILL);
                canvas.drawCircle(cx - s * 0.52f, cy, sw * 0.75f, paint);
                return true;
            }
            case "LB": { /* Sprint double chevrons */
                paint.setStyle(Paint.Style.STROKE);
                paint.setStrokeWidth(sw);
                for (int i = 0; i < 2; i++) {
                    float ox = (i == 0 ? -s * 0.26f : s * 0.18f);
                    tmpPath.reset();
                    tmpPath.moveTo(cx + ox - s * 0.24f, cy - s * 0.46f);
                    tmpPath.lineTo(cx + ox + s * 0.22f, cy);
                    tmpPath.lineTo(cx + ox - s * 0.24f, cy + s * 0.46f);
                    canvas.drawPath(tmpPath, paint);
                }
                return true;
            }
            case "L3": { /* Skyrim stealth eye (open when sneaking, half-closed otherwise) */
                float ey = accent ? s * 0.44f : s * 0.26f;
                tmpPath.reset();
                tmpPath.moveTo(cx - s * 0.72f, cy);
                tmpPath.quadTo(cx, cy - ey * 1.45f, cx + s * 0.72f, cy);
                tmpPath.quadTo(cx, cy + ey * 1.45f, cx - s * 0.72f, cy);
                tmpPath.close();
                paint.setStyle(Paint.Style.STROKE);
                paint.setStrokeWidth(sw);
                canvas.drawPath(tmpPath, paint);
                paint.setStyle(Paint.Style.FILL);
                canvas.drawCircle(cx, cy, Math.max(sw * 0.85f, ey * 0.48f), paint);
                return true;
            }
            case "R3": { /* 1st/3rd person camera viewfinder */
                paint.setStyle(Paint.Style.STROKE);
                paint.setStrokeWidth(sw);
                canvas.drawRect(cx - s * 0.58f, cy - s * 0.34f, cx + s * 0.58f, cy + s * 0.44f, paint);
                canvas.drawLine(cx - s * 0.24f, cy - s * 0.34f, cx - s * 0.14f, cy - s * 0.54f, paint);
                canvas.drawLine(cx - s * 0.14f, cy - s * 0.54f, cx + s * 0.14f, cy - s * 0.54f, paint);
                canvas.drawLine(cx + s * 0.14f, cy - s * 0.54f, cx + s * 0.24f, cy - s * 0.34f, paint);
                canvas.drawCircle(cx, cy + s * 0.05f, s * 0.20f, paint);
                return true;
            }
            case "Start": { /* 3 Skyrim carved menu bars */
                paint.setStyle(Paint.Style.STROKE);
                paint.setStrokeWidth(sw);
                float hw = s * 0.54f;
                canvas.drawLine(cx - hw, cy - s * 0.36f, cx + hw, cy - s * 0.36f, paint);
                canvas.drawLine(cx - hw, cy, cx + hw, cy, paint);
                canvas.drawLine(cx - hw, cy + s * 0.36f, cx + hw, cy + s * 0.36f, paint);
                return true;
            }
            case "Back": { /* Hourglass (wait) */
                paint.setStyle(Paint.Style.STROKE);
                paint.setStrokeWidth(sw);
                float hw = s * 0.44f, hh = s * 0.56f;
                canvas.drawLine(cx - hw, cy - hh, cx + hw, cy - hh, paint);
                canvas.drawLine(cx - hw, cy + hh, cx + hw, cy + hh, paint);
                canvas.drawLine(cx - hw * 0.85f, cy - hh, cx + hw * 0.85f, cy + hh, paint);
                canvas.drawLine(cx + hw * 0.85f, cy - hh, cx - hw * 0.85f, cy + hh, paint);
                return true;
            }
            case KEYBOARD_ID: { /* Compact keyboard grid */
                paint.setStyle(Paint.Style.STROKE);
                paint.setStrokeWidth(sw * 0.9f);
                canvas.drawRect(cx - s * 0.64f, cy - s * 0.42f, cx + s * 0.64f, cy + s * 0.42f, paint);
                paint.setStyle(Paint.Style.FILL);
                for (int rIdx = 0; rIdx < 2; rIdx++) {
                    float ky = cy - s * 0.16f + rIdx * s * 0.24f;
                    for (int cIdx = -2; cIdx <= 2; cIdx++) {
                        canvas.drawCircle(cx + cIdx * s * 0.22f, ky, sw * 0.48f, paint);
                    }
                }
                canvas.drawRect(cx - s * 0.34f, cy + s * 0.24f, cx + s * 0.34f, cy + s * 0.32f, paint);
                return true;
            }
            default:
                return false;
        }
    }

    private void drawStick(Canvas canvas, Control c, float cx, float cy, float r, boolean down, float op) {
        /* Compass-rose outer basin */
        paint.setStyle(Paint.Style.FILL);
        paint.setColor(scaleAlpha(0x8807080B, op));
        canvas.drawCircle(cx, cy, r, paint);

        paint.setStyle(Paint.Style.STROKE);
        paint.setStrokeWidth(Math.max(1.2f * density, r * 0.028f));
        paint.setColor(scaleAlpha(down ? 0xE0C5A45A : 0xB0989FA8, op));
        canvas.drawCircle(cx, cy, r, paint);

        paint.setStrokeWidth(Math.max(0.8f * density, r * 0.014f));
        paint.setColor(scaleAlpha(0x48989FA8, op));
        canvas.drawCircle(cx, cy, r * 0.72f, paint);

        /* 4 cardinal Nordic compass ticks (N/E/S/W) */
        paint.setStyle(Paint.Style.FILL);
        paint.setColor(scaleAlpha(down ? 0xCCD8BC7A : 0x80AEB4BC, op));
        float tickR = Math.max(2.0f * density, r * 0.045f);
        float tickDist = r * 0.86f;
        Se64SkyrimTheme.drawDiamond(canvas, cx, cy - tickDist, tickR, paint);
        Se64SkyrimTheme.drawDiamond(canvas, cx, cy + tickDist, tickR, paint);
        Se64SkyrimTheme.drawDiamond(canvas, cx - tickDist, cy, tickR, paint);
        Se64SkyrimTheme.drawDiamond(canvas, cx + tickDist, cy, tickR, paint);

        /* Floating thumb puck */
        float dx = 0, dy = 0;
        for (Pointer p : pointers.values()) if (!p.cancelled && p.control == c) {
            dx = p.axisX * r * 0.62f;
            dy = p.axisY * r * 0.62f;
            break;
        }
        float px = cx + dx, py = cy + dy, pr = r * 0.42f;
        paint.setStyle(Paint.Style.FILL);
        paint.setColor(scaleAlpha(down ? 0xE02D2416 : 0xCC111318, op));
        canvas.drawCircle(px, py, pr, paint);

        paint.setStyle(Paint.Style.STROKE);
        paint.setStrokeWidth(Math.max(1.3f * density, pr * 0.075f));
        paint.setColor(scaleAlpha(down ? 0xF5D8BC7A : 0xCCAEB4BC, op));
        canvas.drawCircle(px, py, pr, paint);

        paint.setStyle(Paint.Style.FILL);
        paint.setTypeface(Typeface.create(Typeface.SERIF, Typeface.BOLD));
        paint.setTextAlign(Paint.Align.CENTER);
        String stickLabel = contextMicroLabel(c);
        paint.setTextSize(Math.max(8.5f * density, pr * 0.34f));
        paint.setColor(scaleAlpha(down ? 0xFFF5EFE2 : 0xC8DFDBD2, op));
        canvas.drawText(stickLabel, px, py + paint.getTextSize() * 0.35f, paint);
    }

    private void drawDpad(Canvas canvas, Control c, float cx, float cy, float r, float op) {
        boolean down = pressed.contains(c.id);
        /* Carved dark-stone compass disc */
        paint.setStyle(Paint.Style.FILL);
        paint.setColor(scaleAlpha(0x8807080B, op));
        canvas.drawCircle(cx, cy, r, paint);

        paint.setStyle(Paint.Style.STROKE);
        paint.setStrokeWidth(Math.max(1.2f * density, r * 0.028f));
        paint.setColor(scaleAlpha(down ? 0xD8C5A45A : 0xA8969DA6, op));
        canvas.drawCircle(cx, cy, r, paint);

        /* 4 Skyrim tapered directional diamond petals (Up/Down/Left/Right) */
        int[][] dirs = {
                {0, -1, android.view.KeyEvent.KEYCODE_DPAD_UP},
                {0, 1, android.view.KeyEvent.KEYCODE_DPAD_DOWN},
                {-1, 0, android.view.KeyEvent.KEYCODE_DPAD_LEFT},
                {1, 0, android.view.KeyEvent.KEYCODE_DPAD_RIGHT}
        };
        float inner = r * 0.24f, outer = r * 0.88f, mid = r * 0.56f, halfW = r * 0.21f;
        for (int[] d : dirs) {
            boolean lit = (c.liveMask & keyMask(d[2])) != 0;
            float dx = d[0], dy = d[1];
            float px = -dy, py = dx;
            tmpPath.reset();
            tmpPath.moveTo(cx + dx * outer, cy + dy * outer);
            tmpPath.lineTo(cx + dx * mid + px * halfW, cy + dy * mid + py * halfW);
            tmpPath.lineTo(cx + dx * inner, cy + dy * inner);
            tmpPath.lineTo(cx + dx * mid - px * halfW, cy + dy * mid - py * halfW);
            tmpPath.close();

            paint.setStyle(Paint.Style.FILL);
            paint.setColor(scaleAlpha(lit ? 0xE8C5A45A : 0xB814171D, lit ? Math.min(1f, op + 0.3f) : op));
            canvas.drawPath(tmpPath, paint);
            paint.setStyle(Paint.Style.STROKE);
            paint.setStrokeWidth(Math.max(1.0f * density, r * 0.022f));
            paint.setColor(scaleAlpha(lit ? 0xFFF5EFE2 : 0xB89CA3AC, op));
            canvas.drawPath(tmpPath, paint);
        }

        /* Hollow center Nordic diamond hub */
        paint.setStyle(Paint.Style.STROKE);
        paint.setStrokeWidth(Math.max(1.0f * density, r * 0.022f));
        paint.setColor(scaleAlpha(0xA0AEB4BC, op));
        Se64SkyrimTheme.drawHollowDiamond(canvas, cx, cy, r * 0.14f, paint);
    }

    private static void buildOctagon(Path out, float cx, float cy, float r) {
        float c = r * 0.42f;
        out.reset();
        out.moveTo(cx - c, cy - r);
        out.lineTo(cx + c, cy - r);
        out.lineTo(cx + r, cy - c);
        out.lineTo(cx + r, cy + c);
        out.lineTo(cx + c, cy + r);
        out.lineTo(cx - c, cy + r);
        out.lineTo(cx - r, cy + c);
        out.lineTo(cx - r, cy - c);
        out.close();
    }

    private float[] editBarRects() {
        float w = getWidth(), h = getHeight();
        float barW = Math.min(w * 0.72f, 440f * density);
        float barH = 44f * density;
        float left = (w - barW) * 0.5f;
        float top = Math.max(8f * density, h * 0.025f);
        return new float[]{left, top, left + barW, top + barH};
    }

    private void drawEditRing(Canvas canvas, Control c) {
        float cx = c.x * getWidth(), cy = c.y * getHeight(), r = c.radius * unit;
        boolean sel = (c == editSelected);
        paint.setStyle(Paint.Style.STROKE);
        paint.setStrokeWidth((sel ? 2.4f : 1.1f) * density);
        paint.setColor(sel ? 0xFFF2D28B : 0x88C8A963);
        canvas.drawCircle(cx, cy, r + 4f * density, paint);
    }

    private void drawEditToolbar(Canvas canvas) {
        float[] br = editBarRects();
        float left = br[0], top = br[1], right = br[2], bottom = br[3];
        float barW = right - left, cy = (top + bottom) * 0.5f;
        paint.setStyle(Paint.Style.FILL);
        paint.setColor(0xE80A0C12);
        canvas.drawRect(left, top, right, bottom, paint);
        paint.setStyle(Paint.Style.STROKE);
        paint.setStrokeWidth(1.5f * density);
        paint.setColor(0xFFC8A963);
        canvas.drawRect(left, top, right, bottom, paint);

        String selName = editSelected != null ? editSelected.id : "-";
        int sizePct = editSelected != null ? Math.round((editSelected.radius / 0.042f) * 100f) : 100;
        String doneLabel = Se64I18n.tr(getContext(), "Fertig", "Done");
        String[] labels = { selName + " (" + sizePct + "%)", "  -  ", "  +  ", "Reset", doneLabel };
        float[] fracs = { 0f, 0.36f, 0.49f, 0.62f, 0.80f, 1.0f };
        paint.setTextAlign(Paint.Align.CENTER);
        paint.setTypeface(Typeface.create(Typeface.SANS_SERIF, Typeface.BOLD));
        paint.setTextSize(12f * density);
        for (int i = 0; i < labels.length; i++) {
            float x0 = left + barW * fracs[i];
            float x1 = left + barW * fracs[i + 1];
            if (i > 0) {
                paint.setStyle(Paint.Style.STROKE);
                paint.setStrokeWidth(1f * density);
                paint.setColor(0x66C8A963);
                canvas.drawLine(x0, top + 6f * density, x0, bottom - 6f * density, paint);
            }
            if (i == 4) {
                paint.setStyle(Paint.Style.FILL);
                paint.setColor(0xCC3C2E14);
                canvas.drawRect(x0 + 2f * density, top + 2f * density, x1 - 2f * density, bottom - 2f * density, paint);
            }
            paint.setStyle(Paint.Style.FILL);
            paint.setColor(i == 4 ? 0xFFF5E6C4 : (i == 0 ? 0xFFD8BC7A : 0xFFEAE6DE));
            canvas.drawText(labels[i], (x0 + x1) * 0.5f, cy + 4.5f * density, paint);
        }
    }

    private boolean handleEditTouch(MotionEvent event) {
        int act = event.getActionMasked();
        float x = event.getX(), y = event.getY();
        float[] br = editBarRects();
        if (act == MotionEvent.ACTION_DOWN) {
            if (x >= br[0] && x <= br[2] && y >= br[1] && y <= br[3]) {
                float rel = (x - br[0]) / Math.max(1f, br[2] - br[0]);
                if (rel >= 0.36f && rel < 0.49f && editSelected != null) {
                    editSelected.radius = Math.max(0.028f, editSelected.radius - 0.006f);
                } else if (rel >= 0.49f && rel < 0.62f && editSelected != null) {
                    editSelected.radius = Math.min(0.17f, editSelected.radius + 0.006f);
                } else if (rel >= 0.62f && rel < 0.80f) {
                    resetLayoutToDefault();
                } else if (rel >= 0.80f) {
                    saveCurrentLayoutToDisk();
                    Runnable cb = onLayoutEditExit;
                    setLayoutEditMode(false, null);
                    if (cb != null) cb.run();
                }
                invalidate();
                return true;
            }
            Control best = null;
            float bestD = Float.MAX_VALUE;
            for (Control c : controls) {
                float cx = c.x * getWidth(), cy = c.y * getHeight();
                float r = Math.max(c.radius * unit * 1.25f, 28f * density);
                float d = distance(x, y, cx, cy);
                if (d <= r && d < bestD) { bestD = d; best = c; }
            }
            if (best != null) {
                editSelected = best;
                editDragging = best;
                editDragOffX = best.x * getWidth() - x;
                editDragOffY = best.y * getHeight() - y;
                invalidate();
            }
            return true;
        } else if (act == MotionEvent.ACTION_MOVE && editDragging != null) {
            float nx = (x + editDragOffX) / Math.max(1f, getWidth());
            float ny = (y + editDragOffY) / Math.max(1f, getHeight());
            editDragging.x = Math.max(0.04f, Math.min(0.96f, nx));
            editDragging.y = Math.max(0.04f, Math.min(0.96f, ny));
            invalidate();
            return true;
        } else if (act == MotionEvent.ACTION_UP || act == MotionEvent.ACTION_CANCEL) {
            editDragging = null;
            invalidate();
            return true;
        }
        return true;
    }

    @Override public boolean onTouchEvent(MotionEvent event) {
        if (layoutEditMode) return handleEditTouch(event);
        if (!enabled || touchMode == Se64ConfigStore.TouchMode.OFF) return false;
        if (padHidden && touchMode == Se64ConfigStore.TouchMode.AUTO && physicalGamepadPresent) {
            return false;
        }
        final int action = event.getActionMasked();
        final int index = event.getActionIndex();
        switch (action) {
            case MotionEvent.ACTION_DOWN:
            case MotionEvent.ACTION_POINTER_DOWN:
                beginPointer(event.getPointerId(index), event.getX(index), event.getY(index));
                invalidate();
                return true;
            case MotionEvent.ACTION_MOVE:
                for (int i = 0; i < event.getPointerCount(); i++)
                    movePointer(event.getPointerId(i), event.getX(i), event.getY(i));
                invalidate();
                return true;
            case MotionEvent.ACTION_UP:
            case MotionEvent.ACTION_POINTER_UP:
                endPointer(event.getPointerId(index), event.getX(index), event.getY(index));
                invalidate();
                return true;
            case MotionEvent.ACTION_CANCEL:
                clearPointers();
                invalidate();
                return true;
            default:
                return true;
        }
    }

    private void beginPointer(int id, float x, float y) {
        Control selected = hitControl(x, y);
        // One owner per control. Extra fingers on it are swallowed;
        // they must not overwrite the owner's axes or click through to menus.
        if (selected != null) for (Pointer active : pointers.values()) {
            if (!active.cancelled && (active.control == selected || sharesStick(active.control, selected))) {
                Pointer ignored = new Pointer(x, y, selected);
                ignored.cancelled = true;
                pointers.put(id, ignored);
                return;
            }
        }
        Pointer p = new Pointer(x, y, selected);
        pointers.put(id, p);
        if (isCanvas(selected)) { // Unclaimed taps become mouse clicks on release.
            scheduleLongPress(p, () -> {
                if (pointers.containsValue(p) && !p.cancelled && !p.dragged && mouseHeld == 0) {
                    if (clickMouse(p.startX, p.startY, 2)) { // hold = right mouse button
                        p.longFired = true;
                        performHapticFeedback(HapticFeedbackConstants.LONG_PRESS);
                    }
                }
            });
            return;
        }
        boolean alreadyHeld = pressed.contains(selected.id);
        pressed.add(selected.id);
        if (selected.type.equals("stick")) {
            if (!alreadyHeld) updateStick(selected, p, x, y);
        } else if (selected.type.equals("dpad")) {
            if (!alreadyHeld) updateDpad(selected, x, y);
        } else if (selected.type.equals("trigger")) {
            if (!alreadyHeld) TouchGamepad.axis(selected.axisX, 1f);
        } else {
            if (!alreadyHeld) sendButton(selected, true);
            scheduleLongPress(p, () -> {
                if (pointers.containsValue(p) && p.control == selected) {
                    p.longFired = true;
                    performHapticFeedback(HapticFeedbackConstants.LONG_PRESS);
                }
            });
        }
    }

    private void scheduleLongPress(Pointer p, Runnable action) {
        long delay = isCanvas(p.control) ? longPressMs : p.control.longMs;
        if (delay < 0) delay = longPressMs;
        if (delay <= 0) return;
        p.longPress = action;
        postDelayed(action, delay);
    }

    private void cancelLongPress(Pointer p) {
        if (p.longPress != null) { removeCallbacks(p.longPress); p.longPress = null; }
    }

    private void movePointer(int id, float x, float y) {
        Pointer p = pointers.get(id);
        if (p == null || p.cancelled) return;
        p.lastX = x; p.lastY = y;
        // Missing UP/CANCEL on an edge exit must not leave movement latched.
        if (!(x >= 0 && y >= 0 && x < getWidth() && y < getHeight())) {
            cancelLongPress(p);
            if (p.longFired && isCanvas(p.control)) clickMouse(p.startX, p.startY, 0);
            if (p.control != null) releaseControl(p, p.control);
            p.cancelled = true;
            return;
        }
        if (isCanvas(p.control)) {
            if (distance(p.startX, p.startY, x, y) > clickSlop) {
                p.dragged = true;
                cancelLongPress(p);
                if (p.longFired) { clickMouse(p.startX, p.startY, 0); p.longFired = false; }
            }
            if (p.control == lookControl && p.dragged) {
                float[] v = Se64TouchMap.lookVector(x-p.startX, y-p.startY, lookControl.radius*unit);
                p.axisX=v[0]; p.axisY=v[1];
                TouchGamepad.stick(2, 3, v[0], v[1]);
            }
            return;
        }
        if (p.control.type.equals("stick")) {
            updateStick(p.control, p, x, y);
        } else if (p.control.type.equals("dpad")) {
            updateDpad(p.control, x, y);
        } else if (p.control.type.equals("trigger")) {
            if (p.longFired) return; // locked at the value when the hold fired
            float pull = Se64TouchMap.triggerPull(p.startY, y, TRIGGER_TRAVEL_SCALE * unit);
            boolean another = false;
            for (Pointer other : pointers.values()) if (other != p && !other.cancelled && other.control == p.control) another = true;
            if (!another) { p.pull = pull; TouchGamepad.axis(p.control.axisX, 2f * pull - 1f); }
        } else if (distance(x, y, p.control.x * getWidth(), p.control.y * getHeight())
                > p.control.radius * unit * LEAVE_SCALE) {
            // Leaving the button releases it even after a long hold.
            releaseControl(p, p.control);
            p.cancelled = true;
            cancelLongPress(p);
        }
    }

    private void endPointer(int id, float x, float y) {
        Pointer p = pointers.remove(id);
        if (p == null) return;
        cancelLongPress(p);
        Control c = p.control;
        if (p.cancelled) return;
        if (isCanvas(c)) {
            if (c == lookControl) releaseControl(p, c);
            boolean tap = !p.dragged && distance(p.startX, p.startY, x, y) <= clickSlop;
            if (p.longFired) clickMouse(p.startX, p.startY, 0); // right click already down
            else if (tap) click(x, y);
            return;
        }
        releaseControl(p, c);
        if (c.type.equals("keyboard") && keyboardHost != null) { keyboardHost.toggleKeyboard(); invalidate(); return; }
        if (c.type.equals("stick") && c.clickKey != 0
                && Se64TouchMap.isTap(p.downMs, SystemClock.uptimeMillis(),
                        distance(p.startX, p.startY, x, y), clickSlop, tapMs)) {
            sendKey(c.clickKey, true); // tap on the stick = XInput thumb button
            later(() -> sendKey(c.clickKey, false), 90);
        }
    }

    /** Releases whatever the pointer holds: button, trigger, stick or d-pad. */
    private void releaseControl(Pointer p, Control c) {
        boolean another = false;
        for (Pointer other : pointers.values()) if (other != p && !other.cancelled && other.control == c) another = true;
        if (!another) {
            pressed.remove(c.id);
            if (c.type.equals("button")) sendButton(c, false);
            else if (c.type.equals("trigger")) TouchGamepad.axis(c.axisX, -1f);
            else if (c.type.equals("dpad")) setDpad(c, 0);
            else TouchGamepad.stick(c.axisX, c.axisY, 0f, 0f);
        }
    }

    private void clearPointers() {
        for (Pointer p : pointers.values()) cancelLongPress(p);
        inputGeneration++;
        pointers.clear();
        pressed.clear();
        keyHolds.clear();
        for (Control c : controls) c.liveMask = 0;
        if (mouseHeld != 0) SDLActivity.onNativeMouse(0,
                MotionEvent.ACTION_UP, 0, 0, false);
        mouseHeld = 0;
        TouchGamepad.reset();
    }

    private Control hitControl(float x, float y) {
        // Buttons and d-pads take precedence if a user overlaps them with a stick.
        for (int pass = 0; pass < 2; pass++) for (Control c : controls) {
            if (targetWeight(c) <= 0.05f) continue;
            boolean stick = c.type.equals("stick");
            if ((pass == 0) == stick) continue;
            float r = c.radius * unit * 1.22f;
            if (distance(x, y, c.x * getWidth(), c.y * getHeight()) <= r) return c;
        }
        if (allowLookDrag() && x >= getWidth()*.5f
                && Se64TouchMap.framePoint(x,y,getWidth(),getHeight(),frameWidth,frameHeight) != null)
            return lookControl;
        return null;
    }

    private static boolean isCanvas(Control c) { return c == null || c.type.equals("look"); }

    private static boolean sharesStick(Control a, Control b) {
        if (a == null || b == null) return false;
        if (!(a.type.equals("stick") || a.type.equals("look"))
                || !(b.type.equals("stick") || b.type.equals("look"))) return false;
        return a.axisX == b.axisX || a.axisX == b.axisY || a.axisY == b.axisX || a.axisY == b.axisY;
    }

    private void updateStick(Control c, Pointer p, float x, float y) {
        float r = c.radius * unit;
        float[] v = Se64TouchMap.stickVector(x - c.x * getWidth(), y - c.y * getHeight(), r, c.deadzone);
        p.axisX = v[0]; p.axisY = v[1];
        TouchGamepad.stick(c.axisX, c.axisY, v[0], v[1]);
    }

    private void updateDpad(Control c, float x, float y) {
        float r = c.radius * unit;
        setDpad(c, Se64TouchMap.dpadMask(x - c.x * getWidth(), y - c.y * getHeight(), r, c.deadzone));
    }

    /** Presses/releases the four d-pad keys so the diff is minimal. */
    private void setDpad(Control c, int mask) {
        int old = c.liveMask;
        if (old == mask) return;
        c.liveMask = mask;
        int[][] dirs = {{android.view.KeyEvent.KEYCODE_DPAD_UP, Se64TouchMap.BTN_DU},
                {android.view.KeyEvent.KEYCODE_DPAD_DOWN, Se64TouchMap.BTN_DD},
                {android.view.KeyEvent.KEYCODE_DPAD_LEFT, Se64TouchMap.BTN_DL},
                {android.view.KeyEvent.KEYCODE_DPAD_RIGHT, Se64TouchMap.BTN_DR}};
        for (int[] d : dirs) {
            boolean was = (old & d[1]) != 0, now = (mask & d[1]) != 0;
            if (was != now) sendKey(d[0], now);
        }
    }

    private void sendButton(Control c, boolean down) { if (c.key != 0) sendKey(c.key, down); }

    private void sendKey(int key, boolean down) {
        int before = keyHolds.containsKey(key) ? keyHolds.get(key) : 0;
        int after = down ? before + 1 : Math.max(0, before - 1);
        if (after == 0) keyHolds.remove(key); else keyHolds.put(key, after);
        if ((before == 0) != (after == 0)) TouchGamepad.button(key, after != 0);
    }

    private void later(Runnable action, long ms) {
        int generation = inputGeneration;
        postDelayed(() -> { if (inputGeneration == generation) action.run(); }, ms);
    }

    @Override protected void onDetachedFromWindow() {
        cancelTouchState();
        super.onDetachedFromWindow();
    }

    @Override public void onWindowFocusChanged(boolean focused) {
        super.onWindowFocusChanged(focused);
        if (!focused) cancelTouchState();
    }

    private boolean clickMouse(float x, float y, int buttons) {
        float[] point = Se64TouchMap.framePoint(x, y, getWidth(), getHeight(), frameWidth, frameHeight);
        if (buttons != 0 && point == null) return false;
        float gx = point == null ? 0 : point[0], gy = point == null ? 0 : point[1];
        // Shared-memory buttons use left=1/right=2; SDL Android's onNativeMouse
        // expects the live Android getButtonState() bitmask (0 on release so
        // SDL computes changes = last_state & ~button instead of emitting button=0).
        mouseHeld = buttons;
        TouchGamepad.mouse(gx, gy, buttons);
        SDLActivity.onNativeMouse(buttons,
                buttons == 0 ? MotionEvent.ACTION_UP : MotionEvent.ACTION_DOWN, x, y, false);
        return true;
    }

    /** Left mouse tap at pixel coordinates: press, then release shortly after. */
    private void click(float x, float y) {
        if (mouseHeld != 0) return;
        if (clickMouse(x, y, 1)) later(() -> clickMouse(x, y, 0), 90);
    }

    private Layout loadLayout(File file) {
        Layout fallback = defaults();
        boolean write = !file.isFile();
        String text = write ? "" : readAll(file);
        if (write || (text != null && text.equals(LEGACY_DEFAULT))) {
            try (FileOutputStream out = new FileOutputStream(file)) {
                out.write(DEFAULT_LAYOUT.getBytes(StandardCharsets.UTF_8));
            } catch (Exception e) { Log.w(TAG, "cannot write default touch layout: " + e); }
            return fallback;
        }
        try {
            JSONObject root = new JSONObject(text == null ? "" : text);
            if (root.optInt("version", -1) != 1) throw new IllegalArgumentException("unsupported version");
            ArrayList<Control> parsed = new ArrayList<>();
            JSONArray list = root.getJSONArray("controls");
            if (list.length() < 1 || list.length() > 32) throw new IllegalArgumentException("control count out of range");
            Set<String> ids = new HashSet<>();
            Set<Integer> analogAxes = new HashSet<>();
            for (int i = 0; i < list.length(); i++) {
                JSONObject o = list.getJSONObject(i);
                String id = o.getString("id");
                String type = o.getString("type");
                float px = finite(o.getDouble("x")), py = finite(o.getDouble("y"));
                float radius = finite(o.getDouble("radius"));
                float deadzone = o.has("deadzone") ? finite(o.getDouble("deadzone")) : 0f;
                if (!ids.add(id) || px < 0 || px > 1 || py < 0 || py > 1 || radius < .025f || radius > .20f
                        || deadzone < 0f || deadzone > .6f)
                    throw new IllegalArgumentException("invalid control " + id);
                double hold = o.has("longMs") ? o.getDouble("longMs") : -1;
                if (o.has("longMs") && (!Double.isFinite(hold) || hold < 0 || hold > 2000))
                    throw new IllegalArgumentException("bad hold duration");
                long longMs = (long) hold;
                Control c;
                if (type.equals("stick")) {
                    JSONArray axes = o.getJSONArray("axes");
                    int ax = axes.getInt(0), ay = axes.getInt(1);
                    if (axes.length() != 2 || ax < 0 || ax > 3 || ay < 0 || ay > 3 || ax == ay
                            || !analogAxes.add(ax) || !analogAxes.add(ay))
                        throw new IllegalArgumentException("bad or shared stick axes");
                    int click = 0;
                    if (o.has("click") && !o.getString("click").equals("none")) {
                        click = buttonKey(o.getString("click"));
                        if (click == 0) throw new IllegalArgumentException("bad stick click key");
                    }
                    c = new Control(id, type, px, py, radius, 0, ax, ay,
                            deadzone > 0f ? deadzone : Se64TouchMap.DEFAULT_STICK_DEADZONE, click, longMs);
                } else if (type.equals("dpad")) {
                    c = new Control(id, type, px, py, radius, 0, 0, 0,
                            deadzone > 0f ? deadzone : 0.22f, 0, longMs);
                } else if (type.equals("trigger")) {
                    int axis = o.getInt("axis");
                    if (axis < 4 || axis > 5 || !analogAxes.add(axis)) throw new IllegalArgumentException("bad or shared trigger axis");
                    c = new Control(id, type, px, py, radius, 0, axis, 0, 0f, 0, longMs);
                } else if (type.equals("button")) {
                    int key = buttonKey(o.getString("key"));
                    if (key == 0) throw new IllegalArgumentException("unknown button key");
                    c = new Control(id, type, px, py, radius, key, 0, 0, 0f, 0, longMs);
                } else throw new IllegalArgumentException("unknown type " + type);
                parsed.add(c);
            }
            fallback.controls.clear(); fallback.controls.addAll(parsed);
            if (root.optBoolean("keyboardButton", true)) addKeyboardControl(fallback.controls);
            fallback.enabled = root.optBoolean("enabled", true);
            longPressMs = clampMs(root.optDouble("longPressMs", DEFAULT_LONG_PRESS_MS));
            tapMs = clampMs(root.optDouble("tapMs", DEFAULT_TAP_MS));
            return fallback;
        } catch (Exception e) {
            Log.w(TAG, "invalid touch-layout.json; using defaults: " + e);
            return defaults();
        }
    }

    private static long clampMs(double v) {
        if (Double.isNaN(v) || Double.isInfinite(v)) return DEFAULT_LONG_PRESS_MS;
        return v < 0 ? 0 : (long) Math.min(v, 2000);
    }

    private static String readAll(File file) {
        try {
            byte[] bytes = new byte[(int) Math.min(file.length(), 64 * 1024)];
            try (java.io.FileInputStream in = new java.io.FileInputStream(file)) {
                int used = 0, n;
                while (used < bytes.length && (n = in.read(bytes, used, bytes.length - used)) > 0) used += n;
                if (used != bytes.length) bytes = java.util.Arrays.copyOf(bytes, used);
            }
            return new String(bytes, StandardCharsets.UTF_8);
        } catch (Exception e) {
            return null;
        }
    }

    private static float finite(double x) {
        if (Double.isNaN(x) || Double.isInfinite(x)) throw new IllegalArgumentException("non-finite coordinate");
        return (float) x;
    }

    private static int buttonKey(String name) {
        switch (name) {
            case "A": return android.view.KeyEvent.KEYCODE_BUTTON_A;
            case "B": return android.view.KeyEvent.KEYCODE_BUTTON_B;
            case "X": return android.view.KeyEvent.KEYCODE_BUTTON_X;
            case "Y": return android.view.KeyEvent.KEYCODE_BUTTON_Y;
            case "LB": return android.view.KeyEvent.KEYCODE_BUTTON_L1;
            case "RB": return android.view.KeyEvent.KEYCODE_BUTTON_R1;
            case "L3": return android.view.KeyEvent.KEYCODE_BUTTON_THUMBL;
            case "R3": return android.view.KeyEvent.KEYCODE_BUTTON_THUMBR;
            case "BACK": return android.view.KeyEvent.KEYCODE_BUTTON_SELECT;
            case "START": return android.view.KeyEvent.KEYCODE_BUTTON_START;
            default: return 0;
        }
    }

    /** XInput wire bit for an Android keycode handled by the overlay. */
    static int keyMask(int keycode) {
        switch (keycode) {
            case android.view.KeyEvent.KEYCODE_BUTTON_A: return Se64TouchMap.BTN_A;
            case android.view.KeyEvent.KEYCODE_BUTTON_B: return Se64TouchMap.BTN_B;
            case android.view.KeyEvent.KEYCODE_BUTTON_X: return Se64TouchMap.BTN_X;
            case android.view.KeyEvent.KEYCODE_BUTTON_Y: return Se64TouchMap.BTN_Y;
            case android.view.KeyEvent.KEYCODE_BUTTON_L1: return Se64TouchMap.BTN_LB;
            case android.view.KeyEvent.KEYCODE_BUTTON_R1: return Se64TouchMap.BTN_RB;
            case android.view.KeyEvent.KEYCODE_BUTTON_THUMBL: return Se64TouchMap.BTN_L3;
            case android.view.KeyEvent.KEYCODE_BUTTON_THUMBR: return Se64TouchMap.BTN_R3;
            case android.view.KeyEvent.KEYCODE_BUTTON_SELECT: return Se64TouchMap.BTN_BACK;
            case android.view.KeyEvent.KEYCODE_BUTTON_START: return Se64TouchMap.BTN_START;
            case android.view.KeyEvent.KEYCODE_DPAD_UP: return Se64TouchMap.BTN_DU;
            case android.view.KeyEvent.KEYCODE_DPAD_DOWN: return Se64TouchMap.BTN_DD;
            case android.view.KeyEvent.KEYCODE_DPAD_LEFT: return Se64TouchMap.BTN_DL;
            case android.view.KeyEvent.KEYCODE_DPAD_RIGHT: return Se64TouchMap.BTN_DR;
            default: return 0;
        }
    }

    private static Layout defaults() {
        Layout l = new Layout();
        l.controls.add(new Control("L3", "button", .235f, .905f, .036f, android.view.KeyEvent.KEYCODE_BUTTON_THUMBL, 0, 0, 0f, 0, 0));
        l.controls.add(new Control("R3", "button", .765f, .905f, .036f, android.view.KeyEvent.KEYCODE_BUTTON_THUMBR, 0, 0, 0f, 0, 0));
        l.controls.add(new Control("Back", "button", .300f, .060f, .040f, android.view.KeyEvent.KEYCODE_BUTTON_SELECT, 0, 0, 0f, 0, 0));
        l.controls.add(new Control("Start", "button", .700f, .060f, .040f, android.view.KeyEvent.KEYCODE_BUTTON_START, 0, 0, 0f, 0, 0));
        l.controls.add(new Control("LB", "button", .075f, .115f, .042f, android.view.KeyEvent.KEYCODE_BUTTON_L1, 0, 0, 0f, 0, 0));
        l.controls.add(new Control("RB", "button", .925f, .115f, .042f, android.view.KeyEvent.KEYCODE_BUTTON_R1, 0, 0, 0f, 0, 0));
        l.controls.add(new Control("LT", "trigger", .175f, .055f, .042f, 0, 4, 0, 0f, 0, -1));
        l.controls.add(new Control("RT", "trigger", .825f, .055f, .042f, 0, 5, 0, 0f, 0, -1));
        l.controls.add(new Control("Dpad", "dpad", .105f, .335f, .105f, 0, 0, 0, .22f, 0, -1));
        l.controls.add(new Control("leftStick", "stick", .135f, .76f, .105f, 0, 0, 1, .10f, android.view.KeyEvent.KEYCODE_BUTTON_THUMBL, -1));
        l.controls.add(new Control("rightStick", "stick", .865f, .76f, .105f, 0, 2, 3, .10f, android.view.KeyEvent.KEYCODE_BUTTON_THUMBR, -1));
        l.controls.add(new Control("Y", "button", .885f, .225f, .040f, android.view.KeyEvent.KEYCODE_BUTTON_Y, 0, 0, 0f, 0, -1));
        l.controls.add(new Control("X", "button", .800f, .335f, .040f, android.view.KeyEvent.KEYCODE_BUTTON_X, 0, 0, 0f, 0, -1));
        l.controls.add(new Control("B", "button", .962f, .335f, .040f, android.view.KeyEvent.KEYCODE_BUTTON_B, 0, 0, 0f, 0, -1));
        l.controls.add(new Control("A", "button", .885f, .445f, .040f, android.view.KeyEvent.KEYCODE_BUTTON_A, 0, 0, 0f, 0, -1));
        addKeyboardControl(l.controls);
        return l;
    }

    private static void addKeyboardControl(ArrayList<Control> list) {
        for (Control c : list) if (c.id.equals(KEYBOARD_ID)) return;
        list.add(new Control(KEYBOARD_ID, "keyboard", KEYBOARD_X, KEYBOARD_Y, KEYBOARD_R, 0, 0, 0, 0f, 0, 0));
    }

    private static float distance(float x1, float y1, float x2, float y2) {
        float dx = x1 - x2, dy = y1 - y2;
        return (float) Math.sqrt(dx * dx + dy * dy);
    }

    private static final class Layout {
        boolean enabled = true;
        final ArrayList<Control> controls = new ArrayList<>();
    }
    private static final class Control {
        final String id, type;
        float x, y, radius;
        final float deadzone;
        final int key, axisX, axisY, clickKey;
        final long longMs; // -1 = layout default, 0 = no long-press behaviour
        int liveMask;      // d-pad direction bits currently delivered
        Control(String id, String type, float x, float y, float radius, int key,
                int axisX, int axisY, float deadzone, int clickKey, long longMs) {
            this.id = id; this.type = type; this.x = x; this.y = y; this.radius = radius;
            this.key = key; this.axisX = axisX; this.axisY = axisY; this.deadzone = deadzone;
            this.clickKey = clickKey; this.longMs = longMs;
        }
    }
    private static final class Pointer {
        final float startX, startY;
        final long downMs = SystemClock.uptimeMillis();
        final Control control;
        float lastX, lastY, axisX, axisY, pull = 1f;
        boolean dragged, longFired, cancelled;
        Runnable longPress;
        Pointer(float x, float y, Control control) {
            startX = lastX = x; startY = lastY = y; this.control = control;
        }
    }
}

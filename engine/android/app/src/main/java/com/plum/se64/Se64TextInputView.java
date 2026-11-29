package com.plum.se64;

import android.content.Context;
import android.os.Handler;
import android.os.Looper;
import android.text.InputType;
import android.view.KeyEvent;
import android.view.View;
import android.view.inputmethod.BaseInputConnection;
import android.view.inputmethod.EditorInfo;
import android.view.inputmethod.InputConnection;
import android.view.inputmethod.InputMethodManager;
import org.libsdl.app.SDLActivity;

/**
 * One-pixel focus target that owns the Android soft keyboard for SE64 text
 * entry (RaceSexMenu name field, saves, console-free text). It publishes only
 * ordinary SDL key transitions through {@link Se64KeyQueue}; it never writes
 * guest state and never emits SDL text/IME events or WM_CHAR.
 *
 * <p>Physical gamepad/keyboard events that reach this view while it holds focus
 * are passed to SDL's normal key handler unchanged, so a controller keeps
 * working with the keyboard open.</p>
 */
final class Se64TextInputView extends View implements View.OnKeyListener {
    interface StateListener { void onKeyboardVisibility(boolean shown); }

    private final Handler handler = new Handler(Looper.getMainLooper());
    private final Se64KeyQueue queue;
    private final Se64TextBridge bridge;
    private StateListener listener;
    private boolean shown;

    Se64TextInputView(Context context) {
        super(context);
        queue = new Se64KeyQueue(
                (code, down) -> { if (down) SDLActivity.onNativeKeyDown(code); else SDLActivity.onNativeKeyUp(code); },
                new Se64KeyQueue.Timer() {
                    @Override public void post(Runnable r, long delayMs) { handler.postDelayed(r, delayMs); }
                    @Override public void cancel(Runnable r) { handler.removeCallbacks(r); }
                });
        bridge = new Se64TextBridge(queue);
        setFocusable(true);
        setFocusableInTouchMode(true);
        setOnKeyListener(this);
    }

    void setStateListener(StateListener l) { listener = l; }
    boolean isShown64() { return shown; }

    void show() {
        setVisibility(View.VISIBLE);
        requestFocus();
        InputMethodManager imm = (InputMethodManager) getContext().getSystemService(Context.INPUT_METHOD_SERVICE);
        if (imm != null) imm.showSoftInput(this, 0);
        setShown(true);
    }

    void hide() {
        queue.cancel();
        InputMethodManager imm = (InputMethodManager) getContext().getSystemService(Context.INPUT_METHOD_SERVICE);
        if (imm != null) imm.hideSoftInputFromWindow(getWindowToken(), 0);
        clearFocus();
        setShown(false);
    }

    /**
     * One-tap in-game console shortcut: sends a balanced Grave/Tilde ({@code ~})
     * DirectInput key press/release and pops up the Android soft keyboard so
     * commands can be typed immediately. If the soft keyboard is already open,
     * sends {@code ~} to close the console and dismisses the keyboard once the
     * balanced key-up transition finishes.
     */
    void toggleConsoleWithKeyboard(Runnable onHidden) {
        if (!shown) {
            show();
            queue.tap(KeyEvent.KEYCODE_GRAVE);
        } else {
            queue.tap(KeyEvent.KEYCODE_GRAVE);
            handler.postDelayed(() -> {
                hide();
                if (onHidden != null) onHidden.run();
            }, Se64KeyQueue.STEP_MS * 2 + 25);
        }
    }

    private void setShown(boolean value) {
        if (shown == value) return;
        shown = value;
        if (listener != null) listener.onKeyboardVisibility(value);
    }

    @Override public boolean onCheckIsTextEditor() { return true; }

    @Override public InputConnection onCreateInputConnection(EditorInfo outAttrs) {
        // Plain, suggestion-free, single-line field: IMEs commit characters
        // directly and send Enter/Backspace as key events.
        outAttrs.inputType = InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS
                | InputType.TYPE_TEXT_VARIATION_VISIBLE_PASSWORD;
        outAttrs.imeOptions = EditorInfo.IME_ACTION_NONE | EditorInfo.IME_FLAG_NO_EXTRACT_UI
                | EditorInfo.IME_FLAG_NO_FULLSCREEN;
        return new BaseInputConnection(this, false) {
            @Override public boolean commitText(CharSequence text, int newCursorPosition) { bridge.commit(text); return true; }
            @Override public boolean setComposingText(CharSequence text, int newCursorPosition) { bridge.setComposing(text); return true; }
            @Override public boolean finishComposingText() { bridge.finishComposing(); return true; }
            @Override public boolean deleteSurroundingText(int before, int after) { bridge.deleteSurrounding(before, after); return true; }
            @Override public boolean sendKeyEvent(KeyEvent event) {
                return bridge.keyEvent(event.getKeyCode(), event.getAction()) || super.sendKeyEvent(event);
            }
            @Override public boolean performEditorAction(int actionCode) { bridge.editorAction(); return true; }
            // Always empty: tells the IME there is nothing to edit, so Backspace is a key event.
            @Override public CharSequence getTextBeforeCursor(int n, int flags) { return ""; }
            @Override public CharSequence getTextAfterCursor(int n, int flags) { return ""; }
            @Override public CharSequence getSelectedText(int flags) { return ""; }
        };
    }

    /** Back dismisses the keyboard (system hides the IME first; mirror the state). */
    @Override public boolean onKeyPreIme(int keyCode, KeyEvent event) {
        if (keyCode == KeyEvent.KEYCODE_BACK && event.getAction() == KeyEvent.ACTION_UP && shown) {
            hide();
            return true;
        }
        return super.onKeyPreIme(keyCode, event);
    }

    @Override public boolean onKey(View v, int keyCode, KeyEvent event) {
        // Hardware keys that reach the focused view behave exactly as on the game surface.
        return SDLActivity.handleKeyEvent(v, keyCode, event, null);
    }

    @Override protected void onFocusChanged(boolean gainFocus, int direction, android.graphics.Rect previouslyFocused) {
        super.onFocusChanged(gainFocus, direction, previouslyFocused);
        if (!gainFocus) { queue.cancel(); setShown(false); }
    }

    @Override protected void onDetachedFromWindow() { queue.cancel(); super.onDetachedFromWindow(); }
}

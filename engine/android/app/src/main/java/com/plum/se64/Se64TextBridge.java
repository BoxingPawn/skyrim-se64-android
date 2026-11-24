package com.plum.se64;

import android.view.KeyEvent;

/**
 * Turns InputConnection text operations into {@link Se64KeyQueue} transitions.
 *
 * <p>The soft keyboard is given an always-empty editor (no text before the
 * cursor), so IMEs send plain commits, short composing strings and key events
 * for Backspace/Enter. Composing text is reconciled by common-prefix diff:
 * removed tail characters become Backspace, new tail characters are typed.
 * Nothing here knows about the guest, the menu or the name field.</p>
 */
final class Se64TextBridge {
    private final Se64KeyQueue queue;
    private String composing = "";

    Se64TextBridge(Se64KeyQueue queue) { this.queue = queue; }

    private void replaceComposing(String next) {
        int common = 0, max = Math.min(composing.length(), next.length());
        while (common < max && composing.charAt(common) == next.charAt(common)) common++;
        for (int i = composing.length(); i > common; i--) queue.typeChar('\b');
        for (int i = common; i < next.length(); i++) queue.typeChar(next.charAt(i));
        composing = next;
    }

    void setComposing(CharSequence text) { replaceComposing(text == null ? "" : text.toString()); }

    /** Commit replaces any composing text; afterwards nothing is composing. */
    void commit(CharSequence text) {
        replaceComposing(text == null ? "" : text.toString());
        composing = "";
    }

    void finishComposing() { composing = ""; }

    /** Backspaces; forward deletion has no equivalent here and is ignored. */
    void deleteSurrounding(int before, int after) {
        for (int i = 0; i < before && i < 64; i++) {
            if (!composing.isEmpty()) composing = composing.substring(0, composing.length() - 1);
            queue.typeChar('\b');
        }
    }

    /** IME key event: returns true when handled. Only ACTION_DOWN produces a tap. */
    boolean keyEvent(int keyCode, int action) {
        if (!Se64KeyQueue.isForwardedKey(keyCode)) return false;
        if (action == KeyEvent.ACTION_DOWN) { composing = ""; queue.tap(keyCode); }
        return true;
    }

    /** IME "Done/Go/Send" action button == Enter. */
    void editorAction() { composing = ""; queue.tap(KeyEvent.KEYCODE_ENTER); }
}

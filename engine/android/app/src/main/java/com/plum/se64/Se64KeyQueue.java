package com.plum.se64;

import android.view.KeyEvent;
import java.util.ArrayDeque;
import java.util.HashMap;
import java.util.Map;

/**
 * Paced US-layout keyboard transitions for the Android soft keyboard.
 *
 * <p>The original reads text through buffered DirectInput + MapVirtualKey/
 * ToUnicode, so a character is a real key transition pair (with a Shift pair
 * around it for capitals and symbols), never a WM_CHAR or SDL text event. Soft
 * keyboards commit whole strings at once; this queue serialises them into
 * balanced key down/up transitions, one every {@link #STEP_MS}, so the guest's
 * bounded DirectInput buffer is never flooded and a down/up pair is never
 * collapsed into one poll. The sink is {@code SDLActivity.onNativeKeyDown/Up},
 * which already feeds the parent SDL event owner -> player companion ring ->
 * child SDL owner -> original keyboard (no new transport).
 *
 * <p>Characters outside printable US ASCII are rejected (counted, never
 * approximated): non-US layouts/IME are an explicit unsupported profile.
 * Single-threaded: call only from the Android main thread.</p>
 */
final class Se64KeyQueue {
    interface Sink { void key(int keyCode, boolean down); }
    interface Timer { void post(Runnable r, long delayMs); void cancel(Runnable r); }

    /** Milliseconds between transitions (down, up, shift ...). */
    static final long STEP_MS = 35;
    /** Hard bound on queued transitions; a character is queued entirely or not. */
    static final int MAX_OPS = 192;

    private static final String PLAIN = ",.-=[]\\;'/`";
    private static final int[] PLAIN_KEYS = {
        KeyEvent.KEYCODE_COMMA, KeyEvent.KEYCODE_PERIOD, KeyEvent.KEYCODE_MINUS,
        KeyEvent.KEYCODE_EQUALS, KeyEvent.KEYCODE_LEFT_BRACKET, KeyEvent.KEYCODE_RIGHT_BRACKET,
        KeyEvent.KEYCODE_BACKSLASH, KeyEvent.KEYCODE_SEMICOLON, KeyEvent.KEYCODE_APOSTROPHE,
        KeyEvent.KEYCODE_SLASH, KeyEvent.KEYCODE_GRAVE};
    private static final String SHIFTED = "<>_+{}|:\"?~"; // same key order as PLAIN
    private static final String SHIFT_DIGITS = ")!@#$%^&*(";

    private final Sink sink;
    private final Timer timer;
    private final ArrayDeque<int[]> ops = new ArrayDeque<>();
    private final Map<Integer, Integer> held = new HashMap<>();
    private boolean running;
    private int rejected;
    private final Runnable step = this::step;

    Se64KeyQueue(Sink sink, Timer timer) { this.sink = sink; this.timer = timer; }

    /** {keyCode, shift 0/1} for one printable US character, or null. */
    static int[] encode(char c) {
        if (c >= 'a' && c <= 'z') return new int[]{KeyEvent.KEYCODE_A + (c - 'a'), 0};
        if (c >= 'A' && c <= 'Z') return new int[]{KeyEvent.KEYCODE_A + (c - 'A'), 1};
        if (c >= '0' && c <= '9') return new int[]{KeyEvent.KEYCODE_0 + (c - '0'), 0};
        if (c == ' ') return new int[]{KeyEvent.KEYCODE_SPACE, 0};
        if (c == '\n') return new int[]{KeyEvent.KEYCODE_ENTER, 0};
        if (c == '\t') return new int[]{KeyEvent.KEYCODE_TAB, 0};
        if (c == '\b') return new int[]{KeyEvent.KEYCODE_DEL, 0};
        int i = SHIFT_DIGITS.indexOf(c);
        if (i >= 0) return new int[]{KeyEvent.KEYCODE_0 + i, 1};
        i = PLAIN.indexOf(c);
        if (i >= 0) return new int[]{PLAIN_KEYS[i], 0};
        i = SHIFTED.indexOf(c);
        if (i >= 0) return new int[]{PLAIN_KEYS[i], 1};
        return null;
    }

    /** Navigation/editing keys an IME may send as key events. */
    static boolean isForwardedKey(int keyCode) {
        switch (keyCode) {
            case KeyEvent.KEYCODE_ENTER: case KeyEvent.KEYCODE_NUMPAD_ENTER:
            case KeyEvent.KEYCODE_TAB: case KeyEvent.KEYCODE_DEL: case KeyEvent.KEYCODE_FORWARD_DEL:
            case KeyEvent.KEYCODE_DPAD_LEFT: case KeyEvent.KEYCODE_DPAD_RIGHT:
            case KeyEvent.KEYCODE_DPAD_UP: case KeyEvent.KEYCODE_DPAD_DOWN:
            case KeyEvent.KEYCODE_MOVE_HOME: case KeyEvent.KEYCODE_MOVE_END:
            case KeyEvent.KEYCODE_ESCAPE:
                return true;
            default: return false;
        }
    }

    /** Queues one character; false (nothing queued) if unsupported or the queue is full. */
    boolean typeChar(char c) {
        int[] e = encode(c);
        if (e == null) { rejected++; return false; }
        return pair(e[0], e[1] != 0);
    }

    /** Queues one key press/release (Enter, Backspace, arrows ...). */
    boolean tap(int keyCode) { return pair(keyCode, false); }

    private boolean pair(int keyCode, boolean shift) {
        int need = shift ? 4 : 2;
        if (ops.size() + need > MAX_OPS) { rejected++; return false; }
        if (shift) ops.add(new int[]{KeyEvent.KEYCODE_SHIFT_LEFT, 1});
        ops.add(new int[]{keyCode, 1});
        ops.add(new int[]{keyCode, 0});
        if (shift) ops.add(new int[]{KeyEvent.KEYCODE_SHIFT_LEFT, 0});
        if (!running) { running = true; timer.post(step, 0); }
        return true;
    }

    private void step() {
        int[] op = ops.poll();
        if (op == null) { running = false; return; }
        boolean down = op[1] != 0;
        int n = held.containsKey(op[0]) ? held.get(op[0]) : 0;
        if (down) held.put(op[0], n + 1);
        else if (n <= 1) held.remove(op[0]); else held.put(op[0], n - 1);
        sink.key(op[0], down);
        if (ops.isEmpty()) running = false; else timer.post(step, STEP_MS);
    }

    /** Drops queued work and releases anything still held (focus loss, keyboard hidden). */
    void cancel() {
        ops.clear();
        if (running) { timer.cancel(step); running = false; }
        for (Integer k : new java.util.ArrayList<>(held.keySet())) sink.key(k, false);
        held.clear();
    }

    int pending() { return ops.size(); }
    int heldCount() { return held.size(); }
    int rejected() { return rejected; }
}

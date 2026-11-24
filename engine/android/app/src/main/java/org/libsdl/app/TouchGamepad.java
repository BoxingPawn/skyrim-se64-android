package org.libsdl.app;

import android.view.InputDevice;
import android.view.KeyEvent;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;

// round20:touchoverlay2 — Android joystick backend, not keyboard emulation.
public final class TouchGamepad {
    // Android hardware ids are nonnegative; INT_MIN is SDL's accelerometer.
    public static final int DEVICE_ID = -20;
    public static final int LEFT_X = 0, LEFT_Y = 1, RIGHT_X = 2, RIGHT_Y = 3;
    public static final int LEFT_TRIGGER = 4, RIGHT_TRIGGER = 5;
    private static volatile boolean enabled;
    private static volatile boolean registered;
    private static final boolean[] down = new boolean[14];
    private static final float[] axes = new float[6];
    private static int cursorX, cursorY, mouseButtons;
    static { axes[LEFT_TRIGGER] = axes[RIGHT_TRIGGER] = -1f; }
    private static final int[] BUTTONS = {
        KeyEvent.KEYCODE_BUTTON_A, KeyEvent.KEYCODE_BUTTON_B,
        KeyEvent.KEYCODE_BUTTON_X, KeyEvent.KEYCODE_BUTTON_Y,
        KeyEvent.KEYCODE_BUTTON_SELECT, KeyEvent.KEYCODE_BUTTON_START,
        KeyEvent.KEYCODE_BUTTON_THUMBL, KeyEvent.KEYCODE_BUTTON_THUMBR,
        KeyEvent.KEYCODE_BUTTON_L1, KeyEvent.KEYCODE_BUTTON_R1,
        KeyEvent.KEYCODE_DPAD_UP, KeyEvent.KEYCODE_DPAD_DOWN,
        KeyEvent.KEYCODE_DPAD_LEFT, KeyEvent.KEYCODE_DPAD_RIGHT
    };

    private TouchGamepad() {}

    public static boolean hasPhysicalGamepad() {
        for (int id : InputDevice.getDeviceIds()) {
            InputDevice device = InputDevice.getDevice(id);
            if (device == null || device.isVirtual()) continue;
            int sources = device.getSources();
            if ((sources & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD
                    || (sources & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK)
                return true;
        }
        return false;
    }

    public static void setEnabled(boolean value) { enabled = value; SDLActivity.nativeSetTouchEnabled(value); }

    // Called ONLY by SDL's initialized joystick driver. Never add before SDL_Init,
    // and never take a Java monitor around JNI (SDL already holds its joystick lock).
    static void pollInputDevices() {
        boolean connect = enabled && !hasPhysicalGamepad();
        if (registered && !connect) {
            registered = false;
            SDLControllerManager.nativeRemoveJoystick(DEVICE_ID);
        } else if (!registered && connect) {
            // SDL Android capability bits: A/B/X/Y, Back/Start, L3/R3, LB/RB,
            // D-pad; six axes in SDL order. No GUIDE, no fictitious Xbox USB id.
            registered = SDLControllerManager.nativeAddJoystick(DEVICE_ID,
                "Skyrim Touch Gamepad", "plum-skyrim-touch-v1", 0, 0, false,
                0x7fdf, 6, 0x003f, 0, 0) >= 0;
        }
    }

    public static synchronized void button(int keycode, boolean pressed) {
        int index = buttonIndex(keycode);
        if (index >= 0) down[index] = pressed;
        if (registered && enabled) {
            if (pressed) SDLControllerManager.onNativePadDown(DEVICE_ID, keycode);
            else SDLControllerManager.onNativePadUp(DEVICE_ID, keycode);
        }
        publish();
    }

    /** round21:touchgamepad — finite value in [-1,1]; NaN (degenerate layout) becomes centre, never reaches SDL. */
    public static float clampAxis(float value) {
        if (Float.isNaN(value)) return 0f;
        return Math.max(-1f, Math.min(1f, value));
    }

    public static synchronized void axis(int axis, float value) {
        if (axis < 0 || axis >= axes.length) return;
        axes[axis] = clampAxis(value);
        if (registered && enabled) SDLControllerManager.onNativeJoy(DEVICE_ID, axis, axes[axis]);
        publish();
    }

    /** Publish both components together. A guest poll between JNI calls must
     * not observe a new X with an old Y from the same finger sample. */
    public static synchronized void stick(int xAxis, int yAxis, float x, float y) {
        if (xAxis < 0 || xAxis >= 4 || yAxis < 0 || yAxis >= 4 || xAxis == yAxis) return;
        axes[xAxis] = clampAxis(x); axes[yAxis] = clampAxis(y);
        if (registered && enabled) {
            SDLControllerManager.onNativeJoy(DEVICE_ID, xAxis, axes[xAxis]);
            SDLControllerManager.onNativeJoy(DEVICE_ID, yAxis, axes[yAxis]);
        }
        publish();
    }

    public static synchronized void reset() {
        mouseButtons = 0;
        for (int i = 0; i < down.length; ++i) down[i] = false;
        for (int axis = 0; axis < axes.length; ++axis) axes[axis] = axis >= LEFT_TRIGGER ? -1f : 0f;
        if (registered) {
            for (int key : BUTTONS) SDLControllerManager.onNativePadUp(DEVICE_ID, key);
            for (int axis = 0; axis < 6; axis++)
            // SDL Android normalizes physical trigger ranges to [-1,1], too.
                SDLControllerManager.onNativeJoy(DEVICE_ID, axis, axes[axis]);
        }
        publish();
    }

    public static synchronized void mouse(float x, float y, int buttons) {
        cursorX = Math.max(0, Math.round(x)); cursorY = Math.max(0, Math.round(y)); mouseButtons = buttons;
        publish();
    }

    private static int buttonIndex(int key) {
        for (int i = 0; i < BUTTONS.length; ++i) if (BUTTONS[i] == key) return i;
        return -1;
    }

    private static void publish() {
        int mask = 0;
        int[] masks = {0x1000,0x2000,0x4000,0x8000,0x0020,0x0010,0x0040,0x0080,
                0x0100,0x0200,0x0001,0x0002,0x0004,0x0008};
        for (int i = 0; i < down.length; ++i) if (down[i]) mask |= masks[i];
        ByteBuffer b = ByteBuffer.allocate(12).order(ByteOrder.LITTLE_ENDIAN);
        b.putShort((short)mask);
        b.put((byte)Math.round((axes[LEFT_TRIGGER] + 1f) * 127.5f));
        b.put((byte)Math.round((axes[RIGHT_TRIGGER] + 1f) * 127.5f));
        for (int i = 0; i < 4; ++i) {
            float v = axes[i];
            int raw = v <= -1f ? Short.MIN_VALUE : Math.round(v * Short.MAX_VALUE);
            // SDL/screen Y grows downward; XInput Y grows upward. Match
            // dinput8_api.c controller_invert_axis, including -32768 saturation.
            if (i == LEFT_Y || i == RIGHT_Y) raw = raw == Short.MIN_VALUE ? Short.MAX_VALUE : -raw;
            b.putShort((short)raw);
        }
        SDLActivity.nativePublishXInput(b.array(), cursorX, cursorY, mouseButtons);
    }
}

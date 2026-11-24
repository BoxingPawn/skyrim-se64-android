package com.plum.se64;

/** Pure overlay math for the native Android touch layer. No Android imports so
 * the host contract check (android/host-check/Se64TouchMapCheck.java) can run
 * it under a plain JDK, and input/touch_overlay64.h mirrors it in C as the
 * independent reference for the XInput wire values the app publishes. */
public final class Se64TouchMap {
    // XINPUT_GAMEPAD_* wire bits (input/xinput_shm64.h caps 0xf3ff).
    public static final int BTN_DU = 0x0001, BTN_DD = 0x0002, BTN_DL = 0x0004, BTN_DR = 0x0008;
    public static final int BTN_START = 0x0010, BTN_BACK = 0x0020, BTN_L3 = 0x0040, BTN_R3 = 0x0080;
    public static final int BTN_LB = 0x0100, BTN_RB = 0x0200;
    public static final int BTN_A = 0x1000, BTN_B = 0x2000, BTN_X = 0x4000, BTN_Y = 0x8000;

    /** sin(22.5deg): an 8-way sector is 45deg wide, so a pure direction needs
     * its perpendicular component below this and a diagonal has both above. */
    public static final float DPAD_SECTOR = 0.3826834323650898f;

    /** Default radial deadzone for touch sticks (XInput applies none itself). */
    public static final float DEFAULT_STICK_DEADZONE = 0.10f;

    private Se64TouchMap() {}

    private static float clamp01(float v) { return v < 0f ? 0f : (v > 1f ? 1f : v); }

    /** Radial deadzone with rescale on the deflection magnitude: inside the
     * deadzone the stick centres, outside it maps (|v|-dz)/(1-dz) so full
     * deflection is preserved. dx/dy are pixels from the stick centre. */
    public static float[] stickVector(float dx, float dy, float radius, float deadzone) {
        if (!(radius > 0f)) return new float[] {0f, 0f};
        float nx = dx / radius, ny = dy / radius;
        float len = (float) Math.sqrt(nx * nx + ny * ny);
        if (Float.isNaN(len)) return new float[] {0f, 0f};
        if (len <= 0f) return new float[] {0f, 0f};
        float ux = nx / len, uy = ny / len;
        if (len > 1f) len = 1f;
        float dz = clamp01(deadzone);
        float out = len <= dz ? 0f : (len - dz) / (1f - dz);
        return new float[] {ux * out, uy * out};
    }

    /** Floating look stick: displacement from the initial finger position,
     * never a sum of queued per-frame deltas. A quadratic radial response
     * gives fine aim near centre and full turning at the outer radius. The
     * original game still applies its own controller deadzone/sensitivity. */
    public static float[] lookVector(float dx, float dy, float radius) {
        float[] v = stickVector(dx, dy, radius, DEFAULT_STICK_DEADZONE);
        float magnitude = (float)Math.hypot(v[0], v[1]);
        return new float[]{v[0] * magnitude, v[1] * magnitude};
    }

    /** Analog trigger pull for a relative downward drag: 1.0 (full pull) at
     * press and after `travel` pixels of downward drag it reaches 0; dragging
     * back up restores it. A plain tap never leaves 1.0. */
    public static float triggerPull(float pressY, float y, float travel) {
        if (!(travel > 0f)) return 1f;
        return clamp01(1f - (y - pressY) / travel);
    }

    /** 8-way d-pad mask (DU|DD|DL|DR bits) from a pixel offset inside a d-pad
     * control. Inside the deadzone nothing is pressed, on a diagonal two bits. */
    public static int dpadMask(float dx, float dy, float radius, float deadzone) {
        if (!(radius > 0f)) return 0;
        float nx = dx / radius, ny = dy / radius;
        float len = (float) Math.sqrt(nx * nx + ny * ny);
        if (Float.isNaN(len) || len < clamp01(deadzone)) return 0;
        float ux = nx / len, uy = ny / len;
        int mask = 0;
        if (Math.abs(ux) >= DPAD_SECTOR) mask |= ux > 0f ? BTN_DR : BTN_DL;
        if (Math.abs(uy) >= DPAD_SECTOR) mask |= uy > 0f ? BTN_DD : BTN_DU;
        return mask;
    }

    /** XInput trigger byte for an SDL-convention axis in [-1,1] (-1 released). */
    public static int triggerByte(float axis) {
        float v = axis < -1f ? -1f : (axis > 1f ? 1f : axis);
        if (Float.isNaN(v)) v = -1f;
        return Math.round((v + 1f) * 127.5f);
    }

    /** XInput thumb short for an axis in [-1,1]; saturates at the 16-bit range. */
    public static int thumbShort(float axis) {
        float v = Float.isNaN(axis) ? 0f : axis;
        if (v <= -1f) return Short.MIN_VALUE;
        if (v >= 1f) return Short.MAX_VALUE;
        return Math.round(v * Short.MAX_VALUE);
    }

    /** Map a point through the same aspect-fit rectangle as Se64FrameView.
     * Letterbox bars have no guest pixel. Returns null there. */
    public static float[] framePoint(float x, float y, int viewW, int viewH, int frameW, int frameH) {
        if (viewW <= 0 || viewH <= 0 || frameW <= 0 || frameH <= 0) return null;
        float scale = Math.min((float)viewW / frameW, (float)viewH / frameH);
        float left = (viewW - frameW * scale) * .5f, top = (viewH - frameH * scale) * .5f;
        float gx = (x - left) / scale, gy = (y - top) / scale;
        if (!(gx >= 0 && gy >= 0 && gx < frameW && gy < frameH)) return null;
        return new float[]{Math.min(frameW - 1, gx), Math.min(frameH - 1, gy)};
    }

    /** Tap (as opposed to hold) = short dwell and no travel beyond the slop. */
    public static boolean isTap(long downMs, long upMs, float travelPx, float slopPx, long tapMs) {
        return upMs - downMs >= 0 && upMs - downMs <= tapMs && travelPx >= 0f && travelPx <= slopPx;
    }
}

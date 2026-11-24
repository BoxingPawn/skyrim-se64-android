package com.plum.se64;

/**
 * Platform-free Android View-focus & key-dispatch recovery policy shared by
 * {@link Se64Activity} and HOST checks.
 *
 * <p>On Android 15 (multi-window enabled, API >= 24), pulling down and
 * dismissing the notification shade delivers {@code onWindowFocusChanged(false)}
 * then {@code onWindowFocusChanged(true)} without {@code onPause}/{@code onStop}.
 * Because SDL's {@code mCurrentNativeState} stays {@code RESUMED},
 * {@code SDLActivity.handleNativeState()} is a no-op and never calls
 * {@code mSurface.handleResume()} / {@code mSurface.requestFocus()}. If the SDL
 * surface lost View focus, hardware gamepad buttons and physical keyboard keys
 * routed through {@code Activity.dispatchKeyEvent} are silently dropped.
 *
 * <p>This policy restores {@code mSurface} View focus whenever the window is
 * focused (and the soft keyboard view is not open), hides/cancels transient
 * input state cleanly on focus loss, and routes joystick/gamepad key events
 * directly to SDL (matching {@code dispatchGenericMotionEvent}'s direct
 * joystick axis forwarding) regardless of View focus.
 */
final class Se64FocusResume {
    interface Target {
        boolean surfaceHasFocus();
        void requestSurfaceFocus();
        boolean textInputShown();
        void hideTextInput();
        void cancelTouchState();
        boolean dispatchJoystickKey();
    }

    private Se64FocusResume() {}

    static void onWindowFocusChanged(boolean hasFocus, Target target) {
        if (hasFocus) {
            ensureSurfaceFocus(target);
        } else {
            if (target.textInputShown()) target.hideTextInput();
            target.cancelTouchState();
        }
    }

    static void onResume(boolean hasWindowFocus, Target target) {
        if (hasWindowFocus) ensureSurfaceFocus(target);
    }

    static void onTextInputVisibility(boolean shown, Target target) {
        if (!shown) ensureSurfaceFocus(target);
    }

    static void ensureSurfaceFocus(Target target) {
        if (!target.textInputShown() && !target.surfaceHasFocus()) {
            target.requestSurfaceFocus();
        }
    }

    /** Returns true if a joystick/gamepad key event was handled directly. */
    static boolean beforeSuperDispatchKey(boolean isJoystickDevice, boolean volumeOrCamera,
                                          boolean brokenLibraries, Target target) {
        if (volumeOrCamera || brokenLibraries) return false;
        if (isJoystickDevice && target.dispatchJoystickKey()) return true;
        ensureSurfaceFocus(target);
        return false;
    }
}

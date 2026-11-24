package com.plum.se64;

import android.view.Window;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;

/**
 * Sticky immersive fullscreen policy. The same idempotent apply() runs on every
 * event after which Android may have shown the system bars again (resume,
 * focus gain, surface/configuration change, system-UI visibility change).
 * The policy only talks to {@link Target}, so the host check can verify the
 * exact call sequence without an Android runtime.
 */
public final class Se64Immersive {
    public interface Target {
        /** Draw behind the system bars and the display cutout. */
        void layoutBehindSystemBars();
        /** layoutInDisplayCutoutMode = SHORT_EDGES. */
        void cutoutShortEdges();
        /** Bars come back only transiently on an edge swipe, then hide again. */
        void behaviorTransientBarsBySwipe();
        /** hide(systemBars()). */
        void hideSystemBars();
        void keepScreenOn();
    }

    private Se64Immersive() {}

    /** Idempotent; order matters: layout/cutout first, then behavior, then hide. */
    public static void apply(Target t) {
        t.keepScreenOn();
        t.layoutBehindSystemBars();
        t.cutoutShortEdges();
        t.behaviorTransientBarsBySwipe();
        t.hideSystemBars();
    }

    /** Target backed by a real Window (API 30+; minSdk is 33). */
    public static Target forWindow(final Window w) {
        return new Target() {
            @Override public void keepScreenOn() {
                w.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
            }
            @Override public void layoutBehindSystemBars() {
                w.addFlags(WindowManager.LayoutParams.FLAG_FULLSCREEN);
                w.setDecorFitsSystemWindows(false);
            }
            @Override public void cutoutShortEdges() {
                WindowManager.LayoutParams lp = w.getAttributes();
                if (lp.layoutInDisplayCutoutMode
                        != WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES) {
                    lp.layoutInDisplayCutoutMode =
                            WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
                    w.setAttributes(lp);
                }
            }
            @Override public void behaviorTransientBarsBySwipe() {
                WindowInsetsController c = w.getInsetsController();
                if (c != null) c.setSystemBarsBehavior(
                        WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
            }
            @Override public void hideSystemBars() {
                WindowInsetsController c = w.getInsetsController();
                if (c != null) c.hide(WindowInsets.Type.systemBars());
            }
        };
    }
}

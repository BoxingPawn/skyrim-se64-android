package com.plum.se64;

/** Platform-free policy shared by Activity callbacks and HOST contracts.
 * Android visibility/focus gates native output; it never suspends guest CPUs. */
final class Se64Lifecycle {
    static final int RESUMED = 1, FOCUSED = 2, SURFACE = 4;
    private boolean resumed, focused, surface;
    void resumed(boolean value) { resumed = value; }
    void focused(boolean value) { focused = value; }
    void surface(boolean value) { surface = value; }
    int flags() { return (resumed ? RESUMED : 0) | (focused ? FOCUSED : 0)
            | (surface ? SURFACE : 0); }
    boolean active() { return flags() == (RESUMED | FOCUSED | SURFACE); }
}

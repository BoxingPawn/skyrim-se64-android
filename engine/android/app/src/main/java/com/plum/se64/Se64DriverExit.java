package com.plum.se64;

/** Pure formatting of driver exit outcomes. Mirrors the kinds of the native
 * se64_exit_record64.h contract (UNKNOWN=0, NORMAL=1, SIGNAL=2, STOP=3);
 * pinned by android/host-check/Se64DriverExitCheck.java. */
public final class Se64DriverExit {
    public static final int KIND_UNKNOWN = 0;
    public static final int KIND_NORMAL = 1;
    public static final int KIND_SIGNAL = 2;
    public static final int KIND_STOP = 3;

    /** One bounded human-readable line for logs, e.g.
     * "driver exited: normal exit code=0 runtime_ms=812345 last_frame=1024". */
    public static String describe(int kind, int code, int signal, long runtimeMs, long lastFrame) {
        StringBuilder sb = new StringBuilder(128);
        switch (kind) {
            case KIND_NORMAL:
                sb.append("normal exit code=").append(code);
                break;
            case KIND_SIGNAL:
                sb.append("killed by signal ").append(signal);
                break;
            case KIND_STOP:
                sb.append("stopped by signal ").append(signal);
                break;
            default:
                sb.append("unknown exit kind=").append(kind);
                break;
        }
        sb.append(" runtime_ms=").append(runtimeMs);
        sb.append(" last_frame=").append(lastFrame);
        return sb.toString();
    }

    /** Finish only an observed successful driver self-exit. A failed or
     * signalled run keeps its diagnostics visible to the player. */
    public static boolean shouldFinishActivity(int kind, int code, int signal) {
        return kind == KIND_NORMAL && code == 0 && signal == -1;
    }

    private Se64DriverExit() {}
}

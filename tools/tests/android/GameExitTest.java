package io.github.qilin1066.punchout;

import android.app.ActivityManager.RunningAppProcessInfo;
import android.app.ApplicationExitInfo;

// What the launcher says of how the game ended (GameExit), on a desktop JVM with the SDK's constants.
public final class GameExitTest {
    static void check(boolean value, String message) { if (!value) throw new AssertionError(message); }
    static String text(int reason, int status, int importance) { return GameExit.text(reason, status, importance); }
    public static void main(String[] args) {
        int front = RunningAppProcessInfo.IMPORTANCE_FOREGROUND, back = RunningAppProcessInfo.IMPORTANCE_CACHED;
        check(text(ApplicationExitInfo.REASON_EXIT_SELF, 0, front).isEmpty(), "a game left by its menu isn't a failure");
        check(text(ApplicationExitInfo.REASON_SIGNALED, 9, front).isEmpty(), "nor one whose process its own screen ended");
        check(text(ApplicationExitInfo.REASON_EXIT_SELF, 1, front).contains("troubleshooting log"), "an error exit is");
        check(text(ApplicationExitInfo.REASON_CRASH_NATIVE, 11, front).contains("error"), "and a crash");
        check(text(ApplicationExitInfo.REASON_LOW_MEMORY, 0, front).contains("memory"), "memory ran short in play");
        check(text(ApplicationExitInfo.REASON_LOW_MEMORY, 0, back).isEmpty(), "while the player was elsewhere: nothing to say");
        System.out.println("How a game ended: 6 checks passed");
    }
}

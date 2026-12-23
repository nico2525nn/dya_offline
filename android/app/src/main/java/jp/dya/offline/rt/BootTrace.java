// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline.rt;

import android.os.Process;
import android.util.Log;

import java.util.Locale;

/**
 * A timeline of the start in logcat, for measuring (tools/lab/boot.py), also of release builds. Off unless
 * asked for with `adb shell setprop log.tag.DYATIME VERBOSE`. Times are CLOCK_MONOTONIC ms, as native code's.
 */
public final class BootTrace {

    private static final String TAG = "DYATIME";
    private static final boolean ON = Log.isLoggable(TAG, Log.VERBOSE);

    static {
        if (ON) line(Process.getStartUptimeMillis(), "process");
    }

    private BootTrace() { }

    public static void mark(String what) {
        if (ON) line(System.nanoTime() / 1e6, what);
    }

    private static void line(double ms, String what) {
        Log.v(TAG, String.format(Locale.ROOT, "%.2f %s", ms, what));
    }
}

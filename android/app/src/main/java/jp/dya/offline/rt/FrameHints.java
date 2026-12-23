// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline.rt;

import android.annotation.TargetApi;
import android.app.Activity;
import android.os.Build;
import android.os.PerformanceHintManager;
import android.util.Log;
import android.view.Display;

/**
 * ADPF: tells the system how long each frame's work takes on the runtime's threads, so the CPU is
 * clocked for the display's frame deadline (as HWUI does for its RenderThread).
 */
@TargetApi(31)
final class FrameHints {

    private final PerformanceHintManager.Session session;

    private FrameHints(PerformanceHintManager.Session session) { this.session = session; }

    /** Null where the system does not take hints (before API 31, or no support on the device); from API 33 native code gives them. */
    static FrameHints start(Activity activity, int[] tids) {
        if (Build.VERSION.SDK_INT < 31 || Build.VERSION.SDK_INT >= 33) return null;
        PerformanceHintManager manager = activity.getSystemService(PerformanceHintManager.class);
        if (manager == null) return null;
        Display display = activity.getDisplay();
        float hz = Math.max(30f, display != null ? display.getRefreshRate() : 60f);
        try {
            PerformanceHintManager.Session s = manager.createHintSession(tids, (long) (1e9 / hz));
            return s != null ? new FrameHints(s) : null;
        } catch (RuntimeException e) {   // some vendors' services throw instead of returning null
            Log.w("DYART", "no performance hints", e);
            return null;
        }
    }

    void report(long nanos) { session.reportActualWorkDuration(Math.max(1, nanos)); }

    void close() { session.close(); }
}

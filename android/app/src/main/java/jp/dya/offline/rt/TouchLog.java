// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline.rt;

import android.view.MotionEvent;

/**
 * Measurement (debuggable builds): every position the touch screen reported for the first finger,
 * with its time, whatever the system merged on the way; and when the app heard of it.
 */
final class TouchLog {

    private final StringBuilder log = new StringBuilder();

    /** UI thread. */
    synchronized void add(MotionEvent e, long nowMs) {
        if (log.length() > 1 << 20) return;
        for (int i = 0; i < e.getHistorySize(); i++) sample(e.getHistoricalEventTime(i), nowMs, e.getHistoricalX(0, i), e.getHistoricalY(0, i), 2);
        sample(e.getEventTime(), nowMs, e.getX(), e.getY(), e.getActionMasked());
    }

    private void sample(long time, long now, float x, float y, int action) {
        if (log.length() > 0) log.append(',');
        log.append('[').append(time).append(',').append(now).append(',').append(x).append(',').append(y).append(',').append(action).append(']');
    }

    /** JSON: [[time, heard, x, y, action], ...] since the last call (device px, uptime ms). */
    synchronized String take() {
        String s = "[" + log + "]";
        log.setLength(0);
        return s;
    }
}

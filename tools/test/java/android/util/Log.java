// SPDX-License-Identifier: GPL-3.0-or-later
package android.util;

import java.util.Queue;
import java.util.concurrent.ConcurrentLinkedQueue;

/** Stands in for Android's in the JVM tests. */
public final class Log {
    private Log() {}
    /** "thread: message" */
    public static final Queue<String> lines = new ConcurrentLinkedQueue<>();
    public static int d(String tag, String message) { lines.add(Thread.currentThread().getName() + ": " + message); return 0; }
    public static int w(String tag, String message, Throwable t) { return 0; }
}

// SPDX-License-Identifier: GPL-3.0-or-later
package android.util;

/** Stands in for Android's in the JVM tests. */
public final class Log {
    private Log() {}
    public static int d(String tag, String message) { return 0; }
    public static int w(String tag, String message, Throwable t) { return 0; }
}

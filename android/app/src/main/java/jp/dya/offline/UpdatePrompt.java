// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline;

import android.content.Context;
import android.content.SharedPreferences;
import android.util.Log;

import java.io.IOException;
import java.util.function.Consumer;

/**
 * When to ask the site for a newer game (UpdateCheck, a few KB) and whether to tell the player:
 * once per process and at most every few hours, and each newer version is offered once. The settings
 * show it until it is fetched.
 */
final class UpdatePrompt {

    private static final String TAG = "DYAOffline";
    private static final String PREF_SEEN = "updateSeen";
    private static final String PREF_CHECKED = "updateChecked";
    private static final long INTERVAL_MS = 3 * 60 * 60 * 1000L;

    private static volatile boolean available = false;
    private static boolean checked = false;   // UI thread

    private UpdatePrompt() {}

    /** The site has a newer game than the stored copy (as far as this process knows). */
    static boolean available() { return available; }

    static void fetched() { available = false; }

    /** UI thread, online. onNewer gets the version's key on a worker thread; see {@link #offerOnce}. */
    static void check(Context context, SharedPreferences prefs, Consumer<String> onNewer) {
        if (checked) return;
        long since = System.currentTimeMillis() - prefs.getLong(PREF_CHECKED, 0);
        if (since >= 0 && since < INTERVAL_MS) return;
        checked = true;
        Context app = context.getApplicationContext();
        new Thread(() -> {
            String newer;
            try {
                newer = UpdateCheck.newerVersion(app);
            } catch (IOException e) {
                Log.w(TAG, "update check failed: " + e);
                return;
            }
            prefs.edit().putLong(PREF_CHECKED, System.currentTimeMillis()).apply();
            if (newer == null) return;
            available = true;
            onNewer.accept(newer);
        }, "update-check").start();
    }

    /** True the first time this version is about to be offered. */
    static boolean offerOnce(SharedPreferences prefs, String key) {
        if (key.equals(prefs.getString(PREF_SEEN, null))) return false;
        prefs.edit().putString(PREF_SEEN, key).apply();
        return true;
    }
}

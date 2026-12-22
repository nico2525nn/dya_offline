// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline;

import android.content.Context;
import android.content.SharedPreferences;
import android.util.Log;

import java.io.IOException;
import java.util.function.Consumer;

/**
 * When to ask the site for a newer game (UpdateCheck, a few KB) and whether to tell the player:
 * once per process and at most every few hours. A newer version is offered until the player answers
 * (closing the dialog by a touch beside it is no answer); the settings show it until it is fetched.
 */
final class UpdatePrompt {

    private static final String TAG = "DYAOffline";
    private static final String PREF_NEWER = "updateNewer";       // the newer version that was found
    private static final String PREF_DECLINED = "updateDeclined"; // the one the player said "later" to
    private static final String PREF_CHECKED = "updateChecked";
    private static final long INTERVAL_MS = 3 * 60 * 60 * 1000L;

    private static boolean checked = false;   // UI thread

    private UpdatePrompt() {}

    /** The site had a newer game than the stored copy at the last check. */
    static boolean available(SharedPreferences prefs) { return prefs.contains(PREF_NEWER); }

    static void fetched(SharedPreferences prefs) { prefs.edit().remove(PREF_NEWER).apply(); }

    /** UI thread, online. onNewer gets the version's key, on a worker thread, unless it was declined. */
    static void check(Context context, SharedPreferences prefs, Consumer<String> onNewer) {
        if (checked) return;
        long since = System.currentTimeMillis() - prefs.getLong(PREF_CHECKED, 0);
        String found = prefs.getString(PREF_NEWER, null);
        boolean unanswered = found != null && !found.equals(prefs.getString(PREF_DECLINED, null));
        if (since >= 0 && since < INTERVAL_MS && !unanswered) return;
        checked = true;
        Context app = context.getApplicationContext();
        new Thread(() -> {
            String newer;
            try {
                newer = UpdateCheck.newerVersion(app);
            } catch (IOException | RuntimeException e) {   // no answer is no reason to end the app
                Log.w(TAG, "update check failed: " + e);
                return;
            }
            SharedPreferences.Editor e = prefs.edit().putLong(PREF_CHECKED, System.currentTimeMillis());
            (newer != null ? e.putString(PREF_NEWER, newer) : e.remove(PREF_NEWER)).apply();
            if (newer != null && !newer.equals(prefs.getString(PREF_DECLINED, null))) onNewer.accept(newer);
        }, "update-check").start();
    }

    /** The player does not want to be asked about this version again. */
    static void decline(SharedPreferences prefs, String key) { prefs.edit().putString(PREF_DECLINED, key).apply(); }
}

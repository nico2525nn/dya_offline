// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline;

import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;

/**
 * Sets the engine setting from adb, for tests and measurements of release builds:
 *   adb shell am broadcast -f 0x20 -n jp.dya.offline/.EngineReceiver --es engine native|webview
 * The manifest requires android.permission.DUMP from the sender: the shell has it, other apps
 * cannot get it, so no app can change the setting this way.
 */
public final class EngineReceiver extends BroadcastReceiver {
    @Override
    public void onReceive(Context ctx, Intent intent) {
        String e = intent.getStringExtra("engine");
        if ("native".equals(e) || "webview".equals(e)) {
            ctx.getSharedPreferences(MainActivity.PREFS, Context.MODE_PRIVATE).edit().putString(MainActivity.PREF_ENGINE, e).commit();
        }
    }
}

// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline;

import android.content.Context;
import android.content.SharedPreferences;
import android.content.pm.ApplicationInfo;
import android.net.ConnectivityManager;
import android.net.Network;
import android.net.NetworkCapabilities;
import android.util.Log;

import org.json.JSONException;

import java.io.IOException;
import java.util.concurrent.ExecutionException;
import java.util.concurrent.FutureTask;

import jp.dya.offline.rt.Boot;
import jp.dya.offline.rt.BootTrace;
import jp.dya.offline.rt.NativeRuntime;

/**
 * Starts the game as soon as there is a process, while Android still makes the Activity and its window: the
 * page loads its scripts meanwhile and waits for the window only when it asks how large it is. Only the plain
 * case, everything installed and the native engine chosen; anything else starts from MainActivity.
 */
final class Prestart {

    private static final String TAG = "DYAOffline";
    private static FutureTask<NativeRuntime> pending;   // UI thread

    private Prestart() { }

    /** UI thread, once per process. */
    static void begin(Context app) {
        new Thread(NativeRuntime::load, "load").start();   // the library, while the rest is found out
        pending = new FutureTask<>(() -> start(app));
        new Thread(pending, "prestart").start();
    }

    private static NativeRuntime start(Context app) throws IOException, JSONException {
        SharedPreferences prefs = app.getSharedPreferences(MainActivity.PREFS, Context.MODE_PRIVATE);
        if (!"native".equals(prefs.getString(MainActivity.PREF_ENGINE, "native")) || !SiteSync.isInstalled(app)
                || !Boot.withoutWebView(app)) return null;
        BootTrace.mark("files checked");
        boolean debuggable = (app.getApplicationInfo().flags & ApplicationInfo.FLAG_DEBUGGABLE) != 0;
        Boot boot = new Boot(app, isOnline(app), debuggable, null, null);
        BootTrace.mark("boot data");
        NativeRuntime rt = new NativeRuntime(app, SiteSync.siteDir(app).getPath());
        rt.start(boot, debuggable);
        return rt;
    }

    /** The page begun for this process, once; null when there is none (UI thread). */
    static NativeRuntime take() {
        FutureTask<NativeRuntime> p = pending;
        pending = null;
        if (p == null) return null;
        try {
            return p.get();
        } catch (ExecutionException e) {
            Log.w(TAG, "no early start", e.getCause());   // MainActivity starts from scratch and shows what is wrong
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
        }
        return null;
    }

    static boolean isOnline(Context c) {
        ConnectivityManager cm = c.getSystemService(ConnectivityManager.class);
        Network network = cm.getActiveNetwork();
        NetworkCapabilities caps = network != null ? cm.getNetworkCapabilities(network) : null;
        return caps != null && caps.hasCapability(NetworkCapabilities.NET_CAPABILITY_INTERNET);
    }
}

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
    private static FutureTask<Boolean> plain;   // whether runtime can be used; UI thread
    private static NativeRuntime runtime;   // UI thread

    private Prestart() { }

    /** UI thread, once per process. */
    static void begin(Context app) {
        // both at once: what every page needs, and whether and with what this one can start
        NativeRuntime rt = runtime = new NativeRuntime(app, SiteCopy.siteDir(app).getPath());
        boolean debuggable = (app.getApplicationInfo().flags & ApplicationInfo.FLAG_DEBUGGABLE) != 0;
        rt.prepare(debuggable, 0);
        FutureTask<Boolean> check = plain = new FutureTask<>(() -> isPlain(app));
        new Thread(() -> {
            check.run();   // MainActivity need not wait for the rest
            if (!Boolean.TRUE.equals(result(check))) {
                rt.abandon();
                return;
            }
            boolean online = isOnline(app);
            Boot boot = new Boot(app, online, debuggable, null, null);
            BootTrace.mark("boot data");
            rt.start(boot);
        }, "prestart").start();
    }

    private static boolean isPlain(Context app) throws IOException, JSONException {
        SharedPreferences prefs = app.getSharedPreferences(MainActivity.PREFS, Context.MODE_PRIVATE);
        boolean plain = "native".equals(prefs.getString(MainActivity.PREF_ENGINE, "native")) && SiteCopy.isInstalled(app)
                && Boot.withoutWebView(app);
        BootTrace.mark("files checked");
        return plain;
    }

    /** The page begun for this process, once; null when there is none (UI thread). */
    static NativeRuntime take() {
        NativeRuntime rt = runtime;
        FutureTask<Boolean> check = plain;
        runtime = null;
        plain = null;
        if (rt == null || Boolean.TRUE.equals(result(check))) return rt;
        rt.destroy();
        return null;
    }

    private static Boolean result(FutureTask<Boolean> check) {
        try {
            return check.get();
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

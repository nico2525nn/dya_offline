// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.ApplicationInfo;
import android.net.ConnectivityManager;
import android.net.Network;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.SystemClock;
import android.util.Log;
import android.view.View;
import android.view.WindowManager;
import android.widget.Toast;
import android.window.OnBackInvokedDispatcher;

import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

import jp.dya.offline.rt.Boot;
import jp.dya.offline.rt.BootTrace;
import jp.dya.offline.rt.CookieStore;
import jp.dya.offline.rt.NativeRuntime;

/**
 * ダイナマイト野球 オフライン版（個人用）。
 *
 * On first start the game and the manual are downloaded from dya.jp and patched on the device (see
 * SiteSync / PatchEngine). After that everything is served from app storage under the real
 * https://dya.jp origin, so the CPU mode runs without a network.
 *
 * This class puts the pieces together: setup screen, engine (native runtime or WebView), navigation
 * between the game and the manual, back key, settings.
 */
public class MainActivity extends Activity implements NativeRuntime.Shell, GameWebView.Shell {

    private static final String TAG = "DYAOffline";
    static final String PREFS = "settings";
    /** "native" (default; falls back to the WebView if the runtime cannot load) or "webview". */
    static final String PREF_ENGINE = "engine";
    /** The bat cursor is drawn with the frame, for displays that do not show it well otherwise (cursor.cc). */
    private static final String PREF_PLAIN_CURSOR = "plainCursor";

    /** The native runtime failed to start in this process (it stays on the WebView until restart). */
    private static boolean nativeFailed = false;

    private final ExecutorService worker = Executors.newSingleThreadExecutor();
    private final Handler ui = new Handler(Looper.getMainLooper());
    /** True from the moment this Activity is created until onDestroy. */
    private volatile boolean alive = true;
    /** A fetch or install is running (or about to) for this Activity. */
    private boolean busy = false;
    private boolean debuggable = false;
    private String runtimeDiag;   // measurement switches for the native runtime (applyDebugExtras)

    private GameSurface game;    // this Activity's window
    private PageWindow pages;    // over it, when needed: the setup panel or the WebView
    private SetupPanel setup;    // null until there is something to show
    private GameWebView web;     // null when nothing is open in it: it takes longer than the rest of a start, and 20 to 30 MB
    private volatile NativeRuntime runtime;   // also read by the debug server's threads
    /** The WebView shows the manual while the native runtime is the engine. */
    private boolean manualInWebView = false;
    private AlertDialog exitDialog;
    private ConnectivityManager.NetworkCallback netCallback;
    private DebugServer debugServer;

    // ------------------------------------------------------------ lifecycle

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        BootTrace.mark("onCreate");
        super.onCreate(savedInstanceState);
        debuggable = (getApplicationInfo().flags & ApplicationInfo.FLAG_DEBUGGABLE) != 0;
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        getWindow().setBackgroundDrawableResource(android.R.color.black);
        moveOldSettings();
        applyDebugExtras(getIntent());

        game = new GameSurface(this);
        pages = new PageWindow(this, this::handleBack);
        PageWindow.immersive(getWindow());

        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            // Predictive back: the callback gets the system back gesture on API 33+.
            getOnBackInvokedDispatcher().registerOnBackInvokedCallback(
                    OnBackInvokedDispatcher.PRIORITY_DEFAULT, this::handleBack);
        }

        NativeRuntime early = Prestart.take();
        if (early != null && (runtimeDiag != null || !nativeEngine() || early.density() != getResources().getDisplayMetrics().density)) {
            early.destroy();   // started before the intent and this window were known
            early = null;
        }
        if (early != null) {
            show(early);
            checkForUpdate();
        } else {
            startSync(false);
        }
        watchNetwork();
        BootTrace.mark("onCreate done");
        if (debuggable) {
            debugServer = DebugServer.start(code -> {
                NativeRuntime rt = runtime;
                return rt != null ? rt.evalBlocking(code) : "ERR no runtime";
            });
        }
    }

    @Override
    protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        applyDebugExtras(intent);
    }

    @Override
    protected void onResume() {
        super.onResume();
        if (runtime != null) runtime.resume();
        else if (web != null) web.resume();
        PageWindow.immersive(getWindow());
    }

    @Override
    protected void onPause() {
        if (runtime != null) runtime.pause();
        if (web != null) web.pause();
        CookieStore.flush();   // the process may be killed from here on
        super.onPause();
    }

    @Override
    protected void onDestroy() {
        alive = false;
        worker.shutdownNow();
        stopNative();
        if (netCallback != null) getSystemService(ConnectivityManager.class).unregisterNetworkCallback(netCallback);
        if (debugServer != null) debugServer.stop();
        if (exitDialog != null) exitDialog.dismiss();
        closeWeb();
        pages.hide();
        super.onDestroy();
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) PageWindow.immersive(getWindow());
    }

    @Override
    public boolean canShowDialog() {
        return alive && !isFinishing() && !isDestroyed();
    }

    // ------------------------------------------------------------ fetching and patching

    /** Runs the prepare step off the UI thread; force re-fetches even when the data is current. */
    private void startSync(boolean force) {
        if (busy) return;
        busy = true;
        // reading the installed copy takes no time worth a message
        if (force) panel().showPreparing();
        else ui.postDelayed(preparing, 400);
        worker.execute(() -> {
            try {
                SiteSync.prepare(this, force, (done, total) -> ui.post(() -> {
                    ui.removeCallbacks(preparing);
                    if (alive && busy) panel().showProgress(done, total);
                }));
                if (force) UpdatePrompt.fetched(prefs());
                ui.post(() -> {
                    ui.removeCallbacks(preparing);
                    if (!alive) return;
                    busy = false;
                    BootTrace.mark("files ready");
                    startGame();
                    BootTrace.mark("startGame done");
                    checkForUpdate();
                    BootTrace.mark("update check begun");
                });
            } catch (Exception e) {
                Log.w(TAG, "site sync failed", e);
                ui.post(() -> {
                    ui.removeCallbacks(preparing);
                    if (!alive) return;
                    busy = false;
                    showSyncError(e);
                });
            }
        });
    }

    private void showSyncError(Exception e) {
        String reason = e.getMessage() != null ? e.getMessage() : e.getClass().getSimpleName();
        if (e instanceof SiteSync.UnreadableException) {
            panel().showUnreadable(reason);
            return;
        }
        // a changed site (a patch anchor gone, a file renamed) needs a new app version; retrying will not help
        boolean siteChanged = e instanceof PatchEngine.PatchException || e instanceof Downloads.FatalDownloadException;
        panel().showFetchError(siteChanged, SiteSync.hasData(this), reason);
    }

    private void keepData() {
        startGame();
    }

    private final Runnable preparing = () -> { if (alive && busy) panel().showPreparing(); };

    /** The setup panel, on the screen. */
    private SetupPanel panel() {
        if (setup == null) setup = new SetupPanel(this, () -> startSync(false), this::keepData, () -> startSync(true));
        pages.show(setup.view);
        game.shown();
        return setup;
    }

    private void refreshData() {
        if (!isOnline()) {
            Toast.makeText(this, "オフラインのため更新できません", Toast.LENGTH_SHORT).show();
            return;
        }
        stopNative();
        closeWeb();
        startSync(true);
    }

    private void checkForUpdate() {
        if (!isOnline()) return;
        UpdatePrompt.check(this, prefs(), key -> ui.post(() -> {
            if (!canShowDialog() || busy) return;
            new AlertDialog.Builder(this)
                    .setTitle("ゲームが更新されています")
                    .setMessage("公式サイトに新しい版があります。データを取り直しますか？\n"
                            + "（約14MBの通信です。取り直せなかったときは今のデータのまま遊べます）\n\n"
                            + "あとで行う場合は、終了確認の「設定」→「データ更新」から。")
                    .setPositiveButton("更新する", (d, w) -> refreshData())
                    .setNegativeButton("あとで", (d, w) -> UpdatePrompt.decline(prefs(), key))
                    .show();
        }));
    }

    // ------------------------------------------------------------ engine

    private SharedPreferences prefs() { return getSharedPreferences(PREFS, MODE_PRIVATE); }

    /**
     * am start ... --es engine native|webview (persisted), --es dyart_diag '{...}' (this start).
     * Debuggable builds only: any app can start this Activity. Release builds take the engine from
     * EngineReceiver (shell only).
     */
    private void applyDebugExtras(Intent intent) {
        if (!debuggable || intent == null) return;
        String diag = intent.getStringExtra("dyart_diag");
        if (diag != null) runtimeDiag = diag;
        String engine = intent.getStringExtra("engine");
        if ("native".equals(engine) || "webview".equals(engine)) prefs().edit().putString(PREF_ENGINE, engine).apply();
    }

    private boolean nativeEngine() {
        return !nativeFailed && "native".equals(prefs().getString(PREF_ENGINE, "native")) && NativeRuntime.available();
    }

    /** Opens the game with the selected engine. */
    private void startGame() {
        if (nativeEngine()) {
            startNative(null);
        } else {
            stopNative();
            openInWebView(GameWebView.START_URL);
        }
    }

    private void openInWebView(String url) {
        CookieStore.handOver(this);
        if (web == null) web = new GameWebView(this, debuggable, this);
        pages.show(web.view);
        game.shown();
        web.open(url);
    }

    private void closeWeb() {
        if (web == null) return;
        web.destroy();
        web = null;
    }

    @Override
    public void onFirstFrame() {
        if (!alive || runtime == null) return;
        game.shown();
        pages.hide();
    }

    /** The game plays as ever, only not as fast: said once for each version of the game. */
    @Override
    public void onGameChanged(String which) {
        if (!alive) return;
        if (which.equals(prefs().getString("toldChanged", null))) return;
        prefs().edit().putString("toldChanged", which).apply();
        Toast.makeText(this, "ゲームの更新で、一部の高速化が使えません。そのまま遊べます。", Toast.LENGTH_LONG).show();
    }

    /** url: the m.html URL to open (keeps its ?query and #fragment); null for the plain page. */
    private void startNative(String url) {
        stopNative();
        manualInWebView = false;
        closeWeb();
        NativeRuntime rt = new NativeRuntime(this, SiteSync.siteDir(this).getPath());
        Boot boot = new Boot(this, isOnline(), debuggable, url, runtimeDiag);
        rt.prepare(debuggable, boot.v8Workers);
        rt.start(boot);
        show(rt);
    }

    /** A page that is starting gets its place in the window. */
    private void show(NativeRuntime rt) {
        runtime = rt;
        NativeRuntime.nPlainCursor(plainCursor());
        rt.attach(this, game.view, this);
        game.attach(rt);
        if (game.view.getWidth() > 0) {
            rt.layout(game.view.getWidth(), game.view.getHeight());
            return;
        }
        String window = windowKey();
        int[] last = window != null ? Boot.lastLayout(this, window) : null;
        if (last != null) rt.layout(last[0], last[1]);   // it will be the same; if not, the page gets a resize event
        game.view.addOnLayoutChangeListener(new View.OnLayoutChangeListener() {
            @Override
            public void onLayoutChange(View v, int l, int t, int r, int b, int ol, int ot, int or, int ob) {
                if (r - l <= 0 || b - t <= 0) return;
                v.removeOnLayoutChangeListener(this);
                BootTrace.mark("laid out");
                rt.layout(r - l, b - t);
                if (window != null && (last == null || last[0] != r - l || last[1] != b - t)) Boot.keepLayout(MainActivity.this, window, r - l, b - t);
            }
        });
    }

    /** All that the game view's size depends on, known before the layout; null before Android 11. */
    private String windowKey() {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.R) return null;
        return getWindowManager().getCurrentWindowMetrics().getBounds() + " " + isInMultiWindowMode() + " "
                + getResources().getDisplayMetrics().densityDpi + " " + Build.FINGERPRINT;
    }

    private void stopNative() {
        if (runtime == null) return;
        NativeRuntime rt = runtime;
        runtime = null;
        // the surface first: it is detached while the JS thread still runs (no wait on a
        // thread that has already quit), then the page ends
        long t0 = SystemClock.uptimeMillis();
        game.attach(null);
        rt.destroy();
        if (debuggable) Log.d(TAG, "native engine stopped in " + (SystemClock.uptimeMillis() - t0) + " ms (UI thread)");
    }

    /** The native runtime could not start: the game opens in the WebView instead (for this process). */
    @Override
    public void onRuntimeFailed() {
        if (!alive) return;
        Log.w(TAG, "native runtime failed; using the WebView");
        nativeFailed = true;
        startGame();
    }

    // ------------------------------------------------------------ navigation

    /** The native runtime's page navigates. */
    @Override
    public void onNavigate(String url) {
        if (!alive || runtime == null) return;
        Uri uri = Uri.parse(url);
        NetPolicy.Route route = GameWebView.route(uri);
        if (route != null && route.isGamePage()) {
            startNative(url);   // (re)load, with the URL's query and fragment
        } else if (route != null && !route.isPdf()) {
            // the manual (or another stored page) opens in the WebView, leaving the game
            stopNative();
            manualInWebView = true;
            openInWebView(url);
        } else {
            openOutside(uri);
        }
    }

    /** A page in the WebView navigates. */
    @Override
    public boolean onOpen(Uri uri, NetPolicy.Route route, boolean mainFrame) {
        if (route != null && !route.isPdf()) {
            if (!manualInWebView || !nativeEngine() || !route.isGamePage()) return false;
            ui.post(() -> { if (alive) startNative(null); });   // back to the game, in the native runtime
            return true;
        }
        if (mainFrame) openOutside(uri);
        return true;
    }

    /** Share links go to the share sheet; other sites are never opened, neither here nor in a browser. */
    private void openOutside(Uri uri) {
        if (ShareLinks.open(this, uri)) return;
        String scheme = uri.getScheme();
        if (("http".equals(scheme) || "https".equals(scheme)) && canShowDialog()) {
            Toast.makeText(this, "アプリ内では開けません", Toast.LENGTH_SHORT).show();
        }
    }

    // ------------------------------------------------------------ network state

    private boolean isOnline() { return Prestart.isOnline(this); }

    private void watchNetwork() {
        ConnectivityManager.NetworkCallback callback = new ConnectivityManager.NetworkCallback() {
            @Override public void onAvailable(Network n) { ui.post(() -> notifyOnline()); }
            @Override public void onLost(Network n) { ui.post(() -> notifyOnline()); }
        };
        try {
            getSystemService(ConnectivityManager.class).registerDefaultNetworkCallback(callback);
            netCallback = callback;
        } catch (RuntimeException e) {
            // Android limits the callbacks per app (TooManyRequestsException). The game still runs;
            // navigator.onLine then keeps the value it had when the page was opened.
            Log.w(TAG, "network changes will not reach the page", e);
        }
    }

    private void notifyOnline() {
        if (runtime != null) runtime.event(isOnline() ? "online" : "offline", "");
    }

    // ------------------------------------------------------------ back key and settings

    @Override
    public void onBackPressed() {
        // API 33+ goes through the registered OnBackInvokedCallback instead.
        handleBack();
    }

    private void handleBack() {
        if (!alive || (exitDialog != null && exitDialog.isShowing())) return;
        if (web != null && web.goBackInManual(manualInWebView)) return;
        if (manualInWebView && nativeEngine()) {
            startNative(null);   // back from the manual to the game (the WebView engine goes back to m.html, reloading it)
            return;
        }
        exitDialog = new AlertDialog.Builder(this)
                .setMessage("ゲームを終了しますか？")
                .setPositiveButton("終了", (dialog, which) -> finish())
                .setNegativeButton("キャンセル", null)
                .setNeutralButton("設定", (dialog, which) -> showSettings())
                .show();
    }

    /** 1.1.3 had three ways to choose from, 2 was the plain one. */
    private void moveOldSettings() {
        int way = prefs().getInt("cursorWay", -1);
        if (way >= 0) prefs().edit().putBoolean(PREF_PLAIN_CURSOR, way == 2).remove("cursorWay").apply();
    }

    private boolean plainCursor() { return prefs().getBoolean(PREF_PLAIN_CURSOR, false); }

    /** For a look from afar at devices that cannot be measured: which way the cursor takes there. */
    private static String cursorReader(boolean nativeOn) {
        int reader = nativeOn ? NativeRuntime.nCursorReader() : 0;
        return reader == 1 ? "・直接表示" : reader == 2 ? "・GPU合成" : "";
    }

    private void showSettings() {
        if (!canShowDialog()) return;
        String update = UpdatePrompt.available(prefs()) ? "データ更新（公式サイトに新しい版があります）" : "データ更新";
        boolean nativeOn = nativeEngine();
        String engine = "実行エンジン: " + (nativeOn ? "ネイティブ（標準）" : "WebView（予備）") + " → 切り替える";
        boolean plain = plainCursor();
        String cursor = "バットのカーソル: " + (plain ? "ゲーム画面と一緒（予備）" : "最速（標準" + cursorReader(nativeOn) + "）") + " → 切り替える";
        String[] items = nativeOn ? new String[] {update, engine, cursor}
                : NativeRuntime.available() ? new String[] {update, engine} : new String[] {update};
        new AlertDialog.Builder(this)
                .setItems(items, (dialog, which) -> {
                    if (which == 0) {
                        refreshData();
                    } else if (which == 2) {
                        prefs().edit().putBoolean(PREF_PLAIN_CURSOR, !plain).apply();
                        NativeRuntime.nPlainCursor(!plain);
                    } else {
                        prefs().edit().putString(PREF_ENGINE, nativeOn ? "webview" : "native").apply();
                        if (!busy) startGame();
                    }
                })
                .setNegativeButton("閉じる", null)
                .show();
    }
}

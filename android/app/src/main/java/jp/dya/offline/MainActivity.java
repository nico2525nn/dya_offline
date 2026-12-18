// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.ActivityNotFoundException;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.ApplicationInfo;
import android.graphics.Color;
import android.net.ConnectivityManager;
import android.net.LocalServerSocket;
import android.net.LocalSocket;
import android.net.Network;
import android.net.NetworkCapabilities;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.view.ViewParent;
import android.view.Window;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.webkit.ConsoleMessage;
import android.webkit.JsPromptResult;
import android.webkit.JsResult;
import android.webkit.WebChromeClient;
import android.webkit.WebResourceRequest;
import android.webkit.WebResourceResponse;
import android.webkit.WebSettings;
import android.webkit.WebView;
import android.webkit.WebViewClient;
import android.widget.Button;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.TextView;
import android.widget.Toast;
import android.window.OnBackInvokedDispatcher;

import java.io.BufferedReader;
import java.io.ByteArrayInputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.util.HashMap;
import java.util.Locale;
import java.util.Map;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

import jp.dya.offline.rt.Boot;
import jp.dya.offline.rt.NativeRuntime;

import org.json.JSONArray;
import org.json.JSONException;

/**
 * ダイナマイト野球 オフライン版（個人用）。
 *
 * On first start the game and the manual are downloaded from dya.jp and
 * patched on the device (see SiteSync / PatchEngine). After that everything is
 * served from app storage under the real https://dya.jp origin, so the CPU mode
 * runs without a network. Only online play and accounts reach the network.
 */
public class MainActivity extends Activity {

    private static final String TAG = "DYAOffline";
    private static final String START_URL = "https://dya.jp/d11/m.html";
    private static final String SITE_HOST = "dya.jp";
    /** Hosts outside dya.jp the game may reach: online play and accounts only. */
    private static final String[] ONLINE_HOSTS = {"db.dya.jp", "sv2.splaxserver.net", "play.splax.net"};
    /**
     * Content-Security-Policy for the game's HTML. 'unsafe-inline' and 'unsafe-eval'
     * are needed because the original code uses inline handlers and string timers.
     */
    private static final String CONTENT_SECURITY_POLICY =
            "default-src 'none'; "
            + "script-src https://dya.jp 'unsafe-inline' 'unsafe-eval'; "
            + "style-src https://dya.jp 'unsafe-inline'; "
            + "img-src https://dya.jp data: blob:; "
            + "media-src https://dya.jp data: blob:; "
            + "font-src https://dya.jp data:; "
            + "connect-src https://dya.jp https://db.dya.jp https://sv2.splaxserver.net https://play.splax.net wss://sv2.splaxserver.net; "
            + "frame-src 'none'; object-src 'none'; base-uri 'self'; form-action 'none'";

    private WebView webView;
    private LinearLayout setupPanel;
    private TextView setupText;
    private ProgressBar setupBar;
    private Button setupRetry;
    private Button setupContinue;
    private AlertDialog exitDialog;

    private final ExecutorService worker = Executors.newSingleThreadExecutor();
    private final Handler ui = new Handler(Looper.getMainLooper());
    /** True from the moment this Activity is created until onDestroy. */
    private boolean alive = true;
    /** A fetch or install is running (or about to) for this Activity. */
    private boolean busy = false;
    private boolean debuggable = false;

    /** Engine setting: "native" (default; falls back to WebView if the runtime cannot load) or "webview". */
    private static final String PREFS = "settings";
    private static final String PREF_ENGINE = "engine";
    /** Update check: the newer site version the user already answered, and when it last ran. */
    private static final String PREF_UPDATE_SEEN = "updateSeen";
    private static final String PREF_UPDATE_CHECKED = "updateChecked";
    private static final long UPDATE_CHECK_INTERVAL_MS = 3 * 60 * 60 * 1000L;
    /** The site has a newer game than the stored copy (found by UpdateCheck in this process). */
    private static volatile boolean updateAvailable = false;
    private FrameLayout root;
    private NativeRuntime runtime;
    /** The WebView shows the manual while the native runtime is the engine. */
    private boolean manualInWebView = false;
    /** The native runtime failed to start in this process (it stays on the WebView until restart). */
    private static boolean nativeFailed = false;
    private ConnectivityManager.NetworkCallback netCallback;
    private LocalServerSocket debugServer;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);

        debuggable = (getApplicationInfo().flags & ApplicationInfo.FLAG_DEBUGGABLE) != 0;
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        getWindow().setBackgroundDrawableResource(android.R.color.black);
        if (debuggable) {
            WebView.setWebContentsDebuggingEnabled(true);
        }

        // No background on the root: the window background (black) is the only layer under the
        // WebView, and hideSetup() drops that too (see there).
        root = new FrameLayout(this);
        applyEngineExtra(getIntent());

        webView = new WebView(this);
        webView.setBackgroundColor(Color.BLACK);
        webView.setOverScrollMode(View.OVER_SCROLL_NEVER);
        webView.setVerticalScrollBarEnabled(false);
        webView.setHorizontalScrollBarEnabled(false);
        webView.setRendererPriorityPolicy(WebView.RENDERER_PRIORITY_IMPORTANT, false);
        root.addView(webView, new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.MATCH_PARENT));

        buildSetupPanel();
        root.addView(setupPanel, new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.MATCH_PARENT));

        setContentView(root);
        enterImmersiveMode();

        configureWebView();
        webView.setWebViewClient(new GameWebViewClient());
        webView.setWebChromeClient(new GameChromeClient());

        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            // Predictive back: the callback gets the system back gesture on API 33+.
            getOnBackInvokedDispatcher().registerOnBackInvokedCallback(
                    OnBackInvokedDispatcher.PRIORITY_DEFAULT, this::handleBack);
        }

        // Shows the panel only while something is actually being fetched or patched.
        startSync(false);
        watchNetwork();
        if (debuggable) startDebugServer();
    }

    @Override
    protected void onNewIntent(Intent intent) {
        super.onNewIntent(intent);
        applyEngineExtra(intent);
    }

    // ------------------------------------------------------------ engine selection

    /**
     * am start ... --es engine native|webview (persisted; tests). Debuggable builds only: any app
     * can start this Activity. Release builds take the setting from EngineReceiver (shell only).
     */
    private void applyEngineExtra(Intent intent) {
        if (!debuggable) return;
        String d = intent != null ? intent.getStringExtra("dyart_diag") : null;
        if (d != null) jp.dya.offline.rt.Boot.diag = d;
        String e = intent != null ? intent.getStringExtra("engine") : null;
        if ("native".equals(e) || "webview".equals(e)) {
            getSharedPreferences(PREFS, MODE_PRIVATE).edit().putString(PREF_ENGINE, e).apply();
        }
    }

    private boolean nativeEngine() {
        return !nativeFailed
                && "native".equals(getSharedPreferences(PREFS, MODE_PRIVATE).getString(PREF_ENGINE, "native"))
                && NativeRuntime.available();
    }

    /** Opens the game with the selected engine. */
    private void startGame() {
        if (!nativeEngine()) {
            stopNative();
            webView.onResume();
            webView.resumeTimers();
            webView.setVisibility(View.VISIBLE);
            webView.loadUrl(START_URL);
            return;
        }
        startNative();
    }

    private void startNative() { startNative(null); }

    /** url: the m.html URL to open (keeps its ?query and #fragment); null for the plain page. */
    private void startNative(String url) {
        stopNative();
        manualInWebView = false;
        webView.loadUrl("about:blank");
        webView.clearHistory();
        webView.setVisibility(View.GONE);
        // the hidden WebView would keep asking for frames (and timers) while the game runs natively
        webView.onPause();
        webView.pauseTimers();
        final NativeRuntime rt = new NativeRuntime(this, SiteSync.siteDir(this).getPath(), new NativeRuntime.Shell() {
            @Override public void onNavigate(String url) { onRuntimeNavigate(url); }
            @Override public void onRuntimeFailed() { onNativeFailed(); }
        });
        runtime = rt;
        root.addView(rt.view, 1, new FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT));
        rt.view.addOnLayoutChangeListener(new View.OnLayoutChangeListener() {
            @Override
            public void onLayoutChange(View v, int l, int t, int r, int b, int ol, int ot, int or, int ob) {
                if (r - l <= 0 || b - t <= 0) return;
                v.removeOnLayoutChangeListener(this);
                if (runtime != rt) return;
                rt.start(Boot.build(MainActivity.this, r - l, b - t, isOnline(), debuggable, url));
            }
        });
    }

    private void stopNative() {
        if (runtime == null) return;
        NativeRuntime rt = runtime;
        runtime = null;
        // the view first: its surface is detached while the JS thread still runs (no wait on a
        // thread that has already quit), then the page ends
        long t0 = android.os.SystemClock.uptimeMillis();
        root.removeView(rt.view);
        rt.destroy();
        if (debuggable) Log.d(TAG, "native engine stopped in " + (android.os.SystemClock.uptimeMillis() - t0) + " ms (UI thread)");
    }

    /** The native runtime could not start: the game opens in the WebView instead (for this process). */
    private void onNativeFailed() {
        if (!alive) return;
        Log.w(TAG, "native runtime failed; using the WebView");
        nativeFailed = true;
        stopNative();
        startGame();
    }

    /** Navigations from the native runtime, routed like the WebView's shouldOverrideUrlLoading. */
    private void onRuntimeNavigate(String url) {
        if (!alive || runtime == null) return;
        Uri uri = Uri.parse(url);
        String[] route = localRoute(uri);
        if (route != null && "game".equals(route[0]) && "m.html".equals(route[1])) {
            startNative(url);   // (re)load, with the URL's query and fragment
            return;
        }
        if (route != null && !isPdf(uri)) {
            // the manual (or another stored page) opens in the WebView, leaving the game
            stopNative();
            manualInWebView = true;
            webView.onResume();
            webView.resumeTimers();
            webView.setVisibility(View.VISIBLE);
            webView.loadUrl(url);
            return;
        }
        if (openShare(uri)) return;
        String scheme = uri.getScheme();
        if (("http".equals(scheme) || "https".equals(scheme)) && canShowDialog()) {
            Toast.makeText(this, "アプリ内では開けません", Toast.LENGTH_SHORT).show();
        }
    }

    private void watchNetwork() {
        ConnectivityManager cm = (ConnectivityManager) getSystemService(CONNECTIVITY_SERVICE);
        if (cm == null) return;
        netCallback = new ConnectivityManager.NetworkCallback() {
            @Override public void onAvailable(Network n) { ui.post(() -> notifyOnline()); }
            @Override public void onLost(Network n) { ui.post(() -> notifyOnline()); }
        };
        try { cm.registerDefaultNetworkCallback(netCallback); } catch (RuntimeException e) { netCallback = null; }
    }

    private void notifyOnline() {
        if (runtime != null) runtime.event(isOnline() ? "online" : "offline", "");
    }

    /** Debuggable builds: evaluates JavaScript in the native runtime over adb (localabstract:dyart_debug). */
    private void startDebugServer() {
        Thread t = new Thread(() -> {
            try {
                debugServer = new LocalServerSocket("dyart_debug");
                while (alive) {
                    LocalSocket s = debugServer.accept();
                    Thread c = new Thread(() -> serveDebug(s), "dyart-debug-client");
                    c.setDaemon(true);
                    c.start();
                }
            } catch (IOException e) {
                Log.d(TAG, "debug server stopped");
            }
        }, "dyart-debug");
        t.setDaemon(true);
        t.start();
    }

    private void serveDebug(LocalSocket s) {
        try (LocalSocket sock = s) {
            // only adb's shell user or this app itself (other apps on the device can reach abstract sockets)
            int uid = sock.getPeerCredentials().getUid();
            if (uid != android.os.Process.SHELL_UID && uid != android.os.Process.myUid()) return;
            BufferedReader in = new BufferedReader(new InputStreamReader(sock.getInputStream(), StandardCharsets.UTF_8));
            OutputStream out = sock.getOutputStream();
            for (String line; (line = in.readLine()) != null; ) {
                String code;
                try { code = new JSONArray("[" + line + "]").getString(0); } catch (JSONException e) { code = line; }
                NativeRuntime rt = runtime;
                String r = rt != null ? rt.evalBlocking(code) : "ERR no runtime";
                out.write((new JSONArray().put(r == null ? "null" : r).toString() + "\n").getBytes(StandardCharsets.UTF_8));
                out.flush();
            }
        } catch (IOException ignored) {
        }
    }

    @Override
    protected void onDestroy() {
        alive = false;
        worker.shutdownNow();
        stopNative();
        if (netCallback != null) {
            ConnectivityManager cm = (ConnectivityManager) getSystemService(CONNECTIVITY_SERVICE);
            try { cm.unregisterNetworkCallback(netCallback); } catch (RuntimeException ignored) { }
        }
        if (debugServer != null) { try { debugServer.close(); } catch (IOException ignored) { } }
        if (exitDialog != null) {
            exitDialog.dismiss();
            exitDialog = null;
        }
        if (webView != null) {
            ViewParent parent = webView.getParent();
            if (parent instanceof ViewGroup) {
                ((ViewGroup) parent).removeView(webView);
            }
            webView.stopLoading();
            webView.setWebChromeClient(null);
            webView.setWebViewClient(null);
            webView.destroy();
            webView = null;
        }
        super.onDestroy();
    }

    // ------------------------------------------------------------ setup screen

    private void buildSetupPanel() {
        setupPanel = new LinearLayout(this);
        setupPanel.setOrientation(LinearLayout.VERTICAL);
        setupPanel.setGravity(Gravity.CENTER);
        setupPanel.setBackgroundColor(Color.BLACK);
        int pad = dp(32);
        setupPanel.setPadding(pad, pad, pad, pad);

        setupText = new TextView(this);
        setupText.setTextColor(Color.WHITE);
        setupText.setTextSize(16);
        setupText.setGravity(Gravity.CENTER);
        setupPanel.addView(setupText, new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT));

        setupBar = new ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal);
        setupBar.setMax(100);
        LinearLayout.LayoutParams barParams = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        barParams.topMargin = dp(20);
        setupPanel.addView(setupBar, barParams);

        setupRetry = new Button(this);
        setupRetry.setText("再試行");
        setupRetry.setOnClickListener(v -> startSync(false));
        setupRetry.setVisibility(View.GONE);
        setupPanel.addView(setupRetry);

        setupContinue = new Button(this);
        setupContinue.setText("今のデータで続ける");
        setupContinue.setOnClickListener(v -> {
            hideSetup();
            startGame();
        });
        setupContinue.setVisibility(View.GONE);
        setupPanel.addView(setupContinue);

        setupPanel.setVisibility(View.VISIBLE);
    }

    /** Runs the prepare step off the UI thread; force re-fetches even when the data is current. */
    private void startSync(boolean force) {
        if (busy) {
            return;
        }
        busy = true;
        showSetupProgress();
        worker.execute(() -> {
            try {
                SiteSync.prepare(MainActivity.this, force, (done, total) -> ui.post(() -> {
                    if (!alive) return;
                    setupBar.setProgress(total > 0 ? done * 100 / total : 0);
                    setupText.setText("データを取得・パッチ適用中…\n" + done + " / " + total);
                }));
                if (force) updateAvailable = false;
                ui.post(() -> {
                    if (!alive) return;
                    busy = false;
                    hideSetup();
                    startGame();
                    maybeCheckForUpdate();
                });
            } catch (Exception e) {
                Log.w(TAG, "site sync failed", e);
                String reason = e.getMessage() != null ? e.getMessage() : e.getClass().getSimpleName();
                // a changed site (a patch anchor gone, a file renamed) needs a new app version;
                // retrying will not help
                boolean siteChanged = e instanceof PatchEngine.PatchException || e instanceof SiteSync.FatalDownloadException;
                ui.post(() -> {
                    if (!alive) return;
                    busy = false;
                    showSetupError(siteChanged, reason);
                });
            }
        });
    }

    private void showSetupProgress() {
        setupText.setText("データを準備しています…");
        setupBar.setProgress(0);
        setupBar.setVisibility(View.VISIBLE);
        setupRetry.setVisibility(View.GONE);
        setupContinue.setVisibility(View.GONE);
        setupPanel.setVisibility(View.VISIBLE);
    }

    private void showSetupError(boolean siteChanged, String reason) {
        setupText.setText(siteChanged
                ? "公式サイトの更新に、このアプリがまだ対応していません。\n"
                        + (SiteSync.hasData(this) ? "今のデータのまま遊べます。" : "") + "アプリの更新をお待ちください。\n\n" + reason
                : "データの取得に失敗しました。\nインターネット接続を確認して再試行してください。\n\n" + reason);
        setupBar.setVisibility(View.GONE);
        setupRetry.setVisibility(View.VISIBLE);
        setupContinue.setVisibility(SiteSync.hasData(this) ? View.VISIBLE : View.GONE);
        setupPanel.setVisibility(View.VISIBLE);
    }

    private void hideSetup() {
        setupPanel.setVisibility(View.GONE);
        // The WebView now covers the whole window with an opaque black background of its own, so
        // the window background would only be painted underneath it on every frame (a full-screen
        // fill that is never seen). The setup panel brings its own black background when shown.
        getWindow().setBackgroundDrawable(null);
    }

    private int dp(int value) {
        return Math.round(value * getResources().getDisplayMetrics().density);
    }

    // ------------------------------------------------------------ WebView setup

    private void configureWebView() {
        WebSettings s = webView.getSettings();
        s.setJavaScriptEnabled(true);
        s.setDomStorageEnabled(true);
        s.setAllowFileAccess(false);
        s.setAllowContentAccess(false);
        s.setMediaPlaybackRequiresUserGesture(false);
        s.setSupportZoom(false);
        s.setBuiltInZoomControls(false);
        s.setDisplayZoomControls(false);
        s.setTextZoom(100);
        s.setMixedContentMode(WebSettings.MIXED_CONTENT_NEVER_ALLOW);
        s.setCacheMode(WebSettings.LOAD_DEFAULT);
        s.setGeolocationEnabled(false);
        s.setSaveFormData(false);
    }

    private void enterImmersiveMode() {
        Window window = getWindow();
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            window.setDecorFitsSystemWindows(false);
            WindowInsetsController controller = window.getInsetsController();
            if (controller != null) {
                controller.hide(WindowInsets.Type.systemBars());
                controller.setSystemBarsBehavior(
                        WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
            }
        } else {
            window.getDecorView().setSystemUiVisibility(
                    View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                            | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
                            | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                            | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                            | View.SYSTEM_UI_FLAG_FULLSCREEN
                            | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY);
        }
    }

    @Override
    public void onWindowFocusChanged(boolean hasFocus) {
        super.onWindowFocusChanged(hasFocus);
        if (hasFocus) {
            enterImmersiveMode();
        }
    }

    @Override
    protected void onResume() {
        super.onResume();
        if (webView != null && runtime == null) {
            webView.onResume();
            webView.resumeTimers();
        }
        if (runtime != null) runtime.resume();
        enterImmersiveMode();
    }

    @Override
    protected void onPause() {
        if (runtime != null) runtime.pause();
        if (webView != null) {
            webView.onPause();
            webView.pauseTimers();
        }
        super.onPause();
    }

    // ------------------------------------------------------------ back / exit

    @Override
    public void onBackPressed() {
        // API 33+ goes through the registered OnBackInvokedCallback instead.
        handleBack();
    }

    private void handleBack() {
        if (!alive || (exitDialog != null && exitDialog.isShowing())) {
            return;
        }
        if (webView != null && webView.canGoBack() && isManualUrl(webView.getUrl())) {
            // with the native engine the page before the first manual page is not the game
            android.webkit.WebBackForwardList list = webView.copyBackForwardList();
            int i = list.getCurrentIndex();
            String prev = i > 0 ? list.getItemAtIndex(i - 1).getUrl() : null;
            if (!manualInWebView || isManualUrl(prev)) {
                webView.goBack();
                return;
            }
        }
        if (manualInWebView && nativeEngine() && webView != null) {
            // back from the manual to the game (the WebView build goes back to m.html, reloading it)
            startNative();
            return;
        }
        exitDialog = new AlertDialog.Builder(this)
                .setMessage("ゲームを終了しますか？")
                .setPositiveButton("終了", (dialog, which) -> finish())
                .setNegativeButton("キャンセル", null)
                .setNeutralButton("設定", (dialog, which) -> showSettings())
                .create();
        exitDialog.show();
    }

    private void showSettings() {
        if (!canShowDialog()) return;
        boolean nativeOn = nativeEngine();
        String engine = "実行エンジン: " + (nativeOn ? "ネイティブ（標準）" : "WebView（予備）") + " → 切り替える";
        String[] items = NativeRuntime.available()
                ? new String[] {updateLabel(), engine}
                : new String[] {updateLabel()};
        new AlertDialog.Builder(this)
                .setItems(items, (dialog, which) -> {
                    if (which == 0) {
                        refreshData();
                    } else {
                        getSharedPreferences(PREFS, MODE_PRIVATE).edit()
                                .putString(PREF_ENGINE, nativeOn ? "webview" : "native").apply();
                        if (!busy) startGame();
                    }
                })
                .setNegativeButton("閉じる", null)
                .show();
    }

    private static String updateLabel() {
        return updateAvailable ? "データ更新（公式サイトに新しい版があります）" : "データ更新";
    }

    /**
     * Once per process (and at most every few hours), when online: asks the site whether the game
     * changed since the stored copy was fetched (UpdateCheck: m.html and the script's headers, a
     * few KB). A newer version is offered once in a dialog; the settings show it until fetched.
     */
    private static boolean updateChecked = false;

    private void maybeCheckForUpdate() {
        if (updateChecked || !isOnline()) return;
        SharedPreferences prefs = getSharedPreferences(PREFS, MODE_PRIVATE);
        long now = System.currentTimeMillis(), last = prefs.getLong(PREF_UPDATE_CHECKED, 0);
        if (now - last >= 0 && now - last < UPDATE_CHECK_INTERVAL_MS && !updateAvailable) return;
        updateChecked = true;
        new Thread(() -> {
            String newer;
            try {
                newer = UpdateCheck.newerVersion(getApplicationContext());
            } catch (Exception e) {
                Log.w(TAG, "update check failed: " + e);
                return;
            }
            prefs.edit().putLong(PREF_UPDATE_CHECKED, System.currentTimeMillis()).apply();
            if (newer == null) return;
            updateAvailable = true;
            ui.post(() -> {
                if (!canShowDialog() || busy) return;
                if (newer.equals(prefs.getString(PREF_UPDATE_SEEN, null))) return;   // asked before
                prefs.edit().putString(PREF_UPDATE_SEEN, newer).apply();
                new AlertDialog.Builder(this)
                        .setTitle("ゲームが更新されています")
                        .setMessage("公式サイトに新しい版があります。データを取り直しますか？\n"
                                + "（約14MBの通信です。取り直せなかったときは今のデータのまま遊べます）\n\n"
                                + "あとで行う場合は、終了確認の「設定」→「データ更新」から。")
                        .setPositiveButton("更新する", (d, w) -> refreshData())
                        .setNegativeButton("あとで", null)
                        .show();
            });
        }, "update-check").start();
    }

    private void refreshData() {
        if (!isOnline()) {
            Toast.makeText(this, "オフラインのため更新できません", Toast.LENGTH_SHORT).show();
            return;
        }
        stopNative();
        if (webView != null) {
            webView.loadUrl("about:blank");
        }
        startSync(true);
    }

    // ------------------------------------------------------------ URL routing

    /** Maps an https://dya.jp/... path to a stored folder ("game" or "manual") and a relative path. */
    private static String[] localRoute(Uri uri) {
        if (uri == null || !"https".equals(uri.getScheme())) return null;
        String host = uri.getHost();
        if (host == null || !SITE_HOST.equals(host.toLowerCase(Locale.ROOT))) return null;
        String path = uri.getPath();
        if (path == null) return null;
        if (path.startsWith("/d11/")) return new String[] {"game", path.substring("/d11/".length())};
        if (path.equals("/manual") || path.startsWith("/manual/")) {
            return new String[] {"manual", path.length() > "/manual/".length() ? path.substring("/manual/".length()) : ""};
        }
        return null;
    }

    private static boolean isLocalUrl(Uri uri) {
        return localRoute(uri) != null;
    }

    private static boolean isPdf(Uri uri) {
        String path = uri.getPath();
        return path != null && path.toLowerCase(Locale.ROOT).endsWith(".pdf");
    }

    private static boolean isManualUrl(String url) {
        if (url == null) return false;
        String[] route = localRoute(Uri.parse(url));
        return route != null && "manual".equals(route[0]);
    }

    private static boolean isOnlineHost(String host) {
        if (host == null) return false;
        String h = host.toLowerCase(Locale.ROOT);
        for (String allowed : ONLINE_HOSTS) {
            if (allowed.equals(h)) return true;
        }
        return false;
    }

    private boolean isOnline() {
        ConnectivityManager cm = (ConnectivityManager) getSystemService(CONNECTIVITY_SERVICE);
        if (cm == null) return false;
        Network network = cm.getActiveNetwork();
        if (network == null) return false;
        NetworkCapabilities caps = cm.getNetworkCapabilities(network);
        return caps != null && caps.hasCapability(NetworkCapabilities.NET_CAPABILITY_INTERNET);
    }

    private static String mimeTypeFor(String path) {
        String p = path.toLowerCase(Locale.ROOT);
        if (p.endsWith(".html") || p.endsWith(".htm")) return "text/html";
        if (p.endsWith(".js")) return "application/javascript";
        if (p.endsWith(".css")) return "text/css";
        if (p.endsWith(".json")) return "application/json";
        if (p.endsWith(".png")) return "image/png";
        if (p.endsWith(".jpg") || p.endsWith(".jpeg")) return "image/jpeg";
        if (p.endsWith(".gif")) return "image/gif";
        if (p.endsWith(".svg")) return "image/svg+xml";
        if (p.endsWith(".glb")) return "model/gltf-binary";
        if (p.endsWith(".gltf")) return "model/gltf+json";
        if (p.endsWith(".mp3")) return "audio/mpeg";
        if (p.endsWith(".ogg")) return "audio/ogg";
        if (p.endsWith(".wav")) return "audio/wav";
        if (p.endsWith(".mp4")) return "video/mp4";
        if (p.endsWith(".woff")) return "font/woff";
        if (p.endsWith(".woff2")) return "font/woff2";
        if (p.endsWith(".ttf")) return "font/ttf";
        return "application/octet-stream";
    }

    private static WebResourceResponse emptyResponse(int status) {
        // Blocked requests answer with a CORS header so the page sees a clean
        // empty response instead of a network error (keeps the console quiet).
        Map<String, String> headers = new HashMap<>();
        headers.put("Access-Control-Allow-Origin", "https://dya.jp");
        headers.put("Cache-Control", "no-store");
        return new WebResourceResponse(
                "text/plain",
                "utf-8",
                status,
                status == 204 ? "No Content" : "Blocked",
                headers,
                new ByteArrayInputStream(new byte[0]));
    }

    private static WebResourceResponse blocked(Uri uri) {
        // Host only: request paths can carry room IDs and must not reach the log.
        Log.d(TAG, "blocked request to " + uri.getHost());
        return emptyResponse(204);
    }

    /** The file for a relative path, or null if it resolves outside base. */
    private static File resolveInside(File base, String rel) {
        try {
            File candidate = new File(base, rel).getCanonicalFile();
            String root = base.getCanonicalPath() + File.separator;
            return candidate.getPath().startsWith(root) ? candidate : null;
        } catch (IOException e) {
            return null;
        }
    }

    /** Serves a stored file. Nothing under dya.jp is ever fetched over the network here. */
    private WebResourceResponse serveLocal(Uri uri) {
        String[] route = localRoute(uri);
        if (route == null) return emptyResponse(404);
        boolean manual = "manual".equals(route[0]);
        String rel = route[1];
        if (rel.isEmpty() || rel.endsWith("/")) {
            rel = rel + "index.html";
        }

        File base = manual ? SiteSync.manualDir(this) : SiteSync.gameDir(this);
        File file = resolveInside(base, rel);
        if (file == null || !file.isFile()) {
            return emptyResponse(404);
        }
        try {
            InputStream in = new FileInputStream(file);
            String mime = mimeTypeFor(rel);
            boolean isText = mime.startsWith("text/")
                    || mime.equals("application/javascript")
                    || mime.equals("application/json")
                    || mime.equals("model/gltf+json")
                    || mime.equals("image/svg+xml");
            WebResourceResponse response = new WebResourceResponse(
                    mime,
                    isText ? "utf-8" : null,
                    in);
            Map<String, String> headers = new HashMap<>();
            headers.put("Access-Control-Allow-Origin", "https://dya.jp");
            headers.put("Cache-Control", "no-store");
            if (mime.equals("text/html")) {
                headers.put("Content-Security-Policy", CONTENT_SECURITY_POLICY);
            }
            response.setResponseHeaders(headers);
            return response;
        } catch (IOException e) {
            Log.w(TAG, "cannot read a stored file");
            return emptyResponse(404);
        }
    }

    /** Hands LINE / Twitter / mail sharing to the native share sheet or mail app. */
    private boolean openShare(Uri uri) {
        String scheme = uri.getScheme();
        String host = uri.getHost() != null ? uri.getHost().toLowerCase(Locale.ROOT) : "";
        String path = uri.getPath() != null ? uri.getPath() : "";
        try {
            if ("mailto".equals(scheme)) {
                startActivity(new Intent(Intent.ACTION_SENDTO, uri));
                return true;
            }
            String text = null;
            if ("line.me".equals(host) && path.startsWith("/R/msg/text")) {
                String raw = uri.toString();
                int q = raw.indexOf('?');
                text = q >= 0 ? Uri.decode(raw.substring(q + 1)) : null;
            } else if (("twitter.com".equals(host) || "x.com".equals(host)) && "/share".equals(path)) {
                String body = uri.getQueryParameter("text");
                String link = uri.getQueryParameter("url");
                text = (body != null ? body : "") + (link != null ? " " + link : "");
            }
            if (text != null) {
                Intent send = new Intent(Intent.ACTION_SEND);
                send.setType("text/plain");
                send.putExtra(Intent.EXTRA_TEXT, text);
                startActivity(Intent.createChooser(send, "共有"));
                return true;
            }
        } catch (ActivityNotFoundException e) {
            Toast.makeText(this, "共有できるアプリがありません", Toast.LENGTH_SHORT).show();
            return true;
        }
        return false;
    }

    private boolean canShowDialog() {
        return alive && !isFinishing() && !isDestroyed();
    }

    private class GameWebViewClient extends WebViewClient {

        @Override
        public WebResourceResponse shouldInterceptRequest(WebView view, WebResourceRequest request) {
            Uri uri = request.getUrl();
            String scheme = uri.getScheme();
            if (!"https".equals(scheme) && !"http".equals(scheme)) {
                // data:, blob: and about: stay inside the WebView.
                return null;
            }
            String host = uri.getHost();
            if (host != null && SITE_HOST.equals(host.toLowerCase(Locale.ROOT))) {
                if ("https".equals(scheme) && isLocalUrl(uri)) {
                    return serveLocal(uri);
                }
                // Telemetry CGI and any other page on the site.
                return blocked(uri);
            }
            if (isOnlineHost(host) && "https".equals(scheme)) {
                return null;
            }
            // Ads, analytics and everything else: default deny.
            return blocked(uri);
        }

        @Override
        public boolean shouldOverrideUrlLoading(WebView view, WebResourceRequest request) {
            Uri uri = request.getUrl();
            // Game and manual pages stay in the WebView. PDFs cannot be shown here.
            if (isLocalUrl(uri) && !isPdf(uri)) {
                String[] route = localRoute(uri);
                if (manualInWebView && nativeEngine() && "game".equals(route[0]) && "m.html".equals(route[1])) {
                    view.post(MainActivity.this::startNative);   // the game runs in the native runtime
                    return true;
                }
                return false;
            }
            if (MainActivity.this.openShare(uri)) {
                return true;
            }
            // No external browser: other sites are never opened from inside the game.
            String scheme = uri.getScheme();
            boolean web = "http".equals(scheme) || "https".equals(scheme);
            if (web && request.isForMainFrame() && canShowDialog()) {
                Toast.makeText(MainActivity.this, "アプリ内では開けません", Toast.LENGTH_SHORT).show();
            }
            return true;
        }
    }

    private class GameChromeClient extends WebChromeClient {

        @Override
        public boolean onConsoleMessage(ConsoleMessage message) {
            if (debuggable) {
                Log.d(TAG, message.message());
            }
            return true;
        }

        @Override
        public boolean onJsAlert(WebView view, String url, String message, final JsResult result) {
            if (!canShowDialog()) {
                result.cancel();
                return true;
            }
            new AlertDialog.Builder(MainActivity.this)
                    .setMessage(message)
                    .setCancelable(false)
                    .setPositiveButton("OK", (dialog, which) -> result.confirm())
                    .show();
            return true;
        }

        @Override
        public boolean onJsConfirm(WebView view, String url, String message, final JsResult result) {
            if (!canShowDialog()) {
                result.cancel();
                return true;
            }
            new AlertDialog.Builder(MainActivity.this)
                    .setMessage(message)
                    .setCancelable(false)
                    .setPositiveButton("OK", (dialog, which) -> result.confirm())
                    .setNegativeButton("キャンセル", (dialog, which) -> result.cancel())
                    .show();
            return true;
        }

        @Override
        public boolean onJsPrompt(WebView view, String url, String message,
                                  String defaultValue, final JsPromptResult result) {
            if (!canShowDialog()) {
                result.cancel();
                return true;
            }
            final EditText input = new EditText(MainActivity.this);
            input.setText(defaultValue != null ? defaultValue : "");
            input.setSingleLine(false);
            new AlertDialog.Builder(MainActivity.this)
                    .setMessage(message)
                    .setView(input)
                    .setCancelable(false)
                    .setPositiveButton("OK", (dialog, which) -> result.confirm(input.getText().toString()))
                    .setNegativeButton("キャンセル", (dialog, which) -> result.cancel())
                    .show();
            return true;
        }
    }
}

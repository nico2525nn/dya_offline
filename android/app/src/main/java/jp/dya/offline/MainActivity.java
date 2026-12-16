package jp.dya.offline;

import android.app.Activity;
import android.app.AlertDialog;
import android.content.ActivityNotFoundException;
import android.content.Intent;
import android.content.pm.ApplicationInfo;
import android.graphics.Color;
import android.net.ConnectivityManager;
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

import java.io.ByteArrayInputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.util.HashMap;
import java.util.Map;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/**
 * ダイナマイト野球 オフライン版（個人用）。
 *
 * On first start the game and the manual are downloaded from dya.jp and
 * patched on the device (see SiteSync / PatchEngine). After that everything is
 * served from app storage under the real https://dya.jp origin, so the CPU mode
 * runs without a network while the online mode keeps working when connected.
 */
public class MainActivity extends Activity {

    private static final String TAG = "DYAOffline";
    private static final String START_URL = "https://dya.jp/d11/m.html";
    /** The only hosts outside dya.jp the game may reach: online play and accounts. */
    private static final String[] ONLINE_HOSTS = {"db.dya.jp", "sv2.splaxserver.net"};

    private WebView webView;
    private LinearLayout setupPanel;
    private TextView setupText;
    private ProgressBar setupBar;
    private Button setupRetry;
    private Button setupContinue;
    private AlertDialog exitDialog;

    private final ExecutorService worker = Executors.newSingleThreadExecutor();
    private final Handler ui = new Handler(Looper.getMainLooper());
    private boolean syncing = false;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);

        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        getWindow().setBackgroundDrawableResource(android.R.color.black);
        if ((getApplicationInfo().flags & ApplicationInfo.FLAG_DEBUGGABLE) != 0) {
            WebView.setWebContentsDebuggingEnabled(true);
        }

        FrameLayout root = new FrameLayout(this);
        root.setBackgroundColor(Color.BLACK);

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

        if (SiteSync.isReady(this)) {
            webView.loadUrl(START_URL);
        } else {
            startSync();
        }
    }

    @Override
    protected void onDestroy() {
        worker.shutdownNow();
        if (webView != null) {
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
        setupRetry.setOnClickListener(v -> startSync());
        setupRetry.setVisibility(View.GONE);
        setupPanel.addView(setupRetry);

        setupContinue = new Button(this);
        setupContinue.setText("今のデータで続ける");
        setupContinue.setOnClickListener(v -> {
            hideSetup();
            webView.loadUrl(START_URL);
        });
        setupContinue.setVisibility(View.GONE);
        setupPanel.addView(setupContinue);

        setupPanel.setVisibility(View.GONE);
    }

    private void startSync() {
        if (syncing) {
            return;
        }
        syncing = true;
        showSetupProgress();
        worker.execute(() -> {
            try {
                SiteSync.sync(MainActivity.this, (done, total) -> ui.post(() -> {
                    setupBar.setProgress(total > 0 ? done * 100 / total : 0);
                    setupText.setText("データを取得・パッチ適用中…\n" + done + " / " + total);
                }));
                ui.post(() -> {
                    syncing = false;
                    hideSetup();
                    if (webView != null) {
                        webView.loadUrl(START_URL);
                    }
                });
            } catch (Exception e) {
                Log.w(TAG, "site sync failed", e);
                String reason = e.getMessage() != null ? e.getMessage() : e.getClass().getSimpleName();
                ui.post(() -> {
                    syncing = false;
                    showSetupError(reason);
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

    private void showSetupError(String reason) {
        setupText.setText("データの取得に失敗しました。\nインターネット接続を確認して再試行してください。\n\n" + reason);
        setupBar.setVisibility(View.GONE);
        setupRetry.setVisibility(View.VISIBLE);
        setupContinue.setVisibility(SiteSync.isReady(this) ? View.VISIBLE : View.GONE);
        setupPanel.setVisibility(View.VISIBLE);
    }

    private void hideSetup() {
        setupPanel.setVisibility(View.GONE);
    }

    private int dp(int value) {
        return Math.round(value * getResources().getDisplayMetrics().density);
    }

    // ------------------------------------------------------------ WebView setup

    private void configureWebView() {
        WebSettings s = webView.getSettings();
        s.setJavaScriptEnabled(true);
        s.setDomStorageEnabled(true);
        s.setDatabaseEnabled(true);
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
        if (webView != null) {
            webView.onResume();
            webView.resumeTimers();
        }
        enterImmersiveMode();
    }

    @Override
    protected void onPause() {
        if (webView != null) {
            webView.onPause();
            webView.pauseTimers();
        }
        super.onPause();
    }

    // ------------------------------------------------------------ back / exit

    @Override
    public void onBackPressed() {
        handleBack();
    }

    private void handleBack() {
        if (exitDialog != null && exitDialog.isShowing()) {
            return;
        }
        if (webView != null && webView.canGoBack() && isManualUrl(webView.getUrl())) {
            webView.goBack();
            return;
        }
        exitDialog = new AlertDialog.Builder(this)
                .setMessage("ゲームを終了しますか？")
                .setPositiveButton("終了", (dialog, which) -> finish())
                .setNegativeButton("キャンセル", null)
                .setNeutralButton("データ更新", (dialog, which) -> refreshData())
                .create();
        exitDialog.show();
    }

    private void refreshData() {
        if (!isOnline()) {
            Toast.makeText(this, "オフラインのため更新できません", Toast.LENGTH_SHORT).show();
            return;
        }
        if (webView != null) {
            webView.loadUrl("about:blank");
        }
        startSync();
    }

    // ------------------------------------------------------------ URL routing

    /** Maps an https://dya.jp/... path to a stored folder ("game" or "manual") and a relative path. */
    private static String[] localRoute(Uri uri) {
        if (uri == null || !"dya.jp".equals(uri.getHost()) || uri.getPath() == null) return null;
        String path = uri.getPath();
        if (path.startsWith("/d11/")) return new String[] {"game", path.substring("/d11/".length())};
        if (path.equals("/manual") || path.startsWith("/manual/")) {
            return new String[] {"manual", path.length() > "/manual/".length() ? path.substring("/manual/".length()) : ""};
        }
        return null;
    }

    private static boolean isLocalUrl(Uri uri) {
        return localRoute(uri) != null;
    }

    private static boolean isManualUrl(String url) {
        if (url == null) return false;
        String[] route = localRoute(Uri.parse(url));
        return route != null && "manual".equals(route[0]);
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
        String p = path.toLowerCase();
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

    /** Serves a stored file. Nothing under dya.jp is ever fetched over the network here. */
    private WebResourceResponse serveLocal(Uri uri) {
        String[] route = localRoute(uri);
        if (route == null) return null;
        boolean manual = "manual".equals(route[0]);
        String rel = route[1];
        if (rel.isEmpty() || rel.endsWith("/")) {
            rel = rel + "index.html";
        }
        if (rel.contains("..")) {
            return emptyResponse(404);
        }

        File base = manual ? SiteSync.manualDir(this) : SiteSync.gameDir(this);
        File file = new File(base, rel);
        if (!file.isFile()) {
            Log.w(TAG, "not stored: " + route[0] + "/" + rel);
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
            response.setResponseHeaders(headers);
            return response;
        } catch (IOException e) {
            Log.w(TAG, "cannot read " + file, e);
            return emptyResponse(404);
        }
    }

    private static boolean isOnlineHost(String host) {
        if (host == null) return false;
        for (String allowed : ONLINE_HOSTS) {
            if (allowed.equals(host)) return true;
        }
        return false;
    }

    private static WebResourceResponse blocked(Uri uri) {
        Log.d(TAG, "blocked request to " + uri.getHost());
        return emptyResponse(204);
    }

    /** Hands LINE / Twitter / mail sharing to the native share sheet or mail app. */
    private boolean openShare(Uri uri) {
        String scheme = uri.getScheme();
        String host = uri.getHost();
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

    private class GameWebViewClient extends WebViewClient {

        @Override
        public WebResourceResponse shouldInterceptRequest(WebView view, WebResourceRequest request) {
            Uri uri = request.getUrl();
            String scheme = uri.getScheme();
            if (!"http".equals(scheme) && !"https".equals(scheme)) {
                // data:, blob: and about: stay inside the WebView.
                return null;
            }
            String host = uri.getHost();
            if ("dya.jp".equals(host)) {
                if (isLocalUrl(uri)) {
                    return serveLocal(uri);
                }
                // Telemetry CGI and any other page on the site.
                return blocked(uri);
            }
            if (isOnlineHost(host)) {
                return null;
            }
            // Ads, analytics and everything else: default deny.
            return blocked(uri);
        }

        @Override
        public boolean shouldOverrideUrlLoading(WebView view, WebResourceRequest request) {
            Uri uri = request.getUrl();
            String path = uri.getPath() != null ? uri.getPath().toLowerCase() : "";
            // Game and manual pages stay in the WebView. PDFs cannot be shown here.
            if (isLocalUrl(uri) && !path.endsWith(".pdf")) {
                return false;
            }
            if (MainActivity.this.openShare(uri)) {
                return true;
            }
            // No external browser: other sites are never opened from inside the game.
            Toast.makeText(MainActivity.this, "アプリ内では開けません", Toast.LENGTH_SHORT).show();
            return true;
        }

        @Override
        public void onPageFinished(WebView view, String url) {
            Log.i(TAG, "loaded " + url);
        }
    }

    private class GameChromeClient extends WebChromeClient {

        @Override
        public boolean onConsoleMessage(ConsoleMessage message) {
            Log.d(TAG, message.message() + " @" + message.sourceId() + ":" + message.lineNumber());
            return true;
        }

        @Override
        public boolean onJsAlert(WebView view, String url, String message, final JsResult result) {
            new AlertDialog.Builder(MainActivity.this)
                    .setMessage(message)
                    .setCancelable(false)
                    .setPositiveButton("OK", (dialog, which) -> result.confirm())
                    .show();
            return true;
        }

        @Override
        public boolean onJsConfirm(WebView view, String url, String message, final JsResult result) {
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

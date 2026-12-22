// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline;

import android.app.Activity;
import android.app.AlertDialog;
import android.graphics.Color;
import android.net.Uri;
import android.util.Log;
import android.view.View;
import android.view.ViewGroup;
import android.view.ViewParent;
import android.webkit.ConsoleMessage;
import android.webkit.JsPromptResult;
import android.webkit.JsResult;
import android.webkit.WebBackForwardList;
import android.webkit.WebChromeClient;
import android.webkit.WebResourceRequest;
import android.webkit.WebResourceResponse;
import android.webkit.WebSettings;
import android.webkit.WebView;
import android.webkit.WebViewClient;
import android.widget.EditText;

import java.io.ByteArrayInputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.util.HashMap;
import java.util.Map;

/**
 * The WebView: the fallback engine, and the viewer for the manual. Everything under dya.jp is
 * answered from app storage and NetPolicy decides about the rest.
 */
final class GameWebView {

    /** What the pages ask of the app (UI thread). */
    interface Shell {
        /** A page wants to open uri. True: the app took care of it. */
        boolean onOpen(Uri uri, NetPolicy.Route route, boolean mainFrame);
        boolean canShowDialog();
    }

    private static final String TAG = "DYAOffline";
    static final String START_URL = NetPolicy.ORIGIN + "/d11/m.html";

    final WebView view;
    private final Activity activity;
    private final Shell shell;
    private final boolean debuggable;

    GameWebView(Activity activity, boolean debuggable, Shell shell) {
        this.activity = activity;
        this.debuggable = debuggable;
        this.shell = shell;
        if (debuggable) WebView.setWebContentsDebuggingEnabled(true);
        view = new WebView(activity);
        view.setBackgroundColor(Color.BLACK);
        view.setOverScrollMode(View.OVER_SCROLL_NEVER);
        view.setVerticalScrollBarEnabled(false);
        view.setHorizontalScrollBarEnabled(false);
        view.setRendererPriorityPolicy(WebView.RENDERER_PRIORITY_IMPORTANT, false);
        configure(view.getSettings());
        view.setWebViewClient(new Client());
        view.setWebChromeClient(new Chrome());
    }

    private static void configure(WebSettings s) {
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

    // ------------------------------------------------------------ what it shows

    void open(String url) {
        resume();
        view.setVisibility(View.VISIBLE);
        view.loadUrl(url);
    }

    /** Nothing to show: no page, and no frames or timers while the game runs natively. */
    void hide() {
        view.loadUrl("about:blank");
        view.clearHistory();
        view.setVisibility(View.GONE);
        pause();
    }

    /** The page ends (its files are about to be replaced). */
    void unload() { view.loadUrl("about:blank"); }

    void resume() {
        view.onResume();
        view.resumeTimers();
    }

    void pause() {
        view.onPause();
        view.pauseTimers();
    }

    /** Back within the manual. onlyManual: the page before the first manual page does not count. */
    boolean goBackInManual(boolean onlyManual) {
        if (!view.canGoBack() || !isManual(view.getUrl())) return false;
        if (onlyManual) {
            WebBackForwardList list = view.copyBackForwardList();
            int i = list.getCurrentIndex();
            if (i <= 0 || !isManual(list.getItemAtIndex(i - 1).getUrl())) return false;
        }
        view.goBack();
        return true;
    }

    private static boolean isManual(String url) {
        NetPolicy.Route route = url != null ? route(Uri.parse(url)) : null;
        return route != null && route.manual;
    }

    static NetPolicy.Route route(Uri uri) {
        return NetPolicy.route(uri.getScheme(), uri.getHost(), uri.getPath());
    }

    void destroy() {
        ViewParent parent = view.getParent();
        if (parent instanceof ViewGroup) ((ViewGroup) parent).removeView(view);
        view.stopLoading();
        view.setWebChromeClient(null);
        view.setWebViewClient(null);
        view.destroy();
    }

    // ------------------------------------------------------------ requests

    /** Blocked and missing files answer with a CORS header, so the page sees a clean empty response. */
    private static WebResourceResponse empty(int status) {
        return new WebResourceResponse("text/plain", "utf-8", status, status == 204 ? "No Content" : "Not Found",
                headers(), new ByteArrayInputStream(new byte[0]));
    }

    private static Map<String, String> headers() {
        Map<String, String> h = new HashMap<>();
        h.put("Access-Control-Allow-Origin", NetPolicy.ORIGIN);
        h.put("Cache-Control", "no-store");
        return h;
    }

    private static WebResourceResponse blocked(Uri uri) {
        // Host only: request paths can carry room IDs and must not reach the log.
        Log.d(TAG, "blocked request to " + uri.getHost());
        return empty(204);
    }

    /** Serves a stored file. Nothing under dya.jp is ever fetched over the network here. */
    private WebResourceResponse serve(NetPolicy.Route route) {
        String rel = route.path.isEmpty() || route.path.endsWith("/") ? route.path + "index.html" : route.path;
        File file = StoredFiles.resolveInside(route.manual ? SiteSync.manualDir(activity) : SiteSync.gameDir(activity), rel);
        if (file == null || !file.isFile()) return empty(404);
        String mime = StoredFiles.mimeTypeFor(rel);
        Map<String, String> headers = headers();
        if (mime.equals("text/html")) headers.put("Content-Security-Policy", NetPolicy.contentSecurityPolicy());
        try {
            WebResourceResponse r = new WebResourceResponse(mime, StoredFiles.isText(mime) ? "utf-8" : null, new FileInputStream(file));
            r.setResponseHeaders(headers);
            return r;
        } catch (IOException e) {
            Log.w(TAG, "cannot read a stored file");
            return empty(404);
        }
    }

    private final class Client extends WebViewClient {

        @Override
        public WebResourceResponse shouldInterceptRequest(WebView v, WebResourceRequest request) {
            Uri uri = request.getUrl();
            String scheme = uri.getScheme();
            // data:, blob: and about: stay inside the WebView
            if (!"https".equals(scheme) && !"http".equals(scheme)) return null;
            NetPolicy.Route route = route(uri);
            if (route != null) return serve(route);
            // other pages of the site (telemetry), ads, analytics and everything else: default deny
            return "https".equals(scheme) && NetPolicy.isOnlineHost(uri.getHost()) ? null : blocked(uri);
        }

        @Override
        public boolean shouldOverrideUrlLoading(WebView v, WebResourceRequest request) {
            Uri uri = request.getUrl();
            return shell.onOpen(uri, route(uri), request.isForMainFrame());
        }
    }

    // ------------------------------------------------------------ console and dialogs

    private final class Chrome extends WebChromeClient {

        @Override
        public boolean onConsoleMessage(ConsoleMessage message) {
            if (debuggable) Log.d(TAG, message.message());
            return true;
        }

        @Override
        public boolean onJsAlert(WebView v, String url, String message, JsResult result) {
            return ask(message, result, false, null);
        }

        @Override
        public boolean onJsConfirm(WebView v, String url, String message, JsResult result) {
            return ask(message, result, true, null);
        }

        @Override
        public boolean onJsPrompt(WebView v, String url, String message, String defaultValue, JsPromptResult result) {
            EditText input = new EditText(activity);
            input.setText(defaultValue != null ? defaultValue : "");
            input.setSingleLine(false);
            return ask(message, result, true, input);
        }

        private boolean ask(String message, JsResult result, boolean canCancel, EditText input) {
            if (!shell.canShowDialog()) {
                result.cancel();
                return true;
            }
            AlertDialog.Builder b = new AlertDialog.Builder(activity).setMessage(message).setCancelable(false)
                    .setPositiveButton("OK", (dialog, which) -> {
                        if (input != null) ((JsPromptResult) result).confirm(input.getText().toString());
                        else result.confirm();
                    });
            if (input != null) b.setView(input);
            if (canCancel) b.setNegativeButton("キャンセル", (dialog, which) -> result.cancel());
            b.show();
            return true;
        }
    }
}

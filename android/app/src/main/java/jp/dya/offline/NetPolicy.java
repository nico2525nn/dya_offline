// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline;

import java.io.UnsupportedEncodingException;
import java.net.MalformedURLException;
import java.net.URI;
import java.net.URISyntaxException;
import java.net.URL;
import java.net.URLDecoder;
import java.util.Arrays;
import java.util.Collections;
import java.util.List;
import java.util.Locale;

/**
 * What the page may reach, for both engines. Everything is refused except: stored files under
 * https://dya.jp (answered from app storage, never from the network), https to ONLINE_HOSTS and one
 * WebSocket server. Nobody else decides: the native engine's prelude hands every request to Host, which
 * asks here, and so does the WebView's interceptor. (The WebView also gets the rules as a
 * Content-Security-Policy, made from the same names: it cannot intercept WebSockets.)
 */
public final class NetPolicy {

    public static final String ORIGIN = "https://dya.jp";
    public static final String SITE_HOST = "dya.jp";
    /** The game's WebSocket server (also reached over https by socket.io). */
    public static final String SOCKET_HOST = "sv2.splaxserver.net";
    /** Accounts and results, the game server, and the IP check at the end of an online match. */
    public static final List<String> ONLINE_HOSTS =
            Collections.unmodifiableList(Arrays.asList("db.dya.jp", SOCKET_HOST, "play.splax.net"));

    private NetPolicy() {}

    /**
     * Content-Security-Policy for the game's HTML. 'unsafe-inline' and 'unsafe-eval' are needed
     * because the original code uses inline handlers and string timers.
     */
    public static String contentSecurityPolicy() {
        StringBuilder connect = new StringBuilder(ORIGIN);
        for (String host : ONLINE_HOSTS) connect.append(" https://").append(host);
        connect.append(" wss://").append(SOCKET_HOST);
        return "default-src 'none'; "
                + "script-src " + ORIGIN + " 'unsafe-inline' 'unsafe-eval'; "
                + "style-src " + ORIGIN + " 'unsafe-inline'; "
                + "img-src " + ORIGIN + " data: blob:; "
                + "media-src " + ORIGIN + " data: blob:; "
                + "font-src " + ORIGIN + " data:; "
                + "connect-src " + connect + "; "
                + "frame-src 'none'; object-src 'none'; base-uri 'self'; form-action 'none'";
    }

    /** What happens to an http(s) request of the page. */
    public enum Answer {
        /** A stored file ({@link Decision#route}). */
        STORED,
        /** The site itself, but nothing that is stored (telemetry): an empty answer, nothing is sent. */
        EMPTY,
        /** Goes to the network. */
        NETWORK,
        /** Fails. */
        REFUSED
    }

    public static final class Decision {
        public final Answer answer;
        /** Where the file is; null unless STORED. */
        public final Route route;

        private Decision(Answer answer, Route route) {
            this.answer = answer;
            this.route = route;
        }
    }

    /**
     * The one place that decides about http(s) requests, for both engines and for every redirect.
     * path: decoded; null when its escapes are broken.
     */
    static Decision decide(String scheme, String host, int port, String path) {
        String h = host != null ? host.toLowerCase(Locale.ROOT) : "";
        if (!"https".equals(scheme) || !isTlsPort(port)) return new Decision(Answer.REFUSED, null);
        if (SITE_HOST.equals(h)) {
            Route route = route(path);
            return new Decision(route != null ? Answer.STORED : Answer.EMPTY, route);
        }
        return new Decision(ONLINE_HOSTS.contains(h) ? Answer.NETWORK : Answer.REFUSED, null);
    }

    public static Decision decide(URL u) {
        return decide(u.getProtocol(), u.getHost(), u.getPort(), decoded(u.getPath()));
    }

    /** The same for what the page wrote; REFUSED for what is no URL. */
    public static Decision decide(String url) {
        try {
            return decide(new URL(url));
        } catch (MalformedURLException e) {
            return new Decision(Answer.REFUSED, null);
        }
    }

    private static String decoded(String path) {
        try {
            return URLDecoder.decode(path.replace("+", "%2B"), "UTF-8");   // in a path a plus is a plus
        } catch (IllegalArgumentException | UnsupportedEncodingException e) {
            return null;
        }
    }

    /** The WebSocket URL if it may be opened, else null. */
    public static URI allowedSocket(String url) {
        try {
            URI u = new URI(url);
            boolean ok = "wss".equalsIgnoreCase(u.getScheme()) && SOCKET_HOST.equalsIgnoreCase(u.getHost()) && isTlsPort(u.getPort());
            return ok ? u : null;
        } catch (URISyntaxException e) {
            return null;
        }
    }

    private static boolean isTlsPort(int port) {
        return port == -1 || port == 443;
    }

    /** Where a page of the site is stored: the game or the manual, and the path inside it. */
    public static final class Route {
        public final boolean manual;
        /** Relative, and always a file: a folder stands for its index.html. */
        public final String path;

        Route(boolean manual, String path) {
            this.manual = manual;
            this.path = path;
        }

        boolean isGamePage() { return !manual && "m.html".equals(path); }
        /** PDFs cannot be shown in the WebView. */
        boolean isPdf() { return path.toLowerCase(Locale.ROOT).endsWith(".pdf"); }
    }

    /** The stored file behind a path of the site, or null when nothing is stored there. */
    private static Route route(String path) {
        if (path == null) return null;
        if (path.startsWith("/d11/")) return new Route(false, file(path.substring("/d11/".length())));
        if (path.equals("/manual")) return new Route(true, file(""));
        if (path.startsWith("/manual/")) return new Route(true, file(path.substring("/manual/".length())));
        return null;
    }

    private static String file(String path) {
        return path.isEmpty() || path.endsWith("/") ? path + "index.html" : path;
    }
}

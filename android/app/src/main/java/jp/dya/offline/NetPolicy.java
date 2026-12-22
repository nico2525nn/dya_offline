// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline;

import java.net.URI;
import java.net.URISyntaxException;
import java.net.URL;
import java.util.Arrays;
import java.util.Collections;
import java.util.List;
import java.util.Locale;

/**
 * What the page may reach, for both engines. Everything is refused except: stored files under
 * https://dya.jp (answered from app storage, never from the network), https to ONLINE_HOSTS and one
 * WebSocket server. The WebView gets the same rules a second time as a Content-Security-Policy; the
 * native engine's prelude gets the host names from here (Boot), and Host checks every request again.
 */
public final class NetPolicy {

    public static final String ORIGIN = "https://dya.jp";
    static final String SITE_HOST = "dya.jp";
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

    static boolean isSiteHost(String host) {
        return host != null && SITE_HOST.equals(host.toLowerCase(Locale.ROOT));
    }

    private static boolean isOnlineHost(String host) {
        return host != null && ONLINE_HOSTS.contains(host.toLowerCase(Locale.ROOT));
    }

    /** https to an online host on the default port. */
    public static boolean allowsHttp(URL u) {
        return allowsHttp(u.getProtocol(), u.getHost(), u.getPort());
    }

    static boolean allowsHttp(String scheme, String host, int port) {
        return "https".equals(scheme) && isOnlineHost(host) && isTlsPort(port);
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
    static final class Route {
        final boolean manual;
        final String path;

        Route(boolean manual, String path) {
            this.manual = manual;
            this.path = path;
        }

        boolean isGamePage() { return !manual && "m.html".equals(path); }
        /** PDFs cannot be shown in the WebView. */
        boolean isPdf() { return path.toLowerCase(Locale.ROOT).endsWith(".pdf"); }
    }

    /** The stored file behind an https://dya.jp/... URL, or null when nothing is stored there. */
    static Route route(String scheme, String host, String path) {
        if (!"https".equals(scheme) || !isSiteHost(host) || path == null) return null;
        if (path.startsWith("/d11/")) return new Route(false, path.substring("/d11/".length()));
        if (path.equals("/manual")) return new Route(true, "");
        if (path.startsWith("/manual/")) return new Route(true, path.substring("/manual/".length()));
        return null;
    }
}

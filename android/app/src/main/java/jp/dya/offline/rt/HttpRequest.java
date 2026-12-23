// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline.rt;

import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.util.List;
import java.util.Map;

import jp.dya.offline.NetPolicy;
import jp.dya.offline.StoredFiles;

/**
 * An XHR to one of the online hosts, as the WebView would send it from https://dya.jp: cookies are
 * sent and stored only with withCredentials, Set-Cookie is not shown to the page, and redirects are
 * followed while NetPolicy allows where they lead.
 */
final class HttpRequest {

    static final int MAX_RESPONSE = 64 << 20;
    private static final int MAX_REDIRECTS = 20;

    /** The cookie store (CookieStore's; tests bring their own). */
    interface Cookies {
        String get(String url);
        void set(String url, List<String> setCookie);
    }

    /** Opens the connection (tests answer without a network). */
    interface Connector {
        HttpURLConnection open(URL url) throws IOException;
    }

    static final class Response {
        final int status;
        final String headers;   // "name: value\r\n..."
        final byte[] body;

        Response(int status, String headers, byte[] body) {
            this.status = status;
            this.headers = headers;
            this.body = body;
        }
    }

    private final String userAgent, acceptLanguage;
    private final Cookies cookies;
    private final Connector connector;

    HttpRequest(String userAgent, String acceptLanguage, Cookies cookies, Connector connector) {
        this.userAgent = userAgent;
        this.acceptLanguage = acceptLanguage;
        this.cookies = cookies;
        this.connector = connector;
    }

    /** headers: "name: value" lines, checked by the prelude (setRequestHeader). body: null for none. */
    Response send(String method, String url, String headers, byte[] body, boolean credentials) throws IOException {
        URL u = new URL(url);
        for (int hop = 0; hop <= MAX_REDIRECTS; hop++) {
            if (NetPolicy.decide(u).answer != NetPolicy.Answer.NETWORK) throw new IOException("blocked");
            HttpURLConnection c = connector.open(u);
            try {
                prepare(c, method, headers, body != null);
                String jar = credentials ? cookies.get(u.toString()) : null;
                if (jar != null && !jar.isEmpty()) c.setRequestProperty("Cookie", jar);
                if (body != null) {
                    c.setDoOutput(true);
                    c.setFixedLengthStreamingMode(body.length);
                    try (OutputStream out = c.getOutputStream()) { out.write(body); }
                }
                int status = c.getResponseCode();
                if (credentials) storeCookies(u, c.getHeaderFields());
                String location = isRedirect(status) ? c.getHeaderField("Location") : null;
                if (location == null) return response(c, status);
                // 301/302/303 turn a POST into a GET without a body (as browsers do); 307/308 repeat it
                if (status == 303 || (status <= 302 && "POST".equals(method))) {
                    method = "GET";
                    body = null;
                }
                u = new URL(u, location);
            } finally {
                c.disconnect();
            }
        }
        throw new IOException("too many redirects");
    }

    private static boolean isRedirect(int status) {
        return status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
    }

    private void prepare(HttpURLConnection c, String method, String headers, boolean hasBody) throws IOException {
        c.setInstanceFollowRedirects(false);
        c.setConnectTimeout(30000);
        c.setReadTimeout(60000);
        c.setUseCaches(false);
        c.setRequestMethod(method);
        for (String line : headers.split("\n")) {
            int i = line.indexOf(':');
            if (i <= 0) continue;
            String name = line.substring(0, i).trim();
            if (!hasBody && name.equalsIgnoreCase("Content-Type")) continue;
            c.setRequestProperty(name, line.substring(i + 1).trim());
        }
        // after the page's headers: these are not the page's to choose
        c.setRequestProperty("User-Agent", userAgent);
        c.setRequestProperty("Accept-Language", acceptLanguage);
        c.setRequestProperty("Origin", NetPolicy.ORIGIN);
        c.setRequestProperty("Referer", NetPolicy.ORIGIN + "/");   // Chrome's default policy: only the origin leaves the site
    }

    private void storeCookies(URL u, Map<String, List<String>> fields) {
        for (Map.Entry<String, List<String>> e : fields.entrySet()) {
            if ("Set-Cookie".equalsIgnoreCase(e.getKey())) cookies.set(u.toString(), e.getValue());
        }
    }

    private static Response response(HttpURLConnection c, int status) throws IOException {
        StringBuilder headers = new StringBuilder();
        for (Map.Entry<String, List<String>> e : c.getHeaderFields().entrySet()) {
            String name = e.getKey();
            if (name == null || name.equalsIgnoreCase("Set-Cookie") || name.equalsIgnoreCase("Set-Cookie2")) continue;
            for (String v : e.getValue()) headers.append(name).append(": ").append(v).append("\r\n");
        }
        InputStream in = status >= 400 ? c.getErrorStream() : c.getInputStream();
        return new Response(status, headers.toString(), in != null ? StoredFiles.readAll(in, MAX_RESPONSE) : new byte[0]);
    }
}

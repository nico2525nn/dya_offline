// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline.rt;

import java.net.MalformedURLException;
import java.net.URL;
import java.text.ParseException;
import java.text.SimpleDateFormat;
import java.util.ArrayList;
import java.util.Date;
import java.util.Iterator;
import java.util.List;
import java.util.Locale;
import java.util.TimeZone;

/**
 * The cookies the online servers have set, after RFC 6265. All requests are https and there are three servers,
 * so Secure needs no check and a "public suffix" is a name without a dot. Not thread-safe (CookieStore locks).
 */
final class CookieJar {

    private static final int MAX_COOKIES = 100, MAX_LENGTH = 4096;   // Chrome allows 180 a site

    static final class Cookie {
        final String name, value;
        /** ms since 1970; 0: none. Kept over restarts all the same, as the WebView does. */
        final long expires;
        final String domain, path;
        final boolean hostOnly, httpOnly;
        /** The host that set it, and what it sent. */
        final String host, line;

        private Cookie(String host, String path, String line, long expires) {
            String[] parts = line.split(";");
            int eq = parts[0].indexOf('=');
            name = eq < 0 ? "" : parts[0].substring(0, eq).trim();
            value = parts[0].substring(eq + 1).trim();
            String d = attribute(parts, "domain");
            d = d == null ? "" : d.startsWith(".") ? d.substring(1) : d;
            this.host = host;
            this.line = line;
            this.path = path;
            this.expires = expires;
            hostOnly = d.isEmpty();
            domain = hostOnly ? host : d.toLowerCase(Locale.ROOT);
            httpOnly = attribute(parts, "httponly") != null;
        }

        private boolean valid() {
            return line.length() <= MAX_LENGTH && !(name.isEmpty() && value.isEmpty()) && within(host, domain)
                    && (hostOnly || domain.indexOf('.') > 0) && line.chars().allMatch(c -> c >= ' ' && c != 127);
        }

        private boolean goesTo(String toHost, String toPath) {
            boolean below = toPath.startsWith(path) && (path.endsWith("/") || toPath.length() == path.length() || toPath.charAt(path.length()) == '/');
            return below && (hostOnly ? toHost.equals(host) : within(toHost, domain));
        }

        /** For the WebView's jar, with the URL "https://host/": as it was sent, the path and the time left written out. */
        String setCookie(long now) {
            return line + "; Path=" + path + (expires > 0 ? "; Max-Age=" + Math.max(0, (expires - now) / 1000) : "");
        }
    }

    private final List<Cookie> all = new ArrayList<>();   // oldest first

    private static boolean within(String host, String domain) {
        return host.equals(domain) || host.endsWith("." + domain);
    }

    /** Of the parts of a Set-Cookie line; the last one counts. Null: not there. */
    private static String attribute(String[] parts, String name) {
        for (int i = parts.length - 1; i > 0; i--) {
            int eq = parts[i].indexOf('=');
            String k = eq < 0 ? parts[i] : parts[i].substring(0, eq);
            if (k.trim().equalsIgnoreCase(name)) return eq < 0 ? "" : parts[i].substring(eq + 1).trim();
        }
        return null;
    }

    private static long expiryOf(String[] parts, long now) {
        String age = attribute(parts, "max-age");
        if (age != null && age.matches("-?\\d{1,15}")) {
            long s = Long.parseLong(age);
            return s <= 0 ? 1 : now + s * 1000;
        }
        String date = attribute(parts, "expires");
        if (date == null) return 0;
        for (String form : new String[] {"EEE, dd MMM yy HH:mm:ss zzz", "EEE, dd-MMM-yy HH:mm:ss zzz", "EEE MMM dd HH:mm:ss yyyy"}) {
            SimpleDateFormat f = new SimpleDateFormat(form, Locale.US);
            f.setTimeZone(TimeZone.getTimeZone("GMT"));
            try {
                Date d = f.parse(date);
                if (d != null) return Math.max(1, d.getTime());
            } catch (ParseException e) {
                // another form, or a cookie for this session
            }
        }
        return 0;
    }

    /** One Set-Cookie line of an answer to url. */
    void set(String url, String line, long now) {
        String host, path;
        try {
            URL u = new URL(url);
            host = u.getHost().toLowerCase(Locale.ROOT);
            path = u.getPath();
        } catch (MalformedURLException e) {
            return;
        }
        String[] parts = line.split(";");
        if (parts.length == 0) return;
        String p = attribute(parts, "path");
        if (p == null || !p.startsWith("/")) p = path.lastIndexOf('/') > 0 ? path.substring(0, path.lastIndexOf('/')) : "/";
        add(new Cookie(host, p, line, expiryOf(parts, now)), now);
    }

    void add(Cookie c, long now) {
        if (!c.valid()) return;
        for (Iterator<Cookie> it = all.iterator(); it.hasNext();) {
            Cookie o = it.next();
            if (o.name.equals(c.name) && o.domain.equals(c.domain) && o.path.equals(c.path)) it.remove();
        }
        if (c.expires > 0 && c.expires <= now) return;
        if (all.size() == MAX_COOKIES) all.remove(0);
        all.add(c);
    }

    List<Cookie> all() { return new ArrayList<>(all); }

    /** What belongs to a request for url, the longest path first. */
    List<Cookie> matching(String url, long now) {
        List<Cookie> out = new ArrayList<>();
        try {
            URL u = new URL(url);
            String path = u.getPath().isEmpty() ? "/" : u.getPath();
            for (Cookie c : all) {
                if (c.goesTo(u.getHost().toLowerCase(Locale.ROOT), path) && (c.expires == 0 || c.expires > now)) out.add(c);
            }
        } catch (MalformedURLException e) {
            return out;
        }
        out.sort((a, b) -> b.path.length() - a.path.length());
        return out;
    }

    /** The Cookie header of a request for url; empty for none. */
    String header(String url, long now) {
        StringBuilder sb = new StringBuilder();
        for (Cookie c : matching(url, now)) sb.append(sb.length() > 0 ? "; " : "").append(c.name.isEmpty() ? "" : c.name + "=").append(c.value);
        return sb.toString();
    }

    /** One cookie a line; valid() keeps tabs and line breaks out. */
    String write() {
        StringBuilder sb = new StringBuilder();
        for (Cookie c : all) sb.append(c.expires).append('\t').append(c.host).append('\t').append(c.path).append('\t').append(c.line).append('\n');
        return sb.toString();
    }

    static CookieJar read(String text, long now) {
        CookieJar jar = new CookieJar();
        for (String l : text.split("\n")) {
            String[] f = l.split("\t", 4);
            if (f.length == 4 && f[0].matches("\\d{1,18}")) jar.add(new Cookie(f[1], f[2], f[3], Long.parseLong(f[0])), now);
        }
        return jar;
    }
}

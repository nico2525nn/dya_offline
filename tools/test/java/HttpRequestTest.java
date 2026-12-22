// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline.rt;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Collections;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

/** XHR to the online hosts: headers, cookies, redirects, limits. No network: connections are scripted. */
public final class HttpRequestTest {

    /** Answers with a fixed status, headers and body, and records what was sent. */
    static final class Fake extends HttpURLConnection {
        final Map<String, String> sent = new LinkedHashMap<>();
        final Map<String, List<String>> reply = new LinkedHashMap<>();
        final ByteArrayOutputStream body = new ByteArrayOutputStream();
        final InputStream answer;

        Fake(URL u, int status, String answer, String... headers) { this(u, status, new ByteArrayInputStream(answer.getBytes(StandardCharsets.UTF_8)), headers); }
        Fake(URL u, int status, InputStream answer, String... headers) {
            super(u);
            this.responseCode = status;
            this.answer = answer;
            for (int i = 0; i < headers.length; i += 2) reply.computeIfAbsent(headers[i], k -> new ArrayList<>()).add(headers[i + 1]);
        }
        @Override public void setRequestProperty(String k, String v) { sent.put(k.toLowerCase(), v); }
        @Override public int getResponseCode() { return responseCode; }
        @Override public Map<String, List<String>> getHeaderFields() { return reply; }
        @Override public String getHeaderField(String k) { List<String> v = reply.get(k); return v != null ? v.get(0) : null; }
        @Override public InputStream getInputStream() { return answer; }
        @Override public InputStream getErrorStream() { return answer; }
        @Override public OutputStream getOutputStream() { return body; }
        @Override public void disconnect() { }
        @Override public boolean usingProxy() { return false; }
        @Override public void connect() { }
    }

    static final class Jar implements HttpRequest.Cookies {
        final List<String> stored = new ArrayList<>();
        @Override public String get(String url) { return "id=1"; }
        @Override public void set(String url, List<String> c) { stored.addAll(c); }
    }

    static final Jar jar = new Jar();
    static final ArrayDeque<Object[]> script = new ArrayDeque<>();
    static final List<Fake> made = new ArrayList<>();

    static HttpRequest request() {
        made.clear();
        jar.stored.clear();
        return new HttpRequest("UA", "ja", jar, u -> {
            Object[] s = script.remove();
            Fake f = new Fake(u, (Integer) s[0], (String) s[1], Arrays.copyOfRange(s, 2, s.length, String[].class));
            made.add(f);
            return f;
        });
    }

    static void answers(Object[]... replies) { script.clear(); Collections.addAll(script, replies); }

    public static void main(String[] args) throws Exception {
        byte[] body = "a=1".getBytes(StandardCharsets.UTF_8);

        answers(new Object[] {200, "hi", "X-A", "1", "Set-Cookie", "s=1"});
        HttpRequest.Response r = request().send("POST", "https://db.dya.jp/db/a.php", "Content-Type: text/plain\nX-B: 2\nUser-Agent: evil\nOrigin: https://evil", body, false);
        T.eq("hi", new String(r.body, StandardCharsets.UTF_8), "body");
        T.eq("X-A: 1\r\n", r.headers, "Set-Cookie is not shown to the page");
        Fake f = made.get(0);
        T.eq("a=1", f.body.toString("UTF-8"), "sent body");
        T.eq("2", f.sent.get("x-b"), "page header");
        T.eq("UA", f.sent.get("user-agent"), "the page cannot choose the user agent");
        T.eq("https://dya.jp", f.sent.get("origin"), "nor the origin");
        T.eq("https://dya.jp/", f.sent.get("referer"), "only the origin goes to other sites");
        T.eq(null, f.sent.get("cookie"), "no cookies without credentials");
        T.eq(0, jar.stored.size(), "none stored either");

        answers(new Object[] {200, "", "Set-Cookie", "s=1"});
        request().send("GET", "https://db.dya.jp/", "", null, true);
        T.eq("id=1", made.get(0).sent.get("cookie"), "cookies with credentials");
        T.eq(Arrays.asList("s=1"), jar.stored, "stored");

        // 302 turns a POST into a GET without a body, 307 repeats it
        answers(new Object[] {302, "", "Location", "/b"}, new Object[] {200, "ok"});
        request().send("POST", "https://db.dya.jp/a", "Content-Type: text/plain", body, false);
        T.eq("GET", made.get(1).getRequestMethod(), "302");
        T.eq(null, made.get(1).sent.get("content-type"), "302 drops the body's type");
        T.eq("/b", made.get(1).getURL().getPath(), "relative location");
        answers(new Object[] {307, "", "Location", "https://sv2.splaxserver.net/c"}, new Object[] {200, "ok"});
        request().send("POST", "https://db.dya.jp/a", "", body, false);
        T.eq("POST", made.get(1).getRequestMethod(), "307");
        T.eq("a=1", made.get(1).body.toString("UTF-8"), "307 repeats the body");

        for (String to : new String[] {"https://evil.example/", "http://db.dya.jp/", "https://db.dya.jp:444/"}) {
            answers(new Object[] {302, "", "Location", to}, new Object[] {200, "leak"});
            T.fails(IOException.class, "redirect to " + to, () -> request().send("GET", "https://db.dya.jp/a", "", null, true));
            T.eq(1, made.size(), "never connected to " + to);
        }
        script.clear();
        for (int i = 0; i < 30; i++) script.add(new Object[] {302, "", "Location", "/a"});
        T.fails(IOException.class, "redirect loop", () -> request().send("GET", "https://db.dya.jp/a", "", null, false));

        answers(new Object[] {404, "gone"});
        r = request().send("GET", "https://db.dya.jp/", "", null, false);
        T.eq(404, r.status, "an error status is an answer");
        T.eq("gone", new String(r.body, StandardCharsets.UTF_8), "with its body");

        InputStream endless = new InputStream() {
            @Override public int read() { return 0; }
            @Override public int read(byte[] b, int o, int n) { return n; }
        };
        HttpRequest big = new HttpRequest("UA", "ja", jar, u -> new Fake(u, 200, endless));
        T.fails(IOException.class, "an endless answer", () -> big.send("GET", "https://db.dya.jp/", "", null, false));
        System.out.println("HttpRequestTest ok");
    }
}

// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline.rt;

/** What the online servers' cookies are sent with, and for how long. */
public final class CookieJarTest {

    static final String DB = "https://db.dya.jp/db/a.php", SV = "https://sv2.splaxserver.net/socket.io/1/", PAGE = "https://dya.jp/d11/m.html";
    static final long NOW = 1766500000000L;   // 2025-12-23

    static CookieJar jar(String... urlThenLine) {
        CookieJar j = new CookieJar();
        for (int i = 0; i < urlThenLine.length; i += 2) j.set(urlThenLine[i], urlThenLine[i + 1], NOW);
        return j;
    }

    public static void main(String[] args) {
        CookieJar j = jar(DB, "a=1; path=/; HttpOnly", DB, "b=2; Domain=.dya.jp; Path=/", SV, "io=x");
        T.eq("a=1; b=2", j.header(DB, NOW), "a host's own and the site's");
        T.eq("b=2", j.header(PAGE, NOW), "only the site's reach the page");
        T.eq("io=x", j.header(SV, NOW), "another site's stay apart");
        T.eq("", j.header("https://sv2.splaxserver.net/other", NOW), "the path is the folder it came from");
        T.eq("", j.header("https://sv2.splaxserver.net/socket.io/10/", NOW), "a path matches whole names");
        T.eq("io=x", j.header("https://sv2.splaxserver.net/socket.io/1", NOW), "with or without the slash");
        T.eq("", j.header("https://dya.jp.evil.example/", NOW), "a name that only begins alike");
        T.eq("", j.header("https://xdya.jp/", NOW), "or ends alike");

        T.eq("", jar(DB, "a=1; Domain=splaxserver.net").header(SV, NOW), "not for a stranger's domain");
        T.eq("", jar(DB, "a=1; Domain=jp").header(DB, NOW), "nor for all of jp");
        T.eq("", jar(DB, "a=1\tb; Path=/").header(DB, NOW), "no control characters");
        T.eq("", jar(DB, "=").header(DB, NOW), "nothing at all");
        T.eq("", jar(DB, ";").header(DB, NOW), "not even that");
        T.eq("a=1=2", jar(DB, " a = 1=2 ; Path=/").header(DB, NOW), "the first = divides");
        T.eq("a=2", jar(DB, "a=1; Path=/", DB, "a=2; Path=/").header(DB, NOW), "a new value");
        T.eq("a=2; a=1", jar(DB, "a=1; Path=/", DB, "a=2").header(DB, NOW), "the longest path first");
        T.eq("", jar(DB, "a=1; Path=/", DB, "a=; Path=/; Max-Age=0").header(DB, NOW), "taken back");
        T.eq("", jar(DB, "a=1", DB, "a=; Expires=Thu, 01 Jan 1970 00:00:00 GMT").header(DB, NOW), "taken back with a date");

        for (String until : new String[] {"Max-Age=60", "Expires=Tue, 01 Jan 2019 00:00:00 GMT; max-age=60", "Expires=Tue, 23 Dec 2025 14:27:40 GMT",
                "expires=Tue, 23-Dec-2025 14:27:40 GMT", "expires=Tue, 23-Dec-25 14:27:40 GMT"}) {
            j = jar(DB, "a=1; " + until);
            T.eq("a=1", j.header(DB, NOW + 59_000), until);
            T.eq("", j.header(DB, NOW + 61_000), until + ", over");
        }

        j = CookieJar.read(jar(DB, "a=1; Domain=dya.jp; Path=/", DB, "b=2; Max-Age=60", SV, "io=x; Path=/; Secure").write(), NOW + 30_000);
        T.eq("b=2; a=1", j.header(DB, NOW + 30_000), "kept over a restart");
        T.eq("a=1", j.header(PAGE, NOW), "with its domain");
        T.eq("a=1", j.header(DB, NOW + 61_000), "and its end");
        T.eq(2, CookieJar.read(j.write(), NOW + 61_000).all().size(), "what is over is not read back");
        T.eq("b=2; Max-Age=60; Path=/db; Max-Age=30", j.all().get(1).setCookie(NOW + 30_000), "for the WebView's jar");
        T.eq("", CookieJar.read("damaged\n1\t2\n\u0000", NOW).write(), "a damaged file");

        j = new CookieJar();
        for (int i = 0; i < 300; i++) j.set(DB, "n" + i + "=1", NOW);
        T.eq(100, j.all().size(), "not without end");
        T.eq("n299", j.all().get(99).name, "the newest stay");
        System.out.println("CookieJarTest ok");
    }
}

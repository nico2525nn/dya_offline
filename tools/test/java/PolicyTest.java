// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline.rt;

import java.io.ByteArrayInputStream;
import java.io.File;
import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.Path;

import jp.dya.offline.NetPolicy;
import jp.dya.offline.StoredFiles;

/** What the page may reach, and which stored files it may read. */
public final class PolicyTest {
    public static void main(String[] args) throws Exception {
        for (String u : new String[] {"https://db.dya.jp/x", "https://SV2.splaxserver.net:443/chat", "https://play.splax.net/dya/ip_chk2.php"})
            T.eq(NetPolicy.Answer.NETWORK, NetPolicy.decide(u).answer, "allowed " + u);
        for (String u : new String[] {"http://db.dya.jp/", "https://db.dya.jp:8443/", "https://evil.example/", "https://db.dya.jp.evil.example/",
                "https://xdb.dya.jp/", "https://db.dya.jp@evil.example/", "https://dya.jp@evil.example/d11/m.html", "http://dya.jp/d11/m.html",
                "https://dya.jp:8443/d11/m.html", "https://dya.jp.evil.example/d11/m.html", "https:///d11/m.html", "file:///d11/m.html", "ftp://db.dya.jp/", "nonsense", ""})
            T.eq(NetPolicy.Answer.REFUSED, NetPolicy.decide(u).answer, "refused " + u);
        for (String u : new String[] {"https://dya.jp/", "https://dya.jp/cgi/log", "https://dya.jp/gk/oraaq1.cgi", "https://dya.jp/d11", "https://dya.jp/d11/%E0%A4%A", "https://dya.jp/manuals/x"})
            T.eq(NetPolicy.Answer.EMPTY, NetPolicy.decide(u).answer, "nothing stored " + u);
        String[][] stored = {{"https://dya.jp/d11/m.html?a=1#b", "m.html"}, {"https://DYA.jp:443/d11/images/a%20b+c.png", "images/a b+c.png"}, {"https://dya.jp/d11/", "index.html"},
                {"https://dya.jp/d11/x/", "x/index.html"}, {"https://dya.jp/d11/%2e%2e/x", "../x"}};   // resolveInside refuses the last
        for (String[] s : stored) {
            NetPolicy.Decision d = NetPolicy.decide(s[0]);
            T.eq(NetPolicy.Answer.STORED, d.answer, "stored " + s[0]);
            T.ok(!d.route.manual && d.route.path.equals(s[1]), "stored as " + d.route.path);
        }
        for (String u : new String[] {"https://dya.jp/manual", "https://dya.jp/manual/", "https://dya.jp/manual/index.html"}) {
            NetPolicy.Decision d = NetPolicy.decide(u);
            T.ok(d.answer == NetPolicy.Answer.STORED && d.route.manual && d.route.path.equals("index.html"), "manual " + u);
        }
        T.ok(NetPolicy.allowedSocket("wss://sv2.splaxserver.net/socket.io/1/websocket/x?a=1") != null, "socket");
        T.ok(NetPolicy.allowedSocket("wss://sv2.splaxserver.net:443/") != null, "socket with its port");
        for (String u : new String[] {"ws://sv2.splaxserver.net/", "wss://db.dya.jp/", "wss://play.splax.net/", "wss://sv2.splaxserver.net:80/", "wss://a b/", "nonsense"})
            T.ok(NetPolicy.allowedSocket(u) == null, "refused socket " + u);

        String csp = "; " + NetPolicy.contentSecurityPolicy() + ";";
        for (String d : new String[] {"default-src 'none'", "frame-src 'none'", "object-src 'none'", "form-action 'none'",
                "connect-src https://dya.jp https://db.dya.jp https://sv2.splaxserver.net https://play.splax.net wss://sv2.splaxserver.net"})
            T.ok(csp.contains("; " + d + ";"), "policy " + d);

        Path dir = Files.createTempDirectory("dya-policy");
        File game = Files.createDirectory(dir.resolve("game")).toFile();
        Files.write(dir.resolve("game/m.html"), new byte[] {1});
        Files.createDirectory(dir.resolve("game2"));
        Files.write(dir.resolve("game2/secret"), new byte[] {1});
        Files.createSymbolicLink(dir.resolve("game/link"), dir.resolve("game2/secret"));
        T.ok(StoredFiles.resolveInside(game, "m.html") != null, "inside");
        T.ok(StoredFiles.resolveInside(game, "a/../m.html") != null, "inside after ..");
        // the neighbour whose name starts with the folder's name
        for (String rel : new String[] {"../game2/secret", "../game", "", ".", "link", "../../etc/passwd"})
            T.ok(StoredFiles.resolveInside(game, rel) == null, "outside: '" + rel + "'");

        T.eq(5, StoredFiles.readAll(new ByteArrayInputStream(new byte[5]), 5).length, "at the limit");
        T.fails(IOException.class, "over the limit", () -> StoredFiles.readAll(new ByteArrayInputStream(new byte[6]), 5));
        System.out.println("PolicyTest ok");
    }
}

// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline.rt;

import java.io.ByteArrayInputStream;
import java.io.File;
import java.io.IOException;
import java.net.URL;
import java.nio.file.Files;
import java.nio.file.Path;

import jp.dya.offline.NetPolicy;
import jp.dya.offline.StoredFiles;

/** What the page may reach, and which stored files it may read. */
public final class PolicyTest {
    public static void main(String[] args) throws Exception {
        for (String u : new String[] {"https://db.dya.jp/x", "https://SV2.splaxserver.net:443/chat", "https://play.splax.net/dya/ip_chk2.php"})
            T.ok(NetPolicy.allowsHttp(new URL(u)), "allowed " + u);
        for (String u : new String[] {"http://db.dya.jp/", "https://db.dya.jp:8443/", "https://dya.jp/", "https://evil.example/", "https://db.dya.jp.evil.example/",
                "https://xdb.dya.jp/", "https://db.dya.jp@evil.example/"})
            T.ok(!NetPolicy.allowsHttp(new URL(u)), "refused " + u);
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

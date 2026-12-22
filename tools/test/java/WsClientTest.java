// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline.rt;

import android.util.Log;

import java.io.BufferedInputStream;
import java.io.FileInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.net.Proxy;
import java.net.ProxySelector;
import java.net.ServerSocket;
import java.net.Socket;
import java.net.SocketAddress;
import java.net.URI;
import java.nio.charset.StandardCharsets;
import java.security.KeyStore;
import java.util.Collections;
import java.util.List;
import java.util.concurrent.BlockingQueue;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.LinkedBlockingQueue;
import java.util.concurrent.TimeUnit;

import javax.net.ssl.HttpsURLConnection;
import javax.net.ssl.KeyManagerFactory;
import javax.net.ssl.SSLContext;
import javax.net.ssl.SSLSocket;
import javax.net.ssl.TrustManagerFactory;

/**
 * WsClient against a TLS server on this machine, reached as the game server's name through the
 * "system proxy". Argument: a PKCS12 key store (password "dyatest") with a certificate for that name.
 */
public final class WsClientTest {

    private static final String URL = "wss://sv2.splaxserver.net/socket.io/1/websocket/x";

    interface Server { void serve(Socket tcp, InputStream in, OutputStream out) throws Exception; }

    private static ServerSocket listener;
    private static SSLContext tls;
    private static volatile boolean answerProxy = true, answerHandshake = true;
    private static volatile Server server;
    private static final BlockingQueue<String> events = new LinkedBlockingQueue<>();
    private static volatile CountDownLatch connected;

    private static void acceptAll() {
        while (true) {
            try {
                Socket s = listener.accept();
                Thread t = new Thread(() -> {
                    try { talk(s); } catch (Exception e) { /* the client went away */ }
                });
                t.setDaemon(true);
                t.start();
            } catch (IOException e) {
                return;
            }
        }
    }

    private static void talk(Socket s) throws Exception {
        InputStream plain = s.getInputStream();
        T.eq("CONNECT sv2.splaxserver.net:443 HTTP/1.1", WsFrames.readLine(plain), "proxy request");
        while (!WsFrames.readLine(plain).isEmpty()) { /* headers */ }
        connected.countDown();
        if (!answerProxy) return;
        s.getOutputStream().write("HTTP/1.1 200 OK\r\n\r\n".getBytes(StandardCharsets.ISO_8859_1));
        SSLSocket ssl = (SSLSocket) tls.getSocketFactory().createSocket(s, null, s.getPort(), true);
        ssl.setUseClientMode(false);
        InputStream in = new BufferedInputStream(ssl.getInputStream());
        String key = null;
        for (String line; !(line = WsFrames.readLine(in)).isEmpty(); ) if (line.startsWith("Sec-WebSocket-Key: ")) key = line.substring(19);
        if (!answerHandshake) return;
        OutputStream out = ssl.getOutputStream();
        out.write(("HTTP/1.1 101 Switching Protocols\r\nSec-WebSocket-Accept: " + WsFrames.acceptFor(key) + "\r\n\r\n").getBytes(StandardCharsets.ISO_8859_1));
        out.flush();
        server.serve(s, in, out);
    }

    /** A client's frame: "opcode text" (the client masks what it sends). */
    private static String read(InputStream in) throws IOException {
        int b0 = in.read(), len = in.read() & 0x7f;
        if (b0 < 0) return "end";
        byte[] mask = in.readNBytes(4), data = in.readNBytes(len);
        for (int i = 0; i < len; i++) data[i] ^= mask[i & 3];
        return (b0 & 15) + " " + (len > 0 && (b0 & 15) == 8 ? (data[0] & 255) * 256 + (data[1] & 255) : new String(data, StandardCharsets.UTF_8));
    }

    private static WsClient client() {
        events.clear();
        connected = new CountDownLatch(1);
        WsClient c = new WsClient(1, URL, "test", "ja", (id, type, data) -> events.add(type + ":" + data));
        c.connect();
        return c;
    }

    private static void expect(String... want) throws InterruptedException {
        for (String w : want) T.eq(w, events.poll(5, TimeUnit.SECONDS), "event");
    }

    private static void quick(String what, Runnable r) {
        long t0 = System.nanoTime();
        r.run();
        long ms = (System.nanoTime() - t0) / 1_000_000;
        T.ok(ms < 200, what + " took " + ms + " ms");
    }

    public static void main(String[] args) throws Exception {
        char[] password = "dyatest".toCharArray();
        KeyStore ks = KeyStore.getInstance("PKCS12");
        try (InputStream in = new FileInputStream(args[0])) { ks.load(in, password); }
        KeyManagerFactory km = KeyManagerFactory.getInstance(KeyManagerFactory.getDefaultAlgorithm());
        km.init(ks, password);
        KeyStore trusted = KeyStore.getInstance("PKCS12");
        trusted.load(null, null);
        trusted.setCertificateEntry("server", ks.getCertificate("server"));
        TrustManagerFactory tm = TrustManagerFactory.getInstance(TrustManagerFactory.getDefaultAlgorithm());
        tm.init(trusted);
        tls = SSLContext.getInstance("TLS");
        tls.init(km.getKeyManagers(), tm.getTrustManagers(), null);
        SSLContext.setDefault(tls);
        HttpsURLConnection.setDefaultHostnameVerifier((host, session) -> true);   // the JDK's says no to everybody; TLS itself checks the name
        listener = new ServerSocket(0, 50, InetAddress.getLoopbackAddress());
        Proxy proxy = new Proxy(Proxy.Type.HTTP, new InetSocketAddress(InetAddress.getLoopbackAddress(), listener.getLocalPort()));
        ProxySelector.setDefault(new ProxySelector() {
            @Override public List<Proxy> select(URI uri) { return Collections.singletonList(proxy); }
            @Override public void connectFailed(URI uri, SocketAddress sa, IOException e) { }
        });
        Thread t = new Thread(WsClientTest::acceptAll);
        t.setDaemon(true);
        t.start();

        // a conversation: message, echo, ping, the page closes
        BlockingQueue<String> got = new LinkedBlockingQueue<>();
        server = (tcp, in, out) -> {
            out.write(WsFramesTest.frame(0x81, WsFramesTest.b("こんにちは")));
            out.write(WsFramesTest.frame(0x89, WsFramesTest.b("p")));
            out.flush();
            for (String m; !(m = read(in)).equals("end"); ) {
                got.add(m);
                if (m.startsWith("8")) { out.write(WsFramesTest.frame(0x88, new byte[] {3, (byte) 0xe8})); out.flush(); }
            }
            got.add("end");
        };
        WsClient c = client();
        expect("0:", "1:こんにちは");
        T.eq("10 p", got.poll(5, TimeUnit.SECONDS), "pong");
        c.send("野球");
        T.eq("1 野球", got.poll(5, TimeUnit.SECONDS), "sent");
        c.closeGracefully();
        T.eq("8 1000", got.poll(5, TimeUnit.SECONDS), "close frame");
        expect("3:1000 ");
        T.eq("end", got.poll(5, TimeUnit.SECONDS), "the connection is closed");
        c.send("too late");
        quick("close after the end", c::close);

        // the page goes away while it is connected: the server sees the end, no error event
        c = client();
        expect("0:", "1:こんにちは");
        T.eq("10 p", got.poll(5, TimeUnit.SECONDS), "pong");
        quick("close", c::close);
        T.eq("end", got.poll(5, TimeUnit.SECONDS), "the connection is closed");
        expect("3:1006 ");

        // Android ends an app that closes a TLS socket on its UI thread
        T.ok(Log.lines.stream().anyMatch((l) -> l.startsWith("dya-ws-close-1: ") && l.endsWith("ending the connection")), "a thread of its own closes");
        T.ok(Log.lines.stream().noneMatch((l) -> l.startsWith(Thread.currentThread().getName() + ": ") && l.endsWith("ending the connection")), "the caller closes nothing");

        // ... while the network takes nothing any more
        CountDownLatch stuck = new CountDownLatch(1);
        server = (tcp, in, out) -> stuck.await();
        c = client();
        expect("0:");
        byte[] big = new byte[16 << 20];
        c.send(new String(big, StandardCharsets.ISO_8859_1));
        Thread.sleep(500);
        quick("close while sending", c::close);
        expect("3:1006 ");
        // the page closes a socket whose server does not answer, with a frame stuck before the goodbye
        WsClient.CLOSE_TIMEOUT_MS = 500;
        c = client();
        expect("0:");
        c.send(new String(big, StandardCharsets.ISO_8859_1));
        quick("WebSocket.close while sending", c::closeGracefully);
        expect("2:", "3:1006 ");
        WsClient.CLOSE_TIMEOUT_MS = 10000;
        stuck.countDown();

        // closed by the page before it was open: it never opens, and ends
        for (boolean proxyAnswers : new boolean[] {false, true}) {
            answerProxy = proxyAnswers;
            answerHandshake = false;
            c = client();
            T.ok(connected.await(5, TimeUnit.SECONDS), "connecting");
            if (proxyAnswers) Thread.sleep(300);
            quick("WebSocket.close while connecting", c::closeGracefully);
            expect("2:", "3:1006 ");
            c = client();
            T.ok(connected.await(5, TimeUnit.SECONDS), "connecting");
            quick("page gone while connecting", c::close);
            expect("3:1006 ");
        }
        // closed before the connecting thread had a socket
        answerProxy = false;
        c = new WsClient(1, URL, "test", "ja", (id, type, data) -> events.add(type + ":" + data));
        c.closeGracefully();
        Thread.sleep(100);
        c.connect();
        expect("2:", "3:1006 ");
        T.eq(null, events.poll(200, TimeUnit.MILLISECONDS), "nothing after the end");

        // another name in the certificate would be refused; so is an address that is not the game server's
        events.clear();
        new WsClient(2, "wss://db.dya.jp/", "test", "ja", (id, type, data) -> events.add(type + ":" + data)).connect();
        expect("2:", "3:1006 ");
        System.out.println("WsClientTest ok");
    }
}

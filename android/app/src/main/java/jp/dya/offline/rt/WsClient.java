// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline.rt;

import android.util.Log;

import java.io.BufferedInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.InetSocketAddress;
import java.net.Proxy;
import java.net.ProxySelector;
import java.net.Socket;
import java.net.URI;
import java.nio.charset.StandardCharsets;
import java.security.SecureRandom;
import java.util.Base64;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.RejectedExecutionException;

import javax.net.ssl.HttpsURLConnection;
import javax.net.ssl.SSLParameters;
import javax.net.ssl.SSLSocket;
import javax.net.ssl.SSLSocketFactory;

import jp.dya.offline.NetPolicy;

/** A WebSocket over TLS for socket.io's websocket transport (text messages). */
final class WsClient {

    interface Listener {
        /** OPEN, MESSAGE (the text), ERROR, CLOSE ("code reason", always last) */
        void onEvent(int id, int type, String data);
    }

    static final int OPEN = 0, MESSAGE = 1, ERROR = 2, CLOSE = 3;

    private static final String TAG = "DYART";
    private static final int CONNECT_TIMEOUT_MS = 30000;
    private static final SecureRandom random = new SecureRandom();

    private final int id;
    private final String url, userAgent, acceptLanguage;
    private final Listener listener;
    /** Sends in order, so the JS thread never waits on the network. */
    private final ExecutorService sender = Executors.newSingleThreadExecutor();
    private Socket socket;        // guarded by this; the TLS socket once there is one
    private OutputStream out;     // guarded by this
    private boolean closed;       // guarded by this: close() was called, nobody listens any more
    private boolean closeSent;    // guarded by this

    WsClient(int id, String url, String userAgent, String acceptLanguage, Listener listener) {
        this.id = id;
        this.url = url;
        this.userAgent = userAgent;
        this.acceptLanguage = acceptLanguage;
        this.listener = listener;
    }

    void connect() {
        Thread t = new Thread(this::run, "dya-ws-" + id);
        t.setDaemon(true);
        t.start();
    }

    private void run() {
        int code = 1006;   // the connection ended without a close frame
        String reason = "";
        try {
            WsFrames frames = open();
            listener.onEvent(id, OPEN, "");
            for (WsFrames.Message m; (m = frames.next()) != null; ) {
                if (m.op == WsFrames.CLOSE) {
                    code = m.closeCode();
                    reason = m.closeReason();
                    sendFrame(WsFrames.CLOSE, m.data);
                    break;
                }
                if (m.op == WsFrames.PING) sendFrame(WsFrames.PONG, m.data);
                // binary messages are not used by socket.io 0.9; deliver them as text
                else if (m.op != WsFrames.PONG) listener.onEvent(id, MESSAGE, m.text());
            }
        } catch (IOException e) {
            if (!isClosed()) {
                Log.d(TAG, "websocket: " + e);
                listener.onEvent(id, ERROR, "");
            }
        } finally {
            closeSocket();
        }
        listener.onEvent(id, CLOSE, code + " " + reason);
    }

    private WsFrames open() throws IOException {
        URI u = NetPolicy.allowedSocket(url);
        if (u == null) throw new IOException("blocked");
        String host = u.getHost();
        int port = 443;
        Socket raw = connectTcp(host, port);
        SSLSocketFactory f = (SSLSocketFactory) SSLSocketFactory.getDefault();
        SSLSocket s = (SSLSocket) f.createSocket(raw, host, port, true);
        use(s);
        SSLParameters params = s.getSSLParameters();
        params.setEndpointIdentificationAlgorithm("HTTPS");
        s.setSSLParameters(params);
        s.startHandshake();
        if (!HttpsURLConnection.getDefaultHostnameVerifier().verify(host, s.getSession())) throw new IOException("hostname mismatch");

        byte[] keyBytes = new byte[16];
        random.nextBytes(keyBytes);
        String key = Base64.getEncoder().encodeToString(keyBytes);
        String path = (u.getRawPath() == null || u.getRawPath().isEmpty() ? "/" : u.getRawPath()) + (u.getRawQuery() != null ? "?" + u.getRawQuery() : "");
        String request = "GET " + path + " HTTP/1.1\r\n"
                + "Host: " + host + "\r\n"
                + "Connection: Upgrade\r\nPragma: no-cache\r\nCache-Control: no-cache\r\n"
                + "User-Agent: " + userAgent + "\r\n"
                + "Upgrade: websocket\r\nOrigin: " + NetPolicy.ORIGIN + "\r\nSec-WebSocket-Version: 13\r\n"
                + "Accept-Language: " + acceptLanguage + "\r\n"
                + "Sec-WebSocket-Key: " + key + "\r\n\r\n";
        OutputStream o = s.getOutputStream();
        o.write(request.getBytes(StandardCharsets.ISO_8859_1));
        o.flush();
        InputStream in = new BufferedInputStream(s.getInputStream());
        WsFrames.checkHandshake(in, key);
        s.setSoTimeout(0);   // from here on silence is normal
        synchronized (this) { out = o; }
        return new WsFrames(in);
    }

    /** A TCP connection to host:port, through the system's HTTP proxy (CONNECT) when one is set. */
    private Socket connectTcp(String host, int port) throws IOException {
        Socket raw = new Socket();
        use(raw);   // close() can end the wait
        raw.setSoTimeout(CONNECT_TIMEOUT_MS);
        InetSocketAddress proxy = systemProxy(host, port);
        if (proxy == null) {
            raw.connect(new InetSocketAddress(host, port), CONNECT_TIMEOUT_MS);
            return raw;
        }
        raw.connect(new InetSocketAddress(proxy.getHostString(), proxy.getPort()), CONNECT_TIMEOUT_MS);
        OutputStream o = raw.getOutputStream();
        o.write(("CONNECT " + host + ":" + port + " HTTP/1.1\r\nHost: " + host + ":" + port + "\r\n\r\n").getBytes(StandardCharsets.ISO_8859_1));
        o.flush();
        InputStream in = raw.getInputStream();   // unbuffered: nothing past the proxy's reply is read here
        String status = WsFrames.readLine(in);
        if (status == null || !status.matches("HTTP/1\\.[01] 200.*")) throw new IOException("proxy: " + status);
        for (String line; (line = WsFrames.readLine(in)) != null && !line.isEmpty(); ) { /* the proxy's headers */ }
        return raw;
    }

    /** The HTTP proxy for this connection, or null for a direct one. */
    private static InetSocketAddress systemProxy(String host, int port) {
        ProxySelector selector = ProxySelector.getDefault();
        if (selector == null) return null;
        try {
            for (Proxy p : selector.select(URI.create("https://" + host + ":" + port))) {
                if (p.type() == Proxy.Type.HTTP && p.address() instanceof InetSocketAddress) return (InetSocketAddress) p.address();
            }
        } catch (IllegalArgumentException e) {   // a proxy setting (PAC result) the platform cannot parse
            Log.w(TAG, "proxy settings not usable, connecting directly", e);
        }
        return null;
    }

    private synchronized void use(Socket s) throws IOException {
        socket = s;
        if (closed) throw new IOException("closed");
    }

    private synchronized boolean isClosed() { return closed; }

    // ------------------------------------------------------------ sending and closing

    private synchronized void sendFrame(int op, byte[] payload) throws IOException {
        if (out == null || closeSent) return;
        closeSent = op == WsFrames.CLOSE;
        byte[] mask = new byte[4];
        random.nextBytes(mask);
        out.write(WsFrames.encode(op, payload, mask));
        out.flush();
    }

    private void sendLater(int op, byte[] payload) {
        try {
            sender.execute(() -> {
                try {
                    sendFrame(op, payload);
                } catch (IOException e) {
                    Log.d(TAG, "websocket send: " + e);
                    closeSocket();   // the reading side then reports the end
                }
            });
        } catch (RejectedExecutionException e) {
            Log.d(TAG, "websocket already closed");   // sent after the end: dropped, as browsers do
        }
    }

    void send(String text) { sendLater(WsFrames.TEXT, text.getBytes(StandardCharsets.UTF_8)); }

    void closeGracefully() { sendLater(WsFrames.CLOSE, new byte[] {0x03, (byte) 0xe8}); }

    /** The page is gone: ends the connection without further events that matter. */
    void close() {
        synchronized (this) { closed = true; }
        closeSocket();
    }

    private void closeSocket() {
        Socket s;
        synchronized (this) { s = socket; }
        try {
            if (s != null) s.close();
        } catch (IOException e) {
            Log.d(TAG, "websocket close: " + e);
        }
        sender.shutdown();
    }
}

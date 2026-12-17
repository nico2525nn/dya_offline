// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline.rt;

import android.util.Base64;
import android.util.Log;

import java.io.BufferedInputStream;
import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.InetSocketAddress;
import java.net.URI;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.security.SecureRandom;

import javax.net.ssl.HostnameVerifier;
import javax.net.ssl.HttpsURLConnection;
import javax.net.ssl.SSLSocket;
import javax.net.ssl.SSLSocketFactory;

/** A small RFC 6455 client (text frames) over TLS, for socket.io's websocket transport. */
final class WsClient {

    interface Listener {
        /** type 0 open, 1 message, 2 error, 3 close ("code reason") */
        void onEvent(int id, int type, String data);
    }

    private static final String TAG = "DYART";
    private static final SecureRandom random = new SecureRandom();
    private final int id;
    private final String url;
    private final String userAgent;
    private final Listener listener;
    private volatile SSLSocket socket;
    private OutputStream out;
    private volatile boolean closed;
    private boolean closeSent;

    WsClient(int id, String url, String userAgent, Listener listener) {
        this.id = id;
        this.url = url;
        this.userAgent = userAgent;
        this.listener = listener;
    }

    void connect() {
        Thread t = new Thread(this::run, "dya-ws-" + id);
        t.setDaemon(true);
        t.start();
    }

    /** A TCP connection to host:port, through the system's HTTP proxy (CONNECT) when one is set. */
    private static java.net.Socket openRaw(String host, int port) throws IOException {
        java.net.Proxy proxy = java.net.Proxy.NO_PROXY;
        try {
            java.net.ProxySelector ps = java.net.ProxySelector.getDefault();
            if (ps != null) {
                for (java.net.Proxy p : ps.select(new URI("https://" + host + ":" + port))) {
                    if (p.type() == java.net.Proxy.Type.HTTP && p.address() instanceof InetSocketAddress) { proxy = p; break; }
                }
            }
        } catch (Exception ignored) { }
        java.net.Socket raw = new java.net.Socket();
        if (proxy == java.net.Proxy.NO_PROXY) {
            raw.connect(new InetSocketAddress(host, port), 30000);
            return raw;
        }
        InetSocketAddress pa = (InetSocketAddress) proxy.address();
        raw.connect(new InetSocketAddress(pa.getHostString(), pa.getPort()), 30000);
        OutputStream o = raw.getOutputStream();
        o.write(("CONNECT " + host + ":" + port + " HTTP/1.1\r\nHost: " + host + ":" + port + "\r\n\r\n").getBytes(StandardCharsets.ISO_8859_1));
        o.flush();
        InputStream in = raw.getInputStream();   // unbuffered: nothing past the proxy's reply is read here
        String status = readLine(in);
        if (status == null || !status.matches("HTTP/1\\.[01] 200.*")) { raw.close(); throw new IOException("proxy " + status); }
        for (String line; (line = readLine(in)) != null && !line.isEmpty(); ) { }
        return raw;
    }

    private void run() {
        int code = 1006;
        String reason = "";
        boolean opened = false;
        try {
            URI u = new URI(url);
            if (!"wss".equals(u.getScheme()) || !Host.isOnlineHost(u.getHost())) throw new IOException("blocked");
            String host = u.getHost();
            int port = u.getPort() > 0 ? u.getPort() : 443;
            SSLSocketFactory f = (SSLSocketFactory) SSLSocketFactory.getDefault();
            java.net.Socket raw = openRaw(host, port);
            SSLSocket s = (SSLSocket) f.createSocket(raw, host, port, true);
            javax.net.ssl.SSLParameters params = s.getSSLParameters();
            params.setEndpointIdentificationAlgorithm("HTTPS");
            s.setSSLParameters(params);
            s.startHandshake();
            HostnameVerifier hv = HttpsURLConnection.getDefaultHostnameVerifier();
            if (!hv.verify(host, s.getSession())) throw new IOException("hostname mismatch");
            socket = s;
            if (closed) throw new IOException("closed");
            out = s.getOutputStream();
            InputStream in = new BufferedInputStream(s.getInputStream());
            byte[] keyBytes = new byte[16];
            random.nextBytes(keyBytes);
            String key = Base64.encodeToString(keyBytes, Base64.NO_WRAP);
            String path = (u.getRawPath() == null || u.getRawPath().isEmpty() ? "/" : u.getRawPath()) + (u.getRawQuery() != null ? "?" + u.getRawQuery() : "");
            String req = "GET " + path + " HTTP/1.1\r\n"
                    + "Host: " + host + (port != 443 ? ":" + port : "") + "\r\n"
                    + "Connection: Upgrade\r\nPragma: no-cache\r\nCache-Control: no-cache\r\n"
                    + "User-Agent: " + userAgent + "\r\n"
                    + "Upgrade: websocket\r\nOrigin: https://dya.jp\r\nSec-WebSocket-Version: 13\r\n"
                    + "Accept-Language: " + Boot.acceptLanguage() + "\r\n"
                    + "Sec-WebSocket-Key: " + key + "\r\n\r\n";
            synchronized (this) { out.write(req.getBytes(StandardCharsets.ISO_8859_1)); out.flush(); }
            String status = readLine(in);
            if (status == null || !status.matches("HTTP/1\\.1 101.*")) throw new IOException("handshake " + status);
            String accept = null;
            for (String line; (line = readLine(in)) != null && !line.isEmpty(); ) {
                int i = line.indexOf(':');
                if (i > 0 && line.substring(0, i).trim().equalsIgnoreCase("Sec-WebSocket-Accept")) accept = line.substring(i + 1).trim();
            }
            MessageDigest sha1 = MessageDigest.getInstance("SHA-1");
            String expect = Base64.encodeToString(sha1.digest((key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").getBytes(StandardCharsets.ISO_8859_1)), Base64.NO_WRAP);
            if (!expect.equals(accept)) throw new IOException("bad accept");
            opened = true;
            listener.onEvent(id, 0, "");
            ByteArrayOutputStream message = new ByteArrayOutputStream();
                while (true) {
                int b0 = in.read(), b1 = in.read();
                if (b0 < 0 || b1 < 0) break;
                boolean fin = (b0 & 0x80) != 0;
                int op = b0 & 0x0f;
                long len = b1 & 0x7f;
                if (len == 126) len = (readByte(in) << 8) | readByte(in);
                else if (len == 127) { len = 0; for (int i = 0; i < 8; i++) len = (len << 8) | readByte(in); }
                byte[] mask = null;
                if ((b1 & 0x80) != 0) { mask = new byte[4]; readFully(in, mask); }
                if (len > (64 << 20)) throw new IOException("frame too large");
                byte[] payload = new byte[(int) len];
                readFully(in, payload);
                if (mask != null) for (int i = 0; i < payload.length; i++) payload[i] ^= mask[i & 3];
                if (op == 8) {
                    if (payload.length >= 2) {
                        code = ((payload[0] & 0xff) << 8) | (payload[1] & 0xff);
                        reason = new String(payload, 2, payload.length - 2, StandardCharsets.UTF_8);
                    } else code = 1005;
                    sendFrame(8, payload);
                    break;
                } else if (op == 9) {
                    sendFrame(10, payload);
                } else if (op == 10) {
                    // pong
                } else {
                    if (op != 0) message.reset();
                    message.write(payload);
                    if (fin) {
                        // binary messages are not used by socket.io 0.9; deliver them as text
                        listener.onEvent(id, 1, new String(message.toByteArray(), StandardCharsets.UTF_8));
                        message.reset();
                    }
                }
            }
        } catch (Exception e) {
            if (!closed) {
                Log.d(TAG, "websocket: " + e.getClass().getSimpleName());
                listener.onEvent(id, 2, "");
            }
        } finally {
            closeSocket();
        }
        if (!opened && code == 1006) reason = "";
        listener.onEvent(id, 3, code + " " + reason);
    }

    private static String readLine(InputStream in) throws IOException {
        StringBuilder sb = new StringBuilder();
        int c;
        while ((c = in.read()) >= 0) {
            if (c == '\n') break;
            if (c != '\r') sb.append((char) c);
            if (sb.length() > 8192) throw new IOException("header too long");
        }
        return c < 0 && sb.length() == 0 ? null : sb.toString();
    }

    private static int readByte(InputStream in) throws IOException {
        int b = in.read();
        if (b < 0) throw new IOException("eof");
        return b;
    }

    private static void readFully(InputStream in, byte[] b) throws IOException {
        int o = 0;
        while (o < b.length) {
            int n = in.read(b, o, b.length - o);
            if (n < 0) throw new IOException("eof");
            o += n;
        }
    }

    private synchronized void sendFrame(int op, byte[] payload) throws IOException {
        if (out == null || (closeSent && op != 8)) return;
        if (op == 8) { if (closeSent) return; closeSent = true; }
        ByteArrayOutputStream f = new ByteArrayOutputStream(payload.length + 14);
        f.write(0x80 | op);
        if (payload.length < 126) f.write(0x80 | payload.length);
        else if (payload.length < 65536) { f.write(0x80 | 126); f.write(payload.length >> 8); f.write(payload.length & 0xff); }
        else { f.write(0x80 | 127); for (int i = 7; i >= 0; i--) f.write((int) (((long) payload.length >> (8 * i)) & 0xff)); }
        byte[] mask = new byte[4];
        random.nextBytes(mask);
        f.write(mask);
        byte[] masked = new byte[payload.length];
        for (int i = 0; i < payload.length; i++) masked[i] = (byte) (payload[i] ^ mask[i & 3]);
        f.write(masked);
        out.write(f.toByteArray());
        out.flush();
    }

    /** Sends a text frame from a worker so the JS thread never waits on the network. */
    void send(String text) {
        final byte[] b = text.getBytes(StandardCharsets.UTF_8);
        try {
            sender.execute(() -> {
                try { sendFrame(1, b); } catch (IOException e) { closeSocket(); }
            });
        } catch (java.util.concurrent.RejectedExecutionException ignored) { }
    }

    private final java.util.concurrent.ExecutorService sender = java.util.concurrent.Executors.newSingleThreadExecutor();

    void closeGracefully() {
        try {
            sender.execute(() -> {
                try { sendFrame(8, new byte[] {0x03, (byte) 0xe8}); } catch (IOException e) { closeSocket(); }
            });
        } catch (java.util.concurrent.RejectedExecutionException ignored) { }
    }

    void close() {
        closed = true;
        closeSocket();
    }

    private void closeSocket() {
        SSLSocket s = socket;
        if (s != null) { try { s.close(); } catch (IOException ignored) { } }
        sender.shutdown();
    }
}

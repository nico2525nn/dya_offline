// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline.rt;

import java.io.ByteArrayOutputStream;
import java.io.EOFException;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.Base64;

/** The WebSocket wire format (RFC 6455), client side: frames, messages and the handshake's lines. */
final class WsFrames {

    static final int CONTINUATION = 0, TEXT = 1, BINARY = 2, CLOSE = 8, PING = 9, PONG = 10;
    static final int MAX_MESSAGE = 64 << 20;

    /** What the server sent breaks the protocol: the connection has to fail. */
    static final class ProtocolException extends IOException {
        ProtocolException(String message) { super(message); }
    }

    /** A whole message (TEXT, BINARY) or a control frame. */
    static final class Message {
        final int op;
        final byte[] data;

        Message(int op, byte[] data) {
            this.op = op;
            this.data = data;
        }

        String text() { return new String(data, StandardCharsets.UTF_8); }

        /** CLOSE: the server's code, 1005 when it gave none. */
        int closeCode() { return data.length >= 2 ? (data[0] & 0xff) << 8 | (data[1] & 0xff) : 1005; }
        String closeReason() { return data.length > 2 ? new String(data, 2, data.length - 2, StandardCharsets.UTF_8) : ""; }
    }

    private final InputStream in;
    private final ByteArrayOutputStream parts = new ByteArrayOutputStream();
    private int partsOp = -1;   // the message whose fragments are being collected

    WsFrames(InputStream in) { this.in = in; }

    /** The next message or control frame (which may arrive between a message's fragments); null at the end of the stream. */
    Message next() throws IOException {
        while (true) {
            int b0 = in.read();
            if (b0 < 0) return null;
            int b1 = readByte(in);
            boolean fin = (b0 & 0x80) != 0;
            int op = b0 & 0x0f;
            if ((b0 & 0x70) != 0) throw new ProtocolException("reserved bits");
            if ((b1 & 0x80) != 0) throw new ProtocolException("masked server frame");
            long len = b1 & 0x7f;
            if (len == 126) len = readByte(in) << 8 | readByte(in);
            else if (len == 127) {
                len = 0;
                for (int i = 0; i < 8; i++) len = len << 8 | readByte(in);
            }
            if (op >= CLOSE) {
                if (op > PONG || !fin || len > 125) throw new ProtocolException("bad control frame");
                return new Message(op, read((int) len));
            }
            if (op > BINARY || (op == CONTINUATION) != (partsOp >= 0)) throw new ProtocolException("unexpected frame " + op);
            if (len < 0 || len > MAX_MESSAGE - parts.size()) throw new ProtocolException("message too large");
            byte[] data = read((int) len);
            if (fin && op != CONTINUATION) return new Message(op, data);
            if (op != CONTINUATION) partsOp = op;
            parts.write(data);
            if (fin) {
                Message m = new Message(partsOp, parts.toByteArray());
                parts.reset();
                partsOp = -1;
                return m;
            }
        }
    }

    private byte[] read(int len) throws IOException {
        byte[] b = new byte[len];
        for (int o = 0; o < len; ) {
            int n = in.read(b, o, len - o);
            if (n < 0) throw new EOFException();
            o += n;
        }
        return b;
    }

    private static int readByte(InputStream in) throws IOException {
        int b = in.read();
        if (b < 0) throw new EOFException();
        return b;
    }

    /** A single client frame. mask: 4 random bytes (RFC 6455 5.3). */
    static byte[] encode(int op, byte[] payload, byte[] mask) {
        ByteArrayOutputStream f = new ByteArrayOutputStream(payload.length + 14);
        int n = payload.length;
        f.write(0x80 | op);
        if (n < 126) f.write(0x80 | n);
        else if (n < 65536) { f.write(0x80 | 126); f.write(n >> 8); f.write(n & 0xff); }
        else { f.write(0x80 | 127); for (int i = 7; i >= 0; i--) f.write((int) ((long) n >> (8 * i) & 0xff)); }
        f.write(mask, 0, 4);
        for (int i = 0; i < n; i++) f.write(payload[i] ^ mask[i & 3]);
        return f.toByteArray();
    }

    /** A line of an HTTP head, without its line end; null at the end of the stream. */
    static String readLine(InputStream in) throws IOException {
        StringBuilder sb = new StringBuilder();
        int c;
        while ((c = in.read()) >= 0 && c != '\n') {
            if (sb.length() >= 8192) throw new ProtocolException("header too long");
            if (c != '\r') sb.append((char) c);
        }
        return c < 0 && sb.length() == 0 ? null : sb.toString();
    }

    /** Reads the server's handshake reply and checks that it accepts this key. */
    static void checkHandshake(InputStream in, String key) throws IOException {
        String status = readLine(in);
        if (status == null || !status.matches("HTTP/1\\.1 101(?: .*)?")) throw new ProtocolException("handshake: " + status);
        String accept = null;
        for (String line; (line = readLine(in)) != null && !line.isEmpty(); ) {
            int i = line.indexOf(':');
            if (i > 0 && line.substring(0, i).trim().equalsIgnoreCase("Sec-WebSocket-Accept")) accept = line.substring(i + 1).trim();
        }
        if (!acceptFor(key).equals(accept)) throw new ProtocolException("handshake: wrong accept");
    }

    static String acceptFor(String key) {
        try {
            byte[] d = MessageDigest.getInstance("SHA-1").digest((key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").getBytes(StandardCharsets.ISO_8859_1));
            return Base64.getEncoder().encodeToString(d);
        } catch (NoSuchAlgorithmException e) {
            throw new IllegalStateException(e);   // every Java platform has SHA-1
        }
    }
}

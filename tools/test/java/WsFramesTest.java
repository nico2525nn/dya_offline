// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline.rt;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;

/** The WebSocket wire format: what a server may and may not send, and what the client sends. */
public final class WsFramesTest {

    static byte[] frame(int b0, byte[] data) {
        ByteArrayOutputStream f = new ByteArrayOutputStream();
        f.write(b0);
        if (data.length < 126) f.write(data.length);
        else if (data.length < 65536) { f.write(126); f.write(data.length >> 8); f.write(data.length); }
        else { f.write(127); for (int i = 7; i >= 0; i--) f.write((int) ((long) data.length >> (8 * i))); }
        f.write(data, 0, data.length);
        return f.toByteArray();
    }

    static WsFrames in(byte[]... frames) {
        ByteArrayOutputStream all = new ByteArrayOutputStream();
        for (byte[] f : frames) all.write(f, 0, f.length);
        return new WsFrames(new ByteArrayInputStream(all.toByteArray()));
    }

    static byte[] b(String s) { return s.getBytes(StandardCharsets.UTF_8); }

    static void bad(String what, byte[]... frames) {
        T.fails(WsFrames.ProtocolException.class, what, () -> { WsFrames f = in(frames); while (f.next() != null) { } });
    }

    public static void main(String[] args) throws Exception {
        for (int n : new int[] {0, 1, 125, 126, 65535, 65536, 100000}) {
            byte[] d = new byte[n];
            Arrays.fill(d, (byte) 'x');
            T.eq(n, in(frame(0x81, d)).next().text().length(), "length " + n);
        }
        T.eq(null, in().next(), "end between frames");
        T.fails(IOException.class, "end inside a frame", () -> in(Arrays.copyOf(frame(0x81, b("hello")), 4)).next());

        // a ping between two halves of a message (cut inside a character)
        byte[] jp = b("野球");
        WsFrames f = in(frame(0x01, Arrays.copyOf(jp, 2)), frame(0x89, b("p")), frame(0x80, Arrays.copyOfRange(jp, 2, jp.length)), frame(0x81, b("next")));
        T.eq(WsFrames.PING, f.next().op, "ping first");
        T.eq("野球", f.next().text(), "joined");
        T.eq("next", f.next().text(), "after it");

        WsFrames.Message c = in(frame(0x88, new byte[] {0x03, (byte) 0xe9, 'b', 'y', 'e'})).next();
        T.eq(1001, c.closeCode(), "close code");
        T.eq("bye", c.closeReason(), "close reason");
        T.eq(1005, in(frame(0x88, new byte[0])).next().closeCode(), "close without a code");

        bad("reserved bits", frame(0xc1, b("x")));
        bad("masked server frame", new byte[] {(byte) 0x81, (byte) 0x80, 0, 0, 0, 0});
        bad("unknown opcode", frame(0x83, b("x")));
        bad("unknown control opcode", frame(0x8b, b("x")));
        bad("long control frame", frame(0x89, new byte[126]));
        bad("fragmented control frame", frame(0x09, b("x")));
        bad("continuation of nothing", frame(0x80, b("x")));
        bad("new message inside a fragmented one", frame(0x01, b("a")), frame(0x81, b("b")));
        bad("huge length", new byte[] {(byte) 0x81, 127, 0, 0, 0, 1, 0, 0, 0, 0});
        bad("negative length", new byte[] {(byte) 0x81, 127, (byte) 0x80, 0, 0, 0, 0, 0, 0, 0});
        // fragments that add up over the limit, each of them small enough
        byte[] part = new byte[WsFrames.MAX_MESSAGE / 4 + 1];
        bad("too large in fragments", frame(0x01, part), frame(0x00, part), frame(0x00, part), frame(0x80, part));

        byte[] mask = {1, 2, 3, 4};
        for (int n : new int[] {0, 125, 126, 65535, 65536}) {
            byte[] e = WsFrames.encode(WsFrames.TEXT, new byte[n], mask);
            int head = n < 126 ? 2 : n < 65536 ? 4 : 10;
            T.eq(head + 4 + n, e.length, "encoded size " + n);
            T.ok((e[1] & 0x80) != 0, "client frames are masked");
            for (int i = 0; i < n; i++) if (e[head + 4 + i] != mask[i & 3]) throw new AssertionError("mask at " + i);
        }

        // RFC 6455 1.3
        String key = "dGhlIHNhbXBsZSBub25jZQ==", accept = "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=";
        T.eq(accept, WsFrames.acceptFor(key), "accept");
        WsFrames.checkHandshake(new ByteArrayInputStream(b("HTTP/1.1 101 Switching Protocols\r\nsec-websocket-accept: " + accept + "\r\n\r\n")), key);
        for (String reply : new String[] {"HTTP/1.1 200 OK\r\n\r\n", "HTTP/1.1 101 X\r\n\r\n", "HTTP/1.1 101 X\r\nSec-WebSocket-Accept: no\r\n\r\n", "",
                "HTTP/1.1 101 " + new String(new char[9000]).replace('\0', 'x')})
            T.fails(WsFrames.ProtocolException.class, "handshake " + reply.length(), () -> WsFrames.checkHandshake(new ByteArrayInputStream(b(reply)), key));
        System.out.println("WsFramesTest ok");
    }
}

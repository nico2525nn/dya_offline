// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline.rt;

import android.app.AlertDialog;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.Canvas;
import android.graphics.ColorSpace;
import android.graphics.Paint;
import android.graphics.Typeface;
import android.media.MediaCodec;
import android.media.MediaDataSource;
import android.media.MediaExtractor;
import android.media.MediaFormat;
import android.util.Log;
import android.widget.EditText;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.URL;
import java.nio.ByteBuffer;
import java.nio.ByteOrder;
import java.nio.ShortBuffer;
import java.util.HashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

import javax.net.ssl.HttpsURLConnection;

/**
 * Platform services for libdyart, called from native code on the JS thread. Slow work (files,
 * network, decoding) runs on worker threads and reports back on the JS thread.
 */
public final class Host {

    private static final String TAG = "DYART";
    private static volatile NativeRuntime rt;
    private static final ExecutorService io = Executors.newFixedThreadPool(3);
    private static final ExecutorService decode = Executors.newFixedThreadPool(2);
    private static final Map<Integer, WsClient> sockets = new HashMap<>();
    private static final String[] ONLINE_HOSTS = {"db.dya.jp", "sv2.splaxserver.net", "play.splax.net"};

    private Host() { }

    static void attach(NativeRuntime r) { rt = r; }
    static void detach(NativeRuntime r) {
        if (rt == r) rt = null;
        synchronized (sockets) {
            for (WsClient c : sockets.values()) c.close();
            sockets.clear();
        }
    }

    // ------------------------------------------------------------ frames, timers

    static void requestFrame() { NativeRuntime r = rt; if (r != null) r.requestFrame(); }
    static void setWake(double delayMs) { NativeRuntime r = rt; if (r != null) r.setWake(delayMs); }

    // ------------------------------------------------------------ files and network

    private static File resolveInside(File base, String rel) {
        try {
            File candidate = new File(base, rel).getCanonicalFile();
            String root = base.getCanonicalPath() + File.separator;
            return candidate.getPath().startsWith(root) ? candidate : null;
        } catch (IOException e) {
            return null;
        }
    }

    static byte[] readAll(InputStream in) throws IOException {
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        byte[] buf = new byte[65536];
        int n;
        while ((n = in.read(buf)) > 0) out.write(buf, 0, n);
        return out.toByteArray();
    }

    /** XHR to a stored game file: 200 with the bytes, or 404 (like the WebView's interceptor). */
    static void readFileAsync(int id, String rel) {
        final NativeRuntime r = rt;
        if (r == null) return;
        io.execute(() -> {
            File base = new File(r.siteDir, "game");
            File f = rel.isEmpty() || rel.charAt(0) == 1 ? null : resolveInside(base, rel);
            byte[] body = null;
            if (f != null && f.isFile()) {
                try (InputStream in = new FileInputStream(f)) { body = readAll(in); } catch (IOException e) { body = null; }
            }
            final byte[] b = body;
            final int status = b != null ? 200 : 404;
            final String headers = "Access-Control-Allow-Origin: https://dya.jp\r\nCache-Control: no-store\r\nContent-Type: " + mimeTypeFor(rel);
            r.post(() -> NativeRuntime.nFileDone(id, status, headers, b != null ? b : new byte[0]));
        });
    }

    /** WebSocket is only the game server; play.splax.net is https-only (the IP check). */
    static boolean isWsHost(String host) {
        return "sv2.splaxserver.net".equals(host);
    }

    static boolean isOnlineHost(String host) {
        if (host == null) return false;
        String h = host.toLowerCase(Locale.ROOT);
        for (String allowed : ONLINE_HOSTS) if (allowed.equals(h)) return true;
        return false;
    }

    /**
     * XHR to the online hosts (the same ones the WebView build lets through). Like the WebView's
     * cross-origin XHR from https://dya.jp: cookies (the WebView's own cookie store) are sent and
     * stored only with withCredentials, Set-Cookie is not shown to the page, and redirects are
     * followed while they stay on https and the allowed hosts.
     */
    static void http(int id, String method, String url, String headers, byte[] body) {
        final NativeRuntime r = rt;
        if (r == null) return;
        io.execute(() -> {
            int status = 0;
            String respHeaders = "";
            byte[] resp = null;
            HttpsURLConnection c = null;
            boolean credentials = false;
            for (String line : headers.split("\n")) {
                int i = line.indexOf(':');
                if (i > 0 && line.substring(0, i).trim().equalsIgnoreCase("X-Dya-Credentials")) credentials = true;
            }
            try {
                String m = method;
                byte[] sendBody = body;
                URL u = new URL(url);
                for (int hop = 0; ; hop++) {
                    if (!"https".equals(u.getProtocol()) || !isOnlineHost(u.getHost()) || (u.getPort() != -1 && u.getPort() != 443)) throw new IOException("blocked");
                    if (hop > 20) throw new IOException("too many redirects");
                    c = (HttpsURLConnection) u.openConnection();
                    c.setInstanceFollowRedirects(false);
                    c.setConnectTimeout(30000);
                    c.setReadTimeout(60000);
                    c.setUseCaches(false);
                    c.setRequestMethod(m);
                    c.setRequestProperty("User-Agent", Boot.userAgent);
                    c.setRequestProperty("Accept-Language", Boot.acceptLanguage());
                    for (String line : headers.split("\n")) {
                        int i = line.indexOf(':');
                        if (i <= 0) continue;
                        String k = line.substring(0, i).trim(), v = line.substring(i + 1).trim();
                        if (k.equalsIgnoreCase("X-Dya-Credentials") || k.equalsIgnoreCase("Cookie")) continue;
                        if (sendBody == null && k.equalsIgnoreCase("Content-Type")) continue;
                        c.setRequestProperty(k, v);
                    }
                    if (credentials) {
                        String ck = android.webkit.CookieManager.getInstance().getCookie(u.toString());
                        if (ck != null && !ck.isEmpty()) c.setRequestProperty("Cookie", ck);
                    }
                    if (sendBody != null) {
                        c.setDoOutput(true);
                        c.setFixedLengthStreamingMode(sendBody.length);
                        try (OutputStream out = c.getOutputStream()) { out.write(sendBody); }
                    }
                    status = c.getResponseCode();
                    if (credentials) storeCookies(u, c.getHeaderFields());
                    String loc = c.getHeaderField("Location");
                    if ((status == 301 || status == 302 || status == 303 || status == 307 || status == 308) && loc != null) {
                        URL next = new URL(u, loc);
                        // 301/302/303 turn a POST into a GET without a body (as browsers do); 307/308 repeat it
                        if (status == 303 || ((status == 301 || status == 302) && "POST".equals(m))) { m = "GET"; sendBody = null; }
                        c.disconnect();
                        c = null;
                        u = next;
                        continue;
                    }
                    break;
                }
                StringBuilder sb = new StringBuilder();
                for (Map.Entry<String, List<String>> e : c.getHeaderFields().entrySet()) {
                    String k = e.getKey();
                    if (k == null || k.equalsIgnoreCase("Set-Cookie") || k.equalsIgnoreCase("Set-Cookie2")) continue;
                    for (String v : e.getValue()) sb.append(k).append(": ").append(v).append("\r\n");
                }
                respHeaders = sb.toString();
                InputStream in = status >= 400 ? c.getErrorStream() : c.getInputStream();
                resp = in != null ? readAll(in) : new byte[0];
            } catch (Exception e) {
                status = 0;
                Log.d(TAG, "http failed: " + e.getClass().getSimpleName());
            } finally {
                if (c != null) c.disconnect();
            }
            final int st = status;
            final String h = respHeaders;
            final byte[] b = resp;
            r.post(() -> NativeRuntime.nFileDone(id, st, h, b));
        });
    }

    private static void storeCookies(URL u, Map<String, List<String>> fields) {
        android.webkit.CookieManager cm = android.webkit.CookieManager.getInstance();
        boolean any = false;
        for (Map.Entry<String, List<String>> e : fields.entrySet()) {
            if (e.getKey() == null || !e.getKey().equalsIgnoreCase("Set-Cookie")) continue;
            for (String v : e.getValue()) { cm.setCookie(u.toString(), v); any = true; }
        }
        if (any) cm.flush();
    }

    static String mimeTypeFor(String path) {
        String p = path.toLowerCase(Locale.ROOT);
        if (p.endsWith(".html") || p.endsWith(".htm")) return "text/html";
        if (p.endsWith(".js")) return "application/javascript";
        if (p.endsWith(".json")) return "application/json";
        if (p.endsWith(".png")) return "image/png";
        if (p.endsWith(".jpg") || p.endsWith(".jpeg")) return "image/jpeg";
        if (p.endsWith(".glb")) return "model/gltf-binary";
        if (p.endsWith(".mp3")) return "audio/mpeg";
        return "application/octet-stream";
    }

    // ------------------------------------------------------------ images

    /** Decodes with the platform's Skia decoders, unpremultiplied RGBA in sRGB (like the browser). */
    static void decodeImage(int id, byte[] data) {
        final NativeRuntime r = rt;
        if (r == null) return;
        decode.execute(() -> {
            Bitmap bmp = null;
            if (data != null) {
                BitmapFactory.Options o = new BitmapFactory.Options();
                o.inPremultiplied = false;
                o.inPreferredConfig = Bitmap.Config.ARGB_8888;
                o.inScaled = false;
                o.inPreferredColorSpace = ColorSpace.get(ColorSpace.Named.SRGB);
                try { bmp = BitmapFactory.decodeByteArray(data, 0, data.length, o); } catch (Throwable t) { bmp = null; }
                if (bmp != null && bmp.getConfig() != Bitmap.Config.ARGB_8888) {
                    Bitmap c = bmp.copy(Bitmap.Config.ARGB_8888, false);
                    bmp.recycle();
                    bmp = c;
                }
            }
            final Bitmap b = bmp;
            r.post(() -> {
                NativeRuntime.nImageDone(id, b);
                if (b != null) b.recycle();
            });
        });
    }

    // ------------------------------------------------------------ text (Canvas2D fillText / measureText)

    private static final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private static Typeface regular, bold;
    private static boolean fakeBold;   // the primary font has no bold face: synthesized, as Skia does

    /**
     * Blink, for a lang="ja" page, uses the font that draws U+4E00 in Japanese as the primary
     * "sans-serif" font when it can match that font by family (FontCache::GetGenericFamilyNameForScript).
     * Measured: on a Sony Xperia (single-file "Sony Mobile UD Gothic") the WebView draws Latin text
     * with it; on the emulator (variable Noto Sans CJK collection) it stays on Roboto. This follows
     * both: a plain, non-variable, single-font file becomes the primary font, otherwise Roboto.
     */
    private static Typeface cjkPrimary() {
        if (android.os.Build.VERSION.SDK_INT < 31) return null;
        try {
            Paint p = new Paint();
            p.setTextLocale(Locale.JAPAN);
            p.setTypeface(Typeface.create(Typeface.SANS_SERIF, 400, false));
            android.graphics.text.PositionedGlyphs g =
                    android.graphics.text.TextRunShaper.shapeTextRun("\u4e00", 0, 1, 0, 1, 0, 0, false, p);
            if (g.glyphCount() < 1) return null;
            android.graphics.fonts.Font f = g.getFont(0);
            java.io.File file = f.getFile();
            if (file == null || f.getTtcIndex() != 0 || (f.getAxes() != null && f.getAxes().length > 0)) return null;
            String name = file.getName().toLowerCase(Locale.ROOT);
            if (!name.endsWith(".ttf") && !name.endsWith(".otf")) return null;
            android.graphics.fonts.Font font = new android.graphics.fonts.Font.Builder(file).setWeight(400).build();
            android.graphics.fonts.FontFamily fam = new android.graphics.fonts.FontFamily.Builder(font).build();
            Log.i(TAG, "canvas sans-serif primary font: " + file.getName());
            return new Typeface.CustomFallbackBuilder(fam).setSystemFallback("sans-serif").build();
        } catch (Throwable t) {
            return null;
        }
    }

    private static Paint textPaint(float px, boolean isBold, float letter) {
        if (regular == null) {
            // weights as numbers: with the variable system Roboto, the BOLD style alone does not
            // select the 700 instance
            Typeface cjk = cjkPrimary();
            if (cjk != null) {
                regular = bold = cjk;
                fakeBold = true;
            } else if (android.os.Build.VERSION.SDK_INT >= 28) {
                regular = Typeface.create(Typeface.SANS_SERIF, 400, false);
                bold = Typeface.create(Typeface.SANS_SERIF, 700, false);
            } else {
                regular = Typeface.create(Typeface.SANS_SERIF, Typeface.NORMAL);
                bold = Typeface.create(Typeface.SANS_SERIF, Typeface.BOLD);
            }
            paint.setTextLocale(Locale.JAPAN);   // the page is lang="ja": Japanese CJK glyph forms
            // like Chrome's canvas text: fractional sizes and advances, no hinting
            paint.setSubpixelText(true);
            paint.setLinearText(true);
            paint.setHinting(Paint.HINTING_ON);
        }
        paint.setTypeface(isBold ? bold : regular);
        paint.setFakeBoldText(isBold && fakeBold);
        paint.setTextSize(px);
        paint.setLetterSpacing(px > 0 ? letter / px : 0);
        return paint;
    }

    static float measureText(String text, float px, boolean isBold, float letter) {
        // measureText rounds up; the run advance is the exact width Chrome reports
        return textPaint(px, isBold, letter).getRunAdvance(text, 0, text.length(), 0, text.length(), false, text.length());
    }

    /** ALPHA_8 bitmap of text; meta gets the pen origin (x, y) inside the bitmap. */
    static Bitmap rasterText(String text, float px, boolean isBold, float letter, float fx, float fy, float[] meta) {
        Paint p = textPaint(px, isBold, letter);
        Paint.FontMetrics fm = p.getFontMetrics();
        float w = p.getRunAdvance(text, 0, text.length(), 0, text.length(), false, text.length());
        int pad = (int) Math.ceil(px * 0.25f) + 2;
        int ox = pad;
        int oy = pad + (int) Math.ceil(-fm.top);
        int bw = (int) Math.ceil(w) + 2 * pad + 1;
        int bh = (int) Math.ceil(fm.bottom - fm.top) + 2 * pad + 1;
        if (bw <= 0 || bh <= 0 || bw > 8192 || bh > 8192) return null;
        Bitmap b = Bitmap.createBitmap(bw, bh, Bitmap.Config.ALPHA_8);
        // as an outline: plain anti-aliased coverage, without the platform's text gamma (the
        // runtime applies Chrome's when it draws the text)
        android.graphics.Path path = new android.graphics.Path();
        p.getTextPath(text, 0, text.length(), ox + fx, oy + fy, path);
        Paint fill = new Paint(Paint.ANTI_ALIAS_FLAG);
        new Canvas(b).drawPath(path, fill);
        meta[0] = ox;
        meta[1] = oy;
        return b;
    }

    // ------------------------------------------------------------ audio

    /** MP3 (or other) to 16-bit PCM with MediaCodec; the encoder delay and padding are trimmed. */
    static void decodeAudio(int id, int gen, byte[] data) {
        final NativeRuntime r = rt;
        if (r == null) return;
        decode.execute(() -> {
            boolean ok = false;
            MediaExtractor ex = new MediaExtractor();
            MediaCodec codec = null;
            try {
                ex.setDataSource(new MediaDataSource() {
                    @Override public int readAt(long pos, byte[] buf, int off, int size) {
                        if (pos >= data.length) return -1;
                        int n = (int) Math.min(size, data.length - pos);
                        System.arraycopy(data, (int) pos, buf, off, n);
                        return n;
                    }
                    @Override public long getSize() { return data.length; }
                    @Override public void close() { }
                });
                int track = -1;
                MediaFormat fmt = null;
                for (int i = 0; i < ex.getTrackCount(); i++) {
                    MediaFormat f = ex.getTrackFormat(i);
                    String mime = f.getString(MediaFormat.KEY_MIME);
                    if (mime != null && mime.startsWith("audio/")) { track = i; fmt = f; break; }
                }
                if (track < 0) throw new IOException("no audio track");
                ex.selectTrack(track);
                int delay = fmt.containsKey("encoder-delay") ? fmt.getInteger("encoder-delay") : 0;
                int padding = fmt.containsKey("encoder-padding") ? fmt.getInteger("encoder-padding") : 0;
                // Since Android 10 the decoder trims the encoder delay and padding itself when the
                // format carries them; they are trimmed below instead (once, as in browsers), so the
                // decoder gets them as 0. Trimmed twice, every part of the sound sprite started
                // ~25-38 ms late and ended with the start of the next part.
                fmt.setInteger("encoder-delay", 0);
                fmt.setInteger("encoder-padding", 0);
                codec = MediaCodec.createDecoderByType(fmt.getString(MediaFormat.KEY_MIME));
                codec.configure(fmt, null, null, 0);
                codec.start();
                MediaCodec.BufferInfo info = new MediaCodec.BufferInfo();
                ShortBuffer pcm = ShortBuffer.allocate(1 << 20);
                int rate = fmt.getInteger(MediaFormat.KEY_SAMPLE_RATE);
                int channels = fmt.getInteger(MediaFormat.KEY_CHANNEL_COUNT);
                boolean inDone = false, outDone = false;
                while (!outDone) {
                    if (!inDone) {
                        int ib = codec.dequeueInputBuffer(10000);
                        if (ib >= 0) {
                            ByteBuffer in = codec.getInputBuffer(ib);
                            int n = ex.readSampleData(in, 0);
                            if (n < 0) { codec.queueInputBuffer(ib, 0, 0, 0, MediaCodec.BUFFER_FLAG_END_OF_STREAM); inDone = true; }
                            else { codec.queueInputBuffer(ib, 0, n, ex.getSampleTime(), 0); ex.advance(); }
                        }
                    }
                    int ob = codec.dequeueOutputBuffer(info, 10000);
                    if (ob >= 0) {
                        ByteBuffer out = codec.getOutputBuffer(ob);
                        if (out != null && info.size > 0) {
                            out.position(info.offset);
                            out.limit(info.offset + info.size);
                            ShortBuffer s = out.order(ByteOrder.nativeOrder()).asShortBuffer();
                            if (pcm.remaining() < s.remaining()) {
                                ShortBuffer bigger = ShortBuffer.allocate(Math.max(pcm.capacity() * 2, pcm.position() + s.remaining()));
                                pcm.flip();
                                bigger.put(pcm);
                                pcm = bigger;
                            }
                            pcm.put(s);
                        }
                        codec.releaseOutputBuffer(ob, false);
                        if ((info.flags & MediaCodec.BUFFER_FLAG_END_OF_STREAM) != 0) outDone = true;
                    } else if (ob == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED) {
                        MediaFormat of = codec.getOutputFormat();
                        rate = of.getInteger(MediaFormat.KEY_SAMPLE_RATE);
                        channels = of.getInteger(MediaFormat.KEY_CHANNEL_COUNT);
                    }
                }
                int total = pcm.position();
                int start = Math.min(total, delay * channels);
                int end = Math.max(start, total - padding * channels);
                short[] samples = new short[end - start];
                pcm.position(start);
                pcm.get(samples, 0, samples.length);
                NativeRuntime.nAudioPcm(id, gen, samples, rate, channels);
                ok = true;
            } catch (Exception e) {
                Log.w(TAG, "audio decode failed: " + e.getClass().getSimpleName());
            } finally {
                if (codec != null) { try { codec.stop(); } catch (Exception ignored) { } codec.release(); }
                ex.release();
            }
            final boolean good = ok;
            r.post(() -> NativeRuntime.nEvent("audio", id + "," + (good ? "1" : "0")));
        });
    }

    // ------------------------------------------------------------ WebSocket

    static void wsOpen(int id, String url) {
        final NativeRuntime r = rt;
        if (r == null) return;
        WsClient c = new WsClient(id, url, Boot.userAgent, new WsClient.Listener() {
            @Override public void onEvent(int sid, int type, String data) {
                r.post(() -> {
                    if (type == 3) synchronized (sockets) { sockets.remove(sid); }
                    NativeRuntime.nWsEvent(sid, type, data);
                });
            }
        });
        synchronized (sockets) { sockets.put(id, c); }
        c.connect();
    }

    static void wsSend(int id, String data) {
        WsClient c;
        synchronized (sockets) { c = sockets.get(id); }
        if (c != null) c.send(data);
    }

    static void wsClose(int id) {
        WsClient c;
        synchronized (sockets) { c = sockets.get(id); }
        if (c != null) c.closeGracefully();
    }

    // ------------------------------------------------------------ cookies, navigation, dialogs

    static void saveCookies(String json) { Boot.saveCookies(json); }

    static void navigate(String url) {
        final NativeRuntime r = rt;
        if (r == null) return;
        r.postUi(() -> r.shell.onNavigate(url));
    }

    /** alert (0), confirm (1), prompt (2): blocks the JS thread like the WebView does. */
    static String dialog(int kind, String message, String def) {
        final NativeRuntime r = rt;
        if (r == null || r.closing) return null;
        final String[] result = {null};
        final CountDownLatch done = new CountDownLatch(1);
        r.dialogWait = done;
        if (r.closing) { r.dialogWait = null; return null; }   // destroy() started meanwhile
        r.postUi(() -> {
            if (r.closing || r.activity.isFinishing() || r.activity.isDestroyed()) { done.countDown(); return; }
            AlertDialog.Builder b = new AlertDialog.Builder(r.activity).setMessage(message).setCancelable(false);
            final EditText input = kind == 2 ? new EditText(r.activity) : null;
            if (input != null) { input.setText(def != null ? def : ""); input.setSingleLine(false); b.setView(input); }
            b.setPositiveButton("OK", (d, w) -> { result[0] = input != null ? input.getText().toString() : ""; r.dialog = null; done.countDown(); });
            if (kind != 0) b.setNegativeButton("キャンセル", (d, w) -> { r.dialog = null; done.countDown(); });
            r.dialog = b.show();
        });
        try { done.await(); } catch (InterruptedException ignored) { }
        r.dialogWait = null;
        return r.closing ? null : result[0];
    }
}

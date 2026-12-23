// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.io.InputStream;
import java.util.Locale;

/** The stored site files as both engines serve them: path checks, content types, reading. */
public final class StoredFiles {

    private StoredFiles() {}

    /**
     * The file for a relative path, or null if it resolves outside base (links resolved). The
     * separator after base keeps /data/game2 from passing as inside /data/game.
     */
    public static File resolveInside(File base, String rel) {
        try {
            File candidate = new File(base, rel).getCanonicalFile();
            return candidate.getPath().startsWith(base.getCanonicalPath() + File.separator) ? candidate : null;
        } catch (IOException e) {
            return null;   // no canonical form (a link loop, ...): not a file to serve
        }
    }

    /** The file a route leads to, in the installed copy at siteDir; null when there is none. */
    public static File find(File siteDir, NetPolicy.Route route) {
        File file = resolveInside(new File(siteDir, route.manual ? "manual" : "game"), route.path);
        return file != null && file.isFile() ? file : null;
    }

    public static String mimeTypeFor(String path) {
        String p = path.toLowerCase(Locale.ROOT);
        if (p.endsWith(".html") || p.endsWith(".htm")) return "text/html";
        if (p.endsWith(".js")) return "application/javascript";
        if (p.endsWith(".css")) return "text/css";
        if (p.endsWith(".json")) return "application/json";
        if (p.endsWith(".png")) return "image/png";
        if (p.endsWith(".jpg") || p.endsWith(".jpeg")) return "image/jpeg";
        if (p.endsWith(".gif")) return "image/gif";
        if (p.endsWith(".svg")) return "image/svg+xml";
        if (p.endsWith(".glb")) return "model/gltf-binary";
        if (p.endsWith(".gltf")) return "model/gltf+json";
        if (p.endsWith(".mp3")) return "audio/mpeg";
        if (p.endsWith(".ogg")) return "audio/ogg";
        if (p.endsWith(".wav")) return "audio/wav";
        if (p.endsWith(".mp4")) return "video/mp4";
        if (p.endsWith(".woff")) return "font/woff";
        if (p.endsWith(".woff2")) return "font/woff2";
        if (p.endsWith(".ttf")) return "font/ttf";
        return "application/octet-stream";
    }

    /** Text that is served with an explicit utf-8 charset. */
    static boolean isText(String mime) {
        return mime.startsWith("text/") || mime.equals("application/javascript") || mime.equals("application/json")
                || mime.equals("model/gltf+json") || mime.equals("image/svg+xml");
    }

    public static byte[] readAll(InputStream in) throws IOException {
        return readAll(in, Integer.MAX_VALUE);
    }

    /** Reads the whole stream; more than limit bytes is an error. */
    public static byte[] readAll(InputStream in, int limit) throws IOException {
        ByteArrayOutputStream out = new ByteArrayOutputStream();
        byte[] buf = new byte[32 * 1024];
        int n;
        while ((n = in.read(buf)) > 0) {
            if (n > limit - out.size()) throw new IOException("more than " + limit + " bytes");
            out.write(buf, 0, n);
        }
        return out.toByteArray();
    }
}

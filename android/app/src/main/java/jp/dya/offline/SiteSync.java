package jp.dya.offline;

import android.content.Context;

import org.json.JSONObject;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Iterator;
import java.util.List;

/**
 * Downloads the game and the manual from the official site into app-private
 * storage, then applies assets/setup/patches.json to them.
 *
 * Nothing from the site is shipped inside the APK. Files are written to a
 * temporary folder first and only replace the working copy when every file
 * was fetched and patched successfully, so a failed refresh keeps the old data.
 */
final class SiteSync {

    interface Listener {
        void onProgress(int done, int total);
    }

    private static final String GAME_BASE = "https://dya.jp/d11/";
    private static final String MANUAL_BASE = "https://dya.jp/manual/";
    private static final int ATTEMPTS = 3;
    private static final String USER_AGENT = "DYAOffline/1.0";

    private SiteSync() {}

    static File siteDir(Context c) {
        return new File(c.getFilesDir(), "site");
    }

    static File gameDir(Context c) {
        return new File(siteDir(c), "game");
    }

    static File manualDir(Context c) {
        return new File(siteDir(c), "manual");
    }

    /** True when a complete, patched copy exists for the current patch version. */
    static boolean isReady(Context c) {
        try {
            int want = patchVersion(c);
            File marker = new File(siteDir(c), "ready.json");
            if (!marker.isFile() || !new File(gameDir(c), "m.html").isFile()) {
                return false;
            }
            JSONObject info = new JSONObject(readFile(marker));
            return info.optInt("patchVersion", -1) == want;
        } catch (Exception e) {
            return false;
        }
    }

    static int patchVersion(Context c) throws IOException, org.json.JSONException {
        return readSpec(c).optInt("patchVersion", 0);
    }

    /** Fetches, patches and installs the site copy. Throws if anything fails. */
    static void sync(Context c, Listener listener) throws Exception {
        JSONObject spec = readSpec(c);
        List<String> gameFiles = readList(c, "setup/game-files.txt");
        List<String> manualFiles = readList(c, "setup/manual-files.txt");
        int total = gameFiles.size() + manualFiles.size();

        File tmp = new File(c.getFilesDir(), "site.tmp");
        deleteRecursively(tmp);
        File tmpGame = new File(tmp, "game");
        File tmpManual = new File(tmp, "manual");

        int done = 0;
        listener.onProgress(done, total);
        for (String rel : gameFiles) {
            download(GAME_BASE + rel, new File(tmpGame, rel));
            listener.onProgress(++done, total);
        }
        for (String rel : manualFiles) {
            download(MANUAL_BASE + rel, new File(tmpManual, rel));
            listener.onProgress(++done, total);
        }

        JSONObject files = spec.getJSONObject("files");
        Iterator<String> names = files.keys();
        while (names.hasNext()) {
            String name = names.next();
            File target = new File(tmpGame, name);
            String text = readFile(target);
            text = PatchEngine.apply(text, files.getJSONArray(name), name);
            writeFile(target, text);
        }

        JSONObject ready = new JSONObject();
        ready.put("patchVersion", spec.optInt("patchVersion", 0));
        ready.put("files", total);
        writeFile(new File(tmp, "ready.json"), ready.toString());

        deleteRecursively(siteDir(c));
        if (!tmp.renameTo(siteDir(c))) {
            throw new IOException("could not install the site files");
        }
    }

    private static void download(String url, File dest) throws IOException {
        IOException last = null;
        for (int attempt = 1; attempt <= ATTEMPTS; attempt++) {
            HttpURLConnection conn = null;
            try {
                conn = (HttpURLConnection) new URL(url).openConnection();
                conn.setConnectTimeout(15000);
                conn.setReadTimeout(30000);
                conn.setRequestProperty("User-Agent", USER_AGENT);
                int code = conn.getResponseCode();
                if (code != HttpURLConnection.HTTP_OK) {
                    throw new IOException("HTTP " + code + " for " + url);
                }
                File parent = dest.getParentFile();
                if (parent != null && !parent.isDirectory() && !parent.mkdirs()) {
                    throw new IOException("cannot create " + parent);
                }
                try (InputStream in = conn.getInputStream();
                     OutputStream out = new FileOutputStream(dest)) {
                    byte[] buf = new byte[32 * 1024];
                    int n;
                    while ((n = in.read(buf)) > 0) {
                        out.write(buf, 0, n);
                    }
                }
                return;
            } catch (IOException e) {
                last = e;
            } finally {
                if (conn != null) {
                    conn.disconnect();
                }
            }
        }
        throw last != null ? last : new IOException("download failed: " + url);
    }

    private static JSONObject readSpec(Context c) throws IOException, org.json.JSONException {
        return new JSONObject(readAsset(c, "setup/patches.json"));
    }

    private static List<String> readList(Context c, String asset) throws IOException {
        List<String> out = new ArrayList<>();
        for (String line : readAsset(c, asset).split("\n")) {
            String t = line.trim();
            if (!t.isEmpty()) {
                out.add(t);
            }
        }
        return out;
    }

    private static String readAsset(Context c, String path) throws IOException {
        try (InputStream in = c.getAssets().open(path)) {
            return readAll(in);
        }
    }

    private static String readFile(File f) throws IOException {
        try (InputStream in = new java.io.FileInputStream(f)) {
            return readAll(in);
        }
    }

    private static String readAll(InputStream in) throws IOException {
        ByteArrayOutputStream bytes = new ByteArrayOutputStream();
        byte[] buf = new byte[32 * 1024];
        int n;
        while ((n = in.read(buf)) > 0) {
            bytes.write(buf, 0, n);
        }
        return new String(bytes.toByteArray(), StandardCharsets.UTF_8);
    }

    private static void writeFile(File f, String text) throws IOException {
        File parent = f.getParentFile();
        if (parent != null && !parent.isDirectory() && !parent.mkdirs()) {
            throw new IOException("cannot create " + parent);
        }
        try (OutputStream out = new FileOutputStream(f)) {
            out.write(text.getBytes(StandardCharsets.UTF_8));
        }
    }

    private static void deleteRecursively(File f) {
        if (f.isDirectory()) {
            File[] children = f.listFiles();
            if (children != null) {
                for (File child : children) {
                    deleteRecursively(child);
                }
            }
        }
        //noinspection ResultOfMethodCallIgnored
        f.delete();
    }
}

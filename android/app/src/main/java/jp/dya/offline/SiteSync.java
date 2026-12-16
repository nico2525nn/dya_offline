// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline;

import android.content.Context;

import org.json.JSONException;
import org.json.JSONObject;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.InterruptedIOException;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Iterator;
import java.util.List;
import java.util.Locale;

/**
 * Downloads the game and the manual from the official site into app-private
 * storage, then applies assets/setup/patches.json to them.
 *
 * Nothing from the site is shipped inside the APK. A run builds a complete copy
 * in a staging folder and only then swaps it in. The swap keeps the previous copy
 * until the new one is in place, and recover() finishes or undoes a swap that was
 * cut short by a crash or a kill. Runs are serialised per process.
 */
final class SiteSync {

    interface Listener {
        void onProgress(int done, int total);
    }

    /** One lock for the whole process, so two Activities never install at the same time. */
    private static final Object LOCK = new Object();

    private static final String GAME_BASE = "https://dya.jp/d11/";
    private static final String MANUAL_BASE = "https://dya.jp/manual/";
    private static final int ATTEMPTS = 3;
    private static final String USER_AGENT = "DYAOffline/1.0";

    /** Errors that retrying will not fix (404, HTML where a script was expected, empty file). */
    private static final class FatalDownloadException extends IOException {
        FatalDownloadException(String message) {
            super(message);
        }
    }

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

    private static File previousDir(Context c) {
        return new File(c.getFilesDir(), "site.old");
    }

    private static File stagingDir(Context c) {
        return new File(c.getFilesDir(), "site.tmp");
    }

    /** The installed copy matches the current patch version. Read-only. */
    static boolean isReady(Context c) {
        try {
            File site = siteDir(c);
            return hasCompleteCopy(site) && markerVersion(site) == patchVersion(c);
        } catch (Exception e) {
            return false;
        }
    }

    /** Some complete copy exists, whatever its patch version. Read-only. */
    static boolean hasData(Context c) {
        return hasCompleteCopy(siteDir(c)) || hasCompleteCopy(previousDir(c));
    }

    static int patchVersion(Context c) throws IOException, JSONException {
        return readSpec(c).optInt("patchVersion", 0);
    }

    /**
     * Makes sure a complete, patched copy is installed. Returns at once when the
     * installed copy already matches the patch version, unless force is set.
     * Honours thread interruption: a cancelled run leaves the installed copy alone.
     */
    static void prepare(Context c, boolean force, Listener listener) throws Exception {
        synchronized (LOCK) {
            recover(c);
            if (!force && isReady(c)) {
                return;
            }
            install(c, listener);
        }
    }

    /** Finishes or undoes a swap that a crash or a kill cut short. Call under LOCK. */
    private static void recover(Context c) throws IOException {
        File previous = previousDir(c);
        if (!previous.exists()) {
            return;
        }
        if (hasCompleteCopy(siteDir(c))) {
            // The new copy is in place; the old one is only garbage now.
            deleteRecursively(previous);
        } else {
            // The swap stopped before the new copy arrived: put the old one back.
            deleteRecursively(siteDir(c));
            if (!previous.renameTo(siteDir(c))) {
                throw new IOException("could not restore the previous site files");
            }
        }
    }

    private static void install(Context c, Listener listener) throws Exception {
        JSONObject spec = readSpec(c);
        List<String> gameFiles = readList(c, "setup/game-files.txt");
        List<String> manualFiles = readList(c, "setup/manual-files.txt");
        int total = gameFiles.size() + manualFiles.size();

        File staging = stagingDir(c);
        deleteRecursively(staging);
        File stagedGame = new File(staging, "game");
        File stagedManual = new File(staging, "manual");

        int done = 0;
        listener.onProgress(done, total);
        for (String rel : gameFiles) {
            checkInterrupted();
            download(GAME_BASE + rel, new File(stagedGame, rel), rel);
            listener.onProgress(++done, total);
        }
        for (String rel : manualFiles) {
            checkInterrupted();
            download(MANUAL_BASE + rel, new File(stagedManual, rel), rel);
            listener.onProgress(++done, total);
        }

        JSONObject files = spec.getJSONObject("files");
        Iterator<String> names = files.keys();
        while (names.hasNext()) {
            checkInterrupted();
            String name = names.next();
            File target = new File(stagedGame, name);
            String text = readFile(target);
            text = PatchEngine.apply(text, files.getJSONArray(name), name);
            writeFile(target, text);
        }

        JSONObject ready = new JSONObject();
        ready.put("patchVersion", spec.optInt("patchVersion", 0));
        ready.put("files", total);
        writeFile(new File(staging, "ready.json"), ready.toString());

        // Swap: current -> previous, staging -> current, then drop previous.
        File site = siteDir(c);
        File previous = previousDir(c);
        deleteRecursively(previous);
        if (site.exists() && !site.renameTo(previous)) {
            throw new IOException("could not move the current site files aside");
        }
        if (!staging.renameTo(site)) {
            if (previous.exists()) {
                previous.renameTo(site);
            }
            throw new IOException("could not install the site files");
        }
        deleteRecursively(previous);
    }

    private static void download(String url, File dest, String rel) throws IOException {
        IOException last = null;
        for (int attempt = 1; attempt <= ATTEMPTS; attempt++) {
            checkInterrupted();
            HttpURLConnection conn = null;
            try {
                conn = (HttpURLConnection) new URL(url).openConnection();
                conn.setConnectTimeout(15000);
                conn.setReadTimeout(30000);
                conn.setRequestProperty("User-Agent", USER_AGENT);
                int code = conn.getResponseCode();
                if (code >= 400 && code < 500) {
                    throw new FatalDownloadException("HTTP " + code + " for " + rel);
                }
                if (code != HttpURLConnection.HTTP_OK) {
                    throw new IOException("HTTP " + code + " for " + rel);
                }
                boolean wantsHtml = rel.endsWith(".html") || rel.endsWith(".htm");
                String type = conn.getContentType();
                if (!wantsHtml && type != null && type.toLowerCase(Locale.ROOT).startsWith("text/html")) {
                    throw new FatalDownloadException("got an HTML page instead of " + rel);
                }
                File parent = dest.getParentFile();
                if (parent != null && !parent.isDirectory() && !parent.mkdirs()) {
                    throw new IOException("cannot create " + parent);
                }
                long bytes = 0;
                try (InputStream in = conn.getInputStream();
                     OutputStream out = new FileOutputStream(dest)) {
                    byte[] buf = new byte[32 * 1024];
                    int n;
                    while ((n = in.read(buf)) > 0) {
                        checkInterrupted();
                        out.write(buf, 0, n);
                        bytes += n;
                    }
                }
                if (bytes == 0) {
                    throw new FatalDownloadException("empty file " + rel);
                }
                return;
            } catch (FatalDownloadException | InterruptedIOException e) {
                throw e;
            } catch (IOException e) {
                last = e;
            } finally {
                if (conn != null) {
                    conn.disconnect();
                }
            }
        }
        throw last != null ? last : new IOException("download failed: " + rel);
    }

    private static void checkInterrupted() throws InterruptedIOException {
        if (Thread.currentThread().isInterrupted()) {
            throw new InterruptedIOException("cancelled");
        }
    }

    private static boolean hasCompleteCopy(File site) {
        return new File(site, "ready.json").isFile() && new File(site, "game/m.html").isFile();
    }

    private static int markerVersion(File site) {
        try {
            return new JSONObject(readFile(new File(site, "ready.json"))).optInt("patchVersion", -1);
        } catch (Exception e) {
            return -1;
        }
    }

    private static JSONObject readSpec(Context c) throws IOException, JSONException {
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
        try (InputStream in = new FileInputStream(f)) {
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

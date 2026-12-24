// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline;

import android.content.Context;
import android.util.JsonReader;
import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;
import android.util.Log;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import java.io.File;
import java.io.FileDescriptor;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.InterruptedIOException;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.ArrayList;
import java.util.Collections;
import java.util.Iterator;
import java.util.LinkedHashMap;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;

/**
 * Downloads the game and the manual from the official site into app-private
 * storage, then applies assets/setup/patches.json to them. What a patched file was
 * before is kept too, so that a new version of the app with other patches applies
 * them to the same copy, without a download.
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

    private static final String TAG = "DYAOffline";

    /** One lock for the whole process, so two Activities never install at the same time. */
    private static final Object LOCK = new Object();

    static final String GAME_BASE = "https://dya.jp/d11/";
    private static final String MANUAL_BASE = "https://dya.jp/manual/";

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

    /** The installed copy is there but could not be read this time (nothing says it is damaged). */
    static final class UnreadableException extends IOException {
        UnreadableException(IOException cause) {
            super(cause.getMessage(), cause);
        }
    }

    /**
     * The installed copy matches the current patch version. Read-only. A copy that cannot be read
     * is an error, not "not ready": fetching everything again is the user's decision then.
     */
    private static boolean isReady(Context c) throws IOException, JSONException {
        File site = siteDir(c);
        if (!hasCompleteCopy(site)) return false;
        int wanted = patchVersion(c);
        JSONObject ready;
        try {
            ready = readMarker(site);
        } catch (IOException e) {
            throw new UnreadableException(e);
        }
        return ready != null && ready.optInt("patchVersion", -1) == wanted;
    }

    /** The patches' version, without parsing the patches (this is part of every start). */
    private static int patchVersion(Context c) throws IOException {
        try (JsonReader r = new JsonReader(new InputStreamReader(c.getAssets().open("setup/patches.json"), StandardCharsets.UTF_8))) {
            r.beginObject();
            while (r.hasNext()) {
                if ("patchVersion".equals(r.nextName())) return r.nextInt();
                r.skipValue();
            }
        }
        return 0;
    }

    /** Nothing to fetch, patch or repair (a swap cut short): the game can start. Read-only. */
    static boolean isInstalled(Context c) throws IOException, JSONException {
        return !previousDir(c).exists() && isReady(c);
    }

    /** Some complete copy exists, whatever its patch version. Read-only. */
    static boolean hasData(Context c) {
        return hasCompleteCopy(siteDir(c)) || hasCompleteCopy(previousDir(c));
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
            try {
                if (force || !patchAgain(c)) install(c, listener);
            } catch (Exception e) {
                deleteRecursively(stagingDir(c));   // a failed run leaves nothing behind (the copy in use stays)
                throw e;
            }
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

    /**
     * Only the patches are new: they are applied to what is here. False: that cannot be done, fetch it all.
     * Optional ones that are for a newer game are left out as ever; UpdateCheck tells the player about that game.
     */
    private static boolean patchAgain(Context c) throws Exception {
        JSONObject ready = readyInfo(c);
        if (ready == null || ready.optJSONArray("originals") == null) return false;   // (a copy of 1.1.3 or older)
        try {
            patchInPlace(c, ready);
            return true;
        } catch (InterruptedIOException e) {
            throw e;
        } catch (IOException | PatchEngine.PatchException e) {   // a file is missing, or the patches are for a newer game
            Log.w(TAG, "the installed copy cannot be patched again", e);
            return false;
        }
    }

    /**
     * Writes only the files that have patches, or had some. Nothing is touched before all of them are there; from the
     * first one put in place until ready.json is, the copy counts as one of the old patches, and is patched once more.
     * For that, a file in original/ is always whole, and always what the site had: it comes before the patched one and
     * goes after ready.json no longer needs it.
     */
    private static void patchInPlace(Context c, JSONObject ready) throws Exception {
        JSONObject spec = readSpec(c), files = spec.getJSONObject("files");
        File game = gameDir(c), manual = manualDir(c), originals = new File(siteDir(c), "original");
        List<String> gameFiles = readList(c, "setup/game-files.txt"), manualFiles = readList(c, "setup/manual-files.txt");
        for (String rel : gameFiles) checkThere(new File(game, rel));
        for (String rel : manualFiles) checkThere(new File(manual, rel));
        checkFetched(files, gameFiles);

        Set<String> names = new LinkedHashSet<>();
        for (Iterator<String> i = files.keys(); i.hasNext(); ) names.add(i.next());
        JSONArray before = ready.getJSONArray("originals");
        for (int i = 0; i < before.length(); i++) {
            checkThere(new File(originals, before.getString(i)));
            names.add(before.getString(i));
        }
        List<String> skipped = new ArrayList<>();
        Map<File, byte[]> wanted = new LinkedHashMap<>();   // an original before the file that is patched
        for (String name : names) {
            File original = new File(originals, name), used = new File(game, name);
            boolean kept = original.exists();
            byte[] data = readBytes(kept ? original : used);
            JSONArray patches = files.optJSONArray(name);
            if (patches != null) {
                if (!kept) wanted.put(original, data);
                String text = PatchEngine.apply(new String(data, StandardCharsets.UTF_8), patches, name, skipped);
                data = text.getBytes(StandardCharsets.UTF_8);
            }
            wanted.put(used, data);
        }
        ready.put("patchVersion", spec.optInt("patchVersion", 0));
        ready.put("files", gameFiles.size() + manualFiles.size());
        ready.put("originals", files.names());
        ready.put("skipped", new JSONArray(skipped));
        wanted.put(new File(siteDir(c), "ready.json"), ready.toString().getBytes(StandardCharsets.UTF_8));

        try {
            for (Map.Entry<File, byte[]> f : wanted.entrySet()) {
                checkInterrupted();
                writeFile(beside(f.getKey()), f.getValue());
            }
            for (File f : wanted.keySet()) {
                if (!beside(f).renameTo(f)) throw new IOException("cannot put in place: " + f);
                syncFolder(f.getParentFile());
            }
        } finally {
            for (File f : wanted.keySet()) {   // a failed run leaves nothing behind
                //noinspection ResultOfMethodCallIgnored
                beside(f).delete();
            }
        }
        for (String name : names) {
            //noinspection ResultOfMethodCallIgnored
            if (!files.has(name)) new File(originals, name).delete();
        }
    }

    private static File beside(File f) {
        return new File(f.getPath() + ".new");
    }

    private static void checkThere(File f) throws IOException {
        if (f.length() == 0) throw new IOException("missing or empty: " + f);   // Downloads lets no empty one through
    }

    private static void checkFetched(JSONObject patched, List<String> gameFiles) throws IOException {
        for (Iterator<String> names = patched.keys(); names.hasNext(); ) {
            String name = names.next();
            if (!gameFiles.contains(name)) throw new IOException("a patch for " + name + ", which is not fetched");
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
        File stagedOriginals = new File(staging, "original");

        // the game's few large files first, the manual's many small ones fill the connections at the end
        List<Downloads.Item> items = new ArrayList<>();
        for (String rel : gameFiles) items.add(new Downloads.Item(GAME_BASE + rel, rel, new File(stagedGame, rel)));
        for (String rel : manualFiles) items.add(new Downloads.Item(MANUAL_BASE + rel, rel, new File(stagedManual, rel)));
        JSONObject files = spec.getJSONObject("files");
        List<String> skipped = Collections.synchronizedList(new ArrayList<>());
        JSONObject origin = new JSONObject();   // what the site served, for UpdateCheck
        int[] done = {0};
        listener.onProgress(0, total);
        Downloads.Listener fetched = (item, etag, lastModified) -> {
            if (item.dest.equals(new File(stagedGame, UpdateCheck.PAGE))) {
                String sha = sha256(item.dest);
                synchronized (origin) {
                    origin.put("pageSha256", sha);
                }
            } else if (item.dest.equals(new File(stagedGame, UpdateCheck.SCRIPT))) {
                synchronized (origin) {
                    origin.put("scriptEtag", etag);
                    origin.put("scriptLastModified", lastModified);
                }
            }
            JSONArray patches = item.url.startsWith(GAME_BASE) ? files.optJSONArray(item.name) : null;
            if (patches != null) {
                byte[] data = readBytes(item.dest);
                writeFile(new File(stagedOriginals, item.name), data);
                writeFile(item.dest, PatchEngine.apply(new String(data, StandardCharsets.UTF_8), patches, item.name, skipped));
            }
            synchronized (done) {
                listener.onProgress(++done[0], total);
            }
        };
        checkFetched(files, gameFiles);
        Downloads.run(items, Downloads.CONNECTIONS, fetched);
        checkInterrupted();

        JSONObject ready = new JSONObject();
        ready.put("patchVersion", spec.optInt("patchVersion", 0));
        ready.put("files", total);
        ready.put("origin", origin);
        ready.put("originals", files.names());   // those in original/: what they were before the patches
        ready.put("skipped", new JSONArray(skipped));
        writeFile(new File(staging, "ready.json"), ready.toString());

        syncFolders(staging);   // a power cut after the swap finds all of it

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
        syncFolder(c.getFilesDir());
        deleteRecursively(previous);
    }

    private static void checkInterrupted() throws InterruptedIOException {
        if (Thread.currentThread().isInterrupted()) {
            throw new InterruptedIOException("cancelled");
        }
    }

    /** The installed copy's ready.json, or null if there is none (or it is damaged). */
    static JSONObject readyInfo(Context c) throws IOException {
        File site = siteDir(c);
        return hasCompleteCopy(site) ? readMarker(site) : null;
    }

    /** ready.json, or null when its contents are damaged (the copy is then installed again). */
    private static JSONObject readMarker(File site) throws IOException {
        try {
            return new JSONObject(readFile(new File(site, "ready.json")));
        } catch (JSONException e) {
            Log.w(TAG, "ready.json is damaged", e);
            return null;
        }
    }

    static String sha256(byte[] data) {
        try {
            byte[] d = MessageDigest.getInstance("SHA-256").digest(data);
            StringBuilder sb = new StringBuilder();
            for (byte b : d) sb.append(String.format(Locale.ROOT, "%02x", b));
            return sb.toString();
        } catch (NoSuchAlgorithmException e) {
            throw new IllegalStateException(e);
        }
    }

    private static String sha256(File f) throws IOException {
        return sha256(readBytes(f));
    }

    private static boolean hasCompleteCopy(File site) {
        return new File(site, "ready.json").isFile() && new File(site, "game/m.html").isFile();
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

    static String readFile(File f) throws IOException {
        return new String(readBytes(f), StandardCharsets.UTF_8);
    }

    private static byte[] readBytes(File f) throws IOException {
        try (InputStream in = new FileInputStream(f)) {
            return StoredFiles.readAll(in);
        }
    }

    private static String readAll(InputStream in) throws IOException {
        return new String(StoredFiles.readAll(in), StandardCharsets.UTF_8);
    }

    private static void writeFile(File f, String text) throws IOException {
        writeFile(f, text.getBytes(StandardCharsets.UTF_8));
    }


    /** On the disk when it returns: what comes after cannot get there before it. */
    private static void writeFile(File f, byte[] data) throws IOException {
        File parent = f.getParentFile();
        if (parent != null && !parent.mkdirs() && !parent.isDirectory()) {   // in this order: another thread may make it
            throw new IOException("cannot create " + parent);
        }
        try (FileOutputStream out = new FileOutputStream(f)) {
            out.write(data);
            out.getFD().sync();
        }
    }

    /** The names in a folder are on the disk: what follows cannot get there before them. */
    private static void syncFolder(File dir) {
        try {
            FileDescriptor fd = Os.open(dir.getPath(), OsConstants.O_RDONLY, 0);
            try {
                Os.fsync(fd);
            } finally {
                Os.close(fd);
            }
        } catch (ErrnoException e) {
            Log.w(TAG, "a folder cannot be synced", e);
        }
    }

    private static void syncFolders(File dir) {
        File[] children = dir.listFiles();
        if (children != null) for (File child : children) if (child.isDirectory()) syncFolders(child);
        syncFolder(dir);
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

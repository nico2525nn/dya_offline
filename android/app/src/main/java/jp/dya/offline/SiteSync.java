// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline;

import android.content.Context;

import org.json.JSONObject;

import java.io.File;
import java.io.InterruptedIOException;
import java.util.ArrayList;
import java.util.Collections;
import java.util.List;
import java.util.Set;

/**
 * Gets the game and the manual from the official site and applies assets/setup/patches.json (SiteSpec) to them; nothing
 * from the site is shipped inside the APK. What a patched file was before is kept too, so that a new version of the app
 * with other patches applies them to the same copy, without a download (SiteRepatch). Runs are serialised per process.
 */
final class SiteSync {

    interface Listener {
        void onProgress(int done, int total);
    }

    /** One lock for the whole process, so two Activities never install at the same time. */
    private static final Object LOCK = new Object();

    static final String GAME_BASE = "https://dya.jp/d11/";
    private static final String MANUAL_BASE = "https://dya.jp/manual/";

    private SiteSync() {}

    /**
     * Makes sure a complete, patched copy is installed. Returns at once when the
     * installed copy already matches the patch version, unless force is set.
     * Honours thread interruption: a cancelled run leaves the installed copy alone.
     */
    static void prepare(Context c, boolean force, Listener listener) throws Exception {
        synchronized (LOCK) {
            SiteCopy.recover(c);
            if (!force && SiteCopy.isReady(c)) {
                return;
            }
            try {
                if (force || !SiteRepatch.run(c)) install(c, listener);
            } catch (Exception e) {
                DiskFiles.deleteAll(SiteCopy.stagingDir(c));   // a failed run leaves nothing behind (the copy in use stays)
                throw e;
            }
        }
    }

    private static void install(Context c, Listener listener) throws Exception {
        SiteSpec spec = new SiteSpec(c);
        int total = spec.fileCount();

        File staging = SiteCopy.stagingDir(c);
        DiskFiles.deleteAll(staging);
        File stagedGame = new File(staging, "game");
        File stagedManual = new File(staging, "manual");
        File stagedOriginals = new File(staging, "original");

        // the game's few large files first, the manual's many small ones fill the connections at the end
        List<Downloads.Item> items = new ArrayList<>();
        for (String rel : spec.gameFiles) items.add(new Downloads.Item(GAME_BASE + rel, rel, new File(stagedGame, rel)));
        for (String rel : spec.manualFiles) items.add(new Downloads.Item(MANUAL_BASE + rel, rel, new File(stagedManual, rel)));
        List<String> skipped = Collections.synchronizedList(new ArrayList<>());
        JSONObject origin = new JSONObject();   // what the site served, for UpdateCheck
        Set<String> patched = spec.patched();
        int[] done = {0};
        listener.onProgress(0, total);
        Downloads.Listener fetched = (item, etag, lastModified) -> {
            if (item.dest.equals(new File(stagedGame, UpdateCheck.PAGE))) {
                String sha = DiskFiles.sha256(item.dest);
                synchronized (origin) {
                    origin.put("pageSha256", sha);
                }
            } else if (item.dest.equals(new File(stagedGame, UpdateCheck.SCRIPT))) {
                synchronized (origin) {
                    origin.put("scriptEtag", etag);
                    origin.put("scriptLastModified", lastModified);
                }
            }
            if (item.url.startsWith(GAME_BASE) && patched.contains(item.name)) {
                byte[] data = DiskFiles.read(item.dest);
                DiskFiles.write(new File(stagedOriginals, item.name), data);
                DiskFiles.write(item.dest, spec.patch(item.name, data, skipped));
            }
            synchronized (done) {
                listener.onProgress(++done[0], total);
            }
        };
        Downloads.run(items, Downloads.CONNECTIONS, fetched);
        checkInterrupted();

        JSONObject ready = new JSONObject();
        ready.put("origin", origin);
        DiskFiles.write(new File(staging, "ready.json"), SiteCopy.describe(ready, spec, skipped).toString());
        SiteCopy.swapIn(c);
    }

    static void checkInterrupted() throws InterruptedIOException {
        if (Thread.currentThread().isInterrupted()) {
            throw new InterruptedIOException("cancelled");
        }
    }
}

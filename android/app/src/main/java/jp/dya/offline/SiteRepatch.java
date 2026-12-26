// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline;

import android.content.Context;
import android.util.Log;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.File;
import java.io.IOException;
import java.io.InterruptedIOException;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.Set;

/** Puts new patches on the installed copy, without a download: what patched files were before is kept in original/. */
final class SiteRepatch {

    private static final String TAG = "DYAOffline";

    private SiteRepatch() {}

    /**
     * Only the patches are new: they are applied to what is here. False: that cannot be done, fetch it all.
     * Optional ones that are for a newer game are left out as ever; UpdateCheck tells the player about that game.
     */
    static boolean run(Context c) throws Exception {
        JSONObject ready = SiteCopy.readyInfo(c);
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
        SiteSpec spec = new SiteSpec(c);
        File site = SiteCopy.siteDir(c), game = SiteCopy.gameDir(c), manual = SiteCopy.manualDir(c), originals = new File(site, "original");
        for (String rel : spec.gameFiles) checkThere(new File(game, rel));
        for (String rel : spec.manualFiles) checkThere(new File(manual, rel));

        Set<String> names = spec.patched();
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
            byte[] data = DiskFiles.read(kept ? original : used), patched = spec.patch(name, data, skipped);
            if (patched != null && !kept) wanted.put(original, data);
            wanted.put(used, patched != null ? patched : data);
        }
        SiteCopy.describe(ready, spec, skipped);
        wanted.put(new File(site, "ready.json"), ready.toString().getBytes(StandardCharsets.UTF_8));

        try {
            for (Map.Entry<File, byte[]> f : wanted.entrySet()) {
                SiteSync.checkInterrupted();
                DiskFiles.write(beside(f.getKey()), f.getValue());
            }
            for (File f : wanted.keySet()) {
                if (!beside(f).renameTo(f)) throw new IOException("cannot put in place: " + f);
                DiskFiles.syncFolder(f.getParentFile());
            }
        } finally {
            for (File f : wanted.keySet()) {   // a failed run leaves nothing behind
                //noinspection ResultOfMethodCallIgnored
                beside(f).delete();
            }
        }
        for (String name : names) {
            //noinspection ResultOfMethodCallIgnored
            if (!spec.patched().contains(name)) new File(originals, name).delete();
        }
    }

    private static File beside(File f) {
        return new File(f.getPath() + ".new");
    }

    private static void checkThere(File f) throws IOException {
        if (f.length() == 0) throw new IOException("missing or empty: " + f);   // Downloads lets no empty one through
    }
}

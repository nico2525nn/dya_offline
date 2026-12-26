// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline;

import android.content.Context;
import android.util.Log;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import java.io.File;
import java.io.IOException;
import java.util.List;

/**
 * The installed copy of the site: site/ with game/, manual/, original/ (what patched files were before) and ready.json,
 * which is written last and says what the copy is. Another copy is built in a staging folder and swapped in: the
 * previous one stays until the new one is in place, and recover() finishes or undoes a swap that was cut short.
 */
final class SiteCopy {

    private static final String TAG = "DYAOffline";

    private SiteCopy() {}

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

    static File stagingDir(Context c) {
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
    static boolean isReady(Context c) throws IOException, JSONException {
        File site = siteDir(c);
        if (!hasCompleteCopy(site)) return false;
        int wanted = SiteSpec.patchVersion(c);
        JSONObject ready;
        try {
            ready = readMarker(site);
        } catch (IOException e) {
            throw new UnreadableException(e);
        }
        return ready != null && ready.optInt("patchVersion", -1) == wanted;
    }

    /** Nothing to fetch, patch or repair (a swap cut short): the game can start. Read-only. */
    static boolean isInstalled(Context c) throws IOException, JSONException {
        return !previousDir(c).exists() && isReady(c);
    }

    /** Some complete copy exists, whatever its patch version. Read-only. */
    static boolean hasData(Context c) {
        return hasCompleteCopy(siteDir(c)) || hasCompleteCopy(previousDir(c));
    }

    /** Finishes or undoes a swap that a crash or a kill cut short. One at a time (SiteSync's lock). */
    static void recover(Context c) throws IOException {
        File previous = previousDir(c);
        if (!previous.exists()) {
            return;
        }
        if (hasCompleteCopy(siteDir(c))) {
            // The new copy is in place; the old one is only garbage now.
            DiskFiles.deleteAll(previous);
        } else {
            // The swap stopped before the new copy arrived: put the old one back.
            DiskFiles.deleteAll(siteDir(c));
            if (!previous.renameTo(siteDir(c))) {
                throw new IOException("could not restore the previous site files");
            }
        }
    }

    /** The copy in the staging folder becomes the installed one. */
    static void swapIn(Context c) throws IOException {
        File site = siteDir(c), previous = previousDir(c), staging = stagingDir(c);
        DiskFiles.syncAll(staging);   // a power cut after the swap finds all of it
        DiskFiles.deleteAll(previous);
        if (site.exists() && !site.renameTo(previous)) {
            throw new IOException("could not move the current site files aside");
        }
        if (!staging.renameTo(site)) {
            if (previous.exists()) {
                previous.renameTo(site);
            }
            throw new IOException("could not install the site files");
        }
        DiskFiles.syncFolder(c.getFilesDir());
        DiskFiles.deleteAll(previous);
    }

    /** Writes into ready what ready.json says of a copy made this way, besides `origin` (UpdateCheck). */
    static JSONObject describe(JSONObject ready, SiteSpec spec, List<String> skipped) throws JSONException {
        ready.put("patchVersion", spec.patchVersion);
        ready.put("files", spec.fileCount());
        ready.put("originals", new JSONArray(spec.patched()));   // those in original/
        ready.put("skipped", new JSONArray(skipped));
        return ready;
    }

    /** The installed copy's ready.json, or null if there is none (or it is damaged). */
    static JSONObject readyInfo(Context c) throws IOException {
        File site = siteDir(c);
        return hasCompleteCopy(site) ? readMarker(site) : null;
    }

    /** ready.json, or null when its contents are damaged (the copy is then installed again). */
    private static JSONObject readMarker(File site) throws IOException {
        try {
            return new JSONObject(DiskFiles.readText(new File(site, "ready.json")));
        } catch (JSONException e) {
            Log.w(TAG, "ready.json is damaged", e);
            return null;
        }
    }

    private static boolean hasCompleteCopy(File site) {
        return new File(site, "ready.json").isFile() && new File(site, "game/m.html").isFile();
    }
}

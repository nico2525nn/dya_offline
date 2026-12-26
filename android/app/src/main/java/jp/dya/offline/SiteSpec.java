// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline;

import android.content.Context;
import android.util.JsonReader;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Iterator;
import java.util.LinkedHashSet;
import java.util.List;
import java.util.Set;

/** What a copy is made of, by assets/setup: the files to fetch, and the patches for some of the game's. */
final class SiteSpec {

    final int patchVersion;
    final List<String> gameFiles, manualFiles;
    private final JSONObject patches;

    SiteSpec(Context c) throws IOException, JSONException {
        JSONObject spec = new JSONObject(readAsset(c, "setup/patches.json"));
        patchVersion = spec.optInt("patchVersion", 0);
        patches = spec.getJSONObject("files");
        gameFiles = readList(c, "setup/game-files.txt");
        manualFiles = readList(c, "setup/manual-files.txt");
        for (String name : patched()) {
            if (!gameFiles.contains(name)) throw new IOException("a patch for " + name + ", which is not fetched");
        }
    }

    int fileCount() {
        return gameFiles.size() + manualFiles.size();
    }

    /** The game files that have patches. */
    Set<String> patched() {
        Set<String> names = new LinkedHashSet<>();
        for (Iterator<String> i = patches.keys(); i.hasNext(); ) names.add(i.next());
        return names;
    }

    /**
     * The game file `name`, patched. Null: there are no patches for it. The labels of optional patches that do not fit
     * are added to skipped.
     */
    byte[] patch(String name, byte[] original, List<String> skipped) throws PatchEngine.PatchException, JSONException {
        JSONArray ops = patches.optJSONArray(name);
        if (ops == null) return null;
        return PatchEngine.apply(new String(original, StandardCharsets.UTF_8), ops, name, skipped).getBytes(StandardCharsets.UTF_8);
    }

    /** The patches' version, without parsing the patches (this is part of every start). */
    static int patchVersion(Context c) throws IOException {
        try (JsonReader r = new JsonReader(new InputStreamReader(c.getAssets().open("setup/patches.json"), StandardCharsets.UTF_8))) {
            r.beginObject();
            while (r.hasNext()) {
                if ("patchVersion".equals(r.nextName())) return r.nextInt();
                r.skipValue();
            }
        }
        return 0;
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
            return new String(StoredFiles.readAll(in), StandardCharsets.UTF_8);
        }
    }
}

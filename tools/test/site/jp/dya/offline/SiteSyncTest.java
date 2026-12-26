// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline;

import android.content.Context;
import android.content.res.AssetManager;
import android.system.Os;

import org.json.JSONObject;

import java.io.File;
import java.io.IOException;
import java.io.InterruptedIOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.Comparator;
import java.util.Map;
import java.util.TreeMap;
import java.util.stream.Stream;

/** The stored copy: fetched, patched again when only the patches are new, and never lost. */
public final class SiteSyncTest {

    private static final String GAME = "https://dya.jp/d11/", MANUAL = "https://dya.jp/manual/";
    private static final Context c = new Context();
    private static File site;

    private static void ok(boolean cond, String what) {
        if (!cond) throw new AssertionError(what);
    }

    private static String text(String name) throws IOException { return DiskFiles.readText(new File(site, name)); }

    private static void write(String name, String text) throws IOException {
        Files.write(new File(site, name).toPath(), text.getBytes(StandardCharsets.UTF_8));
    }

    private static Map<String, String> copy() throws IOException {
        Map<String, String> m = new TreeMap<>();
        try (Stream<Path> s = Files.walk(site.toPath())) {
            for (Path p : (Iterable<Path>) s::iterator) if (Files.isRegularFile(p)) m.put(p.toString(), text(site.toPath().relativize(p).toString()));
        }
        return m;
    }

    /** Another version of the app: each patch puts its version in place of the word DAY. */
    private static void app(int version, String... patched) {
        StringBuilder s = new StringBuilder("{\"patchVersion\": " + version + ", \"files\": {");
        for (String f : patched) s.append(f.equals(patched[0]) ? "" : ", ").append("\"" + f
                + "\": [{\"label\": \"l\", \"type\": \"literal\", \"from\": \"DAY\", \"to\": \"night " + version + "\"}]");
        c.assets.files.put("setup/patches.json", s + "}}");
    }

    /** How many times it went to the site. */
    private static int start(boolean force) throws Exception {
        int before = Downloads.runs;
        SiteSync.prepare(c, force, (done, total) -> { });
        ok(SiteCopy.isInstalled(c) && !new File(c.files, "site.tmp").exists() && !new File(c.files, "site.old").exists(), "installed, and nothing left over");
        return Downloads.runs - before;
    }

    public static void main(String[] args) throws Exception {
        c.files = Files.createTempDirectory("site").toFile();
        c.assets = new AssetManager();
        c.assets.files.put("setup/game-files.txt", "m.html\ndya.js\nsocket.js\n");
        c.assets.files.put("setup/manual-files.txt", "index.html\n");
        for (String n : new String[] {"m.html", "dya.js", "socket.js"}) Downloads.site.put(GAME + n, n + " DAY");
        Downloads.site.put(MANUAL + "index.html", "manual DAY");
        site = SiteCopy.siteDir(c);
        try {
            app(1, "m.html", "dya.js");
            ok(start(false) == 1 && start(false) == 0, "fetched once");
            ok(text("game/dya.js").equals("dya.js night 1") && text("game/socket.js").equals("socket.js DAY") && text("manual/index.html").equals("manual DAY"), "patched");
            String origin = SiteCopy.readyInfo(c).optJSONObject("origin").toString();
            ok(origin.contains("etag of dya.js DAY"), "what the site served: " + origin);

            Downloads.online = false;
            app(2, "m.html", "dya.js");
            ok(start(false) == 0 && text("game/dya.js").equals("dya.js night 2"), "patched again without the site");
            ok(SiteCopy.readyInfo(c).optJSONObject("origin").toString().equals(origin), "it is still the copy of then");
            app(3, "m.html", "socket.js");
            ok(start(false) == 0 && text("game/dya.js").equals("dya.js DAY") && text("game/socket.js").equals("socket.js night 3"), "other files are patched");
            app(4, "m.html", "dya.js");
            ok(start(false) == 0 && text("game/dya.js").equals("dya.js night 4") && text("game/socket.js").equals("socket.js DAY"), "and back");
            Map<String, String> four = copy();
            Downloads.online = true;
            ok(start(true) == 1 && copy().equals(four), "a fresh copy is the same");

            app(5, "m.html", "dya.js");
            int runs = Downloads.runs;
            Thread.currentThread().interrupt();
            try {
                SiteSync.prepare(c, false, (done, total) -> { });
                ok(false, "cancelled");
            } catch (InterruptedIOException e) {
                ok(Thread.interrupted() && Downloads.runs == runs && copy().equals(four), "cancelled: the copy is as it was");
            }
            // killed after each step of putting the files in place, with other files patched than before
            for (int stop = 1; ; stop++) {
                app(4, "m.html", "dya.js");
                start(true);
                app(5, "m.html", "socket.js");
                int[] left = {stop};
                Os.onSync = () -> { if (--left[0] == 0) throw new Error("killed"); };
                boolean killed = false;
                try {
                    SiteSync.prepare(c, false, (done, total) -> { });
                } catch (Error e) {
                    if (!"killed".equals(e.getMessage())) throw e;
                    killed = true;
                }
                Os.onSync = () -> { };
                if (stop == 1) ok(killed && !SiteCopy.isInstalled(c), "killed before it was done");
                ok(start(false) == 0, "killed at " + stop + ": finished without the site");
                Map<String, String> five = copy();
                if (killed) five.remove(new File(site, "original/dya.js").toString());   // may be left: it is what the site had
                ok(start(true) == 1 && copy().equals(five), "killed at " + stop + ": the same as a fresh copy: " + five);
                if (!killed) {
                    ok(stop > 5, "five files, one after the other: " + stop);
                    break;
                }
            }
            app(5, "m.html", "dya.js");
            start(true);
            ok(site.renameTo(new File(c.files, "site.old")) && !SiteCopy.isInstalled(c), "killed in the middle of the swap");
            ok(start(false) == 0 && text("game/m.html").equals("m.html night 5"), "it is finished");

            // whatever is missing or damaged is fetched
            int v = 6;
            for (String gone : new String[] {"original/dya.js", "original/m.html", "game/socket.js", "manual/index.html"}) {
                app(v, "m.html", "dya.js");
                ok(new File(site, gone).delete() && start(false) == 1 && text("game/m.html").equals("m.html night " + v), "without " + gone);
                app(++v, "m.html", "dya.js");
                write(gone, "");
                ok(start(false) == 1 && !text(gone).isEmpty() && text("game/m.html").equals("m.html night " + v), "with an empty " + gone);
                v++;
            }
            JSONObject old = SiteCopy.readyInfo(c);
            old.remove("originals");
            write("ready.json", old.toString());
            app(20, "m.html", "dya.js");
            ok(start(false) == 1, "a copy of 1.1.3 has no originals");

            // patches for a newer game: fetched if there is a way, else the copy stays
            Map<String, String> last = copy();
            for (String n : new String[] {"m.html", "dya.js"}) Downloads.site.put(GAME + n, n + " new DUSK");
            c.assets.files.put("setup/patches.json", c.assets.files.get("setup/patches.json").replace("DAY", "DUSK").replace("20", "21"));
            Downloads.online = false;
            try {
                start(false);
                ok(false, "offline");
            } catch (IOException e) {
                ok(e.getMessage().equals("offline") && copy().equals(last) && SiteCopy.hasData(c), "offline: the copy stays");
            }
            Downloads.online = true;
            ok(start(false) == 1 && text("game/dya.js").equals("dya.js new night 21"), "the newer game");
        } finally {
            try (Stream<Path> s = Files.walk(c.files.toPath())) {
                s.sorted(Comparator.reverseOrder()).map(Path::toFile).forEach(File::delete);
            }
        }
        System.out.println("SiteSyncTest ok");
    }
}

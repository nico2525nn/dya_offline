// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline;

import java.io.File;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

/** Stands in for the real one, which has a test of its own: the site is a map. */
final class Downloads {
    static final Map<String, String> site = new HashMap<>();
    static final int CONNECTIONS = 1;
    static boolean online = true;
    static int runs = 0;

    static final class Item {
        final String url, name;
        final File dest;

        Item(String url, String name, File dest) {
            this.url = url;
            this.name = name;
            this.dest = dest;
        }
    }

    interface Listener {
        void onFetched(Item item, String etag, String lastModified) throws Exception;
    }

    static void run(List<Item> items, int connections, Listener listener) throws Exception {
        runs++;
        if (!online) throw new IOException("offline");
        for (Item i : items) {
            i.dest.getParentFile().mkdirs();
            Files.write(i.dest.toPath(), site.get(i.url).getBytes(StandardCharsets.UTF_8));
            listener.onFetched(i, "etag of " + site.get(i.url), null);
        }
    }
}

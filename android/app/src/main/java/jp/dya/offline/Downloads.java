// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.InterruptedIOException;
import java.net.HttpURLConnection;
import java.net.URL;
import java.util.HashSet;
import java.util.List;
import java.util.Locale;
import java.util.Set;

/**
 * Fetches a list of files over a few connections at once, each kept for the next file: most of the
 * site's files are small, and a connection of its own (TCP, TLS) takes longer than such a file.
 */
final class Downloads {

    /** Errors that retrying will not fix (404, HTML where a script was expected, empty file). */
    static final class FatalDownloadException extends IOException {
        FatalDownloadException(String message) {
            super(message);
        }
    }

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
        /** On the thread that fetched it, several at a time; what it throws ends the run. */
        void onFetched(Item item, String etag, String lastModified) throws Exception;
    }

    static final String USER_AGENT = "DYAOffline/1.0";
    /** Fewer than a browser opens to one host (6): this is somebody's small site. */
    static final int CONNECTIONS = 4;
    private static final int ATTEMPTS = 3;

    private final List<Item> items;
    private final Listener listener;
    private final Set<HttpURLConnection> open = new HashSet<>();   // these four: guarded by this
    private int next = 0;
    private boolean stopped = false;
    private Exception failure;

    private Downloads(List<Item> items, Listener listener) {
        this.items = items;
        this.listener = listener;
    }

    /**
     * Returns when all are there and seen by the listener. The first failure, or an interrupt of the
     * calling thread, stops the rest; no thread is left writing when this returns or throws.
     */
    static void run(List<Item> items, int connections, Listener listener) throws Exception {
        Downloads d = new Downloads(items, listener);
        Thread[] threads = new Thread[Math.min(connections, items.size())];
        for (int i = 0; i < threads.length; i++) {
            threads[i] = new Thread(d::work, "download-" + i);
            threads[i].start();
        }
        boolean interrupted = false;
        for (Thread t : threads) {
            while (t.isAlive()) {
                try {
                    t.join();
                } catch (InterruptedException e) {
                    interrupted = true;
                    d.stop(new InterruptedIOException("cancelled"));
                }
            }
        }
        if (interrupted) Thread.currentThread().interrupt();
        synchronized (d) {
            if (d.failure != null) throw d.failure;
        }
    }

    private void work() {
        try {
            for (Item item; (item = take()) != null; ) fetch(item);
        } catch (Exception e) {
            stop(e);
        }
    }

    private synchronized Item take() {
        return stopped || next == items.size() ? null : items.get(next++);
    }

    private void stop(Exception why) {
        Set<HttpURLConnection> now;
        synchronized (this) {
            if (stopped) return;   // what follows from stopping is not the reason
            stopped = true;
            failure = why;
            now = new HashSet<>(open);
        }
        for (HttpURLConnection c : now) c.disconnect();   // a read that waits for the server ends
    }

    private synchronized void checkStopped() throws InterruptedIOException {
        if (stopped) throw new InterruptedIOException("cancelled");
    }

    private void fetch(Item item) throws Exception {
        for (int attempt = 1; ; attempt++) {
            HttpURLConnection conn = (HttpURLConnection) new URL(item.url).openConnection();
            synchronized (this) {
                checkStopped();
                open.add(conn);
            }
            boolean whole = false;
            try {
                receive(conn, item);
                whole = true;
            } catch (FatalDownloadException e) {
                throw e;
            } catch (IOException e) {
                checkStopped();
                if (attempt == ATTEMPTS) throw e;
            } finally {
                synchronized (this) {
                    open.remove(conn);
                }
                if (!whole) conn.disconnect();   // else it stays open, for the next file
            }
            if (whole) {
                listener.onFetched(item, conn.getHeaderField("ETag"), conn.getHeaderField("Last-Modified"));
                return;
            }
            Thread.sleep(300L * attempt);
        }
    }

    private void receive(HttpURLConnection conn, Item item) throws IOException {
        conn.setConnectTimeout(15000);
        conn.setReadTimeout(30000);
        conn.setRequestProperty("User-Agent", USER_AGENT);
        int code = conn.getResponseCode();
        if (code >= 400 && code < 500) {
            throw new FatalDownloadException("HTTP " + code + " for " + item.name);
        }
        if (code != HttpURLConnection.HTTP_OK) {
            throw new IOException("HTTP " + code + " for " + item.name);
        }
        boolean wantsHtml = item.name.endsWith(".html") || item.name.endsWith(".htm");
        String type = conn.getContentType();
        if (!wantsHtml && type != null && type.toLowerCase(Locale.ROOT).startsWith("text/html")) {
            throw new FatalDownloadException("got an HTML page instead of " + item.name);
        }
        File parent = item.dest.getParentFile();
        if (parent != null && !parent.mkdirs() && !parent.isDirectory()) {   // in this order: another thread may make it
            throw new IOException("cannot create " + parent);
        }
        long bytes = 0;
        try (InputStream in = conn.getInputStream();
             FileOutputStream out = new FileOutputStream(item.dest)) {
            byte[] buf = new byte[32 * 1024];
            int n;
            while ((n = in.read(buf)) > 0) {
                checkStopped();
                out.write(buf, 0, n);
                bytes += n;
            }
            out.getFD().sync();   // on the disk before SiteSync puts the copy in place
        }
        if (bytes == 0) {
            throw new FatalDownloadException("empty file " + item.name);
        }
    }
}

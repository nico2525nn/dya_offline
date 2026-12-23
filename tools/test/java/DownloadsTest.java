// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline;

import com.sun.net.httpserver.HttpExchange;
import com.sun.net.httpserver.HttpServer;

import java.io.File;
import java.io.IOException;
import java.io.InterruptedIOException;
import java.net.InetSocketAddress;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.Map;
import java.util.Set;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.Executors;
import java.util.concurrent.atomic.AtomicInteger;

/** Downloads against a server on this machine. */
public final class DownloadsTest {

    private static HttpServer server;
    private static final Map<String, AtomicInteger> asked = new ConcurrentHashMap<>();
    private static final Set<Integer> ports = ConcurrentHashMap.newKeySet();
    private static final AtomicInteger busy = new AtomicInteger(), most = new AtomicInteger();

    private static byte[] body(String name) {
        byte[] b = new byte[name.length() * 7919 % 200_000 + 1];
        Arrays.fill(b, (byte) name.hashCode());
        return b;
    }

    private static void answer(HttpExchange x) throws IOException {
        String name = x.getRequestURI().getPath().substring(1);
        int n = asked.computeIfAbsent(name, k -> new AtomicInteger()).incrementAndGet();
        ports.add(x.getRemoteAddress().getPort());
        most.accumulateAndGet(busy.incrementAndGet(), Math::max);
        try {
            Thread.sleep(5);
            byte[] b = body(name);
            if (name.startsWith("gone")) x.sendResponseHeaders(404, -1);
            else if (name.startsWith("flaky") && n < 3) x.sendResponseHeaders(503, -1);
            else if (name.startsWith("broken")) x.sendResponseHeaders(500, -1);
            else if (name.startsWith("empty")) x.sendResponseHeaders(200, -1);
            else if (name.startsWith("cut") && n == 1) {   // the connection ends within the file
                x.sendResponseHeaders(200, b.length + 1000);
                x.getResponseBody().write(b);
                x.getResponseBody().flush();
                throw new IOException("cut");
            } else {
                if (name.startsWith("slow")) Thread.sleep(3000);
                if (name.startsWith("page")) x.getResponseHeaders().set("Content-Type", "text/html; charset=utf-8");
                x.getResponseHeaders().set("ETag", "\"" + name + "\"");
                x.sendResponseHeaders(200, b.length);
                x.getResponseBody().write(b);
            }
        } catch (InterruptedException e) {
            throw new IOException(e);
        } finally {
            busy.decrementAndGet();
            x.close();
        }
    }

    private static List<Downloads.Item> items(Path dir, String... names) {
        asked.clear();
        ports.clear();
        most.set(0);
        List<Downloads.Item> l = new ArrayList<>();
        for (String n : names) l.add(new Downloads.Item("http://127.0.0.1:" + server.getAddress().getPort() + "/" + n, n, dir.resolve(n).toFile()));
        return l;
    }

    private static void check(boolean cond, String what) {
        if (!cond) throw new AssertionError(what);
    }

    private static Exception fails(List<Downloads.Item> items, Downloads.Listener l) {
        try {
            Downloads.run(items, Downloads.CONNECTIONS, l);
        } catch (Exception e) {
            return e;
        }
        throw new AssertionError("nothing was thrown");
    }

    private static long writing() {
        return Thread.getAllStackTraces().keySet().stream().filter(t -> t.getName().startsWith("download-")).count();
    }

    public static void main(String[] args) throws Exception {
        server = HttpServer.create(new InetSocketAddress("127.0.0.1", 0), 0);
        server.createContext("/", DownloadsTest::answer);
        server.setExecutor(Executors.newCachedThreadPool(r -> { Thread t = new Thread(r); t.setDaemon(true); return t; }));
        server.start();
        Path dir = Files.createTempDirectory("downloads");
        Downloads.Listener none = (i, e, m) -> { };
        try {
            String[] names = new String[60];
            for (int i = 0; i < names.length; i++) names[i] = "d" + i % 7 + "/sub/file" + i;
            names[20] = "flaky.js";
            names[30] = "cut.png";
            names[40] = "page.html";
            List<Downloads.Item> all = items(dir, names);
            Set<String> seen = ConcurrentHashMap.newKeySet();
            Downloads.run(all, Downloads.CONNECTIONS, (i, etag, modified) -> {
                check(("\"" + i.name + "\"").equals(etag) && modified == null, "validators of " + i.name);
                check(seen.add(i.name), i.name + " seen once");
            });
            check(seen.size() == names.length, "all seen: " + seen.size());
            for (Downloads.Item i : all) check(Arrays.equals(body(i.name), Files.readAllBytes(i.dest.toPath())), "bytes of " + i.name);
            check(most.get() > 1 && most.get() <= Downloads.CONNECTIONS, "at once: " + most.get());
            // connections are used again; only the broken-off ones are replaced
            check(ports.size() <= Downloads.CONNECTIONS + 4, "connections: " + ports.size());
            check(asked.get("flaky.js").get() == 3 && asked.get("cut.png").get() == 2, "retries");

            Exception e = fails(items(dir, "a", "gone.js", "slow1", "slow2", "slow3", "b"), none);
            check(e instanceof Downloads.FatalDownloadException && e.getMessage().contains("404"), "404: " + e);
            check(asked.get("gone.js").get() == 1 && writing() == 0, "a 404 is not asked again and ends the rest");
            check(fails(items(dir, "page.js"), none) instanceof Downloads.FatalDownloadException, "HTML for a script");
            check(fails(items(dir, "empty.png"), none) instanceof Downloads.FatalDownloadException, "empty file");
            e = fails(items(dir, "broken"), none);
            check(!(e instanceof Downloads.FatalDownloadException) && asked.get("broken").get() == 3, "500: " + e);
            e = fails(items(dir, "a", "b", "c"), (i, t, m) -> { throw new IllegalStateException("patch"); });
            check(e instanceof IllegalStateException, "the listener's exception: " + e);

            long t0 = System.nanoTime();
            List<Downloads.Item> slow = items(dir, "slow1", "slow2");
            Thread main = Thread.currentThread();
            new Thread(() -> {
                try { Thread.sleep(200); } catch (InterruptedException x) { return; }
                main.interrupt();
            }).start();
            e = fails(slow, none);
            check(Thread.interrupted() && e instanceof InterruptedIOException, "interrupt: " + e);
            check(System.nanoTime() - t0 < 2_000_000_000L && writing() == 0, "an interrupt does not wait for the server");
        } finally {
            server.stop(0);
            try (java.util.stream.Stream<Path> s = Files.walk(dir)) {
                s.sorted(java.util.Comparator.reverseOrder()).map(Path::toFile).forEach(File::delete);
            }
        }
        System.out.println("DownloadsTest ok");
        System.exit(0);
    }
}

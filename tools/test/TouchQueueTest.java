// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline.rt;

import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.Random;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.TimeUnit;

/** Order of touch events between the UI and the JS thread (run by tools/check_touch_queue.sh). */
public final class TouchQueueTest {
    static final String[] NAMES = {"start", "move", "end", "cancel"};
    static int failures;

    static void check(String what, Object expected, Object got) {
        boolean ok = expected.equals(got);
        if (!ok) failures++;
        System.out.println((ok ? "ok   " : "FAIL ") + what + (ok ? "" : ": expected " + expected + " got " + got));
    }

    static String name(TouchQueue.Event e) { return NAMES[e.type] + (e.type == TouchQueue.MOVE ? "@" + (int) e.xs[0] : "#" + e.changed); }

    static long add(TouchQueue q, int type, int x, int changed, int... ids) {
        float[] xs = new float[ids.length];
        Arrays.fill(xs, x);
        return q.add(type, ids, xs, xs, changed);
    }

    public static void main(String[] args) throws Exception {
        // The JS thread is busy while everything arrives; then its queued tasks run in order.
        TouchQueue q = new TouchQueue();
        List<String> got = new ArrayList<>();
        TouchQueue.Sink sink = e -> got.add(name(e));
        long d1 = add(q, TouchQueue.START, 1, 0, 0);
        add(q, TouchQueue.MOVE, 2, -1, 0);
        add(q, TouchQueue.MOVE, 3, -1, 0);
        long u1 = add(q, TouchQueue.END, 3, 0, 0);
        long d2 = add(q, TouchQueue.START, 4, 0, 0);
        add(q, TouchQueue.MOVE, 5, -1, 0);
        q.deliverThrough(d1, sink); check("start alone, its move stays for the frame", List.of("start#0"), new ArrayList<>(got));
        q.deliverThrough(u1, sink); check("end takes the move before it along", List.of("start#0", "move@3", "end#0"), new ArrayList<>(got));
        q.deliverThrough(d2, sink); q.deliverAll(sink);
        check("down move up down move", List.of("start#0", "move@3", "end#0", "start#0", "move@5"), new ArrayList<>(got));

        // The frame comes before the queued start task: the start must still go first.
        got.clear();
        long d = add(q, TouchQueue.START, 1, 0, 0);
        add(q, TouchQueue.MOVE, 2, -1, 0);
        q.deliverAll(sink); q.deliverThrough(d, sink);
        check("frame before the start task", List.of("start#0", "move@2"), new ArrayList<>(got));

        // Second finger going down and up between moves.
        got.clear();
        add(q, TouchQueue.MOVE, 1, -1, 0);
        long p = add(q, TouchQueue.START, 1, 1, 0, 1);
        add(q, TouchQueue.MOVE, 2, -1, 0, 1);
        long r = add(q, TouchQueue.END, 2, 1, 0, 1);
        add(q, TouchQueue.MOVE, 3, -1, 0);
        q.deliverThrough(p, sink); q.deliverThrough(r, sink); q.deliverAll(sink);
        check("second finger", List.of("move@1", "start#1", "move@2", "end#1", "move@3"), new ArrayList<>(got));

        // Two threads, random events and pauses: what arrives is what was sent, with moves in a
        // row reduced to some of them, the last one of each row included.
        for (int seed = 1; seed <= 20; seed++) {
            TouchQueue tq = new TouchQueue();
            List<String> sent = new ArrayList<>(), seen = new ArrayList<>();
            TouchQueue.Sink s = e -> seen.add(name(e));
            ExecutorService js = Executors.newSingleThreadExecutor();
            Random rnd = new Random(seed);
            for (int i = 0; i < 20000; i++) {
                int type = rnd.nextInt(10) < 7 ? TouchQueue.MOVE : rnd.nextInt(3) == 0 ? TouchQueue.START : TouchQueue.END;
                long seq = add(tq, type, i, i, 0);
                sent.add(NAMES[type] + (type == TouchQueue.MOVE ? "@" : "#") + i);
                if (type != TouchQueue.MOVE) js.execute(() -> tq.deliverThrough(seq, s));
                else if (seq >= 0 || rnd.nextInt(5) == 0) js.execute(() -> tq.deliverAll(s));
            }
            js.shutdown();
            js.awaitTermination(30, TimeUnit.SECONDS);
            tq.deliverAll(s);
            int j = 0;
            String bad = "";
            for (int i = 0; i < sent.size() && bad.isEmpty(); i++) {
                String e = sent.get(i);
                if (j < seen.size() && seen.get(j).equals(e)) j++;
                else if (!e.startsWith("move") || i + 1 == sent.size() || !sent.get(i + 1).startsWith("move")) bad = "lost or out of order: " + e;
            }
            if (j != seen.size()) bad = "extra events";
            if (!bad.isEmpty() || seed == 20) check("random, two threads (seed " + seed + ", " + seen.size() + " of " + sent.size() + " delivered)", "", bad);
        }
        System.exit(failures == 0 ? 0 : 1);
    }
}

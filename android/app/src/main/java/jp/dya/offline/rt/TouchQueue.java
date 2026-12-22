// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline.rt;

import java.util.ArrayDeque;

/**
 * Touch events on their way from the UI thread to the JS thread, in the order the UI thread got
 * them. Only moves that directly follow each other are merged (the latest positions win), so a
 * move is never seen before the touchstart it belongs to, nor after the touchend that followed it.
 */
final class TouchQueue {

    static final int START = 0, MOVE = 1, END = 2, CANCEL = 3;

    static final class Event {
        final int type;
        int[] ids;
        float[] xs, ys;
        /** When the pointers were there (uptime ms; for merged moves the latest). */
        double time;
        final int changed;
        private final long seq;

        private Event(long seq, int type, int[] ids, float[] xs, float[] ys, int changed, double time) {
            this.seq = seq;
            this.type = type;
            this.ids = ids;
            this.xs = xs;
            this.ys = ys;
            this.changed = changed;
            this.time = time;
        }
    }

    interface Sink { void deliver(Event e); }

    private final ArrayDeque<Event> events = new ArrayDeque<>();
    private long nextSeq;

    /**
     * UI thread. Returns the event's number for {@link #deliverThrough}, or -1 when the move was
     * merged into one that is still waiting (whoever delivers that one delivers this too).
     */
    synchronized long add(int type, int[] ids, float[] xs, float[] ys, int changed, double time) {
        Event last = events.peekLast();
        if (type == MOVE && last != null && last.type == MOVE) {
            last.ids = ids;
            last.xs = xs;
            last.ys = ys;
            last.time = time;
            return -1;
        }
        long seq = nextSeq++;
        events.addLast(new Event(seq, type, ids, xs, ys, changed, time));
        return seq;
    }

    /** JS thread: delivers what is waiting up to and including event number seq. */
    void deliverThrough(long seq, Sink sink) {
        for (;;) {
            Event e;
            synchronized (this) {
                e = events.peekFirst();
                if (e == null || e.seq > seq) return;
                events.removeFirst();   // from here on no later move is merged into it
            }
            sink.deliver(e);
        }
    }

    /** JS thread: delivers everything that is waiting. */
    void deliverAll(Sink sink) {
        long end;
        synchronized (this) { end = nextSeq - 1; }
        deliverThrough(end, sink);
    }
}

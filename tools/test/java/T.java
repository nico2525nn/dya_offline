// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline.rt;

import java.util.Objects;

/** The little the tests need of a test framework. A failed check ends the run with its message. */
final class T {

    interface Body { void run() throws Exception; }

    private T() {}

    static void eq(Object want, Object got, String what) {
        if (!Objects.equals(want, got)) throw new AssertionError(what + ": want <" + want + "> got <" + got + ">");
    }

    static void ok(boolean cond, String what) {
        if (!cond) throw new AssertionError(what);
    }

    static <E extends Exception> E fails(Class<E> type, String what, Body body) {
        try {
            body.run();
        } catch (Exception e) {
            if (type.isInstance(e)) return type.cast(e);
            throw new AssertionError(what + ": " + e, e);
        }
        throw new AssertionError(what + ": nothing was thrown");
    }
}

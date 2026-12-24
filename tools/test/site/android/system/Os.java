// SPDX-License-Identifier: GPL-3.0-or-later
package android.system;

import java.io.FileDescriptor;

public final class Os {
    /** Called at each fsync of a folder: a test ends the app there. */
    public static Runnable onSync = () -> { };

    public static FileDescriptor open(String path, int flags, int mode) throws ErrnoException { return null; }
    public static void fsync(FileDescriptor fd) throws ErrnoException { onSync.run(); }
    public static void close(FileDescriptor fd) throws ErrnoException { }
}

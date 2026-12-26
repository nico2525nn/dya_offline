// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline;

import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;
import android.util.Log;

import java.io.File;
import java.io.FileDescriptor;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.security.NoSuchAlgorithmException;
import java.util.Locale;

/** Files that are on the disk when a call returns, so that a power cut finds them in the order they were written. */
final class DiskFiles {

    private static final String TAG = "DYAOffline";

    private DiskFiles() {}

    static String readText(File f) throws IOException {
        return new String(read(f), StandardCharsets.UTF_8);
    }

    static byte[] read(File f) throws IOException {
        try (InputStream in = new FileInputStream(f)) {
            return StoredFiles.readAll(in);
        }
    }

    static void write(File f, String text) throws IOException {
        write(f, text.getBytes(StandardCharsets.UTF_8));
    }

    /** With the folders it is in, and their names on the disk. */
    private static void makeFolder(File dir) throws IOException {
        if (dir.isDirectory()) return;
        File parent = dir.getParentFile();
        if (parent != null) makeFolder(parent);
        if (!dir.mkdir() && !dir.isDirectory()) throw new IOException("cannot create " + dir);   // in this order: another thread may make it
        if (parent != null) syncFolder(parent);
    }

    /** On the disk when it returns: what comes after cannot get there before it. */
    static void write(File f, byte[] data) throws IOException {
        File parent = f.getParentFile();
        if (parent != null) makeFolder(parent);
        try (FileOutputStream out = new FileOutputStream(f)) {
            out.write(data);
            out.getFD().sync();
        }
    }

    /** The names in a folder are on the disk: what follows cannot get there before them. */
    static void syncFolder(File dir) {
        try {
            FileDescriptor fd = Os.open(dir.getPath(), OsConstants.O_RDONLY, 0);
            try {
                Os.fsync(fd);
            } finally {
                Os.close(fd);
            }
        } catch (ErrnoException e) {
            Log.w(TAG, "a folder cannot be synced", e);
        }
    }

    static void syncAll(File dir) {
        File[] children = dir.listFiles();
        if (children != null) for (File child : children) if (child.isDirectory()) syncAll(child);
        syncFolder(dir);
    }

    static void deleteAll(File f) {
        if (f.isDirectory()) {
            File[] children = f.listFiles();
            if (children != null) {
                for (File child : children) {
                    deleteAll(child);
                }
            }
        }
        //noinspection ResultOfMethodCallIgnored
        f.delete();
    }

    static String sha256(byte[] data) {
        try {
            byte[] d = MessageDigest.getInstance("SHA-256").digest(data);
            StringBuilder sb = new StringBuilder();
            for (byte b : d) sb.append(String.format(Locale.ROOT, "%02x", b));
            return sb.toString();
        } catch (NoSuchAlgorithmException e) {
            throw new IllegalStateException(e);
        }
    }

    static String sha256(File f) throws IOException {
        return sha256(read(f));
    }
}

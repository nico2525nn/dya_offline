// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline;

import android.net.LocalServerSocket;
import android.net.LocalSocket;
import android.os.Process;
import android.system.ErrnoException;
import android.system.Os;
import android.system.OsConstants;
import android.util.Log;

import org.json.JSONArray;
import org.json.JSONException;

import java.io.BufferedReader;
import java.io.IOException;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.util.function.Function;

/**
 * Debuggable builds: evaluates JavaScript in the native runtime over adb (localabstract:dyart_debug).
 * One JSON string of code per line; the reply is one JSON array with the result per line.
 */
final class DebugServer {

    private static final String TAG = "DYAOffline";
    private final LocalServerSocket server;
    private final Function<String, String> eval;

    /** eval runs on the client's thread. Null when the socket is taken (another instance is ending). */
    static DebugServer start(Function<String, String> eval) {
        try {
            DebugServer s = new DebugServer(new LocalServerSocket("dyart_debug"), eval);
            daemon("dyart-debug", s::accept);
            return s;
        } catch (IOException e) {
            Log.w(TAG, "debug socket not available: " + e.getMessage());
            return null;
        }
    }

    private DebugServer(LocalServerSocket server, Function<String, String> eval) {
        this.server = server;
        this.eval = eval;
    }

    void stop() {
        try {
            try {
                Os.shutdown(server.getFileDescriptor(), OsConstants.SHUT_RDWR);   // ends the accept() that waits; close() alone does not
            } finally {
                server.close();
            }
        } catch (IOException | ErrnoException e) {
            Log.d(TAG, "debug socket: " + e.getMessage());
        }
    }

    private static void daemon(String name, Runnable r) {
        Thread t = new Thread(r, name);
        t.setDaemon(true);
        t.start();
    }

    private void accept() {
        try {
            while (true) {
                LocalSocket client = server.accept();
                daemon("dyart-debug-client", () -> serve(client));
            }
        } catch (IOException e) {
            Log.d(TAG, "debug server stopped");
        }
    }

    private void serve(LocalSocket client) {
        try (LocalSocket sock = client) {
            // only adb's shell user or this app itself (other apps on the device can reach abstract sockets)
            int uid = sock.getPeerCredentials().getUid();
            if (uid != Process.SHELL_UID && uid != Process.myUid()) return;
            BufferedReader in = new BufferedReader(new InputStreamReader(sock.getInputStream(), StandardCharsets.UTF_8));
            OutputStream out = sock.getOutputStream();
            for (String line; (line = in.readLine()) != null; ) {
                String result = eval.apply(decode(line));
                out.write((new JSONArray().put(result == null ? "null" : result) + "\n").getBytes(StandardCharsets.UTF_8));
                out.flush();
            }
        } catch (IOException e) {
            Log.d(TAG, "debug client gone: " + e.getMessage());
        }
    }

    /** A JSON string, or (typed by hand) plain code. */
    private static String decode(String line) {
        try {
            return new JSONArray("[" + line + "]").getString(0);
        } catch (JSONException e) {
            return line;
        }
    }
}

// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline;

import android.app.Activity;
import android.content.ActivityNotFoundException;
import android.content.Intent;
import android.net.Uri;
import android.widget.Toast;

import java.util.Locale;

/** The game's LINE / Twitter / mail links open the share sheet or the mail app instead of a site. */
final class ShareLinks {

    private ShareLinks() {}

    /** True if uri was a share link (and has been handled). */
    static boolean open(Activity activity, Uri uri) {
        Intent intent;
        if ("mailto".equals(uri.getScheme())) {
            intent = new Intent(Intent.ACTION_SENDTO, uri);
        } else {
            String text = sharedText(uri);
            if (text == null) return false;
            Intent send = new Intent(Intent.ACTION_SEND);
            send.setType("text/plain");
            send.putExtra(Intent.EXTRA_TEXT, text);
            intent = Intent.createChooser(send, "共有");
        }
        try {
            activity.startActivity(intent);
        } catch (ActivityNotFoundException e) {
            Toast.makeText(activity, "共有できるアプリがありません", Toast.LENGTH_SHORT).show();
        }
        return true;
    }

    private static String sharedText(Uri uri) {
        String host = uri.getHost() != null ? uri.getHost().toLowerCase(Locale.ROOT) : "";
        String path = uri.getPath() != null ? uri.getPath() : "";
        if ("line.me".equals(host) && path.startsWith("/R/msg/text")) {
            String raw = uri.toString();
            int q = raw.indexOf('?');
            return q >= 0 ? Uri.decode(raw.substring(q + 1)) : null;
        }
        if (("twitter.com".equals(host) || "x.com".equals(host)) && "/share".equals(path)) {
            String body = uri.getQueryParameter("text");
            String link = uri.getQueryParameter("url");
            return (body != null ? body : "") + (link != null ? " " + link : "");
        }
        return null;
    }
}

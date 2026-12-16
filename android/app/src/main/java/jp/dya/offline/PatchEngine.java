package jp.dya.offline;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * Applies the operations in assets/setup/patches.json to a downloaded file.
 *
 * Every operation must match exactly once. If the site changes and an anchor
 * is no longer found, the whole setup fails instead of silently running an
 * unpatched or half-patched game.
 */
final class PatchEngine {

    static final class PatchException extends Exception {
        PatchException(String message) {
            super(message);
        }
    }

    private PatchEngine() {}

    static String apply(String text, JSONArray ops, String fileName) throws PatchException, JSONException {
        if (text.length() > 0 && text.charAt(0) == '﻿') {
            text = text.substring(1);
        }
        for (int i = 0; i < ops.length(); i++) {
            JSONObject op = ops.getJSONObject(i);
            String label = op.optString("label", "(no label)");
            String type = op.optString("type", "");
            if ("literal".equals(type)) {
                String from = op.getString("from");
                int count = countLiteral(text, from);
                if (count != 1) {
                    throw failure(fileName, label, count);
                }
                text = text.replace(from, op.optString("to", ""));
            } else if ("regex".equals(type)) {
                Pattern pattern = Pattern.compile(op.getString("pattern"));
                int count = 0;
                Matcher counter = pattern.matcher(text);
                while (counter.find()) {
                    count++;
                }
                if (count != 1) {
                    throw failure(fileName, label, count);
                }
                Matcher m = pattern.matcher(text);
                text = m.replaceFirst(Matcher.quoteReplacement(op.optString("to", "")));
            } else {
                throw new PatchException("unknown patch type '" + type + "' in " + label);
            }
        }
        return text;
    }

    private static PatchException failure(String fileName, String label, int count) {
        return new PatchException("patch \"" + label + "\" in " + fileName
                + " matched " + count + " times (expected 1)");
    }

    private static int countLiteral(String text, String needle) {
        if (needle.isEmpty()) {
            return 0;
        }
        int count = 0;
        int from = 0;
        while (true) {
            int at = text.indexOf(needle, from);
            if (at < 0) {
                return count;
            }
            count++;
            from = at + needle.length();
        }
    }
}

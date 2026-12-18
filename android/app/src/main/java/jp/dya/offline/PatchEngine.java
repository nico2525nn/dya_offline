// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline;

import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;

import java.util.List;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * Applies the operations in assets/setup/patches.json to a downloaded file.
 *
 * Every operation must match exactly once. If the site changes and the anchor
 * of a required operation is no longer found, the whole setup fails instead of
 * running an unpatched or half-patched game (the previous copy stays). An
 * operation marked "optional": true (speed-ups, cosmetic fixes; nothing the
 * offline mode or the network rules depend on) is skipped instead, and its label
 * is added to the skipped list. tools/check_patches.js applies the same spec
 * with the same rules on the host; keep the two in step.
 */
final class PatchEngine {

    static final class PatchException extends Exception {
        PatchException(String message) {
            super(message);
        }
    }

    private PatchEngine() {}

    /** skipped: receives "file: label" of each optional operation that did not match once. */
    static String apply(String text, JSONArray ops, String fileName, List<String> skipped)
            throws PatchException, JSONException {
        if (text.length() > 0 && text.charAt(0) == '﻿') {
            text = text.substring(1);
        }
        for (int i = 0; i < ops.length(); i++) {
            JSONObject op = ops.getJSONObject(i);
            String label = op.optString("label", "(no label)");
            String type = op.optString("type", "");
            boolean optional = op.optBoolean("optional", false);
            if ("literal".equals(type)) {
                String from = op.getString("from");
                if (from.isEmpty()) {
                    throw new PatchException("patch \"" + label + "\" has an empty anchor");
                }
                int count = countLiteral(text, from);
                if (count != 1) {
                    if (optional) { skipped.add(fileName + ": " + label); continue; }
                    throw failure(fileName, label, count);
                }
                text = text.replace(from, op.optString("to", ""));
            } else if ("regex".equals(type)) {
                // Patterns spell out their whitespace classes instead of using the Unicode-aware
                // flag (not supported on Android), so the same expression matches here and in
                // tools/check_patches.js.
                Pattern pattern = Pattern.compile(op.getString("pattern"));
                int count = 0;
                Matcher counter = pattern.matcher(text);
                while (counter.find()) {
                    count++;
                }
                if (count != 1) {
                    if (optional) { skipped.add(fileName + ": " + label); continue; }
                    throw failure(fileName, label, count);
                }
                Matcher m = pattern.matcher(text);
                // Replacement text is literal: no $1 or \ handling, in either implementation.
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

    /** Non-overlapping occurrences, the same count String.split would give. */
    private static int countLiteral(String text, String needle) {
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

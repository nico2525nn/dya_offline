// SPDX-License-Identifier: GPL-3.0-or-later
package org.json;

import java.util.Iterator;
import java.util.LinkedHashMap;
import java.util.Map;
import java.util.stream.Collectors;

/** What SiteSync and PatchEngine use of Android's. */
public class JSONObject {
    private final Map<String, Object> all = new LinkedHashMap<>();

    public JSONObject() { }

    public JSONObject(String text) throws JSONException {
        Object o = new Parser(text).whole();
        if (!(o instanceof JSONObject)) throw new JSONException("not an object");
        all.putAll(((JSONObject) o).all);
    }

    public JSONObject put(String k, Object v) { if (v == null) all.remove(k); else all.put(k, v); return this; }
    public Object remove(String k) { return all.remove(k); }
    public Iterator<String> keys() { return all.keySet().iterator(); }
    public JSONArray names() { return all.isEmpty() ? null : new JSONArray(all.keySet()); }
    public boolean has(String k) { return all.containsKey(k); }
    public Object opt(String k) { return all.get(k); }
    public int optInt(String k, int none) { return opt(k) instanceof Number ? ((Number) opt(k)).intValue() : none; }
    public boolean optBoolean(String k, boolean none) { return opt(k) instanceof Boolean ? (Boolean) opt(k) : none; }
    public String optString(String k, String none) { return opt(k) != null ? opt(k).toString() : none; }
    public JSONObject optJSONObject(String k) { return opt(k) instanceof JSONObject ? (JSONObject) opt(k) : null; }
    public JSONArray optJSONArray(String k) { return opt(k) instanceof JSONArray ? (JSONArray) opt(k) : null; }
    public String getString(String k) throws JSONException { return there(k, optString(k, null)); }
    public JSONObject getJSONObject(String k) throws JSONException { return there(k, optJSONObject(k)); }
    public JSONArray getJSONArray(String k) throws JSONException { return there(k, optJSONArray(k)); }

    private static <T> T there(String k, T v) throws JSONException {
        if (v == null) throw new JSONException("no " + k);
        return v;
    }

    @Override public String toString() { return text(this); }

    static String text(Object o) {
        if (o instanceof JSONObject) return ((JSONObject) o).all.entrySet().stream()
                .map(e -> text(e.getKey()) + ":" + text(e.getValue())).collect(Collectors.joining(",", "{", "}"));
        if (o instanceof JSONArray) return ((JSONArray) o).all.stream().map(JSONObject::text).collect(Collectors.joining(",", "[", "]"));
        if (!(o instanceof String)) return String.valueOf(o);
        return '"' + ((String) o).replace("\\", "\\\\").replace("\"", "\\\"").replace("\n", "\\n") + '"';
    }

    private static final class Parser {
        private final String s;
        private int i = 0;

        Parser(String s) { this.s = s; }

        Object whole() throws JSONException {
            Object v = value();
            if (next() != 0) throw new JSONException("more at " + i);
            return v;
        }

        /** The next character that is no space, still to be read; 0 at the end. */
        private char next() {
            while (i < s.length() && s.charAt(i) <= ' ') i++;
            return i < s.length() ? s.charAt(i) : 0;
        }

        private boolean take(char c) {
            if (next() != c) return false;
            i++;
            return true;
        }

        private void need(char c) throws JSONException { if (!take(c)) throw new JSONException("no " + c + " at " + i); }

        private Object value() throws JSONException {
            if (take('{')) {
                JSONObject o = new JSONObject();
                if (take('}')) return o;
                do {
                    next();
                    String k = string();
                    need(':');
                    o.all.put(k, value());
                } while (take(','));
                need('}');
                return o;
            }
            if (take('[')) {
                JSONArray a = new JSONArray();
                if (take(']')) return a;
                do a.all.add(value()); while (take(','));
                need(']');
                return a;
            }
            if (next() == '"') return string();
            int from = i;
            while (i < s.length() && ",]} \n\r\t".indexOf(s.charAt(i)) < 0) i++;
            String word = s.substring(from, i);
            if (word.equals("true") || word.equals("false")) return word.equals("true");
            try {
                return Integer.valueOf(word);
            } catch (NumberFormatException e) {
                throw new JSONException("no value at " + from);
            }
        }

        private String string() throws JSONException {
            need('"');
            StringBuilder b = new StringBuilder();
            for (; i < s.length(); i++) {
                char c = s.charAt(i);
                if (c == '"') { i++; return b.toString(); }
                if (c == '\\') {
                    c = s.charAt(++i);
                    if (c == 'u') { c = (char) Integer.parseInt(s.substring(i + 1, i + 5), 16); i += 4; }
                    else c = c == 'n' ? '\n' : c == 't' ? '\t' : c == 'r' ? '\r' : c;
                }
                b.append(c);
            }
            throw new JSONException("a string without an end");
        }
    }
}

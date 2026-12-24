// SPDX-License-Identifier: GPL-3.0-or-later
package org.json;

import java.util.ArrayList;
import java.util.Collection;
import java.util.List;

public class JSONArray {
    final List<Object> all = new ArrayList<>();

    public JSONArray() { }
    public JSONArray(Collection<?> c) { all.addAll(c); }
    public int length() { return all.size(); }
    public JSONArray put(Object o) { all.add(o); return this; }
    public String getString(int i) throws JSONException { return (String) get(i); }
    public JSONObject getJSONObject(int i) throws JSONException { return (JSONObject) get(i); }

    private Object get(int i) throws JSONException {
        if (i < 0 || i >= all.size()) throw new JSONException("no " + i);
        return all.get(i);
    }

    @Override public String toString() { return JSONObject.text(this); }
}

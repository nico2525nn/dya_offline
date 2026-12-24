// SPDX-License-Identifier: GPL-3.0-or-later
package android.util;

import org.json.JSONException;
import org.json.JSONObject;

import java.io.Closeable;
import java.io.IOException;
import java.io.Reader;
import java.io.StringWriter;
import java.util.Iterator;

/** Of one flat object. */
public final class JsonReader implements Closeable {
    private final JSONObject all;
    private final Iterator<String> names;
    private String name;

    public JsonReader(Reader in) throws IOException {
        StringWriter text = new StringWriter();
        in.transferTo(text);
        try {
            all = new JSONObject(text.toString());
        } catch (JSONException e) {
            throw new IOException(e);
        }
        names = all.keys();
    }

    public void beginObject() { }
    public boolean hasNext() { return names.hasNext(); }
    public String nextName() { return name = names.next(); }
    public int nextInt() { return all.optInt(name, 0); }
    public void skipValue() { }
    @Override public void close() { }
}

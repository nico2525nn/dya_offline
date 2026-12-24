// SPDX-License-Identifier: GPL-3.0-or-later
package android.content.res;

import java.io.ByteArrayInputStream;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.util.HashMap;
import java.util.Map;

public class AssetManager {
    public final Map<String, String> files = new HashMap<>();

    public InputStream open(String path) { return new ByteArrayInputStream(files.get(path).getBytes(StandardCharsets.UTF_8)); }
}

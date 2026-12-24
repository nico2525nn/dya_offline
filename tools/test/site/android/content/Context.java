// SPDX-License-Identifier: GPL-3.0-or-later
package android.content;

import android.content.res.AssetManager;

import java.io.File;

/** Stands in for Android's, as the others here do: enough for SiteSync. */
public class Context {
    public File files;
    public AssetManager assets;

    public File getFilesDir() { return files; }
    public AssetManager getAssets() { return assets; }
}

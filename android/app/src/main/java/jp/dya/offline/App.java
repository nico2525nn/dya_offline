// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline;

import android.app.Application;

import jp.dya.offline.rt.BootTrace;

public final class App extends Application {

    @Override
    public void onCreate() {
        super.onCreate();
        BootTrace.mark("App.onCreate");
        Prestart.begin(this);
    }
}

// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline;

import android.app.Activity;
import android.os.Build;
import android.view.AttachedSurfaceControl;
import android.view.Surface;
import android.view.SurfaceControl;
import android.view.SurfaceHolder;
import android.view.View;

import jp.dya.offline.rt.NativeRuntime;

/**
 * The Activity's window as the game's surface (Window.takeSurface): Android draws nothing into it, so there
 * are no buffers besides the game's. The view fills the window, is never drawn, and gets the touches.
 */
final class GameSurface implements SurfaceHolder.Callback2 {

    final View view;
    private SurfaceHolder holder;   // while there is a surface
    private int width, height;
    private NativeRuntime runtime;
    private SurfaceControl layers;  // the parent of the canvases' own layers (API 31+)
    private Surface layersSurface;
    private Runnable drawn;         // tells Android that the window has its first picture
    private boolean seen;           // there is something to see, here or in a window over this one

    /** Before the Activity's window is shown (onCreate). */
    GameSurface(Activity activity) {
        view = new View(activity);
        activity.getWindow().takeSurface(this);
        activity.setContentView(view);
    }

    /** The runtime draws into the window from now on; null: nobody. */
    void attach(NativeRuntime rt) {
        if (runtime != null && holder != null) runtime.surfaceDestroyed();
        view.setOnTouchListener(rt == null ? null : (v, e) -> { rt.onTouch(e); return true; });
        runtime = rt;
        if (rt != null && holder != null && width > 0) rt.surfaceChanged(holder.getSurface(), layersSurface, width, height);
    }

    /** There is something to see: Android takes the start screen away (at once if it asks only later). */
    void shown() {
        seen = true;
        tellDrawn();
    }

    private void tellDrawn() {
        Runnable r = drawn;
        drawn = null;
        if (r != null) r.run();
    }

    @Override public void surfaceCreated(SurfaceHolder h) {
        holder = h;
        if (Build.VERSION.SDK_INT >= 31) makeLayers();
    }

    /**
     * Since Android 12 native code cannot put layers of its own into a window's surface (it no longer knows its
     * layer), but into one made here. It never gets a buffer itself.
     */
    private void makeLayers() {
        AttachedSurfaceControl window = view.getRootSurfaceControl();
        if (window == null) return;
        SurfaceControl sc = new SurfaceControl.Builder().setName("dya-layers").build();
        SurfaceControl.Transaction t = window.buildReparentTransaction(sc);
        if (t == null) { sc.release(); return; }
        t.setLayer(sc, 1).setVisibility(sc, true).apply();
        layers = sc;
        layersSurface = new Surface(sc);
    }

    private void dropLayers() {
        if (layers == null) return;
        layersSurface.release();
        if (Build.VERSION.SDK_INT >= 29) {
            new SurfaceControl.Transaction().reparent(layers, null).apply();
            layers.release();
        }
        layersSurface = null;
        layers = null;
    }

    @Override public void surfaceChanged(SurfaceHolder h, int format, int w, int hgt) {
        width = w;
        height = hgt;
        if (runtime != null) runtime.surfaceChanged(h.getSurface(), layersSurface, w, hgt);
    }

    @Override public void surfaceDestroyed(SurfaceHolder h) {
        holder = null;
        width = height = 0;
        tellDrawn();
        if (runtime != null) runtime.surfaceDestroyed();
        dropLayers();
    }

    @Override public void surfaceRedrawNeeded(SurfaceHolder h) { }

    @Override public void surfaceRedrawNeededAsync(SurfaceHolder h, Runnable finished) {
        tellDrawn();
        if (seen) finished.run();   // the surface has a picture or gets one at once, or is covered
        else drawn = finished;
    }
}

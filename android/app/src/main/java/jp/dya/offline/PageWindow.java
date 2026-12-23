// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline;

import android.app.Activity;
import android.app.Dialog;
import android.os.Build;
import android.view.View;
import android.view.Window;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.widget.FrameLayout;
import android.window.OnBackInvokedDispatcher;

/**
 * A full-screen window over the game for what consists of Views: the setup panel and the WebView. The
 * Activity's own window belongs to the game (GameSurface); a window with Views costs two or three
 * screen-sized buffers, so this one exists only while it shows something.
 */
final class PageWindow {

    private final Activity activity;
    private final Runnable onBack;
    private final FrameLayout root;
    private Dialog dialog;

    PageWindow(Activity activity, Runnable onBack) {
        this.activity = activity;
        this.onBack = onBack;
        root = new FrameLayout(activity);
    }

    /** Shows only this view (added when it is new). */
    void show(View view) {
        if (activity.isFinishing() || activity.isDestroyed()) return;
        if (view.getParent() == null) {
            root.addView(view, new FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT));
        }
        for (int i = 0; i < root.getChildCount(); i++) {
            View v = root.getChildAt(i);
            v.setVisibility(v == view ? View.VISIBLE : View.GONE);
        }
        if (dialog != null) return;
        dialog = new Dialog(activity, R.style.AppTheme) {
            @Override public void onBackPressed() { onBack.run(); }   // API 33+: the callback below
            @Override public void onWindowFocusChanged(boolean hasFocus) { if (hasFocus) immersive(getWindow()); }
        };
        dialog.setCancelable(false);
        dialog.getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);   // the Activity's does not count under this one
        dialog.setContentView(root);
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            dialog.getOnBackInvokedDispatcher().registerOnBackInvokedCallback(OnBackInvokedDispatcher.PRIORITY_DEFAULT, onBack::run);
        }
        dialog.show();
        dialog.getWindow().setLayout(FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT);
        immersive(dialog.getWindow());
    }

    /** Nothing but the game is on the screen; the views stay for the next time. */
    void hide() {
        if (dialog == null) return;
        dialog.dismiss();
        dialog = null;
        root.removeAllViews();
        if (root.getParent() != null) ((android.view.ViewGroup) root.getParent()).removeView(root);
    }

    static void immersive(Window window) {
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            window.setDecorFitsSystemWindows(false);
            WindowInsetsController controller = window.getInsetsController();
            if (controller != null) {
                controller.hide(WindowInsets.Type.systemBars());
                controller.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
            }
        } else {
            window.getDecorView().setSystemUiVisibility(
                    View.SYSTEM_UI_FLAG_LAYOUT_STABLE
                            | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
                            | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN
                            | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION
                            | View.SYSTEM_UI_FLAG_FULLSCREEN
                            | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY);
        }
    }
}

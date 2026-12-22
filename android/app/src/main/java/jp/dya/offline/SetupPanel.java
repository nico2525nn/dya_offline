// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline;

import android.content.Context;
import android.graphics.Color;
import android.view.Gravity;
import android.view.View;
import android.widget.Button;
import android.widget.LinearLayout;
import android.widget.ProgressBar;
import android.widget.TextView;

/** The screen shown while the game is fetched and patched, and when that fails. */
final class SetupPanel {

    final LinearLayout view;
    private final TextView text;
    private final ProgressBar bar;
    private final Button retry;
    private final Button keepData;
    private final Button refetch;

    SetupPanel(Context context, Runnable onRetry, Runnable onKeepData, Runnable onRefetch) {
        view = new LinearLayout(context);
        view.setOrientation(LinearLayout.VERTICAL);
        view.setGravity(Gravity.CENTER);
        view.setBackgroundColor(Color.BLACK);
        int pad = dp(context, 32);
        view.setPadding(pad, pad, pad, pad);

        text = new TextView(context);
        text.setTextColor(Color.WHITE);
        text.setTextSize(16);
        text.setGravity(Gravity.CENTER);
        view.addView(text, new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT));

        bar = new ProgressBar(context, null, android.R.attr.progressBarStyleHorizontal);
        bar.setMax(100);
        LinearLayout.LayoutParams barParams = new LinearLayout.LayoutParams(
                LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT);
        barParams.topMargin = dp(context, 20);
        view.addView(bar, barParams);

        retry = button(context, "再試行", onRetry);
        keepData = button(context, "今のデータで続ける", onKeepData);
        refetch = button(context, "データを取り直す", onRefetch);
    }

    private Button button(Context context, String label, Runnable action) {
        Button b = new Button(context);
        b.setText(label);
        b.setOnClickListener(v -> action.run());
        b.setVisibility(View.GONE);
        view.addView(b);
        return b;
    }

    private static int dp(Context context, int value) {
        return Math.round(value * context.getResources().getDisplayMetrics().density);
    }

    void showPreparing() {
        text.setText("データを準備しています…");
        bar.setProgress(0);
        show(true, false, false);
    }

    void showProgress(int done, int total) {
        bar.setProgress(total > 0 ? done * 100 / total : 0);
        text.setText("データを取得・パッチ適用中…\n" + done + " / " + total);
    }

    /** The fetch failed. siteChanged: only a new version of the app helps. hasData: a playable copy is installed. */
    void showFetchError(boolean siteChanged, boolean hasData, String reason) {
        text.setText(siteChanged
                ? "公式サイトの更新に、このアプリがまだ対応していません。\n"
                        + (hasData ? "今のデータのまま遊べます。" : "") + "アプリの更新をお待ちください。\n\n" + reason
                : "データの取得に失敗しました。\nインターネット接続を確認して再試行してください。\n\n" + reason);
        show(false, hasData, false);
    }

    /** The installed copy could not be read; nothing was fetched. */
    void showUnreadable(String reason) {
        text.setText("保存済みのデータを読み込めませんでした。\n再試行しても直らないときは、データを取り直してください。\n\n" + reason);
        show(false, true, true);
    }

    private void show(boolean working, boolean canKeepData, boolean canRefetch) {
        bar.setVisibility(working ? View.VISIBLE : View.GONE);
        retry.setVisibility(working ? View.GONE : View.VISIBLE);
        keepData.setVisibility(canKeepData ? View.VISIBLE : View.GONE);
        refetch.setVisibility(canRefetch ? View.VISIBLE : View.GONE);
        view.setVisibility(View.VISIBLE);
    }

    void hide() {
        view.setVisibility(View.GONE);
    }
}

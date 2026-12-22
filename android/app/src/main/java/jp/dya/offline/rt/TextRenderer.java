// SPDX-License-Identifier: GPL-3.0-or-later
package jp.dya.offline.rt;

import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Typeface;
import android.util.Log;

import java.io.IOException;
import java.util.Locale;

/** Canvas2D text (fillText, measureText) with the platform's fonts. JS thread only. */
final class TextRenderer {

    private static final String TAG = "DYART";

    private TextRenderer() { }

    private static final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
    private static Typeface regular, bold;
    private static boolean fakeBold;   // the primary font has no bold face: synthesized, as Skia does

    /**
     * Blink, for a lang="ja" page, uses the font that draws U+4E00 in Japanese as the primary
     * "sans-serif" font when it can match that font by family (FontCache::GetGenericFamilyNameForScript).
     * Measured: on a Sony Xperia (single-file "Sony Mobile UD Gothic") the WebView draws Latin text
     * with it; on the emulator (variable Noto Sans CJK collection) it stays on Roboto. This follows
     * both: a plain, non-variable, single-font file becomes the primary font, otherwise Roboto.
     */
    private static Typeface cjkPrimary() {
        if (android.os.Build.VERSION.SDK_INT < 31) return null;
        try {
            Paint p = new Paint();
            p.setTextLocale(Locale.JAPAN);
            p.setTypeface(Typeface.create(Typeface.SANS_SERIF, 400, false));
            android.graphics.text.PositionedGlyphs g =
                    android.graphics.text.TextRunShaper.shapeTextRun("\u4e00", 0, 1, 0, 1, 0, 0, false, p);
            if (g.glyphCount() < 1) return null;
            android.graphics.fonts.Font f = g.getFont(0);
            java.io.File file = f.getFile();
            if (file == null || f.getTtcIndex() != 0 || (f.getAxes() != null && f.getAxes().length > 0)) return null;
            String name = file.getName().toLowerCase(Locale.ROOT);
            if (!name.endsWith(".ttf") && !name.endsWith(".otf")) return null;
            android.graphics.fonts.Font font = new android.graphics.fonts.Font.Builder(file).setWeight(400).build();
            android.graphics.fonts.FontFamily fam = new android.graphics.fonts.FontFamily.Builder(font).build();
            Log.i(TAG, "canvas sans-serif primary font: " + file.getName());
            return new Typeface.CustomFallbackBuilder(fam).setSystemFallback("sans-serif").build();
        } catch (IOException | RuntimeException e) {
            Log.w(TAG, "Japanese primary font not usable, using the system's sans-serif", e);
            return null;
        }
    }

    private static Paint textPaint(float px, boolean isBold, float letter) {
        if (regular == null) {
            // weights as numbers: with the variable system Roboto, the BOLD style alone does not
            // select the 700 instance
            Typeface cjk = cjkPrimary();
            if (cjk != null) {
                regular = bold = cjk;
                fakeBold = true;
            } else if (android.os.Build.VERSION.SDK_INT >= 28) {
                regular = Typeface.create(Typeface.SANS_SERIF, 400, false);
                bold = Typeface.create(Typeface.SANS_SERIF, 700, false);
            } else {
                regular = Typeface.create(Typeface.SANS_SERIF, Typeface.NORMAL);
                bold = Typeface.create(Typeface.SANS_SERIF, Typeface.BOLD);
            }
            paint.setTextLocale(Locale.JAPAN);   // the page is lang="ja": Japanese CJK glyph forms
            // like Chrome's canvas text: fractional sizes and advances, no hinting
            paint.setSubpixelText(true);
            paint.setLinearText(true);
            paint.setHinting(Paint.HINTING_ON);
        }
        paint.setTypeface(isBold ? bold : regular);
        paint.setFakeBoldText(isBold && fakeBold);
        paint.setTextSize(px);
        paint.setLetterSpacing(px > 0 ? letter / px : 0);
        return paint;
    }

    static float measure(String text, float px, boolean isBold, float letter) {
        // measureText rounds up; the run advance is the exact width Chrome reports
        return textPaint(px, isBold, letter).getRunAdvance(text, 0, text.length(), 0, text.length(), false, text.length());
    }

    /** ALPHA_8 bitmap of text; meta gets the pen origin (x, y) inside the bitmap. */
    static Bitmap rasterize(String text, float px, boolean isBold, float letter, float fx, float fy, float[] meta) {
        Paint p = textPaint(px, isBold, letter);
        Paint.FontMetrics fm = p.getFontMetrics();
        float w = p.getRunAdvance(text, 0, text.length(), 0, text.length(), false, text.length());
        int pad = (int) Math.ceil(px * 0.25f) + 2;
        int ox = pad;
        int oy = pad + (int) Math.ceil(-fm.top);
        int bw = (int) Math.ceil(w) + 2 * pad + 1;
        int bh = (int) Math.ceil(fm.bottom - fm.top) + 2 * pad + 1;
        if (bw <= 0 || bh <= 0 || bw > 8192 || bh > 8192) return null;
        Bitmap b = Bitmap.createBitmap(bw, bh, Bitmap.Config.ALPHA_8);
        // as an outline: plain anti-aliased coverage, without the platform's text gamma (the
        // runtime applies Chrome's when it draws the text)
        android.graphics.Path path = new android.graphics.Path();
        p.getTextPath(text, 0, text.length(), ox + fx, oy + fy, path);
        Paint fill = new Paint(Paint.ANTI_ALIAS_FLAG);
        new Canvas(b).drawPath(path, fill);
        meta[0] = ox;
        meta[1] = oy;
        return b;
    }
}

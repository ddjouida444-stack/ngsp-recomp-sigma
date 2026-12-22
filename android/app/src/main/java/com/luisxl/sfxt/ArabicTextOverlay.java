package com.luisxl.sfxt;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.Typeface;
import android.text.Layout;
import android.text.StaticLayout;
import android.text.TextDirectionHeuristics;
import android.text.TextPaint;
import android.util.TypedValue;
import android.view.View;
import android.widget.FrameLayout;
import java.io.File;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.List;

final class ArabicTextOverlay extends View {
    private static ArabicTextOverlay inst;
    private final TextPaint paint = new TextPaint(Paint.ANTI_ALIAS_FLAG);
    private final List<Item> items = new ArrayList<>();
    private String lastRaw = "";

    private static final class Item {
        final float x, y, sp;
        final String text;
        Item(float x, float y, float sp, String text) {
            this.x = x;
            this.y = y;
            this.sp = sp;
            this.text = text;
        }
    }

    ArabicTextOverlay(Context c) {
        super(c);
        paint.setColor(Color.WHITE);
        paint.setShadowLayer(4f, 0f, 1.5f, Color.BLACK);
        setClickable(false);
        setFocusable(false);
        loadFontFromConfig();
        inst = this;
        post(pollTask);
    }

    private void loadFontFromConfig() {
        String font = "arabic.ttf";
        try {
            File cfg = new File("/storage/emulated/0/Street Fighter X Tekken/language.txt");
            if (cfg.isFile()) {
                List<String> ls = Files.readAllLines(cfg.toPath(), StandardCharsets.UTF_8);
                for (String raw : ls) {
                    String l = raw.trim();
                    if (l.isEmpty() || l.startsWith("#")) continue;
                    int eq = l.indexOf('=');
                    if (eq > 0) {
                        String k = l.substring(0, eq).trim();
                        String v = l.substring(eq + 1).trim();
                        if (k.equals("font") && !v.isEmpty()) font = v;
                    }
                }
            }
            if (!font.isEmpty()) {
                File f = new File("/storage/emulated/0/Street Fighter X Tekken/Fonts/" + font);
                if (f.isFile()) paint.setTypeface(Typeface.createFromFile(f));
            }
        } catch (Throwable ignored) {}
    }

    private static String cleanControlCodes(String s) {
        if (s == null || s.isEmpty()) return "";
        String r = s;
        // Convert PlayStation / Vita inline button icons to clean Unicode symbols
        r = r.replace("@BD", " \u2715 ");
        r = r.replace("@BX", " \u2715 ");
        r = r.replace("@BA", " \u2715 ");
        r = r.replace("@BC", " \u25CB ");
        r = r.replace("@BB", " \u25CB ");
        r = r.replace("@BY", " \u25B3 ");
        r = r.replace("@BT", " \u25B3 ");
        r = r.replace("@BS", " \u25A1 ");
        r = r.replace("@BL", " L ");
        r = r.replace("@BR", " R ");
        r = r.replace("@bL", " L ");
        r = r.replace("@bR", " R ");
        r = r.replace("@Br", " R ");
        r = r.replace("@B+", " \u271B ");
        r = r.replace("@bd", " \u2715 ");
        r = r.replace("@bx", " \u2715 ");
        r = r.replace("@ba", " \u2715 ");
        r = r.replace("@bc", " \u25CB ");
        r = r.replace("@bb", " \u25CB ");
        r = r.replace("@by", " \u25B3 ");
        r = r.replace("@bs", " \u25A1 ");
        r = r.replace("@bl", " L ");
        r = r.replace("@br", " R ");
        // Strip any remaining @B? / @b? or stray @ codes
        r = r.replaceAll("@[Bb][A-Za-z+]?", "");
        r = r.replace("@", "");
        // Also strip accidental literal standalone BD / BC / BX / BB tags if present
        r = r.replaceAll("\\b(BD|BC|BX|BB)\\b", "");
        // Restore line breaks encoded by native side and collapse extra spaces
        r = r.replace("\\n", "\n");
        r = r.replaceAll("[ \\t]{2,}", " ").trim();
        return r;
    }

    private final Runnable pollTask = new Runnable() {
        @Override public void run() {
            try {
                String raw = GameActivity.nativeArabicText();
                if (raw != null && !raw.equals(lastRaw)) {
                    lastRaw = raw;
                    items.clear();
                    if (!raw.isEmpty()) {
                        String[] lines = raw.split("\n");
                        for (String ln : lines) {
                            if (ln == null || ln.isEmpty()) continue;
                            String[] p = ln.split("\\|", 4);
                            if (p.length == 4) {
                                float fx = Float.parseFloat(p[0]);
                                float fy = Float.parseFloat(p[1]);
                                float sp = Float.parseFloat(p[2]);
                                String txt = cleanControlCodes(p[3]);
                                if (!txt.isEmpty()) items.add(new Item(fx, fy, sp, txt));
                            } else {
                                String txt = cleanControlCodes(ln);
                                if (!txt.isEmpty()) items.add(new Item(0.50f, 0.92f, 17f, txt));
                            }
                        }
                    }
                    invalidate();
                }
            } catch (Throwable ignored) {}
            postDelayed(this, 60);
        }
    };

    @Override protected void onDraw(Canvas cv) {
        int W = getWidth(), H = getHeight();
        if (W <= 0 || H <= 0 || items.isEmpty()) return;
        for (Item it : items) {
            try {
                float px = TypedValue.applyDimension(
                    TypedValue.COMPLEX_UNIT_SP, it.sp, getResources().getDisplayMetrics());
                paint.setTextSize(px);
                int maxW = Math.max(120, (int) (W * 0.78f));
                StaticLayout sl = StaticLayout.Builder
                    .obtain(it.text, 0, it.text.length(), paint, maxW)
                    .setAlignment(Layout.Alignment.ALIGN_CENTER)
                    .setTextDirection(TextDirectionHeuristics.RTL)
                    .setLineSpacing(2f, 1.05f)
                    .setIncludePad(false)
                    .build();
                cv.save();
                cv.translate(W * it.x - maxW / 2f, H * it.y - sl.getHeight() / 2f);
                sl.draw(cv);
                cv.restore();
            } catch (Throwable ignored) {}
        }
    }

    static void showText(final String s) {
        final ArabicTextOverlay v = inst;
        if (v == null) return;
        v.post(() -> {
            v.items.clear();
            String txt = cleanControlCodes(s);
            if (!txt.isEmpty()) v.items.add(new Item(0.50f, 0.85f, 18f, txt));
            v.invalidate();
        });
    }

    static FrameLayout.LayoutParams params() {
        return new FrameLayout.LayoutParams(
            FrameLayout.LayoutParams.MATCH_PARENT,
            FrameLayout.LayoutParams.MATCH_PARENT);
    }
}

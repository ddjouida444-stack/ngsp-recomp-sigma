package com.luisxl.sfxt;

import android.graphics.Bitmap;
import android.graphics.BlurMaskFilter;
import android.graphics.Canvas;
import android.graphics.LinearGradient;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.RadialGradient;
import android.graphics.RectF;
import android.graphics.Shader;
import android.graphics.Typeface;

// Controles de jogo de luta: bolhas de vidro escuro com aro metálico e o golpe escrito em itálico (LP, MP, HP...),
// e o direcional octogonal de oito setores. O apertado acende em laranja.
final class DesenhoLuta {
    private DesenhoLuta() {}

    // As imagens prontas (tools/gera_botoes_luta.py -> assets/luta): vidro, cromo e relevo renderizados no PC.
    // Sem elas (ou se falharem), o desenho simples de Canvas abaixo.
    private static android.content.res.AssetManager assets;

    static void iniciar(android.content.Context ctx) { assets = ctx.getAssets(); }

    private static Bitmap pronta(String nome, float r) {
        if (assets == null) return null;
        try (java.io.InputStream in = assets.open("luta/" + nome + ".png")) {
            Bitmap b = android.graphics.BitmapFactory.decodeStream(in);
            if (b == null) return null;
            int lado = Math.max(1, (int) Math.ceil(2 * (r + folga(r))));
            Bitmap e = Bitmap.createScaledBitmap(b, lado, lado, true);
            if (e != b) b.recycle();
            return e;
        } catch (java.io.IOException ex) {
            return null;
        }
    }

    private static final int LARANJA = 0xFFFF8A2A;

    private static Paint p() { return new Paint(Paint.ANTI_ALIAS_FLAG | Paint.FILTER_BITMAP_FLAG); }

    static float folga(float r) { return r * 0.35f; }

    private static Bitmap novo(float r) {
        int lado = (int) Math.ceil(2 * (r + folga(r)));
        return Bitmap.createBitmap(Math.max(1, lado), Math.max(1, lado), Bitmap.Config.ARGB_8888);
    }

    // bolha: sombra, corpo de vidro escuro, aro de metal claro em cima e escuro embaixo, reflexo no alto, rótulo
    static Bitmap botao(float r, String texto, boolean apertado) {
        Bitmap pr = texto == null ? null : pronta(texto.toLowerCase(java.util.Locale.ROOT) + (apertado ? "_1" : "_0"), r);
        if (pr != null) return pr;
        Bitmap b = novo(r);
        Canvas c = new Canvas(b);
        float cx = b.getWidth() / 2f, cy = b.getHeight() / 2f;
        Paint s = p();
        s.setColor(0x80000000);
        s.setMaskFilter(new BlurMaskFilter(r * 0.14f, BlurMaskFilter.Blur.NORMAL));
        c.drawCircle(cx, cy + r * 0.07f, r, s);
        if (apertado) {
            Paint g = p();
            g.setShader(new RadialGradient(cx, cy, r * 1.32f, 0xC0FF8A2A, 0x00FF8A2A, Shader.TileMode.CLAMP));
            c.drawCircle(cx, cy, r * 1.32f, g);
        }
        Paint corpo = p();
        corpo.setShader(new RadialGradient(cx, cy - r * 0.35f, r * 1.25f,
                apertado ? new int[]{0xE0A0603A, 0xE0402418, 0xF0140C08} : new int[]{0xB0707078, 0xB0303038, 0xD0101014},
                new float[]{0f, 0.6f, 1f}, Shader.TileMode.CLAMP));
        c.drawCircle(cx, cy, r * 0.94f, corpo);
        Paint aro = p();
        aro.setStyle(Paint.Style.STROKE);
        aro.setStrokeWidth(r * 0.1f);
        aro.setShader(new LinearGradient(cx, cy - r, cx, cy + r,
                apertado ? new int[]{0xFFFFE0B0, 0xFFFF8A2A, 0xFF6A3010} : new int[]{0xFFE6E6EC, 0xFF8A8A94, 0xFF2A2A30},
                new float[]{0f, 0.5f, 1f}, Shader.TileMode.CLAMP));
        c.drawCircle(cx, cy, r * 0.94f, aro);
        Paint fio = p(); // fio escuro por dentro do aro
        fio.setStyle(Paint.Style.STROKE);
        fio.setStrokeWidth(r * 0.03f);
        fio.setColor(0x90000000);
        c.drawCircle(cx, cy, r * 0.86f, fio);
        Paint brilho = p(); // reflexo de vidro no alto
        brilho.setShader(new LinearGradient(cx, cy - r * 0.82f, cx, cy - r * 0.1f, 0x60FFFFFF, 0x00FFFFFF, Shader.TileMode.CLAMP));
        c.drawOval(new RectF(cx - r * 0.62f, cy - r * 0.82f, cx + r * 0.62f, cy - r * 0.08f), brilho);
        if (texto != null && !texto.isEmpty()) {
            Paint t = p();
            t.setTypeface(Typeface.create(Typeface.SANS_SERIF, Typeface.BOLD_ITALIC));
            t.setTextAlign(Paint.Align.CENTER);
            float tam = r * (texto.length() <= 2 ? 0.66f : 0.5f);
            t.setTextSize(tam);
            Paint.FontMetrics fm = t.getFontMetrics();
            float base = cy - (fm.ascent + fm.descent) / 2f;
            t.setStyle(Paint.Style.STROKE); // contorno escuro: o texto lê em cima de qualquer cena
            t.setStrokeWidth(r * 0.09f);
            t.setStrokeJoin(Paint.Join.ROUND);
            t.setColor(0xD0101014);
            c.drawText(texto, cx, base, t);
            t.setStyle(Paint.Style.FILL);
            t.setShader(new LinearGradient(cx, base + fm.ascent, cx, base, apertado ? 0xFFFFFFFF : 0xFFF4F4F8,
                    apertado ? 0xFFFFD8A8 : 0xFFA8A8B4, Shader.TileMode.CLAMP));
            c.drawText(texto, cx, base, t);
        }
        return b;
    }

    // octógono: setor -1 = nenhum aceso; 0 cima, 1 cima-direita, 2 direita ... 7 cima-esquerda (sentido horário)
    static Bitmap direcional(float r, int setor) {
        Bitmap pr = pronta(setor < 0 ? "dpad" : "dpad_" + setor, r);
        if (pr != null) return pr;
        Bitmap b = novo(r);
        Canvas c = new Canvas(b);
        float cx = b.getWidth() / 2f, cy = b.getHeight() / 2f;
        if (setor < 0) {
            Paint s = p();
            s.setColor(0x80000000);
            s.setMaskFilter(new BlurMaskFilter(r * 0.1f, BlurMaskFilter.Blur.NORMAL));
            c.drawPath(octogono(cx, cy + r * 0.05f, r), s);
            Paint corpo = p();
            corpo.setShader(new RadialGradient(cx, cy - r * 0.3f, r * 1.2f, new int[]{0xA0606068, 0xB0282830, 0xC8101014},
                    new float[]{0f, 0.6f, 1f}, Shader.TileMode.CLAMP));
            c.drawPath(octogono(cx, cy, r), corpo);
            Paint aro = p();
            aro.setStyle(Paint.Style.STROKE);
            aro.setStrokeWidth(r * 0.05f);
            aro.setShader(new LinearGradient(cx, cy - r, cx, cy + r, new int[]{0xFFE0E0E8, 0xFF7A7A84, 0xFF2A2A30},
                    new float[]{0f, 0.5f, 1f}, Shader.TileMode.CLAMP));
            c.drawPath(octogono(cx, cy, r), aro);
            Paint div = p(); // divisões entre os oito setores
            div.setStyle(Paint.Style.STROKE);
            div.setStrokeWidth(r * 0.025f);
            div.setColor(0x70000000);
            for (int i = 0; i < 8; i++) {
                double a = Math.toRadians(-90 + 22.5 + 45 * i);
                c.drawLine(cx + (float) Math.cos(a) * r * 0.3f, cy + (float) Math.sin(a) * r * 0.3f,
                        cx + (float) Math.cos(a) * r * 0.9f, cy + (float) Math.sin(a) * r * 0.9f, div);
            }
            Paint seta = p(); // setas nas quatro direções principais
            seta.setColor(0xC8E8E8F0);
            for (int i = 0; i < 4; i++) {
                double a = Math.toRadians(-90 + 90 * i);
                float px = cx + (float) Math.cos(a) * r * 0.66f, py = cy + (float) Math.sin(a) * r * 0.66f, t = r * 0.13f;
                Path tri = new Path();
                tri.moveTo(px + (float) Math.cos(a) * t, py + (float) Math.sin(a) * t);
                tri.lineTo(px + (float) Math.cos(a + 2.2) * t, py + (float) Math.sin(a + 2.2) * t);
                tri.lineTo(px + (float) Math.cos(a - 2.2) * t, py + (float) Math.sin(a - 2.2) * t);
                tri.close();
                c.drawPath(tri, seta);
            }
            Paint meio = p(); // pino do meio
            meio.setShader(new RadialGradient(cx, cy - r * 0.05f, r * 0.2f, 0xFF9A9AA4, 0xFF2A2A30, Shader.TileMode.CLAMP));
            c.drawCircle(cx, cy, r * 0.17f, meio);
            return b;
        }
        // setor aceso: fatia de 45 graus em laranja translúcido com brilho
        Path fatia = new Path();
        double a0 = Math.toRadians(-90 - 22.5 + 45 * setor), a1 = a0 + Math.toRadians(45);
        fatia.moveTo(cx + (float) Math.cos(a0) * r * 0.24f, cy + (float) Math.sin(a0) * r * 0.24f);
        fatia.lineTo(cx + (float) Math.cos(a0) * r * 0.92f, cy + (float) Math.sin(a0) * r * 0.92f);
        fatia.lineTo(cx + (float) Math.cos(a1) * r * 0.92f, cy + (float) Math.sin(a1) * r * 0.92f);
        fatia.lineTo(cx + (float) Math.cos(a1) * r * 0.24f, cy + (float) Math.sin(a1) * r * 0.24f);
        fatia.close();
        Paint g = p();
        g.setColor(0xB0FF8A2A);
        g.setMaskFilter(new BlurMaskFilter(r * 0.08f, BlurMaskFilter.Blur.SOLID));
        c.drawPath(fatia, g);
        return b;
    }

    private static Path octogono(float cx, float cy, float r) {
        Path o = new Path();
        for (int i = 0; i < 8; i++) {
            double a = Math.toRadians(-90 + 22.5 + 45 * i);
            float x = cx + (float) Math.cos(a) * r, y = cy + (float) Math.sin(a) * r;
            if (i == 0) o.moveTo(x, y);
            else o.lineTo(x, y);
        }
        o.close();
        return o;
    }
}

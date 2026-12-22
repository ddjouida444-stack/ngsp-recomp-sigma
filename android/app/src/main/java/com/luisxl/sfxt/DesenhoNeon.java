package com.luisxl.sfxt;

import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.LinearGradient;
import android.graphics.Matrix;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.RadialGradient;
import android.graphics.RectF;
import android.graphics.Shader;
import android.graphics.SweepGradient;
import android.graphics.Typeface;

// Visual "Neon" dos controles de luta, desenhado a cada quadro (para animar):
//  - botões de golpe isométricos: cilindro com parede lateral, face de vidro colorida (fraco azul, médio roxo,
//    forte vermelho), aro de luz, reflexo e o golpe em itálico; ao apertar a face afunda na parede, acende e solta
//    uma onda de luz; ao soltar volta com um pequeno quique.
//  - analógico neon: aro em degradê ciano -> roxo que gira devagar enquanto é usado, topo escuro brilhante.
//  - cruz: quatro braços de vidro escuro com contorno neon; o braço apertado acende.
// Só gradientes (sem BlurMaskFilter): roda acelerado por hardware em qualquer aparelho.
final class DesenhoNeon {
    private DesenhoNeon() {}

    interface Pintura { void em(Canvas c, float cx, float cy); }

    // desenha numa imagem quadrada de lado 2*meia com o centro no meio (para colar girando/escalando a cada quadro)
    static Bitmap imagem(float meia, Pintura p) {
        int lado = Math.max(2, Math.round(meia * 2));
        Bitmap b = Bitmap.createBitmap(lado, lado, Bitmap.Config.ARGB_8888);
        p.em(new Canvas(b), lado / 2f, lado / 2f);
        return b;
    }

    // cor principal e cor clara de cada golpe
    static int[] cores(String rotulo) {
        if (rotulo == null) return new int[]{0xFF6B7CFF, 0xFFB9C2FF};
        switch (rotulo) {
            case "LP": case "LK": return new int[]{0xFF1E7BFF, 0xFF8EC8FF};
            case "MP": case "MK": return new int[]{0xFF9B30FF, 0xFFD9A8FF};
            case "HP": case "HK": return new int[]{0xFFFF2A4D, 0xFFFFA3B1};
            default: return new int[]{0xFF4A5068, 0xFFC5CBE0}; // atalhos (3P, TAG, 3K) e utilitários
        }
    }

    private static final Paint P = new Paint(Paint.ANTI_ALIAS_FLAG);
    private static final Paint T = new Paint(Paint.ANTI_ALIAS_FLAG);
    private static final RectF R = new RectF();
    private static final Path CAM = new Path();
    private static final Typeface ITALICO = Typeface.create(Typeface.SANS_SERIF, Typeface.BOLD_ITALIC);

    private static int alfa(int cor, float a) {
        int x = Math.max(0, Math.min(255, Math.round(((cor >>> 24) & 0xFF) * a)));
        return (cor & 0x00FFFFFF) | (x << 24);
    }

    private static int mistura(int a, int b, float t) {
        int ar = (a >> 16) & 0xFF, ag = (a >> 8) & 0xFF, ab = a & 0xFF, br = (b >> 16) & 0xFF, bg = (b >> 8) & 0xFF, bb = b & 0xFF;
        return 0xFF000000 | (Math.round(ar + (br - ar) * t) << 16) | (Math.round(ag + (bg - ag) * t) << 8) | Math.round(ab + (bb - ab) * t);
    }

    // halo de luz: anel radial suave em volta de (cx, cy)
    private static void halo(Canvas c, float cx, float cy, float r0, float r1, int cor, float a) {
        if (a <= 0.01f || r1 <= r0) return;
        float k = r0 / r1;
        P.reset();
        P.setAntiAlias(true);
        P.setShader(new RadialGradient(cx, cy, r1, new int[]{alfa(cor, 0), alfa(cor, 0.55f * a), alfa(cor, 0)},
                new float[]{Math.max(0, k - 0.02f), Math.min(0.999f, k + (1 - k) * 0.25f), 1f}, Shader.TileMode.CLAMP));
        c.drawCircle(cx, cy, r1, P);
        P.setShader(null);
    }

    // Botão isométrico. afundar 0 (solto) .. 1 (no fundo); luz 0..1 (aceso ao apertar); onda 0..1 (progresso da onda,
    // <0 = sem onda); a = opacidade geral.
    static void botao(Canvas c, float cx, float cy, float r, String rotulo, float afundar, float luz, float onda, float a) {
        int[] k = cores(rotulo);
        int cor = k[0], clara = k[1];
        boolean atalho = rotulo != null && rotulo.length() > 2; // 3P, TAG, 3K: mais discretos
        float alt = r * 0.30f;                  // altura da parede (a "espessura" isométrica)
        float ry = r * 0.86f;                   // a face vista de cima e um pouco de frente: elipse achatada
        float topo = cy - alt * 0.5f + alt * afundar;
        float base = cy + alt * 0.5f;

        // sombra no chão
        P.reset();
        P.setAntiAlias(true);
        P.setShader(new RadialGradient(cx, base + ry * 0.15f, r * 1.25f, new int[]{alfa(0xFF000000, 0.55f * a), 0}, null, Shader.TileMode.CLAMP));
        R.set(cx - r * 1.25f, base - ry * 0.75f, cx + r * 1.25f, base + ry * 1.05f);
        c.drawOval(R, P);

        // halo neon (mais forte aceso)
        halo(c, cx, (topo + base) / 2, r * 0.9f, r * 1.55f, cor, a * (atalho ? 0.25f + 0.6f * luz : 0.45f + 0.55f * luz));

        // parede lateral: elipse de baixo + retângulo até a face, em degradê escuro da cor
        P.reset();
        P.setAntiAlias(true);
        int escura = mistura(cor, 0xFF05060A, atalho ? 0.75f : 0.62f), maisEscura = mistura(cor, 0xFF000000, 0.85f);
        P.setShader(new LinearGradient(cx - r, 0, cx + r, 0, new int[]{alfa(maisEscura, a), alfa(escura, a), alfa(maisEscura, a)}, null, Shader.TileMode.CLAMP));
        CAM.reset();
        R.set(cx - r, base - ry, cx + r, base + ry);
        CAM.addOval(R, Path.Direction.CW);
        CAM.addRect(cx - r, topo, cx + r, base, Path.Direction.CW);
        c.drawPath(CAM, P);
        // fio de luz na borda de baixo da parede
        P.setShader(null);
        P.setStyle(Paint.Style.STROKE);
        P.setStrokeWidth(Math.max(1f, r * 0.04f));
        P.setColor(alfa(cor, a * (0.55f + 0.45f * luz)));
        R.set(cx - r, base - ry, cx + r, base + ry);
        c.drawArc(R, 10, 160, false, P);
        P.setStyle(Paint.Style.FILL);

        // face de vidro
        float ilum = atalho ? 0.25f + 0.5f * luz : 0.55f + 0.45f * luz;
        int centro = mistura(mistura(cor, 0xFF000000, 0.35f), clara, 0.25f * luz);
        P.setShader(new RadialGradient(cx - r * 0.28f, topo - ry * 0.35f, r * 1.4f,
                new int[]{alfa(mistura(clara, 0xFFFFFFFF, 0.2f * luz), a * ilum), alfa(centro, a), alfa(mistura(cor, 0xFF000000, 0.8f), a)},
                new float[]{0f, 0.45f, 1f}, Shader.TileMode.CLAMP));
        R.set(cx - r, topo - ry, cx + r, topo + ry);
        c.drawOval(R, P);
        P.setShader(null);

        // aro de luz da face
        P.setStyle(Paint.Style.STROKE);
        P.setStrokeWidth(Math.max(1.2f, r * 0.07f));
        P.setShader(new LinearGradient(0, topo - ry, 0, topo + ry, new int[]{alfa(clara, a), alfa(cor, a * 0.9f), alfa(mistura(cor, 0xFF000000, 0.5f), a)}, null, Shader.TileMode.CLAMP));
        R.set(cx - r * 0.965f, topo - ry * 0.965f, cx + r * 0.965f, topo + ry * 0.965f);
        c.drawOval(R, P);
        P.setShader(null);
        P.setStyle(Paint.Style.FILL);

        // reflexo de vidro no alto
        P.setShader(new LinearGradient(0, topo - ry * 0.85f, 0, topo - ry * 0.05f, alfa(0xFFFFFFFF, a * (0.40f + 0.25f * luz)), 0x00FFFFFF, Shader.TileMode.CLAMP));
        R.set(cx - r * 0.66f, topo - ry * 0.84f, cx + r * 0.66f, topo - ry * 0.02f);
        c.drawOval(R, P);
        P.setShader(null);

        // golpe em itálico, com brilho da cor
        if (rotulo != null) {
            T.reset();
            T.setAntiAlias(true);
            T.setTypeface(ITALICO);
            T.setTextAlign(Paint.Align.CENTER);
            T.setTextSize(r * (atalho ? 0.62f : 0.78f));
            T.setTextSkewX(-0.12f);
            T.setColor(alfa(0xFFFFFFFF, a));
            T.setShadowLayer(r * (0.18f + 0.22f * luz), 0, 0, alfa(clara, a));
            float ty = topo + T.getTextSize() * 0.36f;
            c.drawText(rotulo, cx, ty, T);
            T.clearShadowLayer();
        }

        // onda de luz que sai ao apertar
        if (onda >= 0 && onda < 1) {
            float e = 1 - (1 - onda) * (1 - onda);
            P.setStyle(Paint.Style.STROKE);
            P.setStrokeWidth(r * 0.12f * (1 - onda));
            P.setColor(alfa(clara, a * 0.85f * (1 - onda)));
            float rr = r * (1.0f + 0.75f * e);
            R.set(cx - rr, topo - rr * (ry / r), cx + rr, topo + rr * (ry / r));
            c.drawOval(R, P);
            P.setStyle(Paint.Style.FILL);
        }
    }

    // ---------------------------------------------------------------- analógico neon
    static final int CIANO = 0xFF22E1FF, AZUL = 0xFF3D6BFF, ROXO = 0xFF9C3DFF, MAGENTA = 0xFFE040FB;

    // base: disco escuro, setas, aro em degradê que gira (giro em graus) e halo; ativo 0..1 = em uso
    static void baseAnalogico(Canvas c, float cx, float cy, float r, float giro, float ativo, float a) {
        baseAnalogico(c, cx, cy, r, ativo, a);
        aro(c, cx, cy, r, giro, a);
    }
    // só o aro neon (gira por cima da base)
    static void aro(Canvas c, float cx, float cy, float r, float giro, float a) {
        P.reset();
        P.setAntiAlias(true);
        P.setStyle(Paint.Style.STROKE);
        SweepGradient sg = new SweepGradient(cx, cy, new int[]{CIANO, AZUL, ROXO, MAGENTA, ROXO, AZUL, CIANO}, null);
        Matrix m = new Matrix();
        m.setRotate(giro, cx, cy);
        sg.setLocalMatrix(m);
        P.setShader(sg);
        P.setAlpha(Math.round(255 * a));
        P.setStrokeWidth(r * 0.075f);
        c.drawCircle(cx, cy, r * 0.95f, P);
        P.setShader(null);
        P.setStyle(Paint.Style.FILL);
    }
    // a base sem o aro: halo, disco escuro, anel interno e setas
    static void baseAnalogico(Canvas c, float cx, float cy, float r, float ativo, float a) {
        halo(c, cx, cy, r * 0.92f, r * 1.32f, ROXO, a * (0.45f + 0.5f * ativo));
        P.reset();
        P.setAntiAlias(true);
        P.setShader(new RadialGradient(cx, cy - r * 0.2f, r, new int[]{alfa(0xFF1A1D2E, a * 0.92f), alfa(0xFF0B0C14, a * 0.92f)}, null, Shader.TileMode.CLAMP));
        c.drawCircle(cx, cy, r, P);
        P.setShader(null);
        // anel interno fino
        P.setStyle(Paint.Style.STROKE);
        P.setStrokeWidth(Math.max(1f, r * 0.015f));
        P.setColor(alfa(0xFF8C9BFF, a * 0.25f));
        c.drawCircle(cx, cy, r * 0.62f, P);
        P.setStyle(Paint.Style.FILL);
        // setas nas quatro direções
        P.setColor(alfa(0xFFAFC0FF, a * (0.35f + 0.3f * ativo)));
        for (int i = 0; i < 4; i++) {
            c.save();
            c.rotate(90 * i, cx, cy);
            CAM.reset();
            float y = cy - r * 0.80f, s = r * 0.075f;
            CAM.moveTo(cx, y - s);
            CAM.lineTo(cx + s * 1.2f, y + s * 0.7f);
            CAM.lineTo(cx - s * 1.2f, y + s * 0.7f);
            CAM.close();
            c.drawPath(CAM, P);
            c.restore();
        }
    }

    // topo do analógico: esfera escura com aro claro; preso acende em ciano
    static void topoAnalogico(Canvas c, float cx, float cy, float r, boolean preso, float a) {
        P.reset();
        P.setAntiAlias(true);
        P.setShader(new RadialGradient(cx, cy + r * 0.35f, r * 1.2f, new int[]{alfa(0xFF000000, 0.5f * a), 0}, null, Shader.TileMode.CLAMP));
        c.drawCircle(cx, cy + r * 0.18f, r * 1.15f, P);
        if (preso) halo(c, cx, cy, r * 0.85f, r * 1.45f, CIANO, a);
        P.setShader(new RadialGradient(cx - r * 0.3f, cy - r * 0.35f, r * 1.3f,
                new int[]{alfa(0xFF4A5070, a), alfa(0xFF1B1E2C, a), alfa(0xFF07080D, a)}, new float[]{0, 0.5f, 1}, Shader.TileMode.CLAMP));
        c.drawCircle(cx, cy, r, P);
        P.setShader(null);
        P.setStyle(Paint.Style.STROKE);
        P.setStrokeWidth(Math.max(1.2f, r * 0.08f));
        P.setShader(new LinearGradient(0, cy - r, 0, cy + r, alfa(preso ? CIANO : 0xFF9AA6D6, a), alfa(preso ? ROXO : 0xFF2A2F45, a), Shader.TileMode.CLAMP));
        c.drawCircle(cx, cy, r * 0.96f, P);
        P.setShader(null);
        P.setStyle(Paint.Style.FILL);
        P.setShader(new LinearGradient(0, cy - r * 0.9f, 0, cy, alfa(0xFFFFFFFF, a * 0.28f), 0x00FFFFFF, Shader.TileMode.CLAMP));
        R.set(cx - r * 0.6f, cy - r * 0.88f, cx + r * 0.6f, cy - r * 0.05f);
        c.drawOval(R, P);
        P.setShader(null);
    }

    // ---------------------------------------------------------------- cruz
    // bracos: 1 cima, 2 direita, 4 baixo, 8 esquerda (diagonal acende dois)
    static void cruz(Canvas c, float cx, float cy, float r, int bracos, float a) {
        halo(c, cx, cy, r * 0.7f, r * 1.25f, ROXO, a * 0.4f);
        float w = r * 0.40f, cant = w * 0.28f;
        for (int i = 0; i < 4; i++) {
            boolean aceso = (bracos & (1 << i)) != 0;
            c.save();
            c.rotate(90 * i, cx, cy);
            R.set(cx - w / 2, cy - r, cx + w / 2, cy - w * 0.45f);
            P.reset();
            P.setAntiAlias(true);
            if (aceso) {
                P.setShader(new LinearGradient(0, R.top, 0, R.bottom, alfa(CIANO, a), alfa(ROXO, a), Shader.TileMode.CLAMP));
            } else {
                P.setShader(new LinearGradient(0, R.top, 0, R.bottom, alfa(0xFF23273A, a * 0.92f), alfa(0xFF0E1018, a * 0.92f), Shader.TileMode.CLAMP));
            }
            c.drawRoundRect(R, cant, cant, P);
            P.setShader(null);
            P.setStyle(Paint.Style.STROKE);
            P.setStrokeWidth(Math.max(1f, r * 0.03f));
            P.setColor(alfa(aceso ? 0xFFFFFFFF : 0xFF7C8CFF, a * (aceso ? 0.9f : 0.6f)));
            c.drawRoundRect(R, cant, cant, P);
            P.setStyle(Paint.Style.FILL);
            // seta
            P.setColor(alfa(aceso ? 0xFFFFFFFF : 0xFFAFC0FF, a * (aceso ? 1f : 0.55f)));
            CAM.reset();
            float y = cy - r * 0.72f, s = w * 0.22f;
            CAM.moveTo(cx, y - s);
            CAM.lineTo(cx + s * 1.2f, y + s * 0.8f);
            CAM.lineTo(cx - s * 1.2f, y + s * 0.8f);
            CAM.close();
            c.drawPath(CAM, P);
            c.restore();
        }
        // miolo
        P.reset();
        P.setAntiAlias(true);
        P.setShader(new RadialGradient(cx, cy - w * 0.2f, w * 0.75f, new int[]{alfa(0xFF2B3047, a), alfa(0xFF0C0E16, a)}, null, Shader.TileMode.CLAMP));
        R.set(cx - w / 2, cy - w / 2, cx + w / 2, cy + w / 2);
        c.drawRect(R, P);
        P.setShader(null);
        P.setColor(alfa(0xFF7C8CFF, a * 0.45f));
        c.drawCircle(cx, cy, w * 0.16f, P);
    }

    // botão redondo pequeno de sistema (voltar, START...) no mesmo estilo, com um texto ou um símbolo
    static void utilitario(Canvas c, float cx, float cy, float r, String texto, boolean preso, float a) {
        halo(c, cx, cy, r * 0.85f, r * 1.4f, preso ? CIANO : ROXO, a * (preso ? 0.9f : 0.35f));
        P.reset();
        P.setAntiAlias(true);
        P.setShader(new RadialGradient(cx - r * 0.3f, cy - r * 0.35f, r * 1.3f, new int[]{alfa(0xFF3A4060, a), alfa(0xFF121522, a), alfa(0xFF06070C, a)}, new float[]{0, 0.55f, 1}, Shader.TileMode.CLAMP));
        c.drawCircle(cx, cy, r, P);
        P.setShader(null);
        P.setStyle(Paint.Style.STROKE);
        P.setStrokeWidth(Math.max(1f, r * 0.07f));
        P.setShader(new SweepGradient(cx, cy, new int[]{CIANO, ROXO, MAGENTA, ROXO, CIANO}, null));
        P.setAlpha(Math.round(255 * a * (preso ? 1f : 0.75f)));
        c.drawCircle(cx, cy, r * 0.95f, P);
        P.setShader(null);
        P.setStyle(Paint.Style.FILL);
        if (texto != null) {
            T.reset();
            T.setAntiAlias(true);
            T.setTypeface(ITALICO);
            T.setTextAlign(Paint.Align.CENTER);
            T.setTextSize(r * (texto.length() > 3 ? 0.42f : 0.6f));
            T.setColor(alfa(0xFFFFFFFF, a));
            T.setShadowLayer(r * 0.2f, 0, 0, alfa(CIANO, a));
            c.drawText(texto, cx, cy + T.getTextSize() * 0.36f, T);
            T.clearShadowLayer();
        }
    }
}

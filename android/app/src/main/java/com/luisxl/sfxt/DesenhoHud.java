package com.luisxl.sfxt;

import android.graphics.BlurMaskFilter;
import android.graphics.Canvas;
import android.graphics.LinearGradient;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.Shader;

// Visual "HUD" dos controles de toque, na linguagem do HUD da luta do SFxT (forma e cores próprias; nada do jogo):
// placa chanfrada e inclinada como as barras de vida, aro cromado, vão escuro, miolo azul-marinho com reflexo cortado
// na diagonal; cor pela intensidade (fraco ciano, médio dourado, forte vermelho; 3P/3K prateado) nas marcas de força
// inclinadas e no botão apertado; texto grosso, inclinado e com contorno.
// Apertado: a placa enche da cor do golpe e brilha em volta (como a barra cheia). Desenhado uma vez em bitmaps
// (DesenhoNeon.imagem) e colado com a animação do Neon no ControlesView.
final class DesenhoHud {
    private DesenhoHud() {}

    static final int FRACO = 0, MEDIO = 1, FORTE = 2, BRANCO = 3;
    // claro, meio, escuro de cada cor de intensidade
    private static final int[][] COR = {{0xFFC8FBFF, 0xFF3FDCFF, 0xFF0A7FD0}, {0xFFFFF3A8, 0xFFFFD21A, 0xFFD98A00},
            {0xFFFFC2B8, 0xFFFF3B2A, 0xFFA80F08}, {0xFFFFFFFF, 0xFFE4E9F2, 0xFF9AA3B5}};
    private static final int MARINHO_1 = 0xFF2A3F9E, MARINHO_2 = 0xFF142468, MARINHO_3 = 0xFF070D2E, VAO = 0xFF070B1A,
            TINTA = 0xFF0A1030, CONTORNO = 0xFF050916;

    // a intensidade pela primeira letra (L, M, H); TAG = MP+MK (médio); 3P/3K = as três forças (prateado)
    static int nivelDe(String rotulo) {
        if (rotulo == null || rotulo.isEmpty()) return BRANCO;
        if (rotulo.equals("TAG")) return MEDIO;
        switch (rotulo.charAt(0)) {
            case 'L': return FRACO;
            case 'M': return MEDIO;
            case 'H': return FORTE;
            default: return BRANCO;
        }
    }

    static int forcaDe(String rotulo) {
        if (rotulo == null || rotulo.length() != 2) return 0;
        switch (rotulo.charAt(0)) {
            case 'L': return 1;
            case 'M': return 2;
            case 'H': return 3;
            default: return 0;
        }
    }

    static int corDestaque(String rotulo) { return COR[nivelDe(rotulo)][1]; }

    // octógono chanfrado (largura 2*la, altura 2*al) inclinado em x por sk, encolhido de "dentro"
    private static Path placa(float x, float y, float la, float al, float chanfro, float sk, float dentro) {
        float w = la - dentro, h = al - dentro, ch = Math.max(0.5f, chanfro - dentro * 0.45f);
        float[][] p = {{-w + ch, -h}, {w - ch, -h}, {w, -h + ch}, {w, h - ch}, {w - ch, h}, {-w + ch, h}, {-w, h - ch}, {-w, -h + ch}};
        Path c = new Path();
        for (int i = 0; i < p.length; i++) {
            float X = x + p[i][0] + sk * p[i][1], Y = y + p[i][1];
            if (i == 0) c.moveTo(X, Y);
            else c.lineTo(X, Y);
        }
        c.close();
        return c;
    }

    private static Paint pincel() {
        Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
        p.setDither(true);
        return p;
    }

    // a placa completa: sombra, brilho (apertado), aro cromado, vão, miolo, fio de luz e reflexo
    private static void corpo(Canvas c, float x, float y, float la, float al, float chanfro, float sk, float r, int tipo, boolean preso) {
        int[] a = COR[tipo];
        Paint p = pincel();
        // sombra de contato
        p.setColor(0xA6000000);
        p.setMaskFilter(new BlurMaskFilter(r * 0.18f, BlurMaskFilter.Blur.NORMAL));
        c.drawPath(placa(x, y + r * 0.12f, la, al, chanfro, sk, 0), p);
        p.setMaskFilter(null);
        if (preso) { // brilho da cor em volta
            p.setColor(a[1]);
            p.setMaskFilter(new BlurMaskFilter(r * 0.38f, BlurMaskFilter.Blur.OUTER));
            c.drawPath(placa(x, y, la, al, chanfro, sk, 0), p);
            p.setMaskFilter(null);
        }
        // aro cromado
        p.setShader(new LinearGradient(0, y - al, 0, y + al, new int[]{0xFFFBFDFF, 0xFFC3CAD6, 0xFF6D7685, 0xFFAEB6C3, 0xFF2A2F39},
                new float[]{0f, 0.32f, 0.5f, 0.68f, 1f}, Shader.TileMode.CLAMP));
        c.drawPath(placa(x, y, la, al, chanfro, sk, 0), p);
        p.setShader(null);
        // vão escuro
        p.setColor(VAO);
        c.drawPath(placa(x, y, la, al, chanfro, sk, r * 0.085f), p);
        // miolo
        Path miolo = placa(x, y, la, al, chanfro, sk, r * 0.14f);
        if (preso) p.setShader(new LinearGradient(0, y - al, 0, y + al, new int[]{a[0], a[1], a[2]}, new float[]{0f, 0.55f, 1f}, Shader.TileMode.CLAMP));
        else p.setShader(new LinearGradient(0, y - al, 0, y + al, new int[]{MARINHO_1, MARINHO_2, MARINHO_3}, new float[]{0f, 0.5f, 1f}, Shader.TileMode.CLAMP));
        c.drawPath(miolo, p);
        p.setShader(null);
        c.save();
        c.clipPath(miolo);
        // fio de luz da cor do golpe por dentro
        Paint f = pincel();
        f.setStyle(Paint.Style.STROKE);
        f.setStrokeWidth(r * 0.07f);
        f.setColor(preso ? 0x8CFFFFFF : (a[1] & 0x00FFFFFF) | 0x66000000);
        c.drawPath(miolo, f);
        // reflexo cortado na diagonal (o corte inclinado das barras do HUD)
        Path ref = new Path();
        ref.moveTo(x - la * 1.4f, y - al);
        ref.lineTo(x + la * 1.4f, y - al);
        ref.lineTo(x + la * 1.4f, y - al * 0.20f);
        ref.lineTo(x - la * 1.4f, y + al * 0.11f);
        ref.close();
        p.setShader(new LinearGradient(0, y - al, 0, y, 0x57FFFFFF, 0x05FFFFFF, Shader.TileMode.CLAMP));
        c.drawPath(ref, p);
        p.setShader(null);
        c.restore();
    }

    // texto grosso, inclinado e com contorno escuro (claro quando apertado)
    private static void rotulo(Canvas c, float x, float y, float tam, String txt, boolean preso) {
        Paint t = pincel();
        t.setTypeface(Estilo.titulo);
        t.setTextSize(tam);
        t.setTextSkewX(-0.22f);
        t.setTextAlign(Paint.Align.CENTER);
        float base = y + tam * 0.36f;
        t.setStyle(Paint.Style.STROKE);
        t.setStrokeJoin(Paint.Join.ROUND);
        t.setStrokeWidth(tam * 0.22f);
        t.setColor(preso ? 0x8CFFFFFF : CONTORNO);
        c.drawText(txt, x, base, t);
        t.setStyle(Paint.Style.FILL);
        t.setColor(preso ? TINTA : 0xFFFFFFFF);
        c.drawText(txt, x, base, t);
    }

    // botão de golpe (LP..HK) e atalho (3P, TAG, 3K): raio r como os outros visuais
    static void botao(Canvas c, float x, float y, float r, String rot, boolean preso) {
        int tipo = nivelDe(rot), forca = forcaDe(rot);
        float k = preso ? 0.95f : 1f, rr = r * k;
        corpo(c, x, y, rr * 1.04f, rr * 0.90f, rr * 0.34f, -0.20f, rr, tipo, preso);
        if (forca > 0) { // marcas de força: barrinhas inclinadas embaixo
            float e = r < 40 ? 1.35f : 1f, bw = rr * 0.16f * e, bh = rr * 0.11f * e, gap = rr * 0.07f, tot = forca * bw + (forca - 1) * gap;
            Paint p = pincel();
            p.setColor(preso ? TINTA : COR[tipo][1]);
            for (int i = 0; i < forca; i++) {
                float bx = x - tot / 2 + i * (bw + gap) - rr * 0.06f, by = y + rr * 0.50f;
                Path b = new Path();
                b.moveTo(bx + bh * 0.5f, by);
                b.lineTo(bx + bw + bh * 0.5f, by);
                b.lineTo(bx + bw, by + bh);
                b.lineTo(bx, by + bh);
                b.close();
                c.drawPath(b, p);
            }
        }
        float tam = rot.length() > 2 ? rr * 0.50f : rr * 0.62f;
        rotulo(c, x - rr * 0.02f, y - rr * (forca > 0 ? 0.03f : -0.02f), tam, rot, preso);
    }

    // sistema (START, SELECT, ≡, OK, VOLTAR): placa inclinada mais larga, aceso em branco
    static void utilitario(Canvas c, float x, float y, float r, String txt, boolean preso) {
        float k = preso ? 0.95f : 1f, rr = r * k;
        boolean largo = txt.length() > 2;
        float la = largo ? rr * 1.75f : rr * 1.04f, al = largo ? rr * 0.72f : rr * 0.90f;
        corpo(c, x, y, la, al, al * 0.42f, -0.24f, rr, BRANCO, preso);
        if (txt.equals("≡")) { // três traços inclinados
            Paint p = pincel();
            p.setColor(preso ? TINTA : 0xFFFFFFFF);
            p.setStrokeWidth(rr * 0.13f);
            p.setStrokeCap(Paint.Cap.ROUND);
            for (int i = -1; i <= 1; i++) {
                float yy = y + i * rr * 0.26f, d = -0.24f * i * rr * 0.26f;
                c.drawLine(x - rr * 0.36f + d, yy, x + rr * 0.36f + d, yy, p);
            }
            return;
        }
        float tam = largo ? Math.min(rr * 0.62f, la * 1.55f / Math.max(3, txt.length())) : rr * 0.62f;
        rotulo(c, x, y, tam, txt, preso);
    }

    // ---------------------------------------------------------------- direcional
    // base: octógono cromado com o poço marinho e oito marcas inclinadas; ativo = as marcas acendem
    static void base(Canvas c, float x, float y, float r, boolean ativo) {
        corpo(c, x, y, r, r, r * 0.42f, 0f, r, MEDIO, false);
        Paint p = pincel();
        for (int i = 0; i < 8; i++) {
            c.save();
            c.rotate(45 * i, x, y);
            Path m = new Path();
            float w = r * (i % 2 == 0 ? 0.11f : 0.07f), t0 = r * 0.66f, t1 = r * 0.78f;
            m.moveTo(x - w, y - t0);
            m.lineTo(x + w, y - t0);
            m.lineTo(x + w * 0.55f, y - t1);
            m.lineTo(x - w * 0.55f, y - t1);
            m.close();
            p.setColor(ativo ? COR[MEDIO][1] : (i % 2 == 0 ? 0x99FFFFFF : 0x55FFFFFF));
            c.drawPath(m, p);
            c.restore();
        }
    }

    // aro: um anel fino de luz por dentro da base (parado: o octógono girando ficaria estranho)
    static void aro(Canvas c, float x, float y, float r) {
        Paint p = pincel();
        p.setStyle(Paint.Style.STROKE);
        p.setStrokeWidth(Math.max(1f, r * 0.018f));
        p.setColor(0x33FFFFFF);
        c.drawCircle(x, y, r * 0.55f, p);
    }

    // topo: placa chanfrada pequena; apertado enche de dourado
    static void topo(Canvas c, float x, float y, float r, boolean preso) {
        corpo(c, x, y, r, r, r * 0.40f, 0f, r, MEDIO, preso);
        Paint p = pincel(); // losango no meio (as gemas do HUD)
        p.setColor(preso ? TINTA : COR[MEDIO][1]);
        Path d = new Path();
        float s = r * 0.20f;
        d.moveTo(x, y - s);
        d.lineTo(x + s * 0.8f, y);
        d.lineTo(x, y + s);
        d.lineTo(x - s * 0.8f, y);
        d.close();
        c.drawPath(d, p);
    }

    // cruz: quatro braços chanfrados; os apertados (1 cima, 2 direita, 4 baixo, 8 esquerda) acendem em dourado
    static void cruz(Canvas c, float x, float y, float r, int bracos) {
        float w = r * 0.42f;
        for (int i = 0; i < 4; i++) {
            boolean aceso = (bracos & (1 << i)) != 0;
            c.save();
            c.rotate(90 * i, x, y);
            corpo(c, x, y - r * 0.62f, w * 0.5f, r * 0.36f, w * 0.18f, 0f, w, MEDIO, aceso);
            Paint p = pincel(); // seta
            p.setColor(aceso ? TINTA : 0xCCFFFFFF);
            Path s = new Path();
            float sy = y - r * 0.70f, ss = w * 0.20f;
            s.moveTo(x, sy - ss);
            s.lineTo(x + ss * 1.2f, sy + ss * 0.8f);
            s.lineTo(x - ss * 1.2f, sy + ss * 0.8f);
            s.close();
            c.drawPath(s, p);
            c.restore();
        }
        Paint p = pincel();
        p.setColor(VAO);
        c.drawRect(x - w / 2, y - w / 2, x + w / 2, y + w / 2, p);
    }
}

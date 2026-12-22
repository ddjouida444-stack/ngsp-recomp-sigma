package com.luisxl.sfxt;

import android.content.Context;
import android.graphics.Bitmap;
import android.graphics.BitmapShader;
import android.graphics.BlurMaskFilter;
import android.graphics.Canvas;
import android.graphics.LinearGradient;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.RectF;
import android.graphics.Shader;
import android.graphics.Typeface;
import android.os.Build;

import java.util.Random;

// A linguagem visual do lançador: tipografia (fonte embutida em assets/ui/fonts, licença OFL ao lado), cantos contínuos,
// vidro com a arte desfocada por trás (Android 12+; antes disso, vidro translúcido) e granulado fino por cima da arte.
// Tudo gerado aqui: nenhuma imagem de fora vai no APK.
final class Estilo {
    private Estilo() {}

    // ---------------------------------------------------------------- cores (modo escuro, como os apps da Apple)
    static final int BRANCO = 0xFFFFFFFF, TEXTO_1 = 0xFFF5F5F7, TEXTO_2 = 0xB3EBEBF5, TEXTO_3 = 0x75EBEBF5;
    static final int AZUL = 0xFF0A84FF, VERDE = 0xFF30D158, LARANJA = 0xFFFF9F0A, VERMELHO = 0xFFFF453A;
    static final int SEPARADOR = 0x24FFFFFF, PREENCHIDO = 0x14FFFFFF, SELECIONADO = 0x29FFFFFF;

    // ---------------------------------------------------------------- tipografia
    static Typeface regular = Typeface.DEFAULT, medio = Typeface.DEFAULT, semi = Typeface.DEFAULT_BOLD, titulo = Typeface.DEFAULT_BOLD;

    static void carregar(Context c) {
        regular = fonte(c, "Inter-Regular.ttf", Typeface.create("sans-serif", Typeface.NORMAL));
        medio = fonte(c, "Inter-Medium.ttf", Typeface.create("sans-serif-medium", Typeface.NORMAL));
        semi = fonte(c, "Inter-SemiBold.ttf", Typeface.create("sans-serif-medium", Typeface.NORMAL));
        titulo = fonte(c, "InterDisplay-Bold.ttf", Typeface.create("sans-serif", Typeface.BOLD));
    }

    private static Typeface fonte(Context c, String nome, Typeface reserva) {
        try {
            return Typeface.createFromAsset(c.getAssets(), "ui/fonts/" + nome);
        } catch (Exception e) {
            return reserva;
        }
    }

    // estilos de texto (tamanho em sp, peso, espaçamento): escala no espírito da tipografia do iOS
    static final int T_GRANDE = 0, T_TITULO = 1, T_CABECA = 2, T_CORPO = 3, T_NOTA = 4, T_LEGENDA = 5, T_SOBRE = 6, T_BOTAO = 7;

    static Paint texto(float dp, int estilo, int cor) {
        Paint t = new Paint(Paint.ANTI_ALIAS_FLAG | Paint.SUBPIXEL_TEXT_FLAG);
        t.setColor(cor);
        float sp;
        Typeface f;
        float esp;
        switch (estilo) {
            case T_GRANDE: sp = 30; f = titulo; esp = -0.01f; break;
            case T_TITULO: sp = 22; f = titulo; esp = -0.005f; break;
            case T_CABECA: sp = 16; f = semi; esp = -0.01f; break;
            case T_CORPO: sp = 15; f = regular; esp = -0.005f; break;
            case T_NOTA: sp = 13; f = regular; esp = 0f; break;
            case T_LEGENDA: sp = 12; f = medio; esp = 0f; break;
            case T_SOBRE: sp = 11; f = semi; esp = 0.12f; break; // linha em caixa alta acima do título
            default: sp = 16; f = semi; esp = -0.005f; break;   // botão
        }
        t.setTypeface(f);
        t.setTextSize(sp * dp);
        t.setLetterSpacing(esp);
        return t;
    }

    // ---------------------------------------------------------------- cantos contínuos
    // Retângulo com o canto suave dos ícones da Apple: a curva começa antes (1,6 x o raio) e entra sem o degrau de
    // curvatura do arco de círculo.
    static Path squircle(RectF r, float raio) {
        Path p = new Path();
        float m = Math.min(r.width(), r.height()) / 2f;
        float q = Math.min(raio * 1.6f, m); // comprimento da curva em cada lado
        float k = q * 0.28f;                // controle perto do canto
        p.moveTo(r.left + q, r.top);
        p.lineTo(r.right - q, r.top);
        p.cubicTo(r.right - k, r.top, r.right, r.top + k, r.right, r.top + q);
        p.lineTo(r.right, r.bottom - q);
        p.cubicTo(r.right, r.bottom - k, r.right - k, r.bottom, r.right - q, r.bottom);
        p.lineTo(r.left + q, r.bottom);
        p.cubicTo(r.left + k, r.bottom, r.left, r.bottom - k, r.left, r.bottom - q);
        p.lineTo(r.left, r.top + q);
        p.cubicTo(r.left, r.top + k, r.left + k, r.top, r.left + q, r.top);
        p.close();
        return p;
    }

    static Path capsula(RectF r) {
        Path p = new Path();
        float raio = Math.min(r.width(), r.height()) / 2f;
        p.addRoundRect(r, raio, raio, Path.Direction.CW);
        return p;
    }

    // ---------------------------------------------------------------- granulado
    private static Paint grao;

    static void granulado(Canvas c, int w, int h, float forca) {
        if (grao == null) {
            int lado = 192;
            int[] px = new int[lado * lado];
            Random r = new Random(11);
            for (int i = 0; i < px.length; i++) {
                int v = r.nextInt(256);
                px[i] = (r.nextInt(90) << 24) | (v << 16) | (v << 8) | v;
            }
            Bitmap b = Bitmap.createBitmap(px, lado, lado, Bitmap.Config.ARGB_8888);
            grao = new Paint();
            grao.setShader(new BitmapShader(b, Shader.TileMode.REPEAT, Shader.TileMode.REPEAT));
        }
        grao.setAlpha((int) (255 * forca));
        c.drawRect(0, 0, w, h, grao);
    }

    // ---------------------------------------------------------------- vidro
    // A arte é gravada num RenderNode a cada quadro (fundo); uma cópia em 1/4 da resolução com desfoque (borrado) é o que
    // aparece dentro dos painéis. Sem aceleração ou antes do Android 12, os painéis ficam translúcidos.
    static final class Vidro {
        private final float dp;
        private Object fundo, borrado; // android.graphics.RenderNode (API 29+)
        private int w, h;
        private boolean pronto;

        Vidro(float dp) { this.dp = dp; }

        static boolean real() { return Build.VERSION.SDK_INT >= 31; }

        // começa a gravar o fundo: devolve o canvas onde desenhar a arte (o da tela, sem vidro real)
        Canvas comecar(Canvas tela, int w, int h) {
            pronto = false;
            if (!real() || !tela.isHardwareAccelerated()) return tela;
            if (fundo == null) {
                fundo = new android.graphics.RenderNode("fundo");
                borrado = new android.graphics.RenderNode("borrado");
            }
            android.graphics.RenderNode f = (android.graphics.RenderNode) fundo;
            if (w != this.w || h != this.h) {
                this.w = w;
                this.h = h;
                f.setPosition(0, 0, w, h);
                android.graphics.RenderNode b = (android.graphics.RenderNode) borrado;
                b.setPosition(0, 0, Math.max(1, w / 4), Math.max(1, h / 4));
                b.setRenderEffect(android.graphics.RenderEffect.createBlurEffect(9 * dp, 9 * dp, Shader.TileMode.CLAMP));
            }
            return f.beginRecording(w, h);
        }

        // fecha a gravação, põe a arte na tela e atualiza a cópia desfocada
        void terminar(Canvas tela) {
            if (!real() || fundo == null || !tela.isHardwareAccelerated()) return;
            android.graphics.RenderNode f = (android.graphics.RenderNode) fundo, b = (android.graphics.RenderNode) borrado;
            f.endRecording();
            tela.drawRenderNode(f);
            Canvas bc = b.beginRecording(Math.max(1, w / 4), Math.max(1, h / 4));
            bc.scale(0.25f, 0.25f);
            bc.drawRenderNode(f);
            b.endRecording();
            pronto = true;
        }

        // painel de vidro na forma dada: arte desfocada, véu escuro, reflexo no alto e borda fina clara em cima
        void painel(Canvas c, Path forma, RectF r, float escuro, boolean foco) {
            if (pronto) {
                c.save();
                c.clipRect(r); // o retângulo antes da forma: se o recorte pela forma falhar, o desfoque não vaza pela tela
                c.clipPath(forma);
                c.scale(4f, 4f);
                c.drawRenderNode((android.graphics.RenderNode) borrado);
                c.restore();
            }
            Paint f = new Paint(Paint.ANTI_ALIAS_FLAG);
            // véu: mais escuro sem vidro real (a arte nítida por trás atrapalharia a leitura)
            int a = (int) (255 * Math.min(1f, pronto ? escuro : escuro + 0.30f));
            f.setColor((a << 24) | 0x16161A);
            c.drawPath(forma, f);
            f.setShader(new LinearGradient(0, r.top, 0, r.top + Math.min(r.height(), 64 * dp),
                    foco ? 0x30FFFFFF : 0x1AFFFFFF, 0x00FFFFFF, Shader.TileMode.CLAMP));
            c.drawPath(forma, f);
            f.setShader(null);
            Paint b = new Paint(Paint.ANTI_ALIAS_FLAG);
            b.setStyle(Paint.Style.STROKE);
            b.setStrokeWidth(Math.max(1f, 0.75f * dp));
            b.setShader(new LinearGradient(0, r.top, 0, r.bottom, foco ? 0x99FFFFFF : 0x47FFFFFF, 0x0AFFFFFF, Shader.TileMode.CLAMP));
            c.drawPath(forma, b);
        }
    }

    // sombra macia embaixo de um elemento (a forma desfocada, deslocada para baixo)
    static void sombra(Canvas c, RectF r, float raio, float dp, float forca) {
        Paint s = new Paint(Paint.ANTI_ALIAS_FLAG);
        s.setColor(((int) (255 * forca) << 24));
        s.setMaskFilter(new BlurMaskFilter(14 * dp, BlurMaskFilter.Blur.NORMAL));
        RectF o = new RectF(r.left + 4 * dp, r.top + 8 * dp, r.right - 4 * dp, r.bottom + 8 * dp);
        c.drawRoundRect(o, raio, raio, s);
    }

    // aproximação de mola (criticamente amortecida) de v para alvo em dt segundos
    static float mola(float v, float alvo, float dt, float rapidez) {
        return alvo + (v - alvo) * (float) Math.exp(-rapidez * dt);
    }
}

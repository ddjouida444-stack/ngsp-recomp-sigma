package com.luisxl.sfxt;

import android.content.Context;
import android.graphics.BlurMaskFilter;
import android.graphics.Canvas;
import android.graphics.LinearGradient;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.RectF;
import android.graphics.Shader;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.SystemClock;
import android.content.SharedPreferences;
import android.view.MotionEvent;
import android.view.View;

import java.util.Locale;

// Por cima do jogo (GameActivity): o monitor de desempenho, uma placa de vidro como os selos de GPU do lançador
// (sombra, espessura, reflexo, borda iluminada), em vidro neutro, e a tela de "Compilando shaders" de antes do
// primeiro quadro. O monitor só pega o toque que cai nele (arrastar move, pinça ou a alça do canto mudam o tamanho);
// fora dele os controles embaixo continuam valendo.
final class Monitor {
    private Monitor() {}

    static int cor1 = 0xFF0A84FF, cor2 = 0xFF0060DF; // a marca da GPU (DriverCatalog.Secao), azul se desconhecida

    static void cores(Context c) {
        try {
            DriverCatalog.Secao s = DriverCatalog.secao(GpuInfo.detectar(c));
            if (s != null) { cor1 = s.cor1; cor2 = s.cor2; }
        } catch (Exception ignorada) {
            // fica o azul
        }
    }

    static int alfa(int cor, float a) {
        return (Math.max(0, Math.min(255, (int) (255 * a))) << 24) | (cor & 0xFFFFFF);
    }

    static int misturar(int a, int b, float t) {
        int r = (int) (((a >> 16) & 255) * (1 - t) + ((b >> 16) & 255) * t);
        int g = (int) (((a >> 8) & 255) * (1 - t) + ((b >> 8) & 255) * t);
        int bl = (int) ((a & 255) * (1 - t) + (b & 255) * t);
        return 0xFF000000 | r << 16 | g << 8 | bl;
    }

    // A placa: sombra projetada, corpo com a lateral (espessura) escura no tom da marca, face de vidro escuro com o
    // tom da marca de cima para baixo, reflexo claro na metade de cima e borda clara em cima sumindo embaixo.
    static Path placa(Canvas c, RectF face, float raio, float esp, float dp, float luz) {
        return placa(c, face, raio, esp, dp, luz, cor1, cor2, 0.86f);
    }

    // vidro neutro (o monitor): branco/cinza no lugar da marca e a face mais transparente
    static final int NEUTRO1 = 0xFFE8ECF2, NEUTRO2 = 0xFF8A919C;

    static Path placa(Canvas c, RectF face, float raio, float esp, float dp, float luz, int cor1, int cor2, float opaco) {
        Paint sp = new Paint(Paint.ANTI_ALIAS_FLAG);
        sp.setColor(alfa(0, 0.50f));
        sp.setMaskFilter(new BlurMaskFilter(12 * dp, BlurMaskFilter.Blur.NORMAL));
        c.drawPath(Estilo.squircle(new RectF(face.left + 5 * dp, face.top + 10 * dp, face.right - 5 * dp, face.bottom + esp + 9 * dp), raio), sp);
        Paint brilho = new Paint(Paint.ANTI_ALIAS_FLAG);
        brilho.setColor(alfa(cor2, 0.30f * luz));
        brilho.setMaskFilter(new BlurMaskFilter(14 * dp, BlurMaskFilter.Blur.NORMAL));
        c.drawPath(Estilo.squircle(new RectF(face.left + 10 * dp, face.bottom - 2 * dp, face.right - 10 * dp, face.bottom + esp + 10 * dp), raio), brilho);

        RectF corpo = new RectF(face.left, face.top, face.right, face.bottom + esp);
        Path pCorpo = Estilo.squircle(corpo, raio);
        int lado = misturar(0xFF15151B, cor2, 0.45f);
        Paint lat = new Paint(Paint.ANTI_ALIAS_FLAG);
        lat.setShader(new LinearGradient(0, face.bottom - raio, 0, corpo.bottom,
                new int[]{alfa(lado, 0.95f), alfa(misturar(lado, 0xFF000000, 0.55f), 0.97f)}, null, Shader.TileMode.CLAMP));
        c.drawPath(pCorpo, lat);
        Paint fil = new Paint(Paint.ANTI_ALIAS_FLAG);
        fil.setStyle(Paint.Style.STROKE);
        fil.setStrokeWidth(Math.max(1f, 0.9f * dp));
        fil.setShader(new LinearGradient(0, face.bottom, 0, corpo.bottom, 0x00FFFFFF,
                alfa(misturar(cor1, 0xFFFFFFFF, 0.35f), 0.55f), Shader.TileMode.CLAMP));
        c.drawPath(pCorpo, fil);

        Path pFace = Estilo.squircle(face, raio);
        Paint vidro = new Paint(Paint.ANTI_ALIAS_FLAG);
        vidro.setShader(new LinearGradient(0, face.top, 0, face.bottom, alfa(0xFF1C1C24, opaco), alfa(0xFF0B0B10, Math.min(1f, opaco + 0.04f)), Shader.TileMode.CLAMP));
        c.drawPath(pFace, vidro);
        c.save();
        c.clipPath(pFace);
        Paint tom = new Paint(Paint.ANTI_ALIAS_FLAG);
        tom.setShader(new LinearGradient(0, face.top, 0, face.bottom, alfa(cor1, 0.07f), alfa(cor2, 0.20f), Shader.TileMode.CLAMP));
        c.drawRect(face, tom);
        Paint dentro = new Paint(Paint.ANTI_ALIAS_FLAG);
        dentro.setShader(new LinearGradient(0, face.bottom, 0, face.bottom - face.height() * 0.6f,
                alfa(misturar(cor1, 0xFFFFFFFF, 0.2f), 0.16f), 0x00FFFFFF, Shader.TileMode.CLAMP));
        c.drawRect(face, dentro);
        Paint ref = new Paint(Paint.ANTI_ALIAS_FLAG);
        RectF topo = new RectF(face.left + 2.5f * dp, face.top + 1.5f * dp, face.right - 2.5f * dp, face.top + face.height() * 0.42f);
        ref.setShader(new LinearGradient(0, topo.top, 0, topo.bottom, alfa(0xFFFFFF, 0.16f), alfa(0xFFFFFF, 0.01f), Shader.TileMode.CLAMP));
        c.drawPath(Estilo.squircle(topo, raio * 0.8f), ref);
        c.restore();
        Paint borda = new Paint(Paint.ANTI_ALIAS_FLAG);
        borda.setStyle(Paint.Style.STROKE);
        borda.setStrokeWidth(Math.max(1f, 1.1f * dp));
        borda.setShader(new LinearGradient(0, face.top, 0, face.bottom, alfa(0xFFFFFF, 0.60f), alfa(cor1, 0.30f), Shader.TileMode.CLAMP));
        c.drawPath(pFace, borda);
        return pFace;
    }

    // ================================================================ o monitor
    static final class MonitorView extends View {
        private final float dp;
        private final Sensores sen;
        private final HandlerThread fio = new HandlerThread("monitor");
        private final Handler leitor;
        private final Handler tela = new Handler(android.os.Looper.getMainLooper());
        private volatile boolean ligado;
        private float entrada; // 0..1 (mola)
        private long tUlt;
        private float fps, piorMs, jogoFps;
        private int resW, resH, telaW, telaH, ampliacao = -1; // imagem do jogo, área na tela, 0 desativada 1 pixel 2 FSR
        private final float[] hist = new float[48]; // quadros/s, um a cada 0,5 s
        private int nHist;
        private float topoLivre; // px: abaixo dos controles do alto
        // posição (fração da tela, < 0 = canto de sempre) e tamanho escolhidos pelo jogador; guardados
        private final SharedPreferences prefs;
        private float px = -1, py = -1, escala = 1f;
        private final RectF caixa = new RectF(); // onde a placa está na tela (px), para o toque
        private float w0, h0;                    // tamanho da placa sem escala (px)
        private int modo;                        // 0 nada, 1 movendo, 2 alça do canto, 3 pinça
        private float tx, ty, ox, oy, esc0, dist0;

        MonitorView(Context c) {
            super(c);
            dp = c.getResources().getDisplayMetrics().density;
            sen = new Sensores(c);
            prefs = c.getSharedPreferences("monitor", Context.MODE_PRIVATE);
            px = prefs.getFloat("x", -1);
            py = prefs.getFloat("y", -1);
            escala = prefs.getFloat("escala", 1f);
            setWillNotDraw(false);
            setFocusable(false);
            fio.start();
            leitor = new Handler(fio.getLooper());
            leitor.post(this::passo);
        }

        void parar() { fio.quitSafely(); }

        void topo(float px) { topoLivre = px; }

        // um menu aberto por cima do jogo (o ≡ ou o de gráficos): o monitor sai da frente
        volatile java.util.function.BooleanSupplier menuAberto;

        // a cada 0,5 s: o jogo (jni) e, se o monitor está ligado, os sensores
        private void passo() {
            float[] m = null;
            try {
                m = GameActivity.nativeMonitor();
            } catch (Throwable ignorada) {
                // biblioteca ainda não carregada
            }
            boolean on = m != null && m[0] > 0.5f;
            java.util.function.BooleanSupplier menu = menuAberto;
            boolean visivel = on && (menu == null || !menu.getAsBoolean());
            if (on) {
                sen.ler();
                final float f = m[1], p = m[2], j = m[3];
                final int[] r = m.length >= 9 ? new int[]{(int) m[4], (int) m[5], (int) m[6], (int) m[7], (int) m[8]} : null;
                tela.post(() -> {
                    fps = f; piorMs = p; jogoFps = j;
                    if (r != null) { resW = r[0]; resH = r[1]; telaW = r[2]; telaH = r[3]; ampliacao = r[4]; }
                    hist[nHist % hist.length] = f;
                    nHist++;
                    invalidate();
                });
            }
            if (visivel != ligado) {
                ligado = visivel;
                tela.post(this::invalidate);
            }
            leitor.postDelayed(this::passo, 500);
        }

        @Override
        protected void onDraw(Canvas c) {
            long agora = SystemClock.uptimeMillis();
            float dt = tUlt == 0 ? 0.016f : Math.min(0.05f, (agora - tUlt) / 1000f);
            tUlt = agora;
            entrada = Estilo.mola(entrada, ligado ? 1f : 0f, dt, 9f);
            if (Math.abs(entrada - (ligado ? 1f : 0f)) > 0.002f) postInvalidateOnAnimation();
            else tUlt = 0;
            if (entrada < 0.01f) return;
            float e = entrada;

            // medidas: largura fixa, linhas conforme o que o aparelho deixa ler
            Paint rot = Estilo.texto(dp, Estilo.T_SOBRE, Estilo.TEXTO_3);
            rot.setTextSize(9 * dp);
            Paint val = Estilo.texto(dp, Estilo.T_LEGENDA, Estilo.TEXTO_1);
            val.setTextSize(11.5f * dp);
            Paint sub = Estilo.texto(dp, Estilo.T_LEGENDA, Estilo.TEXTO_2);
            sub.setTextSize(10.5f * dp);
            float w = 248 * dp, pad = 12 * dp, lh = 15 * dp;
            boolean temDriver = !sen.driver.isEmpty();
            boolean temRam = sen.ramTotal > 0 || sen.bateria >= 0;
            boolean temRes = resW > 0 && resH > 0;
            int linhas = 3 + (temDriver ? 1 : 0) + (temRam ? 1 : 0) + (temRes ? 1 : 0);
            float hTopo = 38 * dp, h = pad + hTopo + 6 * dp + linhas * (lh + 10 * dp) + pad - 6 * dp;
            float esp = 5 * dp, raio = 16 * dp;
            w0 = w; h0 = h + esp;
            float sw = w0 * escala, sh = h0 * escala;
            float x0, y0;
            if (px < 0 || py < 0) { // o canto de sempre: em cima à esquerda, abaixo dos controles do alto
                x0 = Math.max(10 * dp, getRootWindowInsetsLeft());
                y0 = Math.max(10 * dp, topoLivre + 6 * dp);
            } else {
                x0 = px * getWidth();
                y0 = py * getHeight();
            }
            x0 = Math.max(0, Math.min(getWidth() - sw, x0));
            y0 = Math.max(0, Math.min(getHeight() - sh, y0));
            caixa.set(x0, y0, x0 + sw, y0 + sh);
            c.save();
            float esc = (0.92f + 0.08f * e) * escala;
            c.translate(x0, y0 - (1 - e) * 14 * dp);
            c.scale(esc, esc);
            int camada = e < 0.99f ? c.saveLayerAlpha(-30 * dp, -30 * dp, w + 30 * dp, h + 40 * dp, (int) (255 * e)) : -1;
            RectF face = new RectF(0, 0, w, h);
            placa(c, face, raio, esp, dp, modo != 0 ? 1.4f : 1f, NEUTRO1, NEUTRO2, 0.62f);

            // 1) quadros/s: o número grande na cor da saúde, "FPS" e o tempo do quadro; o gráfico à direita
            int saude = fps >= 55 ? 0xFFFFFFFF : fps >= 28 ? Estilo.LARANJA : Estilo.VERMELHO;
            if (jogoFps > 0 && fps < 40 && jogoFps >= 55 && fps >= 27) saude = 0xFFFFFFFF; // limite de 30: 30 na tela é o certo
            Paint num = Estilo.texto(dp, Estilo.T_GRANDE, saude);
            num.setTextSize(30 * dp);
            num.setShadowLayer(8 * dp, 0, 0, alfa(saude, saude == 0xFFFFFFFF ? 0.25f : 0.55f));
            String nf = String.valueOf(Math.round(fps));
            float by = pad + 28 * dp;
            c.drawText(nf, pad, by, num);
            float xf = pad + num.measureText(nf) + 5 * dp;
            Paint fpsT = Estilo.texto(dp, Estilo.T_SOBRE, 0xFFFFFFFF);
            fpsT.setTextSize(10 * dp);
            fpsT.setShader(new LinearGradient(0, by - 18 * dp, 0, by, 0xFFFFFFFF, NEUTRO2, Shader.TileMode.CLAMP));
            c.drawText("FPS", xf, by - 13 * dp, fpsT);
            String ms = fps > 0 ? String.format(Locale.US, "%.1f ms", 1000f / fps) : "-";
            if (piorMs > 0) ms += "  ↑" + Math.round(piorMs);
            sub.setTextSize(9.5f * dp);
            c.drawText(ms, xf, by, sub);
            if (jogoFps > 0 && Math.abs(jogoFps - fps) > 8) {
                Paint jg = Estilo.texto(dp, Estilo.T_SOBRE, Estilo.TEXTO_3);
                jg.setTextSize(8.5f * dp);
                c.drawText(Tr.t("JOGO") + " " + Math.round(jogoFps), xf + sub.measureText(ms) + 7 * dp, by, jg);
            }
            grafico(c, new RectF(w - pad - 70 * dp, pad + 6 * dp, w - pad, pad + 32 * dp), saude);

            // separador
            Paint sep = new Paint(Paint.ANTI_ALIAS_FLAG);
            sep.setShader(new LinearGradient(pad, 0, w - pad, 0, new int[]{0x00FFFFFF, 0x30FFFFFF, 0x00FFFFFF}, null, Shader.TileMode.CLAMP));
            float ys = pad + hTopo + 2 * dp;
            c.drawRect(pad, ys, w - pad, ys + Math.max(1f, 0.8f * dp), sep);

            // 2) linhas: GPU, CPU, temperatura/uso e memória/bateria
            float y = ys + 8 * dp;
            String gpuDir = junta(sen.gpuUso >= 0 ? sen.gpuUso + "%" : null, sen.gpuMhz > 0 ? sen.gpuMhz + " MHz" : null,
                    sen.gpuTemp > 0 ? Math.round(sen.gpuTemp) + "°C" : null);
            y = linha(c, "GPU", sen.gpuNome, gpuDir, pad, y, w, rot, val, sub, lh);
            if (temDriver) y = linha(c, "DRIVER", sen.driver, null, pad, y, w, rot, val, sub, lh);
            StringBuilder ghz = new StringBuilder();
            for (int i = 0; i < sen.cpuGhz.length && i < 3; i++) {
                if (sen.cpuGhz[i] <= 0) continue;
                if (ghz.length() > 0) ghz.append(" / ");
                ghz.append(String.format(Locale.US, "%.2f", sen.cpuGhz[i]));
            }
            if (ghz.length() > 0) ghz.append(" GHz");
            String cpuDir = junta(sen.cpuTemp > 0 ? Math.round(sen.cpuTemp) + "°C" : null, null, null);
            y = linha(c, "CPU", sen.cpuNome, cpuDir, pad, y, w, rot, val, sub, lh);
            y = linha(c, Tr.t("FREQ."), ghz.length() > 0 ? ghz.toString() : "-", termico(), pad, y, w, rot, val, sub, lh);
            if (temRes) { // a imagem do jogo → o tamanho dela na tela, e quem amplia
                String res = resW + "×" + resH + (telaW > 0 ? " → " + telaW + "×" + telaH : "");
                // ampliando: quem amplia; reduzindo (imagem maior que a tela), a seta já diz
                boolean reduz = telaW > 0 && telaW <= resW && telaH <= resH;
                String amp = reduz ? null : ampliacao == 2 ? "FSR" : ampliacao == 1 ? "Pixel" : null;
                y = linha(c, "RES.", res, amp, pad, y, w, rot, val, sub, lh);
            }
            if (temRam) {
                String ram = sen.ramTotal > 0 ? String.format(Locale.US, "%.1f / %.1f GB", sen.ramUsada, sen.ramTotal) : "-";
                String bat = sen.bateria >= 0 ? sen.bateria + "%" + (sen.bateriaTemp > 0 ? "  " + Math.round(sen.bateriaTemp) + "°C" : "") : null;
                linha(c, "RAM", ram, bat != null ? "🔋 " + bat : null, pad, y, w, rot, val, sub, lh);
            }
            alca(c, w, h);
            if (camada >= 0) c.restoreToCount(camada);
            c.restore();
        }

        // a alça de mudar o tamanho, no canto de baixo à direita: três traços na diagonal
        private void alca(Canvas c, float w, float h) {
            Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
            p.setStrokeWidth(Math.max(1f, 1.3f * dp));
            p.setStrokeCap(Paint.Cap.ROUND);
            p.setColor(modo == 2 || modo == 3 ? 0xCCFFFFFF : 0x59FFFFFF);
            float cx = w - 7 * dp, cy = h - 7 * dp;
            for (int i = 1; i <= 3; i++) {
                float d = i * 3.5f * dp;
                c.drawLine(cx - d, cy, cx, cy - d, p);
            }
        }

        // só o toque que cai na placa é dele; o resto passa para os controles embaixo
        @Override
        public boolean onTouchEvent(MotionEvent ev) {
            switch (ev.getActionMasked()) {
                case MotionEvent.ACTION_DOWN: {
                    if (!ligado || entrada < 0.5f || !caixa.contains(ev.getX(), ev.getY())) return false;
                    float canto = 30 * dp;
                    modo = ev.getX() > caixa.right - canto && ev.getY() > caixa.bottom - canto ? 2 : 1;
                    tx = ev.getX(); ty = ev.getY();
                    ox = caixa.left; oy = caixa.top;
                    esc0 = escala;
                    getParent().requestDisallowInterceptTouchEvent(true);
                    invalidate();
                    return true;
                }
                case MotionEvent.ACTION_POINTER_DOWN:
                    if (modo != 0 && ev.getPointerCount() == 2) {
                        modo = 3;
                        dist0 = Math.max(1f, distancia(ev));
                        esc0 = escala;
                    }
                    return true;
                case MotionEvent.ACTION_MOVE:
                    if (modo == 1) {
                        float nx = ox + ev.getX() - tx, ny = oy + ev.getY() - ty;
                        px = Math.max(0, Math.min(getWidth() - caixa.width(), nx)) / Math.max(1, getWidth());
                        py = Math.max(0, Math.min(getHeight() - caixa.height(), ny)) / Math.max(1, getHeight());
                    } else if (modo == 2) { // o canto segue o dedo: a largura nova diz a escala
                        escala = limitar(esc0 * ((w0 * esc0 + ev.getX() - tx) / (w0 * esc0)));
                        px = ox / Math.max(1, getWidth());
                        py = oy / Math.max(1, getHeight());
                    } else if (modo == 3 && ev.getPointerCount() >= 2) {
                        escala = limitar(esc0 * distancia(ev) / dist0);
                        px = ox / Math.max(1, getWidth());
                        py = oy / Math.max(1, getHeight());
                    }
                    invalidate();
                    return true;
                case MotionEvent.ACTION_POINTER_UP:
                    if (modo == 3) { // sobrou um dedo: continua movendo a partir dele
                        int fica = ev.getActionIndex() == 0 ? 1 : 0;
                        modo = 1;
                        tx = ev.getX(fica); ty = ev.getY(fica);
                        ox = caixa.left; oy = caixa.top;
                    }
                    return true;
                case MotionEvent.ACTION_UP:
                case MotionEvent.ACTION_CANCEL:
                    if (modo != 0) {
                        modo = 0;
                        prefs.edit().putFloat("x", px).putFloat("y", py).putFloat("escala", escala).apply();
                        invalidate();
                    }
                    return true;
            }
            return modo != 0;
        }

        private static float limitar(float e) { return Math.max(0.6f, Math.min(1.8f, e)); }

        private static float distancia(MotionEvent ev) {
            float dx = ev.getX(0) - ev.getX(1), dy = ev.getY(0) - ev.getY(1);
            return (float) Math.sqrt(dx * dx + dy * dy);
        }

        private float getRootWindowInsetsLeft() {
            if (android.os.Build.VERSION.SDK_INT >= 28 && getRootWindowInsets() != null && getRootWindowInsets().getDisplayCutout() != null)
                return getRootWindowInsets().getDisplayCutout().getSafeInsetLeft();
            return 0;
        }

        // estado térmico do Android (o aparelho que esquenta reduz a frequência): só aparece quando não é o normal
        private String termico() {
            switch (sen.termico) {
                case 1: return Tr.t("Morno");
                case 2: return Tr.t("Quente");
                case 3: case 4: case 5: case 6: return Tr.t("Muito quente");
                default: return null;
            }
        }

        private static String junta(String a, String b, String c) {
            StringBuilder s = new StringBuilder();
            for (String x : new String[]{a, b, c}) {
                if (x == null) continue;
                if (s.length() > 0) s.append("  ");
                s.append(x);
            }
            return s.length() == 0 ? null : s.toString();
        }

        // rótulo (caixa alta, cinza, à esquerda), valor (branco) e o complemento à direita
        private float linha(Canvas c, String r, String v, String dir, float pad, float y, float w, Paint rot, Paint val, Paint sub, float lh) {
            float xr = pad, xv = pad + 48 * dp;
            c.drawText(r, xr, y + lh * 0.8f, rot);
            float limite = w - pad - xv;
            if (dir != null) {
                sub.setTextSize(10.5f * dp);
                float lw = sub.measureText(dir);
                c.drawText(dir, w - pad - lw, y + lh * 0.8f, sub);
                limite -= lw + 8 * dp;
            }
            String t = v;
            while (t.length() > 3 && val.measureText(t) > limite) t = t.substring(0, t.length() - 2);
            if (!t.equals(v)) t = t.trim() + "…";
            c.drawText(t, xv, y + lh * 0.8f, val);
            return y + lh + 10 * dp;
        }

        // os últimos 24 s de quadros/s, em área com o degradê da cor da saúde
        private void grafico(Canvas c, RectF r, int cor) {
            int n = Math.min(nHist, hist.length);
            if (n < 2) return;
            float mx = 61;
            for (int i = 0; i < n; i++) mx = Math.max(mx, hist[i]);
            Path linha = new Path(), area = new Path();
            for (int i = 0; i < n; i++) {
                float v = hist[(nHist - n + i) % hist.length];
                float x = r.left + r.width() * i / (hist.length - 1), y = r.bottom - r.height() * Math.min(1f, v / mx);
                if (i == 0) { linha.moveTo(x, y); area.moveTo(x, r.bottom); area.lineTo(x, y); }
                else { linha.lineTo(x, y); area.lineTo(x, y); }
                if (i == n - 1) area.lineTo(x, r.bottom);
            }
            area.close();
            Paint a = new Paint(Paint.ANTI_ALIAS_FLAG);
            a.setShader(new LinearGradient(0, r.top, 0, r.bottom, alfa(cor, 0.35f), alfa(cor, 0f), Shader.TileMode.CLAMP));
            c.drawPath(area, a);
            Paint l = new Paint(Paint.ANTI_ALIAS_FLAG);
            l.setStyle(Paint.Style.STROKE);
            l.setStrokeWidth(1.4f * dp);
            l.setStrokeJoin(Paint.Join.ROUND);
            l.setColor(cor);
            c.drawPath(linha, l);
            Paint g = new Paint(Paint.ANTI_ALIAS_FLAG);
            g.setColor(0x22FFFFFF);
            float y60 = r.bottom - r.height() * 60 / mx, y30 = r.bottom - r.height() * 30 / mx;
            c.drawRect(r.left, y60, r.right, y60 + Math.max(1f, 0.6f * dp), g);
            c.drawRect(r.left, y30, r.right, y30 + Math.max(1f, 0.6f * dp), g);
        }
    }

    // ================================================================ compilando shaders
    static final class CompilandoView extends View {
        private final float dp;
        private final Handler tela = new Handler(android.os.Looper.getMainLooper());
        private int feitos, total;
        private boolean ativo, terminou;
        private long desde;   // quando a compilação foi vista pela primeira vez
        private float vis, barra; // 0..1 (molas)
        private long tUlt;

        CompilandoView(Context c) {
            super(c);
            dp = c.getResources().getDisplayMetrics().density;
            cores(c);
            setWillNotDraw(false);
            setClickable(false);
            tela.post(this::sonda);
        }

        // a cada 100 ms até a compilação terminar (ou o jogo começar sem nada a compilar)
        private void sonda() {
            int[] v = null;
            try {
                v = GameActivity.nativeShaders();
            } catch (Throwable ignorada) {
                // ainda sem a biblioteca
            }
            long agora = SystemClock.uptimeMillis();
            if (v != null) {
                feitos = v[0]; total = v[1];
                boolean a = v[2] != 0;
                if (a && desde == 0) desde = agora;
                if (!a && total > 0) terminou = true;
                ativo = a;
            }
            invalidate();
            boolean visivel = vis > 0.01f;
            if (!terminou || visivel) tela.postDelayed(this::sonda, terminou ? 16 : 100);
            else setVisibility(GONE);
        }

        @Override
        protected void onDraw(Canvas c) {
            long agora = SystemClock.uptimeMillis();
            float dt = tUlt == 0 ? 0.016f : Math.min(0.05f, (agora - tUlt) / 1000f);
            tUlt = agora;
            // só aparece se demorar (no cache quente são milissegundos: nada pisca)
            boolean mostrar = ativo && desde > 0 && agora - desde > 350;
            vis = Estilo.mola(vis, mostrar ? 1f : 0f, dt, mostrar ? 8f : 6f);
            float alvo = total > 0 ? Math.min(1f, (float) feitos / total) : 0f;
            barra = Estilo.mola(barra, terminou ? 1f : alvo, dt, 10f);
            if (vis > 0.002f || mostrar) postInvalidateOnAnimation();
            if (vis < 0.01f) return;
            float e = vis, W = getWidth(), H = getHeight();
            Paint fundo = new Paint();
            fundo.setColor(alfa(0xFF050508, 0.82f * e));
            c.drawRect(0, 0, W, H, fundo);

            float w = Math.min(W - 48 * dp, 420 * dp), h = 132 * dp;
            RectF face = new RectF((W - w) / 2, (H - h) / 2 - (1 - e) * 16 * dp, (W + w) / 2, (H + h) / 2 - (1 - e) * 16 * dp);
            int camada = c.saveLayerAlpha(face.left - 40 * dp, face.top - 40 * dp, face.right + 40 * dp, face.bottom + 50 * dp, (int) (255 * e));
            placa(c, face, 22 * dp, 6 * dp, dp, 0.8f + 0.2f * (float) Math.sin(agora / 400.0), NEUTRO1, NEUTRO2, 0.80f);

            float pad = 22 * dp;
            Paint sobre = Estilo.texto(dp, Estilo.T_SOBRE, 0xFFFFFFFF);
            sobre.setShader(new LinearGradient(0, face.top + pad, 0, face.top + pad + 12 * dp, 0xFFFFFFFF, NEUTRO2, Shader.TileMode.CLAMP));
            c.drawText(Tr.t("PREPARANDO O JOGO"), face.left + pad, face.top + pad + 10 * dp, sobre);
            Paint tit = Estilo.texto(dp, Estilo.T_TITULO, Estilo.TEXTO_1);
            tit.setShadowLayer(2 * dp, 0, 1.5f * dp, alfa(0, 0.7f));
            c.drawText(Tr.t("Compilando shaders"), face.left + pad, face.top + pad + 38 * dp, tit);
            Paint nota = Estilo.texto(dp, Estilo.T_NOTA, Estilo.TEXTO_2);
            nota.setTextSize(12 * dp);
            c.drawText(Tr.t("Só na primeira vez (ou ao trocar de driver)."), face.left + pad, face.top + pad + 58 * dp, nota);

            // barra: cápsula funda, preenchimento no degradê da marca com brilho correndo
            RectF trilho = new RectF(face.left + pad, face.bottom - pad - 10 * dp, face.right - pad - 74 * dp, face.bottom - pad);
            Paint tp = new Paint(Paint.ANTI_ALIAS_FLAG);
            tp.setColor(0x40000000);
            c.drawPath(Estilo.capsula(trilho), tp);
            Paint tb = new Paint(Paint.ANTI_ALIAS_FLAG);
            tb.setStyle(Paint.Style.STROKE);
            tb.setStrokeWidth(Math.max(1f, 0.8f * dp));
            tb.setColor(0x26FFFFFF);
            c.drawPath(Estilo.capsula(trilho), tb);
            float fw = Math.max(trilho.height(), trilho.width() * barra);
            RectF cheio = new RectF(trilho.left, trilho.top, trilho.left + fw, trilho.bottom);
            Paint gl = new Paint(Paint.ANTI_ALIAS_FLAG);
            gl.setColor(alfa(0xFFFFFF, 0.35f));
            gl.setMaskFilter(new BlurMaskFilter(8 * dp, BlurMaskFilter.Blur.NORMAL));
            c.drawPath(Estilo.capsula(cheio), gl);
            Paint ch = new Paint(Paint.ANTI_ALIAS_FLAG);
            ch.setShader(new LinearGradient(cheio.left, 0, cheio.right, 0, 0xFFB8BEC8, 0xFFFFFFFF, Shader.TileMode.CLAMP));
            c.drawPath(Estilo.capsula(cheio), ch);
            float ciclo = (agora % 1400) / 1400f, banda = 40 * dp, cx = cheio.left - banda + (cheio.width() + 2 * banda) * ciclo;
            c.save();
            c.clipPath(Estilo.capsula(cheio));
            Paint pass = new Paint(Paint.ANTI_ALIAS_FLAG);
            pass.setShader(new LinearGradient(cx - banda, 0, cx + banda, 0, new int[]{0x00FFFFFF, 0x66FFFFFF, 0x00FFFFFF}, null, Shader.TileMode.CLAMP));
            c.drawRect(cheio, pass);
            c.restore();

            Paint cont = Estilo.texto(dp, Estilo.T_CABECA, Estilo.TEXTO_1);
            cont.setTextAlign(Paint.Align.RIGHT);
            cont.setTextSize(15 * dp);
            c.drawText(Math.round(barra * 100) + "%", face.right - pad, trilho.bottom + 1 * dp, cont);
            Paint qt = Estilo.texto(dp, Estilo.T_LEGENDA, Estilo.TEXTO_3);
            qt.setTextAlign(Paint.Align.RIGHT);
            qt.setTextSize(10 * dp);
            c.drawText(feitos + " / " + total, face.right - pad, trilho.top - 9 * dp, qt);
            c.restoreToCount(camada);
        }
    }
}

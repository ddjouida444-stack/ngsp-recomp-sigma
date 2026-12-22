package com.luisxl.sfxt;

import java.io.File;

import android.content.Context;
import android.content.SharedPreferences;
import android.graphics.Bitmap;
import android.graphics.Canvas;
import android.graphics.LinearGradient;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.RectF;
import android.graphics.Shader;
import android.os.Build;
import android.os.VibrationEffect;
import android.os.Vibrator;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;

import java.util.ArrayList;
import java.util.List;

// Os controles na tela por cima do jogo. Toque que não pega em nenhum controle vira o dedo no painel frontal do
// Vita (os menus do jogo andam por toque). O botão ≡ no alto abre o menu dos controles.
final class ControlesView extends View {
    // bits do SceCtrlData (host_input.cpp do vitart)
    static final int SELECT = 0x1, L3 = 0x2, R3 = 0x4, START = 0x8, CIMA = 0x10, DIREITA = 0x20, BAIXO = 0x40,
            ESQUERDA = 0x80, L2 = 0x100, R2 = 0x200, L1 = 0x400, R1 = 0x800, TRIANGULO = 0x1000, CIRCULO = 0x2000,
            CRUZ = 0x4000, QUADRADO = 0x8000;

    interface Saida {
        void controles(int botoes, int lx, int ly, int rx, int ry);
        void toque(boolean dedo, float nx, float ny);
        void sair();             // fecha o jogo
        void voltarAoLancador(); // fecha o jogo e abre o lançador
    }

    private enum Tipo { BOTAO, MINI, DIRECIONAL, ANALOGICO, MENU }

    // um controle: centro guardado como distância (dp) de uma âncora (0 esquerda/topo, 1 centro, 2 direita/base)
    private final class Controle {
        final String id;
        final Tipo tipo;
        final int bits, icone, cor;
        final String selo, rotulo; // selo: botão do PlayStation no canto; rotulo: legenda do analógico ou nome do mini
        final boolean esquerdo;
        final int ax, ay;
        final float dx0, dy0, tam0; // padrão (tam = raio)
        float tam;                   // o raio no layout atual (os layouts prontos mudam; tam0 no Padrão)
        float dx, dy;
        // estado
        int dedo = -1;
        boolean apertado;
        int braco; // direcional: braços apertados em bits (1 cima, 2 direita, 4 baixo, 8 esquerda)
        float kx, ky;   // analógico: deslocamento do topo, -1..1
        long ultimoToque;
        Bitmap solto, preso, base;
        Bitmap[] bracos;
        // visual Neon: camadas prontas e o estado das animações
        Bitmap nSolto, nPreso, nAro, nTopo, nTopoPreso;
        final java.util.HashMap<Integer, Bitmap> nCruz = new java.util.HashMap<>();
        float afundar, giro;      // 0 solto .. 1 no fundo; giro do aro do analógico (graus)
        long ondaT = -1, soltouT = -1;
        float fx = Float.NaN, fy;  // direcional flutuante: centro onde o dedo encostou

        Controle(String id, Tipo tipo, int bits, int icone, int cor, String selo, String rotulo, boolean esquerdo, int ax,
                 int ay, float dx, float dy, float tam) {
            this.id = id; this.tipo = tipo; this.bits = bits; this.icone = icone; this.cor = cor; this.selo = selo;
            this.rotulo = rotulo; this.esquerdo = esquerdo; this.ax = ax; this.ay = ay;
            this.dx0 = this.dx = dx; this.dy0 = this.dy = dy; this.tam0 = this.tam = tam;
        }

        float escala() { return tipo == Tipo.MENU ? 1f : tamanho; }
        float raio() { return tam * dp * escala(); }

        float cx() { return !Float.isNaN(fx) ? fx : cx0(); }
        float cy() { return !Float.isNaN(fx) ? fy : cy0(); }
        float cx0() { return ax == 0 ? dx * dp : ax == 1 ? getWidth() / 2f + dx * dp : getWidth() - dx * dp; }
        float cy0() { return ay == 0 ? dy * dp : getHeight() - dy * dp; }

        // área de toque um pouco maior que o desenho (dedo é grosso)
        boolean dentro(float x, float y) {
            float cx = cx0(), cy = cy0();
            float r = raio() * (tipo == Tipo.ANALOGICO ? 1.2f : tipo == Tipo.BOTAO ? 1.15f : tipo == Tipo.MINI ? 1.4f : 1.1f);
            return (x - cx) * (x - cx) + (y - cy) * (y - cy) <= r * r;
        }

        // texto do botão de sistema no Neon
        String textoNeon() {
            if (tipo == Tipo.MENU) return "\u2261";
            if (rotulo != null && (id.equals("ok") || id.equals("voltar"))) return rotulo;
            if (bits == START) return "START";
            if (bits == SELECT) return "SELECT";
            return rotulo;
        }

        boolean golpe() { return tipo == Tipo.BOTAO && icone == 0 && rotulo != null && !id.equals("ok") && !id.equals("voltar"); }

        void desenhar() {
            reciclar();
            if (visual == HUD) { // HUD: o desenho de DesenhoHud nas mesmas camadas do Neon
                final float r = raio();
                switch (tipo) {
                    case BOTAO:
                    case MENU:
                        if (golpe()) {
                            nSolto = DesenhoNeon.imagem(r * 1.75f, (c, x, y) -> DesenhoHud.botao(c, x, y, r, rotulo, false));
                            nPreso = DesenhoNeon.imagem(r * 1.75f, (c, x, y) -> DesenhoHud.botao(c, x, y, r, rotulo, true));
                        } else {
                            final String t = textoNeon();
                            final float meia = r * (t.length() > 2 ? 2.25f : 1.75f);
                            nSolto = DesenhoNeon.imagem(meia, (c, x, y) -> DesenhoHud.utilitario(c, x, y, r, t, false));
                            nPreso = DesenhoNeon.imagem(meia, (c, x, y) -> DesenhoHud.utilitario(c, x, y, r, t, true));
                        }
                        return;
                    case DIRECIONAL:
                        nSolto = DesenhoNeon.imagem(r * 1.35f, (c, x, y) -> DesenhoHud.base(c, x, y, r, false));
                        nPreso = DesenhoNeon.imagem(r * 1.35f, (c, x, y) -> DesenhoHud.base(c, x, y, r, true));
                        nAro = DesenhoNeon.imagem(r * 0.7f, (c, x, y) -> DesenhoHud.aro(c, x, y, r));
                        final float rt = r * 0.42f;
                        nTopo = DesenhoNeon.imagem(rt * 1.7f, (c, x, y) -> DesenhoHud.topo(c, x, y, rt, false));
                        nTopoPreso = DesenhoNeon.imagem(rt * 1.7f, (c, x, y) -> DesenhoHud.topo(c, x, y, rt, true));
                        return;
                    default:
                        break; // analógico (não há no layout de luta): cai no desenho de sempre
                }
            }
            if (visual == NEON) {
                final float r = raio();
                switch (tipo) {
                    case BOTAO:
                    case MENU:
                        if (golpe()) {
                            nSolto = DesenhoNeon.imagem(r * 1.7f, (c, x, y) -> DesenhoNeon.botao(c, x, y, r, rotulo, 0, 0, -1, 1));
                            nPreso = DesenhoNeon.imagem(r * 1.7f, (c, x, y) -> DesenhoNeon.botao(c, x, y, r, rotulo, 1, 1, -1, 1));
                        } else {
                            final String t = textoNeon();
                            nSolto = DesenhoNeon.imagem(r * 1.6f, (c, x, y) -> DesenhoNeon.utilitario(c, x, y, r, t, false, 1));
                            nPreso = DesenhoNeon.imagem(r * 1.6f, (c, x, y) -> DesenhoNeon.utilitario(c, x, y, r, t, true, 1));
                        }
                        return;
                    case DIRECIONAL:
                        nSolto = DesenhoNeon.imagem(r * 1.45f, (c, x, y) -> DesenhoNeon.baseAnalogico(c, x, y, r, 0, 1));
                        nPreso = DesenhoNeon.imagem(r * 1.45f, (c, x, y) -> DesenhoNeon.baseAnalogico(c, x, y, r, 1, 1));
                        nAro = DesenhoNeon.imagem(r * 1.05f, (c, x, y) -> DesenhoNeon.aro(c, x, y, r, 0, 1));
                        final float rt = r * 0.42f;
                        nTopo = DesenhoNeon.imagem(rt * 1.6f, (c, x, y) -> DesenhoNeon.topoAnalogico(c, x, y, rt, false, 1));
                        nTopoPreso = DesenhoNeon.imagem(rt * 1.6f, (c, x, y) -> DesenhoNeon.topoAnalogico(c, x, y, rt, true, 1));
                        return;
                    default:
                        break; // analógico (não há no layout de luta): cai no desenho de sempre
                }
            }
            switch (tipo) {
                case BOTAO:
                    if (icone == 0 && rotulo != null) { // botão de golpe (LP, MP...): bolha com o nome
                        solto = DesenhoLuta.botao(raio(), rotulo, false);
                        preso = DesenhoLuta.botao(raio(), rotulo, true);
                        break;
                    }
                    solto = visual == 2 ? DesenhoMinimal.acao(raio(), icone, cor, selo, false) : visual == 1 ? DesenhoAero.acao(raio(), icone, cor, selo, false) : DesenhoAero.acao(raio(), icone, cor, selo, false);
                    preso = visual == 2 ? DesenhoMinimal.acao(raio(), icone, cor, selo, true) : visual == 1 ? DesenhoAero.acao(raio(), icone, cor, selo, true) : DesenhoAero.acao(raio(), icone, cor, selo, true);
                    break;
                case MINI:
                    solto = visual == 2 ? DesenhoMinimal.mini(raio(), rotulo, false) : visual == 1 ? DesenhoAero.mini(raio(), rotulo, false) : DesenhoAero.mini(raio(), rotulo, false);
                    preso = visual == 2 ? DesenhoMinimal.mini(raio(), rotulo, true) : visual == 1 ? DesenhoAero.mini(raio(), rotulo, true) : DesenhoAero.mini(raio(), rotulo, true);
                    break;
                case DIRECIONAL: // octógono de oito setores (jogo de luta: as diagonais contam)
                    base = DesenhoLuta.direcional(raio(), -1);
                    bracos = new Bitmap[8];
                    for (int i = 0; i < 8; i++) bracos[i] = DesenhoLuta.direcional(raio(), i);
                    break;
                case ANALOGICO:
                    base = visual == 2 ? DesenhoMinimal.baseAnalogico(raio(), rotulo) : visual == 1 ? DesenhoAero.baseAnalogico(raio(), rotulo) : DesenhoAero.baseAnalogico(raio(), rotulo);
                    solto = visual == 2 ? DesenhoMinimal.topoAnalogico(raio() * 0.5f, false) : visual == 1 ? DesenhoAero.topoAnalogico(raio() * 0.5f, false) : DesenhoAero.topoAnalogico(raio() * 0.5f, false);
                    preso = visual == 2 ? DesenhoMinimal.topoAnalogico(raio() * 0.5f, true) : visual == 1 ? DesenhoAero.topoAnalogico(raio() * 0.5f, true) : DesenhoAero.topoAnalogico(raio() * 0.5f, true);
                    break;
                case MENU:
                    solto = visual == 2 ? DesenhoMinimal.menu(raio(), false) : visual == 1 ? DesenhoAero.menu(raio(), false) : DesenhoAero.menu(raio(), false);
                    preso = visual == 2 ? DesenhoMinimal.menu(raio(), true) : visual == 1 ? DesenhoAero.menu(raio(), true) : DesenhoAero.menu(raio(), true);
                    break;
            }
        }

        void reciclar() {
            for (Bitmap b : new Bitmap[]{solto, preso, base, nSolto, nPreso, nAro, nTopo, nTopoPreso}) if (b != null) b.recycle();
            if (bracos != null) for (Bitmap b : bracos) b.recycle();
            for (Bitmap b : nCruz.values()) b.recycle();
            nCruz.clear();
            solto = preso = base = nSolto = nPreso = nAro = nTopo = nTopoPreso = null;
            bracos = null;
        }

        // cruz no Neon: uma imagem por combinação de braços, feita na primeira vez que aparece
        Bitmap cruz(int b) {
            Bitmap x = nCruz.get(b);
            if (x == null) {
                final float r = raio();
                x = visual == HUD ? DesenhoNeon.imagem(r * 1.3f, (c, px, py) -> DesenhoHud.cruz(c, px, py, r, b))
                        : DesenhoNeon.imagem(r * 1.3f, (c, px, py) -> DesenhoNeon.cruz(c, px, py, r, b, 1));
                nCruz.put(b, x);
            }
            return x;
        }
    }

    private static final String LAYOUT = "luta1."; // posições do layout de ícones (as do primeiro ficam de lado)
    private final float densidade;
    private float dp; // dp de verdade vezes o encaixe na altura da tela (onSizeChanged)
    private final List<Controle> controles = new ArrayList<>();
    private final SharedPreferences prefs;
    private final Saida saida;
    private final Vibrator vibrador;
    private float tamanho = 1f, opacidade = 0.8f;
    private boolean vibrar = true, escondidos, editando, menuAberto;
    // visual: 1 Cristal (vidro, Aero), 2 Minimalista (traço; máscara 3D ao tocar), 3 Neon (isométrico), 4 HUD (a linguagem
    // do HUD da luta, DesenhoHud); o 0 não é usado (os números ficam como estão nas preferências gravadas)
    private static final String[] VISUAIS = {null, Tr.t("Cristal"), Tr.t("Minimalista"), Tr.t("Neon"), "HUD"},
            VISUAIS_ID = {null, "cristal", "minimalista", "neon", "hud"};
    private static final int NEON = 3, HUD = 4;
    private int visual;
    // direcional: 0 analógico neon fixo, 1 analógico neon flutuante (aparece onde o dedo encosta), 2 cruz
    private static final String[] ESTILOS = {Tr.t("Neon"), Tr.t("Flutuante"), Tr.t("Cruz")}, ESTILOS_ID = {"neon", "flutuante", "cruz"};
    private int estilo;
    // contexto dito pelo jogo (GameActivity.contexto): -1 desconhecido (tudo), 0 menu (só voltar; o toque vai à tela),
    // 1 seleção de personagem (direcional, OK, voltar, START), 2 luta (tudo menos OK/voltar)
    private int contexto = -1;
    private final Runnable consultaContexto = new Runnable() {
        @Override public void run() {
            int c = GameActivity.contexto();
            if (c != contexto) mudarContexto(c);
            postDelayed(this, 150);
        }
    };
    private boolean autoEscondidos; // um controle físico mexeu: some até o próximo toque
    private int dedoTela = -1;      // o dedo que está no painel de toque do Vita
    private int botoes;
    private final Paint colar = new Paint(Paint.FILTER_BITMAP_FLAG);
    private final RectF[] itens = new RectF[13];
    private final float[] meioAjuste = new float[13]; // Cristal: x entre o − e o + de cada ajuste
    private int selMenu;            // o item do menu na mão do controle
    private boolean menuNoControle; // o menu está sendo usado pelo controle: a linha escolhida acende

    ControlesView(Context ctx, Saida saida) {
        super(ctx);
        this.saida = saida;
        densidade = dp = ctx.getResources().getDisplayMetrics().density;
        prefs = ctx.getSharedPreferences("controles", Context.MODE_PRIVATE);
        DesenhoLuta.iniciar(ctx);
        if (Estilo.titulo == android.graphics.Typeface.DEFAULT_BOLD) Estilo.carregar(ctx); // a fonte do visual HUD
        vibrador = (Vibrator) ctx.getSystemService(Context.VIBRATOR_SERVICE);
        // Distâncias em dp a partir da âncora (0 esquerda/topo, 1 centro, 2 direita/base). Direita: o losango dos botões
        // de face e, num arco por cima, defender, magia e usar; esquerda: o analógico grande e a cruz pequena no alto.
        // Layout de luta (SFxT): o direcional de oito setores à esquerda; à direita socos em cima (LP MP HP = quadrado,
        // triângulo, R) e chutes embaixo (LK MK HK = cruz, círculo, L), como no Vita; acima, os atalhos de três
        // botões (3P, 3K) e o TAG (MP+MK, troca de lutador). START, SELECT e o ≡ no alto, no meio.
        controles.add(new Controle("lp", Tipo.BOTAO, QUADRADO, 0, 0, null, "LP", false, 2, 2, 190, 124, 30));
        controles.add(new Controle("mp", Tipo.BOTAO, TRIANGULO, 0, 0, null, "MP", false, 2, 2, 118, 124, 30));
        controles.add(new Controle("hp", Tipo.BOTAO, R2, 0, 0, null, "HP", false, 2, 2, 46, 124, 30));
        controles.add(new Controle("lk", Tipo.BOTAO, CRUZ, 0, 0, null, "LK", false, 2, 2, 190, 52, 30));
        controles.add(new Controle("mk", Tipo.BOTAO, CIRCULO, 0, 0, null, "MK", false, 2, 2, 118, 52, 30));
        controles.add(new Controle("hk", Tipo.BOTAO, L2, 0, 0, null, "HK", false, 2, 2, 46, 52, 30));
        controles.add(new Controle("3p", Tipo.BOTAO, QUADRADO | TRIANGULO | R2, 0, 0, null, "3P", false, 2, 2, 190, 190, 20));
        controles.add(new Controle("tag", Tipo.BOTAO, TRIANGULO | CIRCULO, 0, 0, null, "TAG", false, 2, 2, 118, 190, 20));
        controles.add(new Controle("3k", Tipo.BOTAO, CRUZ | CIRCULO | L2, 0, 0, null, "3K", false, 2, 2, 46, 190, 20));
        controles.add(new Controle("dpad", Tipo.ANALOGICO, 0, 0, 0, null, null, true, 0, 2, 104, 100, 76));
        controles.add(new Controle("sel", Tipo.BOTAO, SELECT, Icones.PAUSA, Desenho.CINZA, null, null, true, 1, 0, -70, 30, 18));
        controles.add(new Controle("sta", Tipo.BOTAO, START, Icones.INICIAR, Desenho.CINZA, null, null, false, 1, 0, 70, 30, 18));
        controles.add(new Controle("menu", Tipo.MENU, 0, 0, 0, null, null, false, 1, 0, 0, 30, 22));
        // seleção de personagem e menus: confirmar (cruz) e voltar (círculo), à direita embaixo
        controles.add(new Controle("ok", Tipo.BOTAO, CRUZ, 0, 0, null, Tr.t("OK"), false, 2, 2, 84, 84, 36));
        controles.add(new Controle("voltar", Tipo.BOTAO, CIRCULO, 0, 0, null, Tr.t("VOLTAR"), false, 2, 2, 176, 62, 28));
        ler();
    }

    private void ler() {
        tamanho = prefs.getFloat("tamanho", 1f);
        opacidade = prefs.getFloat("opacidade", 0.8f);
        vibrar = prefs.getBoolean("vibrar", true);
        escondidos = prefs.getBoolean("escondidos", false);
        visual = java.util.Arrays.asList(VISUAIS_ID).indexOf(prefs.getString("visual", "neon"));
        if (visual <= 0) visual = HUD;
        estilo = Math.max(0, java.util.Arrays.asList(ESTILOS_ID).indexOf(prefs.getString("direcional", "neon")));
        if (!prefs.getBoolean("v3", false)) { // uma vez: volta ao visual do DualSense (Cristal) e mostra os controles
            visual = 1;
            escondidos = false;
            prefs.edit().putBoolean("v3", true).putString("visual", "cristal").putBoolean("escondidos", false).apply();
        }
        if (!prefs.getBoolean("v4", false)) { // uma vez: o visual Neon passa a ser o padrão
            visual = NEON;
            prefs.edit().putBoolean("v4", true).putString("visual", "neon").apply();
        }
        if (!prefs.getBoolean("v5", false)) { // uma vez: o visual HUD passa a ser o padrão
            visual = HUD;
            prefs.edit().putBoolean("v5", true).putString("visual", "hud").apply();
        }
        for (Controle c : controles) {
            c.dx = prefs.getFloat(LAYOUT + c.id + ".x", c.dx0);
            c.dy = prefs.getFloat(LAYOUT + c.id + ".y", c.dy0);
            c.tam = prefs.getFloat(LAYOUT + c.id + ".t", c.tam0);
        }
        layoutPronto = prefs.getInt("layout_pronto", 0);
    }

    private void gravar() {
        SharedPreferences.Editor e = prefs.edit();
        e.putFloat("tamanho", tamanho).putFloat("opacidade", opacidade).putBoolean("vibrar", vibrar)
                .putBoolean("escondidos", escondidos).putString("visual", VISUAIS_ID[visual])
                .putString("direcional", ESTILOS_ID[estilo]);
        for (Controle c : controles)
            e.putFloat(LAYOUT + c.id + ".x", c.dx).putFloat(LAYOUT + c.id + ".y", c.dy).putFloat(LAYOUT + c.id + ".t", c.tam);
        e.putInt("layout_pronto", layoutPronto);
        e.apply();
    }

    // ---------------------------------------------------------------- layouts prontos
    // Só os botões de luta mudam (direcional, START/SELECT e ≡ ficam onde estão). Valores: dx e dy em dp a partir do
    // canto de baixo à direita e o raio. -1 = mexido à mão (Personalizado).
    private static final String[] LAYOUTS = {Tr.t("Padrão"), Tr.t("Arcade (8 botões)"), Tr.t("Arcade (6 botões)")};
    private static final String[] LAYOUT_IDS = {"lp", "mp", "hp", "3p", "lk", "mk", "hk", "3k", "tag"};
    // Arcade de 8 (painel Vewlix): socos em cima, chutes embaixo, 3P e 3K na quarta coluna, as colunas do meio mais
    // altas como no painel; o TAG pequeno acima, entre HP e 3P
    private static final float[][] ARCADE8 = {
            {254, 119, 28}, {184, 139, 28}, {114, 134, 28}, {44, 125, 28},
            {254, 52, 28}, {184, 72, 28}, {114, 67, 28}, {44, 58, 28}, {79, 196, 19}};
    // Arcade de 6: as duas fileiras escalonadas e, por cima, 3P · TAG · 3K pequenos
    private static final float[][] ARCADE6 = {
            {196, 118, 30}, {126, 134, 30}, {56, 128, 30}, {196, 200, 18},
            {196, 50, 30}, {126, 66, 30}, {56, 60, 30}, {56, 202, 18}, {126, 214, 18}};
    private int layoutPronto; // índice em LAYOUTS, -1 personalizado

    private String nomeLayout() { return layoutPronto >= 0 && layoutPronto < LAYOUTS.length ? LAYOUTS[layoutPronto] : Tr.t("Personalizado"); }

    private void aplicarLayout(int qual) {
        layoutPronto = qual;
        for (Controle c : controles) {
            int k = java.util.Arrays.asList(LAYOUT_IDS).indexOf(c.id);
            if (k < 0) continue;
            if (qual == 0) { c.dx = c.dx0; c.dy = c.dy0; c.tam = c.tam0; continue; }
            float[] v = (qual == 1 ? ARCADE8 : ARCADE6)[k];
            c.dx = v[0]; c.dy = v[1]; c.tam = v[2];
        }
        redesenhar();
    }

    private void redesenhar() {
        for (Controle c : controles) c.desenhar();
        invalidate();
    }

    @Override
    protected void onSizeChanged(int w, int h, int ow, int oh) {
        // o layout foi montado para 420 dp de altura: tela mais baixa (20:9) encolhe tudo na mesma proporção
        if (h > 0) dp = densidade * Math.min(1f, h / densidade / 420f);
        if (w > 0 && h > 0) redesenhar();
    }

    // um controle físico mexeu: os botões da tela somem até alguém tocar na tela
    void controleFisico() {
        if (previa) return; // arrumando os botões da tela: eles não somem
        if (!autoEscondidos) {
            autoEscondidos = true;
            soltarTudo();
            invalidate();
        }
    }

    private boolean visiveis() { return !escondidos && !autoEscondidos; }

    // o controle faz sentido na cena atual?
    // OK e VOLTAR só existem na seleção de personagem: na prévia não aparecem
    private static boolean soDaSelecao(Controle k) { return k.id.equals("ok") || k.id.equals("voltar"); }

    private boolean noContexto(Controle k) {
        if (k.tipo == Tipo.MENU) return true;
        boolean util = k.id.equals("ok") || k.id.equals("voltar");
        switch (contexto) {
            // menu: só voltar; o resto é toque na tela (o SFxT lê pelo SceSystemGesture, hle_gesture.cpp)
            case 0: return k.id.equals("voltar");
            case 1: return util || k.tipo == Tipo.DIRECIONAL || k.tipo == Tipo.ANALOGICO || k.bits == START;    // seleção de personagem
            default: return !util;                                                  // luta (ou desconhecido)
        }
    }

    private void mudarContexto(int c) {
        contexto = c;
        for (Controle k : controles)
            if (!noContexto(k) && k.dedo >= 0) { // solta o que sumiu
                k.dedo = -1; k.apertado = false; k.braco = 0; k.kx = k.ky = 0; k.fx = Float.NaN;
            }
        enviar();
        invalidate();
    }

    @Override
    protected void onAttachedToWindow() {
        super.onAttachedToWindow();
        post(consultaContexto);
    }

    @Override
    protected void onDetachedFromWindow() {
        removeCallbacks(consultaContexto);
        super.onDetachedFromWindow();
    }

    // ---------------------------------------------------------------- desenho
    @Override
    protected void onDraw(Canvas c) {
        int alfa = (int) (opacidade * 255);
        boolean animando = false;
        long agora = android.os.SystemClock.uptimeMillis();
        float passo = ultimoQuadro == 0 ? 16 : Math.min(50, agora - ultimoQuadro);
        ultimoQuadro = agora;
        if (previa && editando && !menuAberto) painelPrevia(c);
        else pvCaixa.setEmpty();
        for (Controle k : controles) {
            if (previa && soDaSelecao(k)) continue;
            if (k.tipo != Tipo.MENU && !visiveis() && !editando) continue;
            if (!editando && !noContexto(k)) continue;
            colar.setAlpha(k.tipo == Tipo.MENU ? Math.max(alfa, 170) : alfa);
            float cx = k.cx(), cy = k.cy();
            if ((visual == NEON || visual == HUD) && k.nSolto != null) {
                animando |= desenharNeon(c, k, cx, cy, alfa, agora, passo);
                if (editando) contornoEdicao(c, k, cx, cy);
                continue;
            }
            switch (k.tipo) {
                case DIRECIONAL:
                    if (k.base == null) break;
                    centro(c, k.base, cx, cy);
                    { // braços (1 cima, 2 direita, 4 baixo, 8 esquerda) -> setor 0..7 no sentido horário
                        int[] setor = {-1, 0, 2, 1, 4, -1, 3, -1, 6, 7, -1, -1, 5, -1, -1, -1};
                        int st = setor[k.braco & 15];
                        if (st >= 0 && k.bracos != null && st < k.bracos.length) centro(c, k.bracos[st], cx, cy);
                    }
                    break;
                case ANALOGICO:
                    if (k.base == null) break;
                    centro(c, k.base, cx, cy);
                    float alc = k.raio() * 0.55f;
                    centro(c, k.dedo >= 0 ? k.preso : k.solto, cx + k.kx * alc, cy + k.ky * alc);
                    break;
                default:
                    Bitmap b = k.apertado ? k.preso : k.solto;
                    if (b != null) centro(c, b, cx, cy);
            }
            if (editando) contornoEdicao(c, k, cx, cy);
        }
        if (animando && !menuAberto) postInvalidateOnAnimation();
        if (editando && !previa) {
            faixa(c, Tr.t("Arraste os controles  ·  toque no ≡ para terminar"));
            botoesEdicao(c);
        }
        if (previa && !menuAberto) botaoLancador(c);
        else btLancador.setEmpty();
        if (menuAberto) painel(c);
        avisarTopoLivre();
    }

    private long ultimoQuadro;

    private void contornoEdicao(Canvas c, Controle k, float cx, float cy) {
        if (k.tipo == Tipo.MENU) return; // contorno tracejado no que dá para arrastar
        Paint e = new Paint(Paint.ANTI_ALIAS_FLAG);
        e.setStyle(Paint.Style.STROKE);
        e.setStrokeWidth(1.5f * dp);
        e.setColor(visual == NEON ? 0xAA22E1FF : 0xAAFF8A30);
        e.setPathEffect(new android.graphics.DashPathEffect(new float[]{6 * dp, 4 * dp}, 0));
        c.drawCircle(cx, cy, k.raio() * 1.08f, e);
    }

    private final Paint neonColar = new Paint(Paint.FILTER_BITMAP_FLAG | Paint.ANTI_ALIAS_FLAG);
    private final Paint neonOnda = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final android.graphics.Matrix neonM = new android.graphics.Matrix();

    private void colarNeon(Canvas c, Bitmap b, float cx, float cy, float escala, float giro, int alfa) {
        if (b == null || alfa <= 0) return;
        neonM.reset();
        neonM.postTranslate(-b.getWidth() / 2f, -b.getHeight() / 2f);
        if (giro != 0) neonM.postRotate(giro);
        if (escala != 1) neonM.postScale(escala, escala);
        neonM.postTranslate(cx, cy);
        neonColar.setAlpha(Math.max(0, Math.min(255, alfa)));
        c.drawBitmap(b, neonM, neonColar);
    }

    // Neon: animações (afundar ao apertar, onda de luz, quique ao soltar, aro girando); true = ainda animando
    private boolean desenharNeon(Canvas c, Controle k, float cx, float cy, int alfa, long agora, float passo) {
        boolean anim = false;
        if (k.tipo == Tipo.DIRECIONAL) {
            boolean ativo = k.dedo >= 0;
            boolean flutua = estilo == 1;
            int a = flutua && !ativo ? Math.round(alfa * 0.35f) : alfa; // flutuante parado: só um fantasma no lugar
            if (estilo == 2) { // cruz
                colarNeon(c, k.cruz(k.braco & 15), cx, cy, 1, 0, a);
                return false;
            }
            float alvo = ativo ? 1 : 0;
            k.afundar += (alvo - k.afundar) * Math.min(1, passo / 90f);
            if (Math.abs(alvo - k.afundar) > 0.01f) anim = true;
            colarNeon(c, k.nSolto, cx, cy, 1, 0, Math.round(a * (1 - k.afundar)));
            colarNeon(c, k.nPreso, cx, cy, 1, 0, Math.round(a * k.afundar));
            if (ativo) { k.giro = (k.giro + passo * 0.25f) % 360; anim = true; }
            colarNeon(c, k.nAro, cx, cy, 1, visual == HUD ? 0 : k.giro, a);
            float alc = k.raio() * 0.5f;
            colarNeon(c, ativo ? k.nTopoPreso : k.nTopo, cx + k.kx * alc, cy + k.ky * alc, 1, 0, a);
            return anim;
        }
        // botões: a face afunda rápido ao apertar e volta com um quique
        float alvo = k.apertado ? 1 : 0;
        float vel = k.apertado ? passo / 45f : passo / 110f;
        if (k.afundar < alvo) k.afundar = Math.min(alvo, k.afundar + vel);
        else if (k.afundar > alvo) k.afundar = Math.max(alvo, k.afundar - vel);
        if (k.afundar != alvo) anim = true;
        float escala = 1;
        if (k.soltouT >= 0) {
            float t = (agora - k.soltouT) / 240f;
            if (t < 1) { escala = 1 + 0.07f * (float) Math.sin(t * Math.PI) * (1 - t); anim = true; }
            else k.soltouT = -1;
        }
        colarNeon(c, k.nSolto, cx, cy, escala, 0, Math.round(alfa * (1 - k.afundar)));
        colarNeon(c, k.nPreso, cx, cy, escala, 0, Math.round(alfa * k.afundar));
        if (k.ondaT >= 0) { // onda de luz que sai do botão
            float t = (agora - k.ondaT) / 380f;
            if (t < 1) {
                int[] cor = visual == HUD ? new int[]{0, DesenhoHud.corDestaque(k.golpe() ? k.rotulo : null)}
                        : DesenhoNeon.cores(k.golpe() ? k.rotulo : null);
                float e = 1 - (1 - t) * (1 - t), r = k.raio() * (1.0f + 0.8f * e);
                neonOnda.setStyle(Paint.Style.STROKE);
                neonOnda.setStrokeWidth(k.raio() * 0.12f * (1 - t));
                neonOnda.setColor((cor[1] & 0x00FFFFFF) | (Math.round(alfa * 0.85f * (1 - t)) << 24));
                c.drawCircle(cx, cy, r, neonOnda);
                anim = true;
            } else k.ondaT = -1;
        }
        return anim;
    }

    // o aviso de troféu desce para baixo dos controles que cruzam o meio de cima da tela (pausa, ≡, ...)
    private void avisarTopoLivre() {
        float w = getWidth(), h = getHeight();
        if (w <= 0 || h <= 0) return;
        float baixo = 0;
        for (Controle k : controles) {
            if (previa && soDaSelecao(k)) continue;
            if (k.tipo != Tipo.MENU && !visiveis() && !editando) continue;
            if (!editando && !noContexto(k)) continue;
            float r = k.raio() * (k.tipo == Tipo.BOTAO ? 1.1f : 1f), cx = k.cx(), cy = k.cy();
            if (Math.abs(cx - w / 2) > w * 0.26f + r || cy - r > h * 0.45f) continue;
            baixo = Math.max(baixo, cy + r);
        }
        float frac = baixo / h;
        if (Math.abs(frac - topoLivre) < 0.002f) return;
        topoLivre = frac;
        GameActivity.topoLivreTrofeu(frac);
    }

    private void comecarEdicao() {
        antesDeEditar = new float[controles.size() * 3];
        for (int i = 0; i < controles.size(); i++) {
            antesDeEditar[3 * i] = controles.get(i).dx;
            antesDeEditar[3 * i + 1] = controles.get(i).dy;
            antesDeEditar[3 * i + 2] = controles.get(i).tam;
        }
        antesLayout = layoutPronto;
        antesOp = opacidade;
        antesTam = tamanho;
        antesVisual = visual;
        antesEstilo = estilo;
        antesVibrar = vibrar;
        editando = true;
        escondidos = false;
        menuAberto = false;
    }
    private float antesOp, antesTam;
    private int antesVisual, antesEstilo, antesLayout;
    private boolean antesVibrar;

    // sai do modo de edição (as posições ficam) e volta ao menu, de onde ele veio
    private void terminarEdicao() {
        if (previa) return;
        editando = false;
        arrastado = null;
        menuAberto = true;
        gravar();
        tique();
        invalidate();
    }

    private void desfazerEdicao() {
        if (antesDeEditar == null) return;
        boolean tamMudou = false;
        for (int i = 0; i < controles.size() && 3 * i + 2 < antesDeEditar.length; i++) {
            Controle c = controles.get(i);
            c.dx = antesDeEditar[3 * i];
            c.dy = antesDeEditar[3 * i + 1];
            if (c.tam != antesDeEditar[3 * i + 2]) { c.tam = antesDeEditar[3 * i + 2]; tamMudou = true; }
        }
        layoutPronto = antesLayout;
        opacidade = antesOp;
        vibrar = antesVibrar;
        if (tamMudou || tamanho != antesTam || visual != antesVisual || estilo != antesEstilo) {
            tamanho = antesTam;
            visual = antesVisual;
            estilo = antesEstilo;
            redesenhar();
        }
        gravar();
        tique();
        invalidate();
    }

    // o voltar do sistema: sai da edição ou fecha o menu; false se não havia nada aberto
    boolean voltar() {
        if (previa) return false; // a GameActivity volta ao lançador
        if (editando) { terminarEdicao(); return true; }
        if (menuAberto) { menuAberto = false; invalidate(); return true; }
        return false;
    }

    // na prévia: "‹ Voltar ao lançador" no meio, embaixo (entre os analógicos)
    private void botaoLancador(Canvas c) {
        String s = Tr.t("Voltar ao lançador");
        Paint t = Estilo.texto(dp, Estilo.T_BOTAO, 0xFF1C1C1E);
        t.setTextSize(15 * dp);
        float h = 44 * dp, w = t.measureText(s) + 64 * dp, cx = getWidth() / 2f, cy = getHeight() - 36 * dp - h / 2;
        btLancador.set(cx - w / 2, cy - h / 2, cx + w / 2, cy + h / 2);
        Estilo.sombra(c, btLancador, h / 2, dp, 0.5f);
        Paint f = new Paint(Paint.ANTI_ALIAS_FLAG);
        f.setShader(new LinearGradient(0, btLancador.top, 0, btLancador.bottom, 0xFFFFFFFF, 0xFFEDEDF0, Shader.TileMode.CLAMP));
        c.drawPath(Estilo.capsula(btLancador), f);
        Paint seta = new Paint(Paint.ANTI_ALIAS_FLAG); // ‹ desenhada, como os ícones de traço do lançador
        seta.setStyle(Paint.Style.STROKE);
        seta.setStrokeWidth(2 * dp);
        seta.setStrokeCap(Paint.Cap.ROUND);
        seta.setStrokeJoin(Paint.Join.ROUND);
        seta.setColor(0xFF1C1C1E);
        float sx = btLancador.left + 24 * dp;
        Path p = new Path();
        p.moveTo(sx + 4 * dp, cy - 6 * dp);
        p.lineTo(sx - 2 * dp, cy);
        p.lineTo(sx + 4 * dp, cy + 6 * dp);
        c.drawPath(p, seta);
        c.drawText(s, sx + 16 * dp, cy + t.getTextSize() * 0.36f, t);
    }

    // "‹ Voltar" e "Desfazer" embaixo da faixa, no meio
    private void botoesEdicao(Canvas c) {
        String v = "‹  " + Tr.t("Voltar"), d = Tr.t("Desfazer");
        Paint t = new Paint(Paint.ANTI_ALIAS_FLAG);
        t.setTypeface(DesenhoAero.SISTEMA);
        t.setTextSize(14 * dp);
        t.setTextAlign(Paint.Align.CENTER);
        float h = 38 * dp, gap = 12 * dp, cy = 74 * dp + 17 * dp + 12 * dp + h / 2;
        float wv = t.measureText(v) + 40 * dp, wd = t.measureText(d) + 40 * dp, x0 = getWidth() / 2f - (wv + gap + wd) / 2;
        btVoltar.set(x0, cy - h / 2, x0 + wv, cy + h / 2);
        btDesfazer.set(btVoltar.right + gap, cy - h / 2, btVoltar.right + gap + wd, cy + h / 2);
        for (int i = 0; i < 2; i++) {
            RectF r = i == 0 ? btVoltar : btDesfazer;
            Paint f = new Paint(Paint.ANTI_ALIAS_FLAG);
            Paint a = new Paint(Paint.ANTI_ALIAS_FLAG);
            a.setStyle(Paint.Style.STROKE);
            a.setStrokeWidth(1.2f * dp);
            if (i == 0) { // o principal: branco
                f.setColor(0xF2FFFFFF);
                a.setColor(0xFFFFFFFF);
            } else {
                f.setShader(new LinearGradient(0, r.top, 0, r.bottom, 0xD9303236, 0xF0101113, Shader.TileMode.CLAMP));
                a.setColor(0x66FFFFFF);
            }
            Paint s = new Paint(Paint.ANTI_ALIAS_FLAG);
            s.setColor(0x80000000);
            s.setMaskFilter(new android.graphics.BlurMaskFilter(8 * dp, android.graphics.BlurMaskFilter.Blur.NORMAL));
            c.drawRoundRect(new RectF(r.left, r.top + 4 * dp, r.right, r.bottom + 4 * dp), h / 2, h / 2, s);
            c.drawRoundRect(r, h / 2, h / 2, f);
            c.drawRoundRect(r, h / 2, h / 2, a);
            t.setColor(i == 0 ? 0xFF101113 : 0xFFF7FAFF);
            c.drawText(i == 0 ? v : d, r.centerX(), r.centerY() + t.getTextSize() * 0.36f, t);
        }
    }

    // a arte do fundo da prévia, desfocada (três reduções com filtro): o que aparece por trás do vidro do painel
    private Bitmap fundoBorrado;

    void fundoPrevia(Bitmap img) {
        if (img == null) return;
        Bitmap a = Bitmap.createScaledBitmap(img, Math.max(1, img.getWidth() / 6), Math.max(1, img.getHeight() / 6), true);
        Bitmap b = Bitmap.createScaledBitmap(a, Math.max(1, a.getWidth() / 4), Math.max(1, a.getHeight() / 4), true);
        fundoBorrado = Bitmap.createScaledBitmap(b, a.getWidth(), a.getHeight(), true);
        invalidate();
    }

    // o painel da prévia na linguagem do lançador (Estilo): vidro com a arte desfocada atrás, véu escuro, reflexo no
    // alto, borda fina clara, cantos contínuos, Inter; os ajustes em cápsula e os botões em vidro
    private void painelPrevia(Canvas c) {
        float topoLivre = 58 * dp, baixo = getHeight() - 36 * dp - 44 * dp - 14 * dp;
        float cab = 48 * dp, bot = 50 * dp, pad = 10 * dp;
        float linha = Math.max(24 * dp, Math.min(32 * dp, (baixo - topoLivre - cab - bot - 2 * pad) / PV_ITENS.length));
        float w = Math.min(getWidth() * 0.44f, 400 * dp), h = cab + linha * PV_ITENS.length + bot + 2 * pad;
        float cy = (topoLivre + baixo) / 2;
        pvCaixa.set(getWidth() / 2f - w / 2, cy - h / 2, getWidth() / 2f + w / 2, cy + h / 2);
        RectF cx = pvCaixa;
        float raio = 24 * dp;
        Path forma = Estilo.squircle(cx, raio);
        Estilo.sombra(c, cx, raio, dp, 0.45f);
        if (fundoBorrado != null) {
            c.save();
            c.clipPath(forma);
            c.drawBitmap(fundoBorrado, null, new RectF(0, 0, getWidth(), getHeight()), new Paint(Paint.FILTER_BITMAP_FLAG));
            c.restore();
        }
        Paint f = new Paint(Paint.ANTI_ALIAS_FLAG);
        f.setColor(((int) (255 * (fundoBorrado != null ? 0.40f : 0.78f)) << 24) | 0x16161A);
        c.drawPath(forma, f);
        f.setShader(new LinearGradient(0, cx.top, 0, cx.top + 64 * dp, 0x1FFFFFFF, 0x00FFFFFF, Shader.TileMode.CLAMP));
        c.drawPath(forma, f);
        Paint borda = new Paint(Paint.ANTI_ALIAS_FLAG);
        borda.setStyle(Paint.Style.STROKE);
        borda.setStrokeWidth(Math.max(1f, 0.75f * dp));
        borda.setShader(new LinearGradient(0, cx.top, 0, cx.bottom, 0x52FFFFFF, 0x0AFFFFFF, Shader.TileMode.CLAMP));
        c.drawPath(forma, borda);

        float xl = cx.left + 22 * dp, xr = cx.right - 22 * dp;
        Paint ti = Estilo.texto(dp, Estilo.T_TITULO, Estilo.TEXTO_1);
        ti.setTextSize(19 * dp);
        c.drawText(Tr.t("Controles na tela"), xl, cx.top + pad + 22 * dp, ti);
        Paint di = Estilo.texto(dp, Estilo.T_NOTA, Estilo.TEXTO_2);
        di.setTextSize(12 * dp);
        c.drawText(Tr.t("Arraste os botões para mudar de lugar"), xl, cx.top + pad + 40 * dp, di);

        String[] t = textosMenu();
        Paint sep = new Paint();
        sep.setColor(Estilo.SEPARADOR);
        float y0 = cx.top + pad + cab;
        for (int r = 0; r < PV_ITENS.length; r++) {
            int i = PV_ITENS[r];
            float y = y0 + linha * r;
            pvLinhas[r] = new RectF(cx.left, y, cx.right, y + linha);
            if (r > 0) c.drawRect(xl, y, xr, y + Math.max(1f, 0.5f * dp), sep);
            String[] partes = t[i].split(" {3}");
            Paint n = Estilo.texto(dp, Estilo.T_CORPO, Estilo.TEXTO_1);
            n.setTextSize(Math.min(14.5f * dp, linha * 0.5f));
            float mid = y + linha / 2, by = mid + n.getTextSize() * 0.36f;
            c.drawText(partes[0], xl, by, n);
            if (partes.length < 2) continue;
            if (i == 1 || i == 2) { // − valor + numa cápsula só, como o seletor do lançador
                float ch = Math.min(linha - 6 * dp, 26 * dp), cw = 128 * dp;
                RectF cap = new RectF(xr - cw, mid - ch / 2, xr, mid + ch / 2);
                Paint pf = new Paint(Paint.ANTI_ALIAS_FLAG);
                pf.setColor(Estilo.PREENCHIDO);
                c.drawPath(Estilo.capsula(cap), pf);
                Paint pb = new Paint(Paint.ANTI_ALIAS_FLAG);
                pb.setStyle(Paint.Style.STROKE);
                pb.setStrokeWidth(Math.max(1f, 0.6f * dp));
                pb.setColor(0x1FFFFFFF);
                c.drawPath(Estilo.capsula(cap), pb);
                float seg = 36 * dp;
                c.drawRect(cap.left + seg, cap.top + 5 * dp, cap.left + seg + Math.max(1f, 0.5f * dp), cap.bottom - 5 * dp, sep);
                c.drawRect(cap.right - seg, cap.top + 5 * dp, cap.right - seg + Math.max(1f, 0.5f * dp), cap.bottom - 5 * dp, sep);
                Paint sinal = new Paint(Paint.ANTI_ALIAS_FLAG);
                sinal.setColor(Estilo.TEXTO_1);
                sinal.setStrokeWidth(1.6f * dp);
                sinal.setStrokeCap(Paint.Cap.ROUND);
                float sm = 5 * dp, xm = cap.left + seg / 2, xp = cap.right - seg / 2;
                c.drawLine(xm - sm, mid, xm + sm, mid, sinal);
                c.drawLine(xp - sm, mid, xp + sm, mid, sinal);
                c.drawLine(xp, mid - sm, xp, mid + sm, sinal);
                Paint v = Estilo.texto(dp, Estilo.T_LEGENDA, Estilo.TEXTO_1);
                v.setTextSize(Math.min(13 * dp, linha * 0.45f));
                v.setTextAlign(Paint.Align.CENTER);
                c.drawText(partes[1], cap.centerX(), mid + v.getTextSize() * 0.36f, v);
                pvMeio[r] = cap.centerX();
            } else { // valor apagado e a seta: tocar troca
                Paint sc = new Paint(Paint.ANTI_ALIAS_FLAG);
                sc.setStyle(Paint.Style.STROKE);
                sc.setStrokeWidth(1.6f * dp);
                sc.setStrokeCap(Paint.Cap.ROUND);
                sc.setStrokeJoin(Paint.Join.ROUND);
                sc.setColor(Estilo.TEXTO_3);
                Path seta = new Path();
                seta.moveTo(xr - 5 * dp, mid - 5 * dp);
                seta.lineTo(xr, mid);
                seta.lineTo(xr - 5 * dp, mid + 5 * dp);
                c.drawPath(seta, sc);
                Paint v = Estilo.texto(dp, Estilo.T_CORPO, Estilo.TEXTO_2);
                v.setTextSize(n.getTextSize());
                v.setTextAlign(Paint.Align.RIGHT);
                c.drawText(partes[1], xr - 14 * dp, by, v);
                pvMeio[r] = 0;
            }
        }

        // embaixo: Desfazer e Posições originais, cápsulas de vidro
        Paint bt = Estilo.texto(dp, Estilo.T_BOTAO, Estilo.TEXTO_1);
        bt.setTextSize(14 * dp);
        bt.setTextAlign(Paint.Align.CENTER);
        float bh = 38 * dp, gap = 10 * dp, byc = cx.bottom - pad - 4 * dp - bh / 2;
        float bwd = (xr - xl - gap) / 2;
        btDesfazer.set(xl, byc - bh / 2, xl + bwd, byc + bh / 2);
        btOriginais.set(btDesfazer.right + gap, byc - bh / 2, xr, byc + bh / 2);
        for (int k = 0; k < 2; k++) {
            RectF r = k == 0 ? btDesfazer : btOriginais;
            Path cp = Estilo.capsula(r);
            Paint bf = new Paint(Paint.ANTI_ALIAS_FLAG);
            bf.setColor(Estilo.SELECIONADO);
            c.drawPath(cp, bf);
            bf.setShader(new LinearGradient(0, r.top, 0, r.bottom, 0x1AFFFFFF, 0x00FFFFFF, Shader.TileMode.CLAMP));
            c.drawPath(cp, bf);
            Paint ba = new Paint(Paint.ANTI_ALIAS_FLAG);
            ba.setStyle(Paint.Style.STROKE);
            ba.setStrokeWidth(Math.max(1f, 0.75f * dp));
            ba.setShader(new LinearGradient(0, r.top, 0, r.bottom, 0x47FFFFFF, 0x0AFFFFFF, Shader.TileMode.CLAMP));
            c.drawPath(cp, ba);
            c.drawText(k == 0 ? Tr.t("Desfazer") : Tr.t("Posições originais"), r.centerX(), r.centerY() + bt.getTextSize() * 0.36f, bt);
        }
    }

    // toque fora dos controles na prévia: botão de voltar, botões do painel ou uma linha de ajuste
    private void tocarPrevia(float x, float y) {
        if (btLancador.contains(x, y)) { tique(); saida.voltarAoLancador(); return; }
        if (!pvCaixa.contains(x, y)) return;
        if (btDesfazer.contains(x, y)) { desfazerEdicao(); return; }
        if (btOriginais.contains(x, y)) { acionarItem(10, true); return; }
        for (int r = 0; r < PV_ITENS.length; r++) {
            if (pvLinhas[r] == null || !pvLinhas[r].contains(x, y)) continue;
            int i = PV_ITENS[r];
            boolean mais = pvMeio[r] <= 0 || x > pvMeio[r];
            acionarItem(i, mais);
            return;
        }
    }

    private void centro(Canvas c, Bitmap b, float cx, float cy) {
        c.drawBitmap(b, cx - b.getWidth() / 2f, cy - b.getHeight() / 2f, colar);
    }

    // aviso em cima: cápsula de vidro com o texto do sistema
    private void faixa(Canvas c, String s) {
        Paint t = new Paint(Paint.ANTI_ALIAS_FLAG);
        t.setTypeface(DesenhoAero.SISTEMA);
        t.setTextSize(13 * dp);
        t.setTextAlign(Paint.Align.CENTER);
        float w = t.measureText(s) + 36 * dp, cx = getWidth() / 2f, cy = 74 * dp;
        RectF r = new RectF(cx - w / 2, cy - 17 * dp, cx + w / 2, cy + 17 * dp);
        Paint f = new Paint(Paint.ANTI_ALIAS_FLAG);
        f.setShader(new LinearGradient(0, r.top, 0, r.bottom, visual == 2 ? 0xE0303236 : 0xE0304662, visual == 2 ? 0xF0101113 : 0xF00C1420, Shader.TileMode.CLAMP));
        c.drawRoundRect(r, r.height() / 2, r.height() / 2, f);
        Paint a = new Paint(Paint.ANTI_ALIAS_FLAG);
        a.setStyle(Paint.Style.STROKE);
        a.setStrokeWidth(1 * dp);
        a.setColor(0x59FFFFFF);
        c.drawRoundRect(r, r.height() / 2, r.height() / 2, a);
        t.setColor(0xFFF7FAFF);
        c.drawText(s, cx, cy + t.getTextSize() * 0.36f, t);
    }

    // o menu dos controles
    private String[] textosMenu() {
        return new String[]{
                Tr.t("Continuar"),
                Tr.t("Opacidade   ") + Math.round(opacidade * 100) + "%",
                Tr.t("Tamanho   ") + Math.round(tamanho * 100) + "%",
                Tr.t("Vibração   ") + (vibrar ? Tr.t("ligada") : Tr.t("desligada")),
                Tr.t("Visual   ") + VISUAIS[visual],
                Tr.t("Direcional   ") + ESTILOS[estilo],
                Tr.t("Layout   ") + nomeLayout(),
                Tr.t("Opções gráficas"),
                escondidos ? Tr.t("Mostrar controles") : Tr.t("Esconder controles"),
                Tr.t("Mudar posições"),
                Tr.t("Posições originais"),
                Tr.t("Voltar ao lançador"),
                Tr.t("Fechar o jogo")};
    }

    private RectF caixaMenu() {
        float w = Math.min(getWidth() * 0.62f, 460 * dp), h = Math.min(getHeight() * 0.9f, 400 * dp);
        return new RectF((getWidth() - w) / 2, (getHeight() - h) / 2, (getWidth() + w) / 2, (getHeight() + h) / 2);
    }

    private void painel(Canvas c) { painelCristal(c); }

    // o menu no visual Cristal: painel de vidro escuro de cantos grandes, texto do sistema, linhas finas entre os itens
    private void painelCristal(Canvas c) {
        Paint veu = new Paint();
        veu.setColor(0x8C000000);
        c.drawRect(0, 0, getWidth(), getHeight(), veu);
        RectF cx = caixaMenu();
        float raio = 22 * dp;
        Paint sombra = new Paint(Paint.ANTI_ALIAS_FLAG);
        sombra.setColor(0x99000000);
        sombra.setMaskFilter(new android.graphics.BlurMaskFilter(24 * dp, android.graphics.BlurMaskFilter.Blur.NORMAL));
        c.drawRoundRect(new RectF(cx.left, cx.top + 8 * dp, cx.right, cx.bottom + 8 * dp), raio, raio, sombra);
        Paint corpo = new Paint(Paint.ANTI_ALIAS_FLAG);
        // vidro neutro do lançador (Estilo): sem a arte atrás, o véu fica mais fechado
        corpo.setShader(new LinearGradient(0, cx.top, 0, cx.bottom, new int[]{0xEB222228, 0xF016161A, 0xF50E0E12}, null, Shader.TileMode.CLAMP));
        Path forma = Estilo.squircle(cx, raio);
        c.drawPath(forma, corpo);
        c.save();
        c.clipPath(forma);
        Paint brilho = new Paint(Paint.ANTI_ALIAS_FLAG); // o brilho do Aero na parte de cima
        RectF ov = new RectF(cx.left - cx.width() * 0.1f, cx.top - cx.height() * 0.32f, cx.right + cx.width() * 0.1f, cx.top + cx.height() * 0.22f);
        brilho.setShader(new LinearGradient(0, cx.top, 0, cx.top + 64 * dp, 0x1FFFFFFF, 0x00FFFFFF, Shader.TileMode.CLAMP));
        c.drawRect(cx, brilho);
        c.restore();
        Paint aro = new Paint(Paint.ANTI_ALIAS_FLAG);
        aro.setStyle(Paint.Style.STROKE);
        aro.setStrokeWidth(Math.max(1f, 0.75f * dp));
        aro.setShader(new LinearGradient(0, cx.top, 0, cx.bottom, 0x52FFFFFF, 0x0AFFFFFF, Shader.TileMode.CLAMP));
        c.drawPath(forma, aro);

        String[] t = textosMenu();
        float topo = cx.top + 12 * dp, passo = (cx.height() - 24 * dp) / t.length;
        Paint linha = new Paint();
        linha.setColor(Estilo.SEPARADOR);
        for (int i = 0; i < t.length; i++) {
            float y = topo + passo * i;
            itens[i] = new RectF(cx.left, y, cx.right, y + passo);
            if (i > 0) c.drawRect(cx.left + 20 * dp, y, cx.right - 20 * dp, y + Math.max(1f, 0.6f * dp), linha);
            if (menuNoControle && i == selMenu) { // a linha na mão do controle
                Paint sel = new Paint(Paint.ANTI_ALIAS_FLAG);
                sel.setColor(Estilo.SELECIONADO);
                RectF q = new RectF(cx.left + 10 * dp, y + 1.5f * dp, cx.right - 10 * dp, y + passo - 1.5f * dp);
                c.drawRoundRect(q, 10 * dp, 10 * dp, sel);
                Paint aroSel = new Paint(Paint.ANTI_ALIAS_FLAG);
                aroSel.setStyle(Paint.Style.STROKE);
                aroSel.setStrokeWidth(1.4f * dp);
                aroSel.setColor(0xB3FFFFFF);
                c.drawRoundRect(q, 10 * dp, 10 * dp, aroSel);
            }
            boolean ajuste = i >= 1 && i <= 2;
            String[] partes = t[i].split(" {3}");
            Paint n = new Paint(Paint.ANTI_ALIAS_FLAG);
            n.setTypeface(i == 0 ? Estilo.semi : Estilo.regular);
            n.setTextSize(Math.min(15 * dp, passo * 0.4f));
            n.setColor(i >= t.length - 2 ? Estilo.VERMELHO : Estilo.TEXTO_1);
            float by = y + passo / 2 + n.getTextSize() * 0.36f;
            c.drawText(partes[0], cx.left + 22 * dp, by, n);
            if (partes.length > 1) { // o valor à direita, mais apagado; os ajustes com − e +
                Paint v = new Paint(n);
                v.setTypeface(Estilo.regular);
                v.setColor(Estilo.TEXTO_2);
                v.setTextAlign(Paint.Align.RIGHT);
                String val = ajuste ? "−    " + partes[1] + "    +" : partes[1];
                c.drawText(val, cx.right - 22 * dp, by, v);
                if (ajuste) meioAjuste[i] = cx.right - 22 * dp - v.measureText(val) / 2; // à esquerda daqui é −
            }
        }
    }

    private void tocarMenu(float x, float y) {
        RectF cx = caixaMenu();
        if (!cx.contains(x, y)) {
            menuAberto = false;
            invalidate();
            return;
        }
        int i = -1;
        for (int k = 0; k < itens.length; k++) if (itens[k] != null && itens[k].contains(x, y)) i = k;
        boolean mais = x > (i >= 0 && meioAjuste[i] > 0 ? meioAjuste[i] : cx.centerX());
        menuNoControle = false;
        if (i >= 0) selMenu = i;
        acionarItem(i, mais);
    }

    private void acionarItem(int i, boolean mais) {
        switch (i) {
            case 0: menuAberto = false; break;
            case 1: opacidade = Math.max(0.2f, Math.min(1f, opacidade + (mais ? 0.1f : -0.1f))); break;
            case 2:
                tamanho = Math.max(0.6f, Math.min(1.5f, tamanho + (mais ? 0.1f : -0.1f)));
                redesenhar();
                break;
            case 3: vibrar = !vibrar; break;
            case 4: visual = visual >= HUD ? 1 : visual + 1; redesenhar(); break;
            case 5: estilo = (estilo + 1) % ESTILOS.length; redesenhar(); break;
            case 6: { // o próximo layout pronto (ou o anterior); do Personalizado vai ao Padrão
                int n = LAYOUTS.length;
                aplicarLayout(layoutPronto < 0 ? 0 : (layoutPronto + (mais ? 1 : n - 1)) % n);
                break;
            }
            case 7: menuAberto = false; GameActivity.nativeMenuGraficos(); break; // menu do vitart, dentro do jogo
            case 8: escondidos = !escondidos; menuAberto = false; break;
            case 9: comecarEdicao(); break;
            case 10:
                for (Controle c : controles) { c.dx = c.dx0; c.dy = c.dy0; c.tam = c.tam0; }
                layoutPronto = 0;
                tamanho = 1f;
                redesenhar();
                break;
            case 11: menuAberto = false; saida.voltarAoLancador(); break;
            case 12: menuAberto = false; saida.sair(); break;
            default: return;
        }
        tique();
        gravar();
        invalidate();
    }

    // ---------------------------------------------------------------- o menu pelo controle
    boolean menuAberto() { return menuAberto; }

    // o botão Home do controle (ou L3+R3): abre e fecha
    void alternarMenu() {
        if (editando) { terminarEdicao(); return; }
        menuAberto = !menuAberto;
        if (menuAberto) { selMenu = 0; menuNoControle = true; soltarTudo(); enviar(); }
        tique();
        invalidate();
    }

    // tecla do controle com o menu aberto: cima/baixo andam, esquerda/direita mudam o valor, ✕ escolhe, ○ fecha
    void teclaMenu(int k) {
        int n = textosMenu().length;
        menuNoControle = true;
        switch (k) {
            case KeyEvent.KEYCODE_DPAD_UP: selMenu = (selMenu + n - 1) % n; tique(); break;
            case KeyEvent.KEYCODE_DPAD_DOWN: selMenu = (selMenu + 1) % n; tique(); break;
            case KeyEvent.KEYCODE_DPAD_LEFT: case KeyEvent.KEYCODE_BUTTON_L1:
                if (selMenu >= 1 && selMenu <= 6) acionarItem(selMenu, false);
                break;
            case KeyEvent.KEYCODE_DPAD_RIGHT: case KeyEvent.KEYCODE_BUTTON_R1:
                if (selMenu >= 1 && selMenu <= 6) acionarItem(selMenu, true);
                break;
            case KeyEvent.KEYCODE_BUTTON_A: case KeyEvent.KEYCODE_DPAD_CENTER: case KeyEvent.KEYCODE_ENTER:
            case KeyEvent.KEYCODE_BUTTON_START:
                acionarItem(selMenu, true);
                break;
            case KeyEvent.KEYCODE_BUTTON_B: case KeyEvent.KEYCODE_ESCAPE: case KeyEvent.KEYCODE_BACK:
                menuAberto = false; tique(); break;
            default: return;
        }
        invalidate();
    }

    private void tique() {
        if (!vibrar || vibrador == null) return;
        if (Build.VERSION.SDK_INT >= 29) vibrador.vibrate(VibrationEffect.createPredefined(VibrationEffect.EFFECT_TICK));
        else vibrador.vibrate(VibrationEffect.createOneShot(12, 90));
    }

    // ---------------------------------------------------------------- toque
    private Controle arrastado;
    private float arrastoX, arrastoY;
    // modo de mudar posições: os botões Voltar (termina e volta ao menu) e Desfazer (as posições de antes de entrar)
    private final RectF btVoltar = new RectF(), btDesfazer = new RectF();
    private float[] antesDeEditar;
    private float topoLivre = -1; // o último valor mandado ao aviso de troféu
    private boolean previa;          // aberta pelo lançador só para arrumar os controles: mostra o botão de voltar
    private final RectF btLancador = new RectF();

    // a prévia abre direto no modo de arrumar: arrasta os botões e o painel do meio muda o resto, sem passar pelo ≡
    void previa(boolean p) {
        previa = p;
        if (p) comecarEdicao();
        invalidate();
    }

    // painel da prévia: as linhas de ajuste (os mesmos itens do menu: 1 opacidade, 2 tamanho, 3 vibração, 4 visual,
    // 5 direcional) e os botões Desfazer / Posições originais
    private final RectF[] pvLinhas = new RectF[7];
    private final float[] pvMeio = new float[7];
    private final RectF pvCaixa = new RectF(), btOriginais = new RectF();
    private static final int[] PV_ITENS = {6, 1, 2, 4, 5, 3};

    // Menu de gráficos do vitart aberto: o toque dentro do painel escolhe o item (nome) ou muda o valor (setas, metade
    // esquerda/direita da coluna do valor); fora do painel os botões seguem valendo.
    private boolean tocarPainelGraficos(float x, float y) {
        float[] r = GameActivity.nativeMenuRetangulo();
        int[] g = GameActivity.menuGeometria;
        if (r == null || g == null || getWidth() == 0 || getHeight() == 0) return false;
        float px = r[0] * getWidth(), py = r[1] * getHeight(), pw = r[2] * getWidth(), ph = r[3] * getHeight();
        if (x < px || x >= px + pw || y < py || y >= py + ph) return false;
        float lx = (x - px) * g[0] / pw, ly = (y - py) * g[1] / ph;
        int item = (int) Math.floor((ly - g[2]) / (float) g[3]);
        if (item < 0 || item >= g[4]) return true; // título, descrição ou aviso: o toque é do painel e não faz nada
        int acao = lx < g[5] ? 0 : (lx < (g[5] + g[6]) / 2f ? -1 : 1);
        tique();
        GameActivity.nativeMenuToque(item, acao);
        return true;
    }

    @Override
    public boolean onTouchEvent(MotionEvent ev) {
        int acao = ev.getActionMasked(), i = ev.getActionIndex();
        // toque no aviso de troféu (no alto, no centro): abre a descrição e o toque é dele
        if ((acao == MotionEvent.ACTION_DOWN || acao == MotionEvent.ACTION_POINTER_DOWN)
                && GameActivity.tocarTrofeu(ev.getX(i), ev.getY(i))) return true;
        if (autoEscondidos && acao == MotionEvent.ACTION_DOWN) {
            autoEscondidos = false;
            invalidate();
        }
        if (menuAberto) {
            if (acao == MotionEvent.ACTION_DOWN) tocarMenu(ev.getX(), ev.getY());
            return true;
        }
        if ((acao == MotionEvent.ACTION_DOWN || acao == MotionEvent.ACTION_POINTER_DOWN) && tocarPainelGraficos(ev.getX(i), ev.getY(i)))
            return true;
        if (acao == MotionEvent.ACTION_DOWN && !editando && !previa && btLancador.contains(ev.getX(), ev.getY())) {
            tique();
            saida.voltarAoLancador(); // o botão diz "Voltar ao lançador": sair() fechava o app inteiro
            return true;
        }
        if (editando) return editar(ev);
        switch (acao) {
            case MotionEvent.ACTION_DOWN:
            case MotionEvent.ACTION_POINTER_DOWN:
                apertar(ev.getPointerId(i), ev.getX(i), ev.getY(i));
                break;
            case MotionEvent.ACTION_MOVE:
                for (int k = 0; k < ev.getPointerCount(); k++) mover(ev.getPointerId(k), ev.getX(k), ev.getY(k));
                break;
            case MotionEvent.ACTION_UP:
            case MotionEvent.ACTION_POINTER_UP:
                soltar(ev.getPointerId(i));
                break;
            case MotionEvent.ACTION_CANCEL:
                soltarTudo();
                break;
        }
        enviar();
        invalidate();
        return true;
    }

    private void apertar(int id, float x, float y) {
        for (int k = controles.size() - 1; k >= 0; k--) {
            Controle c = controles.get(k);
            if (c.tipo != Tipo.MENU && !visiveis()) continue;
            if (!noContexto(c)) continue;
            if (c.dedo >= 0 || !c.dentro(x, y)) continue;
            if (c.tipo == Tipo.MENU) {
                menuAberto = true;
                tique();
                return;
            }
            c.dedo = id;
            if (c.tipo == Tipo.DIRECIONAL && estilo == 1) { c.fx = x; c.fy = y; } // flutuante: nasce sob o dedo
            if (c.tipo == Tipo.BOTAO) c.ondaT = android.os.SystemClock.uptimeMillis();
            if (c.tipo == Tipo.ANALOGICO) { // dois toques rápidos no analógico = L3/R3
                long agora = System.currentTimeMillis();
                if (agora - c.ultimoToque < 280) c.apertado = true;
                c.ultimoToque = agora;
            }
            mover(id, x, y);
            tique();
            return;
        }
        // direcional flutuante: um toque livre na metade esquerda (abaixo do alto da tela) faz o analógico nascer ali
        if (estilo == 1 && visiveis()) {
            Controle d = null;
            for (Controle c : controles) if (c.tipo == Tipo.DIRECIONAL && noContexto(c) && c.dedo < 0) d = c;
            if (d != null && x < getWidth() * 0.5f && y > getHeight() * 0.25f) {
                d.dedo = id; d.fx = x; d.fy = y;
                mover(id, x, y);
                tique();
                return;
            }
        }
        if (dedoTela < 0) { // painel de toque do Vita
            dedoTela = id;
            toqueTela(true, x, y);
        }
    }

    private void mover(int id, float x, float y) {
        if (id == dedoTela) {
            toqueTela(true, x, y);
            return;
        }
        for (Controle c : controles) {
            if (c.dedo != id) continue;
            float dx = x - c.cx(), dy = y - c.cy();
            switch (c.tipo) {
                case ANALOGICO: {
                    float alc = c.raio() * 0.55f;
                    float nx = dx / alc, ny = dy / alc, m = (float) Math.hypot(nx, ny);
                    if (m > 1) { nx /= m; ny /= m; }
                    c.kx = nx; c.ky = ny;
                    break;
                }
                case DIRECIONAL: {
                    int b = 0;
                    float zona = c.raio() * 0.18f;
                    if (Math.hypot(dx, dy) > zona) {
                        double a = Math.toDegrees(Math.atan2(dy, dx)); // 0 = direita, 90 = baixo
                        // oito direções: cada uma com 45 graus, diagonais apertam dois braços
                        int setor = (int) Math.floor(((a + 360 + 22.5) % 360) / 45);
                        int[] mapa = {2, 2 | 4, 4, 4 | 8, 8, 8 | 1, 1, 1 | 2};
                        b = mapa[setor];
                    }
                    { // posição do topo do analógico neon (só o desenho; o jogo recebe as oito direções)
                        float alc = c.raio() * 0.5f, nx = dx / alc, ny = dy / alc, m = (float) Math.hypot(nx, ny);
                        if (m > 1) { nx /= m; ny /= m; }
                        c.kx = nx; c.ky = ny;
                    }
                    if (b != c.braco && b != 0) tique();
                    c.braco = b;
                    break;
                }
                case BOTAO: {
                    // deslizar de um botão para outro aperta o outro (como no controle de verdade)
                    if (!c.dentro(x, y)) {
                        Controle outro = botaoEm(x, y);
                        if (outro != null && outro.dedo < 0) {
                            c.dedo = -1; c.apertado = false; c.soltouT = android.os.SystemClock.uptimeMillis();
                            outro.dedo = id; outro.apertado = true; outro.ondaT = android.os.SystemClock.uptimeMillis();
                            tique();
                        }
                    } else c.apertado = true;
                    break;
                }
                default:
                    c.apertado = true;
            }
        }
    }

    private Controle botaoEm(float x, float y) {
        for (Controle c : controles) if (c.tipo == Tipo.BOTAO && noContexto(c) && c.dentro(x, y)) return c;
        return null;
    }

    private void soltar(int id) {
        if (id == dedoTela) {
            dedoTela = -1;
            saida.toque(false, 0, 0);
        }
        for (Controle c : controles) {
            if (c.dedo != id) continue;
            if (c.apertado && c.tipo == Tipo.BOTAO) c.soltouT = android.os.SystemClock.uptimeMillis();
            c.dedo = -1;
            c.apertado = false;
            c.braco = 0;
            c.kx = c.ky = 0;
            c.fx = Float.NaN;
        }
    }

    private void soltarTudo() {
        for (Controle c : controles) {
            c.dedo = -1;
            c.apertado = false;
            c.braco = 0;
            c.kx = c.ky = 0;
            c.fx = Float.NaN;
        }
        if (dedoTela >= 0) saida.toque(false, 0, 0);
        dedoTela = -1;
        enviar();
    }

    // dedo na tela, em fração da superfície: o vitart converte para a imagem do jogo pela proporção em uso
    // (gvk::tela_para_jogo; com faixas pretas ou corte o toque fora da imagem não conta)
    private void toqueTela(boolean dedo, float x, float y) {
        float w = Math.max(1, getWidth()), h = Math.max(1, getHeight());
        saida.toque(dedo, Math.max(0, Math.min(1, x / w)), Math.max(0, Math.min(1, y / h)));
    }

    private void enviar() {
        int b = 0, lx = 128, ly = 128, rx = 128, ry = 128;
        for (Controle c : controles) {
            if (c.tipo == Tipo.DIRECIONAL) {
                if ((c.braco & 1) != 0) b |= CIMA;
                if ((c.braco & 2) != 0) b |= DIREITA;
                if ((c.braco & 4) != 0) b |= BAIXO;
                if ((c.braco & 8) != 0) b |= ESQUERDA;
            } else if (c.tipo == Tipo.ANALOGICO) {
                int x = Math.round(128 + c.kx * 127), y = Math.round(128 + c.ky * 127);
                if (c.esquerdo) { lx = x; ly = y; } else { rx = x; ry = y; }
                if (c.apertado) b |= c.bits;
            } else if (c.apertado) b |= c.bits;
        }
        botoes = b;
        saida.controles(b, lx, ly, rx, ry);
    }

    // modo de mudar posições: arrasta pelo centro, a posição fica em dp a partir da âncora do controle
    private boolean editar(MotionEvent ev) {
        float x = ev.getX(), y = ev.getY();
        switch (ev.getActionMasked()) {
            case MotionEvent.ACTION_DOWN:
                arrastado = null;
                if (btVoltar.contains(x, y)) { terminarEdicao(); return true; }
                if (btDesfazer.contains(x, y)) { desfazerEdicao(); return true; }
                for (int k = controles.size() - 1; k >= 0; k--) {
                    Controle c = controles.get(k);
                    if (previa && soDaSelecao(c)) continue;
                    if (c.dentro(x, y)) { arrastado = c; break; }
                }
                if (previa && arrastado == null) { tocarPrevia(x, y); return true; }
                if (arrastado != null && arrastado.tipo == Tipo.MENU && !previa) {
                    editando = false;
                    arrastado = null;
                    gravar();
                    tique();
                } else if (arrastado != null) {
                    arrastoX = x - arrastado.cx0();
                    arrastoY = y - arrastado.cy0();
                }
                break;
            case MotionEvent.ACTION_MOVE:
                if (arrastado != null) {
                    float cx = x - arrastoX, cy = y - arrastoY;
                    Controle c = arrastado;
                    c.dx = (c.ax == 0 ? cx : c.ax == 1 ? cx - getWidth() / 2f : getWidth() - cx) / dp;
                    c.dy = (c.ay == 0 ? cy : getHeight() - cy) / dp;
                }
                break;
            case MotionEvent.ACTION_UP:
                if (arrastado != null && java.util.Arrays.asList(LAYOUT_IDS).contains(arrastado.id)) layoutPronto = -1;
                arrastado = null;
                gravar();
                break;
        }
        invalidate();
        return true;
    }

    int botoes() { return botoes; }
}

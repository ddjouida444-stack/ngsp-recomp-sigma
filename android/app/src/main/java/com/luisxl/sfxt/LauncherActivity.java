package com.luisxl.sfxt;

import android.animation.ValueAnimator;
import android.app.Activity;
import android.content.Intent;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.BlurMaskFilter;
import android.graphics.Canvas;
import android.graphics.LinearGradient;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.RectF;
import android.graphics.Shader;
import android.graphics.Typeface;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.provider.Settings;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.animation.LinearInterpolator;
import android.widget.Toast;

import java.io.File;
import java.io.InputStream;
import java.util.ArrayList;
import java.util.List;

// A tela de entrada: a arte do jogo ocupa a tela com luz ambiente e granulado; o jogo num cartão no alto à esquerda, os
// atalhos numa cápsula de vidro no alto à direita, o logotipo, a linha de informação e os botões embaixo, e as telas de
// ajuste numa folha de vidro (listas agrupadas). Linguagem visual em Estilo. A arte vem da pasta do jogo (data/ui-arte e o
// LiveArea do game/PCSE00005); nada do jogo vai no APK.
public final class LauncherActivity extends Activity {
    // O modo escuro forçado do sistema (MIUI/HyperOS, One UI, "tema escuro ampliado" do Android) escurece as cores do
    // que o app desenha à mão e deixa uma névoa cinza sobre a arte. O tema já recusa (forceDarkAllowed); algumas
    // versões só respeitam a recusa na própria janela e nas views.
    static void semEscuroForcado(Activity a) {
        if (Build.VERSION.SDK_INT < 29) return;
        android.view.View d = a.getWindow().getDecorView();
        d.setForceDarkAllowed(false);
        if (d instanceof android.view.ViewGroup) semEscuro((android.view.ViewGroup) d);
    }

    private static void semEscuro(android.view.ViewGroup g) {
        for (int i = 0; i < g.getChildCount(); i++) {
            android.view.View v = g.getChildAt(i);
            v.setForceDarkAllowed(false);
            if (v instanceof android.view.ViewGroup) semEscuro((android.view.ViewGroup) v);
        }
    }

    private static final int PEDIR_ZIP = 7, PEDIR_PASTA = 8, PEDIR_ZIP_MOD = 9, PEDIR_PKG = 10, PEDIR_RIF = 11;
    static final String URL_LIVEPIX = "https://livepix.gg/luisxl15",
            URL_PAYPAL = "https://www.paypal.com/donate/?business=7MWMRNN92Z464&no_recurring=0&item_name=Street+Fighter+X+Tekken+Android",
            URL_GITHUB = "https://github.com/luisxl15";
    private static boolean aberturaMostrada; // a abertura sai uma vez por vida do processo (voltar do jogo não repete)
    private Tela tela;

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        Pastas.carregar(this);
        Estilo.carregar(this);
        tela = new Tela(this);
        Atualizador.tratar(this, getIntent()); // o resultado da instalação de uma atualização
        if (Build.VERSION.SDK_INT >= 29) tela.setForceDarkAllowed(false); // o modo escuro da One UI clareava o preto
        setContentView(tela);
        semEscuroForcado(this);
        telaCheia();
        // sem som tocando, as teclas de volume mexiam na campainha (que o Não perturbe trava): aqui são da mídia
        setVolumeControlStream(android.media.AudioManager.STREAM_MUSIC);
        if (getIntent().getBooleanExtra(EXTRA_SEM_ABERTURA, false)) aberturaMostrada = true; // voltou do jogo pelo menu
        if (!aberturaMostrada) {
            aberturaMostrada = true;
            tela.comecarAbertura();
        }
        // Android 13+: o gesto e a tecla de voltar vêm por aqui (o onBackPressed nem é chamado com o
        // enableOnBackInvokedCallback do manifesto): fecha a aba aberta; só na tela principal o app vai para o fundo
        if (Build.VERSION.SDK_INT >= 33)
            getOnBackInvokedDispatcher().registerOnBackInvokedCallback(android.window.OnBackInvokedDispatcher.PRIORITY_DEFAULT, this::voltarDoSistema);
    }

    static final String EXTRA_SEM_ABERTURA = "sem_abertura";
    private long ultimoVoltar;

    // Voltar fecha a aba aberta. Na tela principal ele não sai de primeira (um voltar a mais, do gesto ou do B do
    // controle, tirava o usuário do lançador): o primeiro avisa e só um segundo, em até 2 s, manda o app para o fundo.
    void voltarDoSistema() {
        if (tela.voltar() || tela.acabouDeFechar()) return;
        long agora = android.os.SystemClock.uptimeMillis();
        if (agora - ultimoVoltar < 2000) {
            ultimoVoltar = 0;
            moveTaskToBack(true);
            return;
        }
        ultimoVoltar = agora;
        Toast.makeText(this, Tr.t("Aperte voltar de novo para sair"), Toast.LENGTH_SHORT).show();
    }

    @Override
    protected void onNewIntent(Intent i) {
        super.onNewIntent(i);
        setIntent(i);
        Atualizador.tratar(this, i); // o resultado da instalação da atualização
    }

    void abrirLink(String url) {
        try {
            startActivity(new Intent(Intent.ACTION_VIEW, Uri.parse(url)).addFlags(Intent.FLAG_ACTIVITY_NEW_TASK));
        } catch (Exception e) {
            Toast.makeText(this, Tr.t("Não foi possível abrir o link") + ": " + url, Toast.LENGTH_LONG).show();
        }
    }

    @Override
    protected void onResume() {
        super.onResume();
        tela.conferir();
    }

    @Override
    public void onWindowFocusChanged(boolean foco) {
        super.onWindowFocusChanged(foco);
        if (foco) telaCheia();
    }

    @Override
    public void onBackPressed() {
        voltarDoSistema();
    }

    private void telaCheia() {
        if (Build.VERSION.SDK_INT >= 30) {
            WindowInsetsController c = getWindow().getInsetsController();
            if (c != null) {
                c.hide(WindowInsets.Type.systemBars());
                c.setSystemBarsBehavior(WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE);
            }
        } else {
            getWindow().getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_FULLSCREEN
                    | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY);
        }
    }

    static boolean temAcesso() {
        return Build.VERSION.SDK_INT < 30 || Environment.isExternalStorageManager();
    }

    void pedirAcesso() {
        if (Build.VERSION.SDK_INT >= 30) {
            try {
                startActivity(new Intent(Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION,
                        Uri.parse("package:" + getPackageName())));
            } catch (Exception e) {
                startActivity(new Intent(Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION));
            }
        } else {
            requestPermissions(new String[]{android.Manifest.permission.READ_EXTERNAL_STORAGE,
                    android.Manifest.permission.WRITE_EXTERNAL_STORAGE}, 1);
        }
    }

    void jogar(String principal) {
        if (!Seguranca.integro(this)) { tela.mostrarAdulterado(); return; } // assinatura não confere: não abre o jogo
        Intent i = new Intent(this, GameActivity.class);
        i.putExtra(GameActivity.EXTRA_PRINCIPAL, principal);
        // tarefa nova: a GameActivity é singleTask e, sem isso, o Android reabria a antiga com o pedido antigo
        i.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_CLEAR_TASK);
        startActivity(i);
        overridePendingTransition(android.R.anim.fade_in, android.R.anim.fade_out);
    }

    // o seletor de pastas do Android, para apontar a pasta do jogo quando a busca não a acha
    // o PKG e o work.bin do instalador (lidos pelo caminho, com o acesso a todos os arquivos: sem copiar 2,2 GB)
    void escolherArquivo(boolean pkg) {
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        i.addCategory(Intent.CATEGORY_OPENABLE);
        i.setType("*/*");
        try {
            startActivityForResult(i, pkg ? PEDIR_PKG : PEDIR_RIF);
        } catch (Exception e) {
            Toast.makeText(this, Tr.t("Sem seletor de arquivos neste celular"), Toast.LENGTH_LONG).show();
        }
    }

    static String caminhoDoc(Uri u) {
        try {
            String id = android.provider.DocumentsContract.getDocumentId(u);
            if (id.startsWith("raw:")) return id.substring(4);
            if (id.contains(":") && !id.startsWith("msf:")) return Pastas.caminhoDaArvore(id);
        } catch (Exception ignorada) {
            // outro provedor
        }
        return null;
    }

    void escolherPasta() {
        try {
            startActivityForResult(new Intent(Intent.ACTION_OPEN_DOCUMENT_TREE), PEDIR_PASTA);
        } catch (Exception e) {
            Toast.makeText(this, Tr.t("Sem seletor de pastas neste celular"), Toast.LENGTH_LONG).show();
        }
    }

    void escolherZip() {
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        i.addCategory(Intent.CATEGORY_OPENABLE);
        i.setType("*/*");
        i.putExtra(Intent.EXTRA_MIME_TYPES, new String[]{"application/zip", "application/x-zip-compressed", "application/octet-stream"});
        try {
            startActivityForResult(i, PEDIR_ZIP);
        } catch (Exception e) {
            Toast.makeText(this, Tr.t("Sem seletor de arquivos: copie o .zip para a pasta drivers do jogo"), Toast.LENGTH_LONG).show();
        }
    }

    private String nomeDoArquivo(Uri u) {
        try (android.database.Cursor c = getContentResolver().query(u, new String[]{android.provider.OpenableColumns.DISPLAY_NAME}, null, null, null)) {
            if (c != null && c.moveToFirst()) return c.getString(0);
        } catch (Exception ignored) {
        }
        return String.valueOf(u.getLastPathSegment());
    }

    // mod de PC em .zip -> mods/ (a adaptação é feita pelo jogo na próxima abertura)
    void escolherZipMod() {
        Intent i = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        i.addCategory(Intent.CATEGORY_OPENABLE);
        i.setType("*/*");
        try {
            startActivityForResult(i, PEDIR_ZIP_MOD);
        } catch (Exception e) {
            Toast.makeText(this, Tr.t("Sem seletor de arquivos: copie a pasta do mod para ") + Pastas.NOME + "/mods", Toast.LENGTH_LONG).show();
        }
    }

    @Override
    protected void onActivityResult(int pedido, int resultado, Intent dados) {
        super.onActivityResult(pedido, resultado, dados);
        if (resultado != RESULT_OK || dados == null || dados.getData() == null) return;
        if (pedido == PEDIR_PKG || pedido == PEDIR_RIF) {
            String cam = caminhoDoc(dados.getData());
            File f = cam != null ? new File(cam) : null;
            if (f == null || !f.isFile()) {
                Toast.makeText(this, Tr.t("Abra o arquivo pelo armazenamento do celular (não por Recentes ou Downloads)"), Toast.LENGTH_LONG).show();
                return;
            }
            if (pedido == PEDIR_PKG) tela.pkgEscolhido = f;
            else tela.rifEscolhido = f;
            tela.invalidate();
            return;
        }
        if (pedido == PEDIR_PASTA) { // a pasta do jogo escolhida à mão (um celular que não a achou sozinho)
            try {
                String cam = Pastas.caminhoDaArvore(android.provider.DocumentsContract.getTreeDocumentId(dados.getData()));
                Pastas.guardar(this, cam);
                String f = Pastas.faltando(new File(cam));
                Toast.makeText(this, f == null ? Tr.t("Pasta do jogo: ") + cam : Tr.t("Essa pasta não tem: ") + f, Toast.LENGTH_LONG).show();
            } catch (Exception e) {
                Toast.makeText(this, Tr.t("Não deu para usar essa pasta"), Toast.LENGTH_LONG).show();
            }
            tela.conferir();
            return;
        }
        if (pedido == PEDIR_ZIP_MOD) {
            final Uri um = dados.getData();
            final File raizMods = Pastas.raiz();
            new Thread(() -> {
                String msg;
                try (InputStream in = getContentResolver().openInputStream(um)) {
                    msg = Tr.t("Mod instalado: ") + Mods.instalarZip(raizMods, in, nomeDoArquivo(um)) + Tr.t(" (adaptado na próxima abertura do jogo)");
                } catch (Exception e) {
                    msg = Tr.t("Não instalou: ") + e.getMessage();
                }
                final String m = msg;
                runOnUiThread(() -> {
                    Toast.makeText(this, m, Toast.LENGTH_LONG).show();
                    tela.recarregarMods();
                });
            }).start();
            return;
        }
        if (pedido != PEDIR_ZIP) return;
        final Uri u = dados.getData();
        new Thread(() -> {
            String msg;
            try (InputStream in = getContentResolver().openInputStream(u)) {
                String id = Drivers.instalarZip(this, in, String.valueOf(u.getLastPathSegment()));
                Drivers.escolherManual(this, id);
                msg = Tr.t("Instalado e em uso no próximo jogo: ") + Drivers.rotulo(this, id);
            } catch (Exception e) {
                msg = Tr.t("Não instalou: ") + e.getMessage();
            }
            final String m = msg;
            runOnUiThread(() -> {
                Toast.makeText(this, m, Toast.LENGTH_LONG).show();
                tela.conferir();
            });
        }).start();
    }

    // ------------------------------------------------------------------------------------------------
    private static final class Tela extends View {
        private static final String[] NOMES = {"Street Fighter X Tekken"};
        private static final String[] CURTOS = {"SFxT"};
        private final RectF dicaX = new RectF(), dicaO = new RectF(); // as dicas também são botões
        private static final String[] META = {Tr.t("Capcom  ·  2012  ·  PS Vita")};
        private static final String[] LIBS = {"libvt_eboot.so"};
        // onde cada arte enquadra (0..1) ao cobrir a tela e no cartão
        private static final float[] HEROI_AX = {0.50f}, HEROI_AY = {0.30f};
        private static final float[] CARTAO_AX = {0.5f};
        private static final int CREME = 0xFFF5F0E6, TINTA = 0xFF14100E, TEXTO = 0xFFE8E2D6, AVISO = 0xFFF0C674;
        // focos: cartões (0..2), atalhos no alto (11 GitHub, 3 troféus, 4 idioma, 5 tela, 6 controles, 7 driver), botões
        // (8 Jogar, 9 Controles, 10 Apoie o projeto)
        private static final int F_TROFEUS = 3, F_IDIOMA = 4, F_TELA = 5, F_CONTROLES = 6, F_DRIVER = 7, F_JOGAR = 8, F_PREVIA = 9,
                F_APOIO = 10, F_GITHUB = 11, F_IMPORTAR = 12, F_MODS = 13, F_ATUALIZAR = 14;
        private static final int[] ALTO = {0, F_GITHUB, F_TROFEUS, F_MODS, F_IDIOMA, F_TELA, F_CONTROLES, F_DRIVER, F_ATUALIZAR},
                BAIXO = {F_JOGAR, F_PREVIA, F_IMPORTAR, F_APOIO};
        private static final int[] COR_NIVEL = {0xFFD08B4C, 0xFFC6CBD2, 0xFFE8C45C, 0xFF9FC6F0}; // bronze, prata, ouro, platina

        private final LauncherActivity act;
        private final float dp;
        private final Typeface medio = Typeface.create("sans-serif-medium", Typeface.NORMAL), normal = Typeface.create("sans-serif", Typeface.NORMAL);
        private int foco = 0, jogo = 0;
        private boolean drivers;
        private String falta; // null: pronto para jogar
        private boolean acesso;
        private File raiz;
        private final Bitmap[] heroi = new Bitmap[NOMES.length], cartao = new Bitmap[NOMES.length];
        private Bitmap logo, sombraLogo;
        private boolean artesLidas;
        // fundo: as artes trocam a cada CICLO s com fade cruzado de FADE s; escolher um jogo põe a dele na hora
        private static final float CICLO = 5f, FADE = 1.2f;
        private int fundo = 0, fundoAntes = -1;
        private float troca = 1f;            // 0..1 do fade da arte nova
        private float noFundo;               // segundos na arte atual (o zoom lento recomeça com ela)
        private float noAntes;
        private float t;
        // fundo animado no tema do SFxT, por cima da própria arte do jogo (sce_sys/pic0.png do usuário): clarão no ponto
        // de choque entre os dois lutadores, impacto periódico (soco de zoom, tremida, flash e onda) e brasas subindo
        private float CHOQUE_U = 0.50f, CHOQUE_V = 0.87f; // ponto de choque na arte (fração da imagem); data/ui-arte/chave.txt muda
        private static final float IMPACTO_CICLO = 4.2f;
        private float choqueX = -1, choqueY = -1, escalaArte = 1;   // o ponto na tela (do último desenho da arte)
        private final float[] brX = new float[70], brY = new float[70], brV = new float[70], brVida = new float[70], brTam = new float[70];
        private final java.util.Random acaso = new java.util.Random(7);
        private long ultimoQuadro;           // relógio real: a tela de 120 Hz não pode andar no dobro
        private final ValueAnimator relogio = ValueAnimator.ofFloat(0, 1);
        private final RectF[] alvo = new RectF[15];
        // foco animado (0..1 por alvo, com mola), o alvo apertado pelo dedo (afunda) e se o controle está em uso (o aro de
        // foco só aparece com controle ou teclado, como no Apple TV)
        private final float[] focoAnim = new float[15], apertoAnim = new float[15];
        private int apertado = -1;
        private boolean usandoControle;
        private Estilo.Vidro vidroReal;
        // apoie o projeto (LivePix e PayPal, com o QR do LivePix) e a abertura (logo, depois o aviso)
        private boolean apoio;
        private final RectF[] cartaoApoio = {new RectF(), new RectF()};
        private Bitmap qr;
        private float aberturaT = -1; // segundos desde o começo da abertura; -1 = sem abertura
        private boolean telaOp; // proporção da imagem
        private final List<RectF> linhasA = new ArrayList<>();
        // troféus e idioma (telas sobre a arte, como a de drivers)
        private boolean trofeus, idiomas;
        private List<Trofeus.Conjunto> conjuntos = new ArrayList<>();
        private int aba, linhaT, topoT;
        private boolean confirmarZerar;
        private final List<RectF> abas = new ArrayList<>(), linhasT = new ArrayList<>();

        // tela de drivers: {texto, ação, detalhe}
        private final List<String[]> itens = new ArrayList<>();
        private final List<RectF> linhas = new ArrayList<>();
        private int escolhido, topo;
        private String statusAuto = "", ativo = "", gpuLinha = "";
        private volatile boolean autoRodando;
        private int visD = 1, topoD0;
        private boolean arrastandoD, listaLivre;
        private DriverCatalog.Secao secaoAberta, secaoGpu, consultando; // a seção na tela, a da GPU e a que está sendo buscada
        private final RectF[] selos = {new RectF(), new RectF(), new RectF(), new RectF()};

        Tela(LauncherActivity a) {
            super(a);
            act = a;
            dp = a.getResources().getDisplayMetrics().density;
            setFocusable(true);
            setFocusableInTouchMode(true);
            for (int i = 0; i < alvo.length; i++) alvo[i] = new RectF();
            try (InputStream in = a.getAssets().open("ui/livepix_qr.png")) {
                qr = BitmapFactory.decodeStream(in);
            } catch (Exception ignorada) {
                // sem o QR: só os botões
            }
            relogio.setDuration(1000);
            relogio.setRepeatCount(ValueAnimator.INFINITE);
            relogio.setInterpolator(new LinearInterpolator());
            vidroReal = new Estilo.Vidro(dp);
            relogio.addUpdateListener(v -> {
                long agora = System.nanoTime();
                float dt = ultimoQuadro == 0 ? 0f : Math.min(0.1f, (agora - ultimoQuadro) / 1e9f);
                ultimoQuadro = agora;
                t += dt;
                for (int i = 0; i < focoAnim.length; i++) {
                    focoAnim[i] = Estilo.mola(focoAnim[i], i == foco && usandoControle ? 1f : 0f, dt, 16f);
                    apertoAnim[i] = Estilo.mola(apertoAnim[i], i == apertado ? 1f : 0f, dt, i == apertado ? 30f : 14f);
                }
                if (aberturaT >= 0) avancarAbertura(dt);
                animarSelos(dt);
                animarBarra(dt);
                if (mods && avisoT < 5f) avisoT += dt;
                noFundo += dt;
                noAntes += dt;
                avancarBrasas(dt);
                if (troca < 1f) troca = Math.min(1f, troca + dt / FADE);
                if (noFundo >= CICLO && !painel()) trocarFundo(proximoFundo(), true);
                invalidate();
            });
        }

        // ---------------------------------------------------------------- estado e arte
        // ---------------------------------------------------------------- atualização (Atualizador.java)
        private volatile String etapaAtu, estadoAtu;
        private volatile long feitoAtu, totalAtu;
        private volatile boolean buscandoAtu;
        private boolean checouAtu;

        // Confere a release mais nova; com versão nova, baixa e instala sozinha. Automática uma vez por abertura do
        // lançador (sem avisos se não houver o que fazer); pelo botão, sempre, e diz o resultado.
        void conferirAtualizacao(boolean manual) {
            if (buscandoAtu || baixandoExtra || rodandoInst) {
                if (manual) Toast.makeText(act, baixandoExtra ? Tr.t("Espere o download terminar")
                        : Tr.t("Já estou buscando atualizações"), Toast.LENGTH_SHORT).show();
                return;
            }
            if (!manual && checouAtu) return;
            checouAtu = true;
            buscandoAtu = true;
            final String atual = Atualizador.versaoInstalada(act);
            if (manual) Toast.makeText(act, Tr.t("Versão ") + atual + Tr.t(": buscando atualizações..."), Toast.LENGTH_SHORT).show();
            new Thread(() -> {
                try {
                    String[] erro = {null};
                    Atualizador.Release r = Atualizador.ultimaRelease(erro);
                    if (r == null) {
                        estadoAtu = Tr.t("não deu para verificar");
                        if (manual) post(() -> Toast.makeText(act, Tr.t("Versão ") + atual + Tr.t(": não deu para verificar (") + erro[0] + ")",
                                Toast.LENGTH_LONG).show());
                        return;
                    }
                    Atualizador.Asset apk = Atualizador.apkDe(r);
                    if (apk == null || !Atualizador.maisNova(r.tag, atual)) {
                        estadoAtu = Tr.t("atualizado");
                        if (manual) post(() -> Toast.makeText(act, Tr.t("Versão ") + atual + Tr.t(": já é a mais nova"), Toast.LENGTH_LONG).show());
                        return;
                    }
                    estadoAtu = Tr.t("versão nova ") + r.tag;
                    if (!Atualizador.podeInstalar(act)) {
                        post(() -> Toast.makeText(act, Tr.t("Versão nova ") + r.tag + Tr.t(": permita instalar apps deste app e toque de novo em Atualizações"),
                                Toast.LENGTH_LONG).show());
                        checouAtu = false; // volta a tentar na próxima abertura
                        return;
                    }
                    etapaAtu = Tr.t("Baixando a atualização ") + r.tag;
                    postInvalidate();
                    File f = Atualizador.baixarApk(act, apk, (feito, total) -> {
                        feitoAtu = feito;
                        totalAtu = total;
                        postInvalidate();
                    });
                    post(() -> {
                        try {
                            Atualizador.instalarApk(act, f);
                        } catch (Exception e) {
                            Toast.makeText(act, Tr.t("A atualização não instalou: ") + e.getMessage(), Toast.LENGTH_LONG).show();
                        }
                    });
                } catch (Exception e) {
                    estadoAtu = Tr.t("a atualização falhou");
                    post(() -> Toast.makeText(act, Tr.t("A atualização falhou: ") + e.getMessage(), Toast.LENGTH_LONG).show());
                } finally {
                    etapaAtu = null;
                    buscandoAtu = false;
                    postInvalidate();
                }
            }, "atualizacao").start();
        }

        // ---------------------------------------------------------------- pacotes extras (Extras.java)
        private volatile boolean baixandoExtra;
        private long confirmaTex;
        private boolean texCompletas, packPronto; // lidos de data/vitart_extras.txt ao contar as texturas / listar os mods // 1º toque nas texturas HD: pede o 2º para começar (são quase 6 GB)

        private String gb(long b) {
            return b >= (1L << 30) ? String.format(java.util.Locale.US, "%.1f GB", b / (double) (1L << 30)).replace('.', ',')
                    : (b >> 20) + " MB";
        }

        // Baixa as partes do pacote e extrai cada uma em destino enquanto chega; no fim, fim() na thread da tela.
        void baixarExtra(final String prefixo, final File destino, final String rotulo, final Runnable fim) {
            if (raiz == null) {
                Toast.makeText(act, Tr.t("Ache a pasta do jogo antes"), Toast.LENGTH_LONG).show();
                return;
            }
            if (buscandoAtu || baixandoExtra || rodandoInst) {
                Toast.makeText(act, Tr.t("Espere o download terminar"), Toast.LENGTH_SHORT).show();
                return;
            }
            baixandoExtra = true;
            final File r = raiz;
            etapaAtu = Tr.t("Procurando ") + rotulo;
            feitoAtu = totalAtu = 0;
            invalidate();
            act.getWindow().addFlags(android.view.WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
            new Thread(() -> {
                String msg;
                try {
                    String[] erro = {null};
                    List<Atualizador.Asset> partes = Extras.achar(prefixo, erro);
                    if (partes == null) throw new Exception(erro[0]);
                    long total = 0, falta = 0;
                    for (Atualizador.Asset a : partes) {
                        total += a.tamanho;
                        if (!Extras.anotada(r, a)) falta += a.tamanho;
                    }
                    long livre = r.getUsableSpace(), precisa = Math.max(0, falta - Extras.tamanhoDe(destino)) + (64L << 20);
                    if (livre < precisa)
                        throw new Exception(Tr.t("falta espaço: precisa de ") + gb(precisa) + Tr.t(", livres ") + gb(livre));
                    long[] feito = {0};
                    totalAtu = total;
                    int arquivos = 0;
                    for (int i = 0; i < partes.size(); i++) {
                        Atualizador.Asset a = partes.get(i);
                        if (Extras.anotada(r, a)) { // parte pronta numa tentativa anterior
                            feito[0] += a.tamanho;
                            feitoAtu = feito[0];
                            continue;
                        }
                        etapaAtu = Tr.t("Baixando ") + rotulo + (partes.size() > 1 ? " " + (i + 1) + "/" + partes.size() : "");
                        postInvalidate();
                        arquivos += Extras.baixarExtrair(r, a, destino, feito, total, (f, t) -> {
                            feitoAtu = f;
                            postInvalidate();
                        });
                    }
                    Extras.marcarCompleto(r, prefixo);
                    msg = rotulo + Tr.t(" instalado: ") + arquivos + Tr.t(" arquivos novos (") + gb(total) + ")";
                } catch (Exception e) {
                    msg = rotulo + Tr.t(" não instalou: ") + e.getMessage() + Tr.t(" (toque de novo para continuar de onde parou)");
                } finally {
                    etapaAtu = null;
                    baixandoExtra = false;
                }
                final String m = msg;
                post(() -> {
                    act.getWindow().clearFlags(android.view.WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
                    Toast.makeText(act, m, Toast.LENGTH_LONG).show();
                    if (fim != null) fim.run();
                    invalidate();
                });
            }, "extra").start();
        }

        private void baixarTexturas() {
            if (raiz != null && Instalador.instalado(raiz, Instalador.TEXTURAS)) {
                Toast.makeText(act, Tr.t("Texturas HD já instaladas; liga e desliga no menu do jogo"), Toast.LENGTH_LONG).show();
                return;
            }
            long agora = android.os.SystemClock.uptimeMillis();
            if (!baixandoExtra && agora - confirmaTex > 6000) {
                confirmaTex = agora;
                Toast.makeText(act, Tr.t("Texturas HD: quase 6 GB pela internet (use Wi-Fi). Toque de novo para baixar e instalar"),
                        Toast.LENGTH_LONG).show();
                return;
            }
            confirmaTex = 0;
            byte[] K = Instalador.chaveGuardada(act);
            if (K == null) { // a pasta veio do PC: a chave sai do PKG e do work.bin uma vez
                abrirInstalacao(true);
                return;
            }
            instalarTexturas(K);
        }

        private void baixarPackMods() {
            if (raiz != null && Extras.completo(raiz, Extras.MODS)) {
                Toast.makeText(act, Tr.t("O pack de mods já está instalado; ligue e desligue cada um aqui"), Toast.LENGTH_LONG).show();
                return;
            }
            baixarExtra(Extras.MODS, new File(Mods.pasta(raiz), "SFxT-Mods-Pack"), Tr.t("Pack de mods"), this::recarregarMods);
        }

        // ---------------------------------------------------------------- instalador (Instalador.java)
        private boolean instalar, soTexturas; // soTexturas: a pasta já existe e só faltam a chave e as texturas HD
        File pkgEscolhido, rifEscolhido;
        private boolean querTexturas = true;
        private volatile boolean rodandoInst, cancelarInst;
        private volatile String erroInst;
        private final List<RectF> linhasN = new ArrayList<>();
        private static final int L_PKG = 0, L_RIF = 1, L_TEX = 2, L_INSTALAR = 3, L_PASTA = 4;

        private int[] linhasInstalar() {
            return soTexturas ? new int[]{L_PKG, L_RIF, L_INSTALAR} : new int[]{L_PKG, L_RIF, L_TEX, L_INSTALAR, L_PASTA};
        }

        void abrirInstalacao(boolean texturas) {
            if (!acesso) { act.pedirAcesso(); return; }
            if (!rodandoInst) soTexturas = texturas;
            instalar = true;
            escolhido = rodandoInst ? 0 : (pkgEscolhido != null && rifEscolhido != null ? linhasInstalar().length - (soTexturas ? 1 : 2) : 0);
            if (!rodandoInst) erroInst = null;
            new Thread(() -> { // achar o PKG e o work.bin pode demorar um pouco (pastas grandes)
                if (pkgEscolhido == null) pkgEscolhido = Instalador.acharPkg();
                if (rifEscolhido == null) rifEscolhido = Instalador.acharLicenca();
                postInvalidate();
            }, "achar-pkg").start();
            invalidate();
        }

        private File destinoInstalacao() { return new File(android.os.Environment.getExternalStorageDirectory(), Pastas.NOME); }

        // as partes baixadas à mão (com os nomes da release) em Download ou na pasta do jogo valem no lugar do download
        private Instalador.Fonte fonte(String grupo, File raizI) throws Exception {
            Instalador.Fonte f = Instalador.acharLocal(grupo,
                    android.os.Environment.getExternalStoragePublicDirectory(android.os.Environment.DIRECTORY_DOWNLOADS), raizI);
            return f != null ? f : Instalador.acharNaRede(grupo);
        }

        private void escolherInstalar() {
            int[] ls = linhasInstalar();
            if (escolhido < 0 || escolhido >= ls.length) return;
            int l = ls[escolhido];
            if (rodandoInst && l != L_INSTALAR) {
                Toast.makeText(act, Tr.t("Espere a instalação terminar (ou cancele)"), Toast.LENGTH_SHORT).show();
                return;
            }
            switch (l) {
                case L_PKG: act.escolherArquivo(true); return;
                case L_RIF: act.escolherArquivo(false); return;
                case L_TEX: querTexturas = !querTexturas; invalidate(); return;
                case L_PASTA: act.escolherPasta(); return;
                default: iniciarInstalacao();
            }
        }

        private void iniciarInstalacao() {
            if (!Seguranca.integro(act)) { mostrarAdulterado(); return; } // APK reassinado: não instala o jogo
            if (rodandoInst) { cancelarInst = true; Toast.makeText(act, Tr.t("Cancelando..."), Toast.LENGTH_SHORT).show(); return; }
            if (buscandoAtu || baixandoExtra) { Toast.makeText(act, Tr.t("Espere o download terminar"), Toast.LENGTH_SHORT).show(); return; }
            if (pkgEscolhido == null || rifEscolhido == null) {
                Toast.makeText(act, Tr.t("Falta o PKG ou o work.bin"), Toast.LENGTH_LONG).show();
                return;
            }
            rodandoInst = true;
            cancelarInst = false;
            erroInst = null;
            final File pkg = pkgEscolhido, rif = rifEscolhido;
            final boolean so = soTexturas, tex = soTexturas || querTexturas;
            final File raizI = so && raiz != null ? raiz : destinoInstalacao();
            act.getWindow().addFlags(android.view.WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON); // a tela não apaga no meio
            new Thread(() -> {
                Instalador.Aviso av = (e, f, t) -> { etapaAtu = e; feitoAtu = f; totalAtu = t; postInvalidate(); };
                Instalador.Cancelar cn = () -> { if (cancelarInst) throw new Instalador.Erro(Tr.t("Cancelado")); };
                String fim;
                try {
                    av.andou(Tr.t("Conferindo a licença"), 0, 0);
                    byte[] klic = Instalador.lerLicenca(rif);
                    Instalador.conferirPkg(pkg);
                    byte[] K = Instalador.derivar(klic, Instalador.sha256Pkg(pkg, av, cn));
                    //noinspection ResultOfMethodCallIgnored
                    raizI.mkdirs();
                    if (!so) {
                        av.andou(Tr.t("Procurando a versão mais nova"), 0, 0);
                        Instalador.Fonte d = fonte(Instalador.DADOS, raizI);
                        if (d == null) throw new Instalador.Erro(Tr.t("Ainda não há uma versão publicada no GitHub"));
                        Instalador.Pacote pd = Instalador.abrir(d, K);
                        long precisa = (4600L << 20) + pd.man.optLong("original"); // o app (2,1 GB) + a cópia temporária do PKG
                        if (raizI.getUsableSpace() < precisa)
                            throw new Instalador.Erro(Tr.t("falta espaço: precisa de ") + gb(precisa) + Tr.t(", livres ") + gb(raizI.getUsableSpace()));
                        Instalador.instalar(d, pd, K, raizI, Tr.t("Instalando os dados do jogo"), av, cn);
                        Instalador.extrairApp(act, pkg, rif, new File(raizI, "game"), av, cn);
                    }
                    Instalador.guardarChave(act, K); // o jogo já abre; as texturas e as atualizações de dados usam a chave
                    if (tex) {
                        av.andou(Tr.t("Procurando as texturas HD"), 0, 0);
                        Instalador.Fonte t = fonte(Instalador.TEXTURAS, raizI);
                        if (t != null) {
                            Instalador.Pacote pt = Instalador.abrir(t, K);
                            Instalador.instalar(t, pt, K, raizI, Tr.t("Instalando as texturas HD"), av, cn);
                        } else if (so) throw new Instalador.Erro(Tr.t("As texturas HD ainda não estão nas releases"));
                    }
                    fim = so ? Tr.t("Texturas HD instaladas") : Tr.t("Jogo instalado");
                } catch (Exception e) {
                    erroInst = e.getMessage() != null ? e.getMessage() : e.toString();
                    fim = null;
                } finally {
                    rodandoInst = false;
                    etapaAtu = null;
                }
                final String f = fim;
                post(() -> {
                    act.getWindow().clearFlags(android.view.WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
                    if (f != null) {
                        if (!so) Pastas.guardar(act, raizI.getPath());
                        instalar = false;
                        texturasHd = -1;
                        artesLidas = false; // as artes da pasta nova
                        conferir();
                        Toast.makeText(act, f, Toast.LENGTH_LONG).show();
                    } else Toast.makeText(act, Tr.t("A instalação parou: ") + erroInst + Tr.t(" (toque em Instalar para continuar de onde parou)"),
                            Toast.LENGTH_LONG).show();
                    invalidate();
                });
            }, "instalar").start();
            invalidate();
        }

        // texturas HD numa pasta que já tem a chave guardada (instalada por aqui)
        private void instalarTexturas(final byte[] K) {
            if (buscandoAtu || baixandoExtra || rodandoInst) { Toast.makeText(act, Tr.t("Espere o download terminar"), Toast.LENGTH_SHORT).show(); return; }
            rodandoInst = true;
            cancelarInst = false;
            final File r = raiz;
            act.getWindow().addFlags(android.view.WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
            new Thread(() -> {
                Instalador.Aviso av = (e, f, t) -> { etapaAtu = e; feitoAtu = f; totalAtu = t; postInvalidate(); };
                Instalador.Cancelar cn = () -> { if (cancelarInst) throw new Instalador.Erro(Tr.t("Cancelado")); };
                String m;
                try {
                    av.andou(Tr.t("Procurando as texturas HD"), 0, 0);
                    Instalador.Fonte t = fonte(Instalador.TEXTURAS, r);
                    if (t == null) throw new Instalador.Erro(Tr.t("As texturas HD ainda não estão nas releases"));
                    Instalador.Pacote pt = Instalador.abrir(t, K);
                    long precisa = pt.man.optLong("original") - Extras.tamanhoDe(new File(r, "data/texpack_vita3k")) + (64L << 20);
                    if (r.getUsableSpace() < precisa)
                        throw new Instalador.Erro(Tr.t("falta espaço: precisa de ") + gb(precisa) + Tr.t(", livres ") + gb(r.getUsableSpace()));
                    Instalador.instalar(t, pt, K, r, Tr.t("Instalando as texturas HD"), av, cn);
                    m = Tr.t("Texturas HD instaladas");
                } catch (Exception e) {
                    m = Tr.t("Texturas HD") + Tr.t(" não instalou: ") + e.getMessage() + Tr.t(" (toque de novo para continuar de onde parou)");
                } finally {
                    rodandoInst = false;
                    etapaAtu = null;
                }
                final String fm = m;
                post(() -> {
                    act.getWindow().clearFlags(android.view.WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
                    texturasHd = -1;
                    Toast.makeText(act, fm, Toast.LENGTH_LONG).show();
                    invalidate();
                });
            }, "texturas").start();
            invalidate();
        }

        private void telaInstalar(Canvas c, int w, int h) {
            float y0 = folha(c, w, h, false, soTexturas ? Tr.t("Texturas HD") : Tr.t("Instalar o jogo"),
                    soTexturas ? Tr.t("Elas abrem com a chave do seu jogo: escolha o PKG e o work.bin uma vez")
                            : Tr.t("O jogo sai do seu PKG americano (PCSE00005) e do work.bin; os dados vêm cifrados do GitHub"));
            int[] ls = linhasInstalar();
            float alt = 58 * dp, x = folhaR.left + 16 * dp, largura = folhaR.width() - 32 * dp;
            int vis = Math.max(2, (int) ((folhaR.bottom - 16 * dp - y0) / alt));
            int topo = Math.max(0, Math.min(escolhido - vis + 1, ls.length - vis));
            int ult = Math.min(ls.length, topo + vis) - 1;
            linhasN.clear();
            grupo(c, x, y0, largura, (ult - topo + 1) * alt);
            for (int i = 0; i < ls.length; i++) {
                if (i < topo || i > ult) { linhasN.add(new RectF()); continue; }
                RectF r = new RectF(x, y0 + (i - topo) * alt, x + largura, y0 + (i - topo + 1) * alt);
                linhasN.add(r);
                String nome, det, selo = null;
                int cor = Estilo.AZUL;
                switch (ls[i]) {
                    case L_PKG:
                        nome = Tr.t("PKG do jogo (2,2 GB)");
                        det = pkgEscolhido != null ? pkgEscolhido.getPath() : Tr.t("Não encontrado: toque para escolher");
                        selo = pkgEscolhido != null ? Tr.t("Achado") : Tr.t("Falta");
                        cor = pkgEscolhido != null ? Estilo.VERDE : Estilo.LARANJA;
                        break;
                    case L_RIF:
                        nome = Tr.t("Licença (work.bin)");
                        det = rifEscolhido != null ? rifEscolhido.getPath() : Tr.t("Não encontrado: toque para escolher");
                        selo = rifEscolhido != null ? Tr.t("Achado") : Tr.t("Falta");
                        cor = rifEscolhido != null ? Estilo.VERDE : Estilo.LARANJA;
                        break;
                    case L_TEX:
                        nome = Tr.t("Texturas HD (+5,7 GB)");
                        det = Tr.t("Opcional: dá para instalar depois em Tela");
                        selo = querTexturas ? Tr.t("Sim") : Tr.t("Não");
                        cor = querTexturas ? Estilo.VERDE : 0xFF8A8F98;
                        break;
                    case L_PASTA:
                        nome = Tr.t("Já tenho a pasta copiada do PC");
                        det = Tr.t("Escolher a pasta ") + Pastas.NOME;
                        break;
                    default:
                        nome = rodandoInst ? Tr.t("Cancelar") : soTexturas ? Tr.t("Instalar as texturas HD") : Tr.t("Instalar");
                        det = rodandoInst && etapaAtu != null ? etapaAtu + (totalAtu > 0 ? "  ·  " + Math.round(100f * feitoAtu / totalAtu) + "%" : "")
                                : erroInst != null ? erroInst
                                : soTexturas ? Tr.t("Quase 6 GB pela internet (use Wi-Fi)")
                                : Tr.t("Use Wi-Fi e deixe o celular carregando, com a tela ligada");
                        if (erroInst != null && !rodandoInst) { selo = Tr.t("Parou"); cor = Estilo.LARANJA; }
                        if (rodandoInst) { selo = Tr.t("Instalando"); cor = Estilo.AZUL; }
                }
                linhaLista(c, r, i == escolhido, i == ult, nome, det, selo, cor, ls[i] == L_INSTALAR || ls[i] == L_PASTA);
            }
            dicas(c, w, h, Tr.t("Selecionar"));
        }

        // a barra da atualização no alto, no meio (só enquanto baixa)
        private void barraAtualizacao(Canvas c, int w) {
            String e = etapaAtu;
            if (e == null) return;
            Paint t = Estilo.texto(dp, Estilo.T_LEGENDA, Estilo.TEXTO_1);
            String txt = totalAtu > 0 ? e + "  ·  " + Math.round(100f * feitoAtu / totalAtu) + "%" : e;
            float bw = Math.max(260 * dp, t.measureText(txt) + 40 * dp), cx = w / 2f, top = 14 * dp;
            RectF r = new RectF(cx - bw / 2, top, cx + bw / 2, top + 40 * dp);
            vidroReal.painel(c, Estilo.capsula(r), r, 0.5f, false);
            t.setTextAlign(Paint.Align.CENTER);
            c.drawText(txt, cx, r.top + 17 * dp, t);
            Paint pb = new Paint(Paint.ANTI_ALIAS_FLAG);
            pb.setColor(0x33FFFFFF);
            RectF tr = new RectF(r.left + 16 * dp, r.bottom - 12 * dp, r.right - 16 * dp, r.bottom - 8 * dp);
            c.drawRoundRect(tr, 2 * dp, 2 * dp, pb);
            if (totalAtu > 0) {
                pb.setColor(Estilo.AZUL);
                RectF f = new RectF(tr.left, tr.top, tr.left + tr.width() * Math.min(1f, (float) feitoAtu / totalAtu), tr.bottom);
                c.drawRoundRect(f, 2 * dp, 2 * dp, pb);
            }
        }

        void conferir() {
            conferirAtualizacao(false); // uma vez por abertura do lançador
            acesso = temAcesso();
            raiz = Pastas.raiz();
            falta = acesso ? Pastas.faltando(raiz) : "acesso";
            if (acesso) {
                if (Drivers.importarDaPasta(act, raiz) > 0)
                    Toast.makeText(act, Tr.t("Drivers novos da pasta drivers instalados"), Toast.LENGTH_SHORT).show();
                if (!artesLidas) lerArtes();
            }
            rodarAuto(false); // no automático confere o driver; em qualquer modo, desfaz o driver que não abriu o jogo
            if (drivers) montarDrivers();
            invalidate();
        }

        private void lerArtes() {
            artesLidas = true;
            File ui = new File(raiz, "data/ui-arte"), sys = new File(Pastas.jogo(raiz), "sce_sys");
            int larg = Math.max(1280, getResources().getDisplayMetrics().widthPixels);
            // arte: data/ui-arte/chave.jpg se houver; senão a do lançador (no APK); por último a do jogo (sce_sys/pic0.png)
            Bitmap chave = abrir(new File(ui, "chave.jpg"), larg);
            if (chave == null) chave = abrir(new File(ui, "chave.png"), larg);
            // arte do usuário: data/ui-arte/chave.txt com "choque=0.50,0.87" (fração da largura e da altura) põe o clarão
            // da animação no ponto de encontro dos lutadores da imagem escolhida
            if (chave != null) try {
                for (String l : java.nio.file.Files.readAllLines(new File(ui, "chave.txt").toPath())) {
                    l = l.trim();
                    if (!l.startsWith("choque=")) continue;
                    String[] v = l.substring(7).split(",");
                    CHOQUE_U = Math.max(0f, Math.min(1f, Float.parseFloat(v[0].trim())));
                    CHOQUE_V = Math.max(0f, Math.min(1f, Float.parseFloat(v[1].trim())));
                }
            } catch (Exception ignorada) {
                // sem chave.txt (ou inválido): o ponto padrão
            }
            // a arte própria do lançador (assets/ui/fundo_lancador.png, autoral), com o clarão no encontro dos punhos
            if (chave == null) {
                try (InputStream in = getContext().getAssets().open("ui/fundo_lancador.png")) {
                    chave = BitmapFactory.decodeStream(in);
                } catch (Exception ignorada) {
                    chave = null;
                }
                if (chave != null) { CHOQUE_U = 0.496f; CHOQUE_V = 0.904f; }
            }
            if (chave == null) chave = abrir(new File(sys, "pic0.png"), larg);
            if (chave == null) chave = abrir(new File(sys, "livearea/contents/bg0.png"), larg);
            heroi[0] = chave;
            Bitmap icone = abrir(new File(sys, "icon0.png"), 512);
            cartao[0] = icone != null ? icone : quadrado(chave, 0.5f);
            // logo: data/ui-arte/logo.png do usuário; senão a da tela de título do próprio jogo (LogoDoJogo, extraída do
            // archive/CMN/CMN.eaf da pasta do jogo uma vez, numa thread, e guardada em data/ui-arte/logo_jogo.png)
            Bitmap propria = abrir(new File(ui, "logo.png"), 2048);
            if (propria != null) definirLogo(propria);
            else {
                final File jogoDir = Pastas.jogo(raiz), cache = new File(ui, "logo_jogo.png");
                new Thread(() -> {
                    Bitmap b = LogoDoJogo.obter(jogoDir, cache);
                    if (b != null) post(() -> { definirLogo(b); invalidate(); });
                }, "logo-do-jogo").start();
            }
        }

        private void definirLogo(Bitmap b) {
            logo = b;
            Paint p = new Paint();
            p.setMaskFilter(new BlurMaskFilter(Math.max(1, logo.getWidth() / 120f), BlurMaskFilter.Blur.NORMAL));
            sombraLogo = logo.extractAlpha(p, new int[2]);
        }

        private static Bitmap abrir(File f, int maxLado) {
            if (!f.isFile()) return null;
            BitmapFactory.Options o = new BitmapFactory.Options();
            o.inJustDecodeBounds = true;
            BitmapFactory.decodeFile(f.getPath(), o);
            int s = 1;
            while (Math.max(o.outWidth, o.outHeight) / (s * 2) >= maxLado) s *= 2;
            o.inJustDecodeBounds = false;
            o.inSampleSize = s;
            return BitmapFactory.decodeFile(f.getPath(), o);
        }

        private static Bitmap quadrado(Bitmap b, float ax) {
            if (b == null) return null;
            int lado = Math.min(b.getWidth(), b.getHeight());
            int x = Math.round((b.getWidth() - lado) * ax), y = Math.round((b.getHeight() - lado) * 0.3f);
            return Bitmap.createScaledBitmap(Bitmap.createBitmap(b, x, y, lado, lado), 384, 384, true);
        }

        private void focar(int f) {
            if (f == foco) return;
            foco = f;
            if (f < NOMES.length && f != jogo) {
                jogo = f;
                trocarFundo(f, false);
            }
            invalidate();
        }

        // a próxima arte diferente da atual (sem as que faltam e repetiriam a arte-chave)
        private int proximoFundo() {
            for (int k = 1; k <= NOMES.length; k++) {
                int i = (fundo + k) % NOMES.length;
                if (heroi[i] != null && heroi[i] != heroi[fundo]) return i;
            }
            return fundo;
        }

        private void trocarFundo(int novo, boolean ciclo) {
            float vidaAntes = noFundo; // o zoom da que sai continua de onde estava
            noFundo = 0;
            if (novo == fundo || heroi[novo] == null) return;
            if (heroi[fundo] == heroi[novo]) { fundo = novo; return; }
            fundoAntes = fundo;
            noAntes = vidaAntes;
            fundo = novo;
            troca = 0f;
        }

        private void acionar(int f) {
            switch (f) {
                case 0: case 1: case 2: case F_JOGAR:
                    if (!acesso) { act.pedirAcesso(); return; }
                    if (falta != null) { // sem a pasta do jogo: o instalador (ou apontar a pasta copiada do PC)
                        abrirInstalacao(false);
                        return;
                    }
                    act.jogar(LIBS[jogo]);
                    return;
                case F_CONTROLES: case F_PREVIA:
                    act.jogar(GameActivity.PREVIA);
                    return;
                case F_DRIVER:
                    abrirDrivers();
                    return;
                case F_IMPORTAR: // driver baixado (.zip do AdrenoTools/Turnip): instala e já fica em uso no próximo jogo
                    act.escolherZip();
                    return;
                case F_TROFEUS:
                    abrirTrofeus();
                    return;
                case F_APOIO:
                    apoio = true;
                    escolhido = 0;
                    invalidate();
                    return;
                case F_GITHUB:
                    act.abrirLink(URL_GITHUB);
                    return;
                case F_ATUALIZAR:
                    conferirAtualizacao(true);
                    return;
                case F_TELA:
                    if (!acesso || raiz == null) { act.pedirAcesso(); return; }
                    telaOp = true;
                    escolhido = 0;
                    String asp = Opcoes.ler(raiz, Opcoes.PROPORCAO, Opcoes.PROPORCAO_PADRAO);
                    for (int i = 0; i < Opcoes.PROPORCOES.length; i++) if (Opcoes.PROPORCOES[i][0].equals(asp)) escolhido = i;
                    invalidate();
                    return;
                case F_MODS:
                    if (!acesso || raiz == null) { act.pedirAcesso(); return; }
                    mods = true;
                    avisoT = 0f; // o bloco de notas do aviso entra deslizando
                    escolhido = 0;
                    rolagemM = 0;
                    seguirM = true;
                    listaMods = Mods.listar(raiz);
                    packPronto = Extras.completo(raiz, Extras.MODS);
                    invalidate();
                    return;
                case F_IDIOMA:
                    idiomas = true;
                    escolhido = 0;
                    for (int i = 0; i < Idioma.OPCOES.length; i++) if ((int) Idioma.OPCOES[i][0] == Idioma.atual(act)) escolhido = i;
                    invalidate();
                    return;
                default:
            }
        }

        // ---------------------------------------------------------------- desenho
        @Override
        protected void onDraw(Canvas c) {
            int w = getWidth(), h = getHeight();
            Paint p = new Paint(Paint.ANTI_ALIAS_FLAG | Paint.FILTER_BITMAP_FLAG);
            if (adulterado) { desenharAdulterado(c, w, h); return; }
            if (aberturaT >= 0) { abertura(c, w, h); return; }
            // o fundo (arte, luz, véus, granulado) vai para o vidro: os painéis mostram ele desfocado
            Canvas f = vidroReal.comecar(c, w, h);
            f.drawColor(0xFF0A0A0C);
            float a = suave(troca);
            if (troca < 1f && fundoAntes >= 0 && heroi[fundoAntes] != null)
                desenharHeroi(f, p, heroi[fundoAntes], fundoAntes, w, h, zoom(noAntes), (int) (255 * (1 - a)));
            if (heroi[fundo] != null) desenharHeroi(f, p, heroi[fundo], fundo, w, h, zoom(noFundo), (int) (255 * a));
            luzAmbiente(f, w, h);
            veus(f, p, w, h);
            Estilo.granulado(f, w, h, 0.06f);
            vidroReal.terminar(c);
            if (drivers) { telaDrivers(c, w, h); return; }
            if (trofeus) { telaTrofeus(c, w, h); return; }
            if (idiomas) { telaIdiomas(c, w, h); return; }
            if (mods) { telaMods(c, w, h); barraAtualizacao(c, w); return; }
            if (telaOp) { telaProporcao(c, w, h); barraAtualizacao(c, w); return; }
            if (instalar) { telaInstalar(c, w, h); barraAtualizacao(c, w); return; }
            if (apoio) { telaApoio(c, w, h); return; }
            cartoes(c, p);
            atalhos(c, w);
            barraAtualizacao(c, w);
            destaque(c, p, w, h);
            dicas(c, w, h, Tr.t("Jogar"));
        }

        private static float suave(float x) { return x * x * (3 - 2 * x); }

        // 0..1: pico curto a cada IMPACTO_CICLO s (sobe em 60 ms, cai em ~0,5 s)

        private void novaBrasa(int i, int w, int h, boolean espalhar) {
            brX[i] = acaso.nextFloat() * w;
            brY[i] = espalhar ? acaso.nextFloat() * h : h + acaso.nextFloat() * 40 * dp;
            brV[i] = (6 + acaso.nextFloat() * 14) * dp;           // px/s para cima: poeira de luz, devagar
            brVida[i] = 0.35f + acaso.nextFloat() * 0.65f;
            brTam[i] = (0.8f + acaso.nextFloat() * 1.6f) * dp;
        }

        private boolean brasasProntas;

        private void avancarBrasas(float dt) {
            int w = getWidth(), h = getHeight();
            if (w <= 0 || h <= 0) return;
            if (!brasasProntas) {
                for (int i = 0; i < brX.length; i++) novaBrasa(i, w, h, true);
                brasasProntas = true;
            }
            for (int i = 0; i < brX.length; i++) {
                brY[i] -= brV[i] * dt;
                brX[i] += (float) Math.sin(t * 0.6f + i) * 6 * dp * dt; // deriva lenta
                if (brY[i] < -10 * dp) novaBrasa(i, w, h, false);
            }
        }

        private final Paint efeito = new Paint(Paint.ANTI_ALIAS_FLAG);

        // clarão pulsando no choque, onda e flash do impacto, e as brasas (tudo somado à imagem: modo ADD)
        // luz ambiente: um brilho quente que respira devagar no ponto de encontro dos lutadores e partículas de luz
        // subindo (somadas à imagem)
        private void luzAmbiente(Canvas c, int w, int h) {
            efeito.setXfermode(new android.graphics.PorterDuffXfermode(android.graphics.PorterDuff.Mode.ADD));
            if (choqueX >= 0) {
                float pulso = 0.5f + 0.5f * (float) Math.sin(t * 0.9f);
                float r = Math.max(w, h) * (0.30f + 0.04f * pulso);
                int nucleo = (int) (46 + 26 * pulso);
                efeito.setShader(new android.graphics.RadialGradient(choqueX, choqueY, r,
                        new int[]{(nucleo << 24) | 0xFFD9A6, ((nucleo / 3) << 24) | 0xFF8A3D, 0x00FF6A20},
                        new float[]{0f, 0.45f, 1f}, Shader.TileMode.CLAMP));
                c.drawCircle(choqueX, choqueY, r, efeito);
                efeito.setShader(null);
            }
            for (int i = 0; i < brX.length; i++) {
                float alt = 1f - Math.max(0f, Math.min(1f, brY[i] / Math.max(1, h)));
                int a = (int) (120 * brVida[i] * (1f - 0.8f * alt) * (0.6f + 0.4f * (float) Math.sin(t * 2.1f + i)));
                if (a <= 3) continue;
                efeito.setColor((a << 24) | 0xFFE7C8);
                c.drawCircle(brX[i], brY[i], brTam[i], efeito);
            }
            efeito.setXfermode(null);
        }

        // a arte um pouco mais viva: saturação +20% e contraste +8%
        private static final android.graphics.ColorMatrixColorFilter VIVO = vivo();

        private static android.graphics.ColorMatrixColorFilter vivo() {
            android.graphics.ColorMatrix m = new android.graphics.ColorMatrix();
            m.setSaturation(1.2f);
            float k = 1.08f, o = 128 * (1 - k);
            m.postConcat(new android.graphics.ColorMatrix(new float[]{k, 0, 0, 0, o, 0, k, 0, 0, o, 0, 0, k, 0, o, 0, 0, 0, 1, 0}));
            return new android.graphics.ColorMatrixColorFilter(m);
        }

        // 1.0 -> 1.05 ao longo da vida da arte na tela (CICLO + FADE)
        private static float zoom(float seg) { return 1f + 0.05f * Math.min(1f, seg / (CICLO + 2 * FADE)); }

        private void desenharHeroi(Canvas c, Paint p, Bitmap b, int i, int w, int h, float zoom, int alfa) {
            float s = Math.max(w / (float) b.getWidth(), h / (float) b.getHeight()) * zoom;
            float bw = b.getWidth() * s, bh = b.getHeight() * s;
            float x = (w - bw) * HEROI_AX[i], y = (h - bh) * HEROI_AY[i];
            if (i == fundo) { choqueX = x + bw * CHOQUE_U; choqueY = y + bh * CHOQUE_V; escalaArte = s; }
            p.setAlpha(alfa);
            p.setColorFilter(VIVO);
            c.drawBitmap(b, null, new RectF(x, y, x + bw, y + bh), p);
            p.setColorFilter(null);
            p.setAlpha(255);
        }

        // véus: embaixo (onde fica o texto), à esquerda e um leve no alto para os cartões
        // véus: embaixo (onde ficam o logotipo e os botões), à esquerda e no alto, e uma vinheta leve nas bordas
        private void veus(Canvas c, Paint p, int w, int h) {
            p.setShader(new LinearGradient(0, h * 0.35f, 0, h, new int[]{0x000A0A0C, 0x730A0A0C, 0xE60A0A0C},
                    new float[]{0f, 0.5f, 1f}, Shader.TileMode.CLAMP));
            c.drawRect(0, 0, w, h, p);
            p.setShader(new LinearGradient(0, 0, w * 0.62f, 0, new int[]{0xA60A0A0C, 0x400A0A0C, 0x000A0A0C}, new float[]{0f, 0.5f, 1f},
                    Shader.TileMode.CLAMP));
            c.drawRect(0, 0, w, h, p);
            p.setShader(new LinearGradient(0, 0, 0, h * 0.28f, 0x800A0A0C, 0x000A0A0C, Shader.TileMode.CLAMP));
            c.drawRect(0, 0, w, h * 0.28f, p);
            p.setShader(new android.graphics.RadialGradient(w / 2f, h / 2f, Math.max(w, h) * 0.75f, new int[]{0x00000000, 0x00000000, 0x66000000},
                    new float[]{0f, 0.6f, 1f}, Shader.TileMode.CLAMP));
            c.drawRect(0, 0, w, h, p);
            p.setShader(null);
        }

        private float margem() { return 52 * dp * Math.min(1f, getWidth() / (dp * 760)); }

        // o jogo: ícone com canto contínuo e o nome ao lado, como uma linha da biblioteca do Apple Arcade
        private void cartoes(Canvas c, Paint p) {
            float x = margem(), y = 22 * dp, lado = 52 * dp;
            for (int i = 0; i < NOMES.length; i++) {
                float k = 1f + 0.05f * focoAnim[i] - 0.04f * apertoAnim[i];
                RectF r = new RectF(x, y, x + lado, y + lado);
                c.save();
                c.scale(k, k, r.centerX(), r.centerY());
                Path forma = Estilo.squircle(r, 12 * dp);
                Estilo.sombra(c, r, 12 * dp, dp, 0.55f);
                c.save();
                c.clipPath(forma);
                if (cartao[i] != null) c.drawBitmap(cartao[i], null, r, p);
                else { Paint g = new Paint(); g.setColor(0xFF2C2C2E); c.drawRect(r, g); }
                c.restore();
                Paint b = new Paint(Paint.ANTI_ALIAS_FLAG);
                b.setStyle(Paint.Style.STROKE);
                b.setStrokeWidth(Math.max(1f, 0.75f * dp));
                b.setColor(0x33FFFFFF);
                c.drawPath(forma, b);
                c.restore();
                float tx = r.right + 14 * dp;
                Paint n = Estilo.texto(dp, Estilo.T_CABECA, Estilo.TEXTO_1);
                n.setShadowLayer(6 * dp, 0, 1 * dp, 0x99000000);
                c.drawText(NOMES[i], tx, r.centerY() - 2 * dp, n);
                Paint m = Estilo.texto(dp, Estilo.T_LEGENDA, Estilo.TEXTO_2);
                m.setShadowLayer(6 * dp, 0, 1 * dp, 0x99000000);
                c.drawText(acesso && falta == null ? Tr.t("Pronto para jogar") : "PS Vita", tx, r.centerY() + 16 * dp, m);
                float fim = tx + Math.max(n.measureText(NOMES[i]), m.measureText("PS Vita"));
                alvo[i].set(r.left - 6 * dp, r.top - 6 * dp, fim + 8 * dp, r.bottom + 6 * dp);
                aro(c, new RectF(r.left - 1 * dp, r.top - 1 * dp, r.right + 1 * dp, r.bottom + 1 * dp), 13 * dp, focoAnim[i], false);
                x = fim + 28 * dp;
            }
        }

        // os atalhos numa cápsula de vidro no alto à direita; o nome do focado aparece num balão embaixo
        private void atalhos(Canvas c, int w) {
            int[] ordem = {F_GITHUB, F_TROFEUS, F_MODS, F_IDIOMA, F_TELA, F_CONTROLES, F_DRIVER, F_ATUALIZAR};
            float cel = 44 * dp, pad = 5 * dp, alt = cel + 2 * pad;
            float largura = ordem.length * cel + 2 * pad, dir = w - margem(), top = 22 * dp + (52 * dp - alt) / 2;
            RectF cap = new RectF(dir - largura, top, dir, top + alt);
            Estilo.sombra(c, cap, alt / 2, dp, 0.35f);
            vidroReal.painel(c, Estilo.capsula(cap), cap, 0.38f, false);
            for (int i = 0; i < ordem.length; i++) {
                float cx = cap.left + pad + cel * (i + 0.5f), cy = cap.centerY();
                atalho(c, cx, cy, ordem[i]);
            }
            int qual = -1;
            float melhor = 0.02f;
            for (int o : ordem) if (focoAnim[o] > melhor) { melhor = focoAnim[o]; qual = o; }
            if (qual >= 0 && usandoControle) {
                String r = qual == F_GITHUB ? "GitHub  ·  luisxl15" : qual == F_TROFEUS ? Tr.t("Troféus") : qual == F_MODS ? Tr.t("Mods") : qual == F_IDIOMA ? Tr.t("Idioma: ") + Idioma.nome(Idioma.atual(act))
                        : qual == F_TELA ? Tr.t("Tela: proporção e texturas HD")
                        : qual == F_CONTROLES ? Tr.t("Controles na tela")
                        : qual == F_ATUALIZAR ? Tr.t("Versão ") + Atualizador.versaoInstalada(act)
                                + (estadoAtu != null ? "  ·  " + estadoAtu : Tr.t("  ·  buscar atualizações"))
                        : Tr.t("Driver de vídeo");
                Paint t = Estilo.texto(dp, Estilo.T_LEGENDA, Estilo.TEXTO_1);
                float tw = t.measureText(r) + 24 * dp, th = 28 * dp, tx = Math.min(dir - tw, alvo[qual].centerX() - tw / 2);
                RectF bal = new RectF(tx, cap.bottom + 8 * dp, tx + tw, cap.bottom + 8 * dp + th);
                int a = (int) (255 * Math.min(1f, focoAnim[qual]));
                c.saveLayerAlpha(bal.left - 20 * dp, bal.top - 20 * dp, bal.right + 20 * dp, bal.bottom + 20 * dp, a);
                vidroReal.painel(c, Estilo.capsula(bal), bal, 0.5f, false);
                c.drawText(r, bal.left + 12 * dp, bal.centerY() + t.getTextSize() * 0.36f, t);
                c.restore();
            }
        }

        private void atalho(Canvas c, float cx, float cy, int qual) {
            float r = 19 * dp;
            alvo[qual].set(cx - 22 * dp, cy - 22 * dp, cx + 22 * dp, cy + 22 * dp);
            // destaque do focado ou apertado: um círculo claro que cresce com a mola
            float dz = Math.max(focoAnim[qual], apertoAnim[qual]);
            if (dz > 0.01f) {
                Paint hl = new Paint(Paint.ANTI_ALIAS_FLAG);
                hl.setColor(((int) (60 * dz) << 24) | 0xFFFFFF);
                c.drawCircle(cx, cy, r * (0.75f + 0.25f * dz), hl);
            }
            c.save();
            float k = 1f - 0.08f * apertoAnim[qual];
            c.scale(k * 0.92f, k * 0.92f, cx, cy); // os ícones um pouco menores dentro da cápsula
            Paint s = new Paint(Paint.ANTI_ALIAS_FLAG);
            s.setStyle(Paint.Style.STROKE);
            s.setStrokeWidth(1.8f * dp);
            s.setStrokeCap(Paint.Cap.ROUND);
            s.setStrokeJoin(Paint.Join.ROUND);
            s.setColor(0xFFFFFFFF);
            s.setShadowLayer(2 * dp, 0, 1 * dp, 0x66000000);
            k = dp;
            if (qual == F_CONTROLES) { // DualSense: corpo com as pegadas longas, touchpad no meio, os dois analógicos
                Path g = new Path();
                g.moveTo(cx - 5 * k, cy - 7.5f * k);
                g.lineTo(cx + 5 * k, cy - 7.5f * k);
                g.cubicTo(cx + 9 * k, cy - 7.5f * k, cx + 12 * k, cy - 6 * k, cx + 13.5f * k, cy - 2 * k);
                g.cubicTo(cx + 15 * k, cy + 2.5f * k, cx + 16.5f * k, cy + 7 * k, cx + 15.5f * k, cy + 9.5f * k);
                g.cubicTo(cx + 14.5f * k, cy + 11.5f * k, cx + 11.5f * k, cy + 11 * k, cx + 10 * k, cy + 8.5f * k);
                g.cubicTo(cx + 8.5f * k, cy + 6 * k, cx + 6.5f * k, cy + 4.5f * k, cx + 4 * k, cy + 4.5f * k);
                g.lineTo(cx - 4 * k, cy + 4.5f * k);
                g.cubicTo(cx - 6.5f * k, cy + 4.5f * k, cx - 8.5f * k, cy + 6 * k, cx - 10 * k, cy + 8.5f * k);
                g.cubicTo(cx - 11.5f * k, cy + 11 * k, cx - 14.5f * k, cy + 11.5f * k, cx - 15.5f * k, cy + 9.5f * k);
                g.cubicTo(cx - 16.5f * k, cy + 7 * k, cx - 15 * k, cy + 2.5f * k, cx - 13.5f * k, cy - 2 * k);
                g.cubicTo(cx - 12 * k, cy - 6 * k, cx - 9 * k, cy - 7.5f * k, cx - 5 * k, cy - 7.5f * k);
                g.close();
                c.drawPath(g, s);
                Paint fino = new Paint(s);
                fino.setStrokeWidth(1.2f * dp);
                c.drawRoundRect(new RectF(cx - 4.5f * k, cy - 7.5f * k, cx + 4.5f * k, cy - 1.5f * k), 1.5f * k, 1.5f * k, fino); // touchpad
                c.drawCircle(cx - 4 * k, cy + 1.8f * k, 1.6f * k, fino); // analógicos
                c.drawCircle(cx + 4 * k, cy + 1.8f * k, 1.6f * k, fino);
                c.drawLine(cx - 11 * k, cy - 2 * k, cx - 7 * k, cy - 2 * k, fino); // cruz
                c.drawLine(cx - 9 * k, cy - 4 * k, cx - 9 * k, cy, fino);
                Paint d = new Paint(Paint.ANTI_ALIAS_FLAG);
                d.setColor(0xFFFFFFFF);
                c.drawCircle(cx + 9 * k, cy - 4 * k, 1.1f * k, d); // △ ○ ✕ □ em pontos
                c.drawCircle(cx + 11 * k, cy - 2 * k, 1.1f * k, d);
                c.drawCircle(cx + 9 * k, cy, 1.1f * k, d);
                c.drawCircle(cx + 7 * k, cy - 2 * k, 1.1f * k, d);
            } else if (qual == F_TROFEUS) { // taça
                Path t = new Path();
                t.moveTo(cx - 7 * k, cy - 9 * k);
                t.lineTo(cx + 7 * k, cy - 9 * k);
                t.lineTo(cx + 7 * k, cy - 3 * k);
                t.cubicTo(cx + 7 * k, cy + 2 * k, cx + 3.5f * k, cy + 4.5f * k, cx, cy + 4.5f * k);
                t.cubicTo(cx - 3.5f * k, cy + 4.5f * k, cx - 7 * k, cy + 2 * k, cx - 7 * k, cy - 3 * k);
                t.close();
                c.drawPath(t, s);
                c.drawArc(new RectF(cx - 11.5f * k, cy - 8 * k, cx - 4.5f * k, cy - 1 * k), 90, 180, false, s);
                c.drawArc(new RectF(cx + 4.5f * k, cy - 8 * k, cx + 11.5f * k, cy - 1 * k), 270, 180, false, s);
                c.drawLine(cx, cy + 4.5f * k, cx, cy + 8 * k, s);
                c.drawLine(cx - 5 * k, cy + 9.5f * k, cx + 5 * k, cy + 9.5f * k, s);
            } else if (qual == F_TELA) { // tela larga com as setas de esticar
                c.drawRoundRect(new RectF(cx - 12 * k, cy - 7.5f * k, cx + 12 * k, cy + 7.5f * k), 2.5f * k, 2.5f * k, s);
                c.drawLine(cx - 7 * k, cy, cx + 7 * k, cy, s);
                c.drawLine(cx - 7 * k, cy, cx - 4 * k, cy - 3 * k, s);
                c.drawLine(cx - 7 * k, cy, cx - 4 * k, cy + 3 * k, s);
                c.drawLine(cx + 7 * k, cy, cx + 4 * k, cy - 3 * k, s);
                c.drawLine(cx + 7 * k, cy, cx + 4 * k, cy + 3 * k, s);
            } else if (qual == F_IDIOMA) { // globo
                c.drawCircle(cx, cy, 10 * k, s);
                c.drawOval(new RectF(cx - 4.5f * k, cy - 10 * k, cx + 4.5f * k, cy + 10 * k), s);
                c.drawLine(cx - 10 * k, cy, cx + 10 * k, cy, s);
                c.drawLine(cx - 8.5f * k, cy - 5 * k, cx + 8.5f * k, cy - 5 * k, s);
                c.drawLine(cx - 8.5f * k, cy + 5 * k, cx + 8.5f * k, cy + 5 * k, s);
            } else if (qual == F_GITHUB) { // a marca do GitHub: o gato recortado num disco
                Paint d = new Paint(Paint.ANTI_ALIAS_FLAG);
                d.setColor(0xFFFFFFFF);
                d.setShadowLayer(2 * dp, 0, 1 * dp, 0x66000000);
                c.drawCircle(cx, cy, 11 * k, d);
                d.clearShadowLayer();
                d.setColor(0xFF17191D);
                c.save();
                Path disco = new Path();
                disco.addCircle(cx, cy, 11 * k, Path.Direction.CW);
                c.clipPath(disco);
                c.drawOval(new RectF(cx - 5.6f * k, cy - 5.4f * k, cx + 5.6f * k, cy + 3.6f * k), d); // cabeça
                Path orelhas = new Path();
                orelhas.moveTo(cx - 5.4f * k, cy - 2.2f * k);
                orelhas.lineTo(cx - 5.0f * k, cy - 7.6f * k);
                orelhas.lineTo(cx - 1.6f * k, cy - 4.9f * k);
                orelhas.close();
                orelhas.moveTo(cx + 5.4f * k, cy - 2.2f * k);
                orelhas.lineTo(cx + 5.0f * k, cy - 7.6f * k);
                orelhas.lineTo(cx + 1.6f * k, cy - 4.9f * k);
                orelhas.close();
                c.drawPath(orelhas, d);
                c.drawRect(cx - 2.5f * k, cy + 1.5f * k, cx + 2.5f * k, cy + 12 * k, d); // pescoço até a borda
                Paint rabo = new Paint(Paint.ANTI_ALIAS_FLAG);
                rabo.setStyle(Paint.Style.STROKE);
                rabo.setStrokeWidth(1.5f * k);
                rabo.setStrokeCap(Paint.Cap.ROUND);
                rabo.setColor(0xFF17191D);
                Path br = new Path();
                br.moveTo(cx - 2.5f * k, cy + 6.2f * k);
                br.cubicTo(cx - 4.5f * k, cy + 6.4f * k, cx - 5.4f * k, cy + 4.2f * k, cx - 7.2f * k, cy + 3.8f * k);
                c.drawPath(br, rabo);
                c.restore();
            } else if (qual == F_ATUALIZAR) { // seta circular: buscar a versão nova
                setaCircular(c, cx, cy, k, s);
                if (etapaAtu != null) { // baixando: um ponto no meio
                    Paint m = new Paint(Paint.ANTI_ALIAS_FLAG);
                    m.setColor(0xFFFFFFFF);
                    c.drawCircle(cx, cy, 2.2f * k, m);
                }
            } else if (qual == F_MODS) { // camadas empilhadas: o que o mod põe por cima do jogo
                for (int i = 0; i < 3; i++) {
                    float y = cy + (i - 1) * 5.5f * k;
                    Path l = new Path();
                    if (i == 0) { // a de cima inteira
                        l.moveTo(cx, y - 5 * k);
                        l.lineTo(cx + 10.5f * k, y);
                        l.lineTo(cx, y + 5 * k);
                        l.lineTo(cx - 10.5f * k, y);
                        l.close();
                    } else { // das de trás, só a borda de baixo
                        l.moveTo(cx - 10.5f * k, y);
                        l.lineTo(cx, y + 5 * k);
                        l.lineTo(cx + 10.5f * k, y);
                    }
                    c.drawPath(l, s);
                }
            } else { // chip da GPU
                RectF q = new RectF(cx - 8 * k, cy - 8 * k, cx + 8 * k, cy + 8 * k);
                c.drawRoundRect(q, 3 * k, 3 * k, s);
                Paint m = new Paint(Paint.ANTI_ALIAS_FLAG);
                m.setColor(0xFFFFFFFF);
                c.drawRoundRect(new RectF(cx - 3.5f * k, cy - 3.5f * k, cx + 3.5f * k, cy + 3.5f * k), 1.5f * k, 1.5f * k, m);
                for (int dd = -4; dd <= 4; dd += 4) {
                    c.drawLine(cx + dd * k, cy - 8 * k, cx + dd * k, cy - 11.5f * k, s);
                    c.drawLine(cx + dd * k, cy + 8 * k, cx + dd * k, cy + 11.5f * k, s);
                    c.drawLine(cx - 8 * k, cy + dd * k, cx - 11.5f * k, cy + dd * k, s);
                    c.drawLine(cx + 8 * k, cy + dd * k, cx + 11.5f * k, cy + dd * k, s);
                }
            }
            c.restore();
        }

        // vidro: fundo translúcido com reflexo em cima e borda clara que some para baixo; em foco, mais claro e com aro
        // vidro (Estilo.Vidro): a arte desfocada por trás, véu, reflexo e borda fina; em foco, mais claro e com o aro
        private void vidro(Canvas c, RectF r, float raio, boolean foco) {
            Path forma = raio * 2 >= Math.min(r.width(), r.height()) - 1 ? Estilo.capsula(r) : Estilo.squircle(r, raio);
            vidroReal.painel(c, forma, r, foco ? 0.30f : 0.40f, foco);
        }

        // aro de foco (só com controle): branco, um pouco por fora, com brilho macio
        private void aro(Canvas c, RectF r, float raio, float forca, boolean capsula) {
            if (forca < 0.01f) return;
            RectF o = new RectF(r.left - 4 * dp, r.top - 4 * dp, r.right + 4 * dp, r.bottom + 4 * dp);
            Path forma = capsula ? Estilo.capsula(o) : Estilo.squircle(o, raio + 4 * dp);
            Paint g = new Paint(Paint.ANTI_ALIAS_FLAG);
            g.setColor(((int) (90 * forca) << 24) | 0xFFFFFF);
            g.setMaskFilter(new BlurMaskFilter(10 * dp, BlurMaskFilter.Blur.OUTER));
            c.drawPath(forma, g);
            Paint a = new Paint(Paint.ANTI_ALIAS_FLAG);
            a.setStyle(Paint.Style.STROKE);
            a.setStrokeWidth(2 * dp);
            a.setColor(((int) (255 * forca) << 24) | 0xFFFFFF);
            c.drawPath(forma, a);
        }

        // Jogar: branco nítido com uma sombra macia; em foco, um halo branco e o aro (o botão principal do PS5)
        // Jogar: cápsula branca com sombra macia, a ação principal (como o "Jogar" do Apple Arcade)
        private void botaoBranco(Canvas c, RectF r, boolean ativo, float foco) {
            Estilo.sombra(c, r, r.height() / 2, dp, 0.5f);
            Paint f = new Paint(Paint.ANTI_ALIAS_FLAG);
            f.setShader(new LinearGradient(0, r.top, 0, r.bottom, 0xFFFFFFFF, 0xFFEDEDF0, Shader.TileMode.CLAMP));
            if (!ativo) f.setAlpha(150);
            c.drawPath(Estilo.capsula(r), f);
            aro(c, r, r.height() / 2, foco, true);
        }

        // (o de ouro, guardado: ouro do logotipo em degradê, reflexo no alto; em foco, brasa em volta e aro)
        private void botaoOuro(Canvas c, RectF r, boolean ativo, boolean foco) {
            float raio = r.height() / 2;
            if (foco) {
                Paint g = new Paint(Paint.ANTI_ALIAS_FLAG);
                g.setColor(0xFFFF9A2E);
                g.setMaskFilter(new BlurMaskFilter(14 * dp, BlurMaskFilter.Blur.OUTER));
                c.drawRoundRect(r, raio, raio, g);
            }
            Paint s = new Paint(Paint.ANTI_ALIAS_FLAG); // sombra: a pílula desfocada um pouco abaixo, sem borda escura em cima
            s.setColor(0x8C000000);
            s.setMaskFilter(new BlurMaskFilter(8 * dp, BlurMaskFilter.Blur.NORMAL));
            c.drawRoundRect(new RectF(r.left + 6 * dp, r.top + 12 * dp, r.right - 6 * dp, r.bottom + 5 * dp), raio, raio, s);
            Paint f = new Paint(Paint.ANTI_ALIAS_FLAG);
            f.setShader(new LinearGradient(0, r.top, 0, r.bottom, new int[]{0xFFFFEBB0, 0xFFF2C266, 0xFFD18E35, 0xFFA8661F},
                    new float[]{0f, 0.35f, 0.75f, 1f}, Shader.TileMode.CLAMP));
            if (!ativo) f.setAlpha(110);
            c.drawRoundRect(r, raio, raio, f);
            Paint luz = new Paint(Paint.ANTI_ALIAS_FLAG); // reflexo: meia-pílula clara no alto
            luz.setShader(new LinearGradient(0, r.top, 0, r.centerY(), 0x80FFFFFF, 0x00FFFFFF, Shader.TileMode.CLAMP));
            c.save(); // o reflexo fica dentro da pílula (nas pontas ele passava da curva)
            Path forma = new Path();
            forma.addRoundRect(r, raio, raio, Path.Direction.CW);
            c.clipPath(forma);
            c.drawRect(r.left, r.top, r.right, r.centerY(), luz);
            c.restore();
            Paint b = new Paint(Paint.ANTI_ALIAS_FLAG);
            b.setStyle(Paint.Style.STROKE);
            b.setStrokeWidth(1 * dp);
            b.setShader(new LinearGradient(0, r.top, 0, r.bottom, 0xFFFFF6D8, 0xFF7A4510, Shader.TileMode.CLAMP));
            c.drawRoundRect(new RectF(r.left + 0.5f * dp, r.top + 0.5f * dp, r.right - 0.5f * dp, r.bottom - 0.5f * dp), raio, raio, b);
            if (foco) {
                Paint a = new Paint(Paint.ANTI_ALIAS_FLAG);
                a.setStyle(Paint.Style.STROKE);
                a.setStrokeWidth(2 * dp);
                a.setColor(0xFFFFFFFF);
                RectF o = new RectF(r.left - 4 * dp, r.top - 4 * dp, r.right + 4 * dp, r.bottom + 4 * dp);
                c.drawRoundRect(o, raio + 4 * dp, raio + 4 * dp, a);
            }
        }

        // embaixo à esquerda: a linha de cima em caixa alta, o logotipo, a informação (ou o que falta) e os botões
        private void destaque(Canvas c, Paint p, int w, int h) {
            float gx = margem(), bh = 50 * dp, by = h - 58 * dp - bh;
            String linha = META[jogo];
            int cor = Estilo.TEXTO_2;
            if (!acesso) { linha = Tr.t("O jogo lê a pasta do PC no armazenamento do celular: permita o acesso aos arquivos"); cor = Estilo.LARANJA; }
            else if (falta != null) {
                linha = rodandoInst && etapaAtu != null ? etapaAtu
                        : Tr.t("Jogo não instalado: o instalador usa o seu PKG e o work.bin  ·  falta: ") + falta + "  ·  " + raiz.getPath();
                cor = Estilo.LARANJA;
            }
            Paint m = Estilo.texto(dp, Estilo.T_NOTA, cor);
            m.setShadowLayer(6 * dp, 0, 1 * dp, 0xAA000000);
            float my = by - 18 * dp;
            c.drawText(cortar(linha, m, w - 2 * gx), gx, my, m);
            float topoTexto = my - m.getTextSize() - 14 * dp;
            if (logo != null) {
                float lw = w * 0.28f, lh = lw * logo.getHeight() / logo.getWidth();
                float ly = topoTexto - lh;
                if (sombraLogo != null) {
                    Paint s = new Paint(Paint.FILTER_BITMAP_FLAG);
                    s.setColor(0xB3000000);
                    c.drawBitmap(sombraLogo, null, new RectF(gx + 2 * dp, ly + 4 * dp, gx + 2 * dp + lw, ly + 4 * dp + lh), s);
                }
                c.drawBitmap(logo, null, new RectF(gx, ly, gx + lw, ly + lh), p);
                topoTexto = ly - 10 * dp;
            } else {
                Paint tl = Estilo.texto(dp, Estilo.T_GRANDE, Estilo.BRANCO);
                tl.setShadowLayer(8 * dp, 0, 2 * dp, 0xAA000000);
                c.drawText("Street Fighter X Tekken", gx, topoTexto, tl);
                topoTexto -= tl.getTextSize() + 8 * dp;
            }
            Paint sob = Estilo.texto(dp, Estilo.T_SOBRE, Estilo.TEXTO_2);
            sob.setShadowLayer(6 * dp, 0, 1 * dp, 0xAA000000);
            c.drawText(Tr.t("Luta  ·  1 a 2 jogadores  ·  On-line").toUpperCase(java.util.Locale.ROOT), gx, topoTexto, sob);

            // Jogar
            boolean pronto = acesso && falta == null;
            String rot = !acesso ? Tr.t("Permitir acesso") : falta != null ? Tr.t("Instalar o jogo") : Tr.t("Jogar");
            Paint tj = Estilo.texto(dp, Estilo.T_BOTAO, 0xFF1C1C1E);
            float bw = Math.max(150 * dp, tj.measureText(rot) + (pronto ? 26 * dp : 0) + 56 * dp);
            RectF j = new RectF(gx, by, gx + bw, by + bh);
            alvo[F_JOGAR].set(j);
            float kj = 1f + 0.04f * focoAnim[F_JOGAR] - 0.04f * apertoAnim[F_JOGAR];
            c.save();
            c.scale(kj, kj, j.centerX(), j.centerY());
            botaoBranco(c, j, pronto || !acesso, focoAnim[F_JOGAR]);
            float conteudo = (pronto ? 24 * dp : 0) + tj.measureText(rot), x0 = j.centerX() - conteudo / 2;
            if (pronto) {
                Paint tri = new Paint(Paint.ANTI_ALIAS_FLAG);
                tri.setColor(0xFF1C1C1E);
                tri.setStrokeJoin(Paint.Join.ROUND);
                tri.setStyle(Paint.Style.FILL_AND_STROKE);
                tri.setStrokeWidth(2.2f * dp);
                Path pt = new Path();
                float cy = j.centerY();
                pt.moveTo(x0 + 1.5f * dp, cy - 7 * dp);
                pt.lineTo(x0 + 1.5f * dp, cy + 7 * dp);
                pt.lineTo(x0 + 13 * dp, cy);
                pt.close();
                c.drawPath(pt, tri);
            }
            c.drawText(rot, x0 + (pronto ? 24 * dp : 0), j.centerY() + tj.getTextSize() * 0.36f, tj);
            c.restore();
            // os secundários: cápsulas de vidro com ícone
            float x = j.right + 12 * dp;
            x = botaoVidro(c, x, by, bh, F_PREVIA, Tr.t("Controles na tela"), 0) + 10 * dp;
            x = botaoVidro(c, x, by, bh, F_IMPORTAR, Tr.t("Importar driver"), 1) + 10 * dp;
            botaoVidro(c, x, by, bh, F_APOIO, Tr.t("Apoie o projeto"), 2);
        }

        // cápsula de vidro com ícone à esquerda; devolve a borda direita
        private float botaoVidro(Canvas c, float x, float y, float bh, int qual, String rot, int icone) {
            Paint ts = Estilo.texto(dp, Estilo.T_BOTAO, Estilo.TEXTO_1);
            float bw = ts.measureText(rot) + 40 * dp + 26 * dp;
            RectF r = new RectF(x, y, x + bw, y + bh);
            alvo[qual].set(r);
            float k = 1f + 0.04f * focoAnim[qual] - 0.04f * apertoAnim[qual];
            c.save();
            c.scale(k, k, r.centerX(), r.centerY());
            Estilo.sombra(c, r, bh / 2, dp, 0.30f);
            vidroReal.painel(c, Estilo.capsula(r), r, 0.36f - 0.12f * apertoAnim[qual], focoAnim[qual] > 0.5f);
            float ix = r.left + 26 * dp, iy = r.centerY();
            if (icone == 2) coracao(c, ix, iy, 0.85f * dp);
            else iconeBotao(c, ix, iy, icone);
            c.drawText(rot, ix + 16 * dp, r.centerY() + ts.getTextSize() * 0.36f, ts);
            aro(c, r, bh / 2, focoAnim[qual], true);
            c.restore();
            return r.right;
        }

        // ícones de traço dos botões: 0 controle (D-pad e botões), 1 baixar (seta para a bandeja)
        private void iconeBotao(Canvas c, float cx, float cy, int qual) {
            Paint s = new Paint(Paint.ANTI_ALIAS_FLAG);
            s.setStyle(Paint.Style.STROKE);
            s.setStrokeWidth(1.7f * dp);
            s.setStrokeCap(Paint.Cap.ROUND);
            s.setStrokeJoin(Paint.Join.ROUND);
            s.setColor(Estilo.TEXTO_1);
            float k = dp;
            if (qual == 0) {
                c.drawRoundRect(new RectF(cx - 10 * k, cy - 6.5f * k, cx + 10 * k, cy + 6.5f * k), 6.5f * k, 6.5f * k, s);
                c.drawLine(cx - 6.5f * k, cy, cx - 2.5f * k, cy, s);
                c.drawLine(cx - 4.5f * k, cy - 2 * k, cx - 4.5f * k, cy + 2 * k, s);
                Paint d = new Paint(Paint.ANTI_ALIAS_FLAG);
                d.setColor(Estilo.TEXTO_1);
                c.drawCircle(cx + 4.5f * k, cy - 1.5f * k, 1.2f * k, d);
                c.drawCircle(cx + 6.8f * k, cy + 1.2f * k, 1.2f * k, d);
            } else {
                c.drawLine(cx, cy - 8 * k, cx, cy + 2.5f * k, s);
                c.drawLine(cx - 4 * k, cy - 1.5f * k, cx, cy + 2.5f * k, s);
                c.drawLine(cx + 4 * k, cy - 1.5f * k, cx, cy + 2.5f * k, s);
                Path b = new Path();
                b.moveTo(cx - 8 * k, cy + 2 * k);
                b.lineTo(cx - 8 * k, cy + 7 * k);
                b.lineTo(cx + 8 * k, cy + 7 * k);
                b.lineTo(cx + 8 * k, cy + 2 * k);
                c.drawPath(b, s);
            }
        }

        private void coracao(Canvas c, float cx, float cy, float k) {
            Path co = new Path();
            co.moveTo(cx, cy + 7 * k);
            co.cubicTo(cx - 12 * k, cy - 1 * k, cx - 6.5f * k, cy - 10.5f * k, cx, cy - 4.2f * k);
            co.cubicTo(cx + 6.5f * k, cy - 10.5f * k, cx + 12 * k, cy - 1 * k, cx, cy + 7 * k);
            co.close();
            Paint f = new Paint(Paint.ANTI_ALIAS_FLAG);
            f.setShader(new LinearGradient(0, cy - 8 * k, 0, cy + 7 * k, 0xFFFF7A8C, 0xFFE0304B, Shader.TileMode.CLAMP));
            f.setShadowLayer(3 * dp, 0, 1 * dp, 0x66000000);
            c.drawPath(co, f);
        }

        // foco do controle: aro branco por fora do botão
        private void anel(Canvas c, RectF r, boolean on) {
            if (!on) return;
            Paint a = new Paint(Paint.ANTI_ALIAS_FLAG);
            a.setStyle(Paint.Style.STROKE);
            a.setStrokeWidth(2 * dp);
            a.setColor(0xFFFFFFFF);
            RectF o = new RectF(r.left - 4 * dp, r.top - 4 * dp, r.right + 4 * dp, r.bottom + 4 * dp);
            c.drawRoundRect(o, o.height() / 2, o.height() / 2, a);
        }

        private Paint texto(float sp, boolean forte, int cor) {
            Paint t = new Paint(Paint.ANTI_ALIAS_FLAG | Paint.SUBPIXEL_TEXT_FLAG);
            t.setTypeface(forte ? Estilo.semi : Estilo.regular);
            t.setTextSize(sp * dp);
            t.setLetterSpacing(sp >= 16 ? -0.01f : 0f);
            t.setColor(cor);
            return t;
        }

        // "✕ Jogar   ○ Voltar" embaixo à direita
        // "✕ Jogar   ○ Voltar" embaixo à direita, numa cápsula de vidro
        private void dicas(Canvas c, int w, int h, String acao) {
            Paint t = Estilo.texto(dp, Estilo.T_LEGENDA, Estilo.TEXTO_1);
            float largura = 20 * dp + 22 * dp + t.measureText(acao) + 18 * dp + 22 * dp + t.measureText(Tr.t("Voltar")) + 16 * dp;
            float alt = 34 * dp, y = h - 22 * dp - alt, dir = w - margem();
            RectF cap = new RectF(dir - largura, y, dir, y + alt);
            vidroReal.painel(c, Estilo.capsula(cap), cap, 0.42f, false);
            float cy = cap.centerY();
            float xo = dica(c, cap.right - 14 * dp, cy, false, Tr.t("Voltar"));
            dicaO.set(xo - 8 * dp, cap.top - 6 * dp, cap.right, cap.bottom + 6 * dp);
            float xx = dica(c, xo - 18 * dp, cy, true, acao);
            dicaX.set(cap.left, cap.top - 6 * dp, xo - 9 * dp, cap.bottom + 6 * dp);
        }

        // tocar na dica: ✕ faz o que o botão do controle faria, ○ volta
        private boolean tocarDica(float x, float y) {
            if (dicaO.contains(x, y)) {
                if (!voltar()) act.voltarDoSistema();
                return true;
            }
            if (!dicaX.contains(x, y)) return false;
            onKeyDown(KeyEvent.KEYCODE_BUTTON_A, new KeyEvent(KeyEvent.ACTION_DOWN, KeyEvent.KEYCODE_BUTTON_A));
            return true;
        }

        private float dica(Canvas c, float xDireita, float y, boolean cruz, String rot) {
            Paint t = Estilo.texto(dp, Estilo.T_LEGENDA, Estilo.TEXTO_1);
            float tw = t.measureText(rot), x = xDireita - tw;
            c.drawText(rot, x, y + t.getTextSize() * 0.36f, t);
            float cx = x - 14 * dp, r = 9 * dp, k = 3.2f * dp;
            Paint d = new Paint(Paint.ANTI_ALIAS_FLAG);
            d.setColor(0x38FFFFFF);
            c.drawCircle(cx, y, r, d);
            Paint s = new Paint(Paint.ANTI_ALIAS_FLAG);
            s.setStyle(Paint.Style.STROKE);
            s.setStrokeWidth(1.5f * dp);
            s.setStrokeCap(Paint.Cap.ROUND);
            s.setColor(Estilo.TEXTO_1);
            if (cruz) {
                c.drawLine(cx - k, y - k, cx + k, y + k, s);
                c.drawLine(cx + k, y - k, cx - k, y + k, s);
            } else {
                c.drawCircle(cx, y, k + 0.5f * dp, s);
            }
            return cx - r;
        }

        // ---------------------------------------------------------------- drivers (Drivers/DriverCatalog), por seção de GPU
        private void abrirDrivers() {
            drivers = true;
            entradaD = 0f; // os selos entram um a um e a aberta sobe depois
            pularLista = true;
            barraSel = -1;
            apagarAte = -1f;
            trocaD = 1f;
            for (int i = 0; i < 4; i++) { seloSobe[i] = 0f; seloVel[i] = 0f; seloAperto[i] = 0f; }
            secaoAberta = null; // abre na seção da GPU detectada
            listaLivre = !usandoControle; // pelo dedo abre no topo (Automático); pelo controle, no driver em uso
            topo = 0;
            escolhido = itens.size(); // monta a partir do item em uso
            montarDrivers();
            // a lista da seção da GPU: o automático só busca no modo automático; com um driver escolhido à mão ela
            // nunca vinha e só aparecia o importado
            if (secaoAberta != DriverCatalog.Secao.POWERVR && DriverCatalog.velha(act, secaoAberta)
                    && !(autoRodando && secaoAberta == secaoGpu)) {
                consultar(secaoAberta);
                montarDrivers();
            }
            invalidate();
        }

        private boolean painel() { return drivers || trofeus || idiomas || telaOp || apoio || mods || instalar || aberturaT >= 0; }

        boolean voltar() {
            if (aberturaT >= 0) { pularAbertura(); return true; }
            if (!painel()) return false;
            foco = drivers ? F_DRIVER : trofeus ? F_TROFEUS : telaOp ? F_TELA : apoio ? F_APOIO : mods ? F_MODS : instalar ? F_JOGAR : F_IDIOMA;
            drivers = trofeus = idiomas = telaOp = apoio = mods = instalar = false; // a instalação segue (a barra fica no alto)
            fechouEm = android.os.SystemClock.uptimeMillis();
            invalidate();
            return true;
        }

        // Um "voltar" que chega logo depois de fechar uma aba é o mesmo toque chegando de novo (o gesto e a tecla, ou o
        // B do controle repetido): sem isso ele passava da tela principal e mandava o app para o fundo, onde o
        // Android acabava fechando o jogo.
        private long fechouEm = 0;
        boolean acabouDeFechar() { return android.os.SystemClock.uptimeMillis() - fechouEm < 500; }

        // ---------------------------------------------------------------- folha de vidro das telas de ajuste
        private final RectF folhaR = new RectF();

        // A folha: à esquerda (até 640 dp) ou a tela toda; título grande e a linha de explicação embaixo. Devolve o y onde
        // começa o conteúdo.
        private float folha(Canvas c, int w, int h, boolean larga, String titulo, String sub) {
            float m = 16 * dp;
            float dir = larga ? w - m : Math.min(w - m, m + Math.max(Math.min(640 * dp, w * 0.64f), 420 * dp));
            folhaR.set(m, m, dir, h - m);
            Paint v = new Paint();
            v.setColor(0x59000000); // a arte recua um pouco
            c.drawRect(0, 0, w, h, v);
            Estilo.sombra(c, folhaR, 26 * dp, dp, 0.45f);
            vidroReal.painel(c, Estilo.squircle(folhaR, 26 * dp), folhaR, 0.52f, false);
            float x = folhaR.left + 28 * dp, y = folhaR.top + 24 * dp;
            Paint t = Estilo.texto(dp, Estilo.T_GRANDE, Estilo.TEXTO_1);
            c.drawText(titulo, x, y + t.getTextSize() * 0.80f, t);
            float yy = y + t.getTextSize() + 4 * dp;
            if (sub != null && !sub.isEmpty()) {
                Paint g = Estilo.texto(dp, Estilo.T_NOTA, Estilo.TEXTO_2);
                c.drawText(cortar(sub, g, folhaR.width() - 56 * dp), x, yy + g.getTextSize(), g);
                yy += g.getTextSize() + 6 * dp;
            }
            return yy + 14 * dp;
        }

        // o fundo do grupo de linhas (lista agrupada)
        private void grupo(Canvas c, float x, float y, float largura, float altura) {
            if (altura <= 0) return;
            Paint f = new Paint(Paint.ANTI_ALIAS_FLAG);
            f.setColor(Estilo.PREENCHIDO);
            RectF r = new RectF(x, y, x + largura, y + altura);
            c.drawPath(Estilo.squircle(r, 14 * dp), f);
        }

        // linha de lista agrupada: nome e detalhe à esquerda; à direita o selo (marca e texto na cor dada) e a seta
        private void linhaLista(Canvas c, RectF r, boolean sel, boolean ultima, String nome, String det, String selo, int corSelo,
                                boolean seta) {
            if (sel) {
                Paint f = new Paint(Paint.ANTI_ALIAS_FLAG);
                f.setColor(Estilo.SELECIONADO);
                RectF q = new RectF(r.left + 4 * dp, r.top + 3 * dp, r.right - 4 * dp, r.bottom - 3 * dp);
                c.drawPath(Estilo.squircle(q, 11 * dp), f);
                if (usandoControle) {
                    Paint a = new Paint(Paint.ANTI_ALIAS_FLAG);
                    a.setStyle(Paint.Style.STROKE);
                    a.setStrokeWidth(1.5f * dp);
                    a.setColor(0xB3FFFFFF);
                    c.drawPath(Estilo.squircle(q, 11 * dp), a);
                }
            }
            float tx = r.left + 18 * dp, direita = r.right - 18 * dp, cy = r.centerY();
            if (seta) {
                Paint s = new Paint(Paint.ANTI_ALIAS_FLAG);
                s.setStyle(Paint.Style.STROKE);
                s.setStrokeWidth(1.8f * dp);
                s.setStrokeCap(Paint.Cap.ROUND);
                s.setStrokeJoin(Paint.Join.ROUND);
                s.setColor(Estilo.TEXTO_3);
                Path ch = new Path();
                ch.moveTo(direita - 5 * dp, cy - 6 * dp);
                ch.lineTo(direita, cy);
                ch.lineTo(direita - 5 * dp, cy + 6 * dp);
                c.drawPath(ch, s);
                direita -= 20 * dp;
            }
            if (selo != null) {
                Paint u = Estilo.texto(dp, Estilo.T_LEGENDA, corSelo);
                float uw = u.measureText(selo);
                c.drawText(selo, direita - uw, cy + u.getTextSize() * 0.36f, u);
                Paint m = new Paint(Paint.ANTI_ALIAS_FLAG); // a marca de seleção
                m.setStyle(Paint.Style.STROKE);
                m.setStrokeWidth(2 * dp);
                m.setStrokeCap(Paint.Cap.ROUND);
                m.setStrokeJoin(Paint.Join.ROUND);
                m.setColor(corSelo);
                float mx = direita - uw - 18 * dp;
                Path mk = new Path();
                mk.moveTo(mx, cy);
                mk.lineTo(mx + 4 * dp, cy + 4 * dp);
                mk.lineTo(mx + 11 * dp, cy - 4.5f * dp);
                c.drawPath(mk, m);
                direita = mx - 12 * dp;
            }
            Paint n = Estilo.texto(dp, Estilo.T_CABECA, Estilo.TEXTO_1);
            Paint d = Estilo.texto(dp, Estilo.T_NOTA, Estilo.TEXTO_2);
            boolean temDet = det != null && !det.isEmpty();
            c.drawText(cortar(nome, n, direita - tx), tx, temDet ? cy - 2 * dp : cy + n.getTextSize() * 0.36f, n);
            if (temDet) c.drawText(cortar(det, d, direita - tx), tx, cy + 16 * dp, d);
            if (!ultima) {
                Paint sp = new Paint();
                sp.setColor(Estilo.SEPARADOR);
                c.drawRect(tx, r.bottom - Math.max(1f, 0.5f * dp), r.right, r.bottom, sp);
            }
        }

        // ---------------------------------------------------------------- troféus
        private void abrirTrofeus() {
            if (!acesso || raiz == null) { act.pedirAcesso(); return; }
            conjuntos = Trofeus.ler(raiz, Idioma.atual(act));
            trofeus = true;
            aba = Math.min(aba, Math.max(0, conjuntos.size() - 1));
            linhaT = 0;
            topoT = 0;
            rolagemT = 0;
            seguirT = true;
            confirmarZerar = false;
            invalidate();
        }

        private void zerarAba() {
            if (aba >= conjuntos.size()) return;
            if (!confirmarZerar) { confirmarZerar = true; invalidate(); return; }
            Trofeus.Conjunto cj = conjuntos.get(aba);
            boolean ok = Trofeus.zerar(raiz, cj.npwr);
            Toast.makeText(act, ok ? Tr.t("Troféus de ") + cj.titulo + Tr.t(" zerados neste celular (o antigo ficou em unlocked.txt.bak)")
                    : Tr.t("Não deu para zerar"), Toast.LENGTH_LONG).show();
            confirmarZerar = false;
            int a = aba;
            abrirTrofeus();
            aba = a;
        }

        // grade de troféus: duas colunas no celular deitado, rola arrastando o dedo; o zerar fica no alto, à direita
        private float rolagemT, maxRolagemT, toqueX0, toqueY0, rolagemT0;
        private boolean seguirT = true, arrastandoT;
        private int colsT = 1;
        private final RectF zerarR = new RectF(), areaT = new RectF();

        private void telaTrofeus(Canvas c, int w, int h) {
            folha(c, w, h, true, Tr.t("Troféus"), null);
            float gx = folhaR.left + 28 * dp, topo = folhaR.top + 14 * dp;
            Paint t = Estilo.texto(dp, Estilo.T_GRANDE, Estilo.TEXTO_1);
            abas.clear();
            zerarR.setEmpty();
            areaT.setEmpty();
            linhasT.clear();
            if (conjuntos.isEmpty()) {
                Paint m = Estilo.texto(dp, Estilo.T_CORPO, Estilo.TEXTO_2);
                c.drawText(Tr.t("Nenhum troféu encontrado em game/PCSE00005/sce_sys/trophy"), gx, topo + 90 * dp, m);
                dicas(c, w, h, Tr.t("Selecionar"));
                return;
            }
            // abas (um jogo por aba, com o ícone e o progresso) na mesma linha do título
            float ax = gx + t.measureText(Tr.t("Troféus")) + 24 * dp, ay = topo, ah = 48 * dp;
            for (int i = 0; i < conjuntos.size(); i++) {
                Trofeus.Conjunto cj = conjuntos.get(i);
                Paint tn = texto(14, true, i == aba ? 0xFFFFFFFF : 0xB3FFFFFF);
                Paint tp = texto(11, false, i == aba ? 0xCCFFFFFF : 0x80FFFFFF);
                String pr = cj.ganhos() + Tr.t(" de ") + cj.lista.size() + "  ·  " + cj.porcento() + "%";
                float aw = 10 * dp + 32 * dp + 10 * dp + Math.max(tn.measureText(cj.titulo), tp.measureText(pr)) + 14 * dp;
                RectF r = new RectF(ax, ay, ax + aw, ay + ah);
                abas.add(r);
                Paint f = new Paint(Paint.ANTI_ALIAS_FLAG);
                f.setColor(i == aba ? Estilo.SELECIONADO : Estilo.PREENCHIDO);
                c.drawPath(Estilo.squircle(r, 14 * dp), f);
                if (cj.icone != null)
                    c.drawBitmap(cj.icone, null, new RectF(r.left + 10 * dp, r.top + 8 * dp, r.left + 42 * dp, r.top + 40 * dp),
                            new Paint(Paint.FILTER_BITMAP_FLAG));
                c.drawText(cj.titulo, r.left + 52 * dp, r.top + 21 * dp, tn);
                c.drawText(pr, r.left + 52 * dp, r.top + 37 * dp, tp);
                if (i == aba) { // barra de progresso embaixo da aba
                    Paint b = new Paint(Paint.ANTI_ALIAS_FLAG);
                    b.setColor(0x33FFFFFF);
                    c.drawRoundRect(new RectF(r.left + 12 * dp, r.bottom - 5 * dp, r.right - 12 * dp, r.bottom - 2 * dp), 2 * dp, 2 * dp, b);
                    b.setColor(Estilo.AZUL);
                    float fim = r.left + 12 * dp + (r.width() - 24 * dp) * cj.porcento() / 100f;
                    c.drawRoundRect(new RectF(r.left + 12 * dp, r.bottom - 5 * dp, fim, r.bottom - 2 * dp), 2 * dp, 2 * dp, b);
                }
                ax = r.right + 10 * dp;
            }
            Trofeus.Conjunto cj = conjuntos.get(aba);
            final int n = cj.lista.size();
            // zerar: botão no alto à direita (o teclado chega nele com linhaT == n)
            {
                String zt = confirmarZerar ? Tr.t("Toque de novo para zerar") : Tr.t("Zerar troféus");
                Paint zp = Estilo.texto(dp, Estilo.T_LEGENDA, confirmarZerar ? Estilo.BRANCO : Estilo.VERMELHO);
                float zw = zp.measureText(zt) + 32 * dp, zx = Math.max(ax + 8 * dp, folhaR.right - 20 * dp - zw);
                zerarR.set(zx, ay + 8 * dp, zx + zw, ay + ah - 8 * dp);
                Paint zf = new Paint(Paint.ANTI_ALIAS_FLAG);
                zf.setColor(confirmarZerar ? Estilo.VERMELHO : Estilo.PREENCHIDO);
                c.drawRoundRect(zerarR, zerarR.height() / 2, zerarR.height() / 2, zf);
                if (linhaT == n) {
                    zf.setStyle(Paint.Style.STROKE);
                    zf.setStrokeWidth(2 * dp);
                    zf.setColor(0xFFFFFFFF);
                    c.drawRoundRect(zerarR, zerarR.height() / 2, zerarR.height() / 2, zf);
                }
                c.drawText(zt, zerarR.left + 16 * dp, zerarR.centerY() + zp.getTextSize() * 0.36f, zp);
            }
            // a grade
            float y0 = ay + ah + 14 * dp, baixo = folhaR.bottom - 58 * dp;
            areaT.set(folhaR.left, y0, folhaR.right, baixo);
            colsT = (folhaR.width() - 32 * dp) >= 600 * dp ? 2 : 1;
            float gap = 10 * dp, x0 = folhaR.left + 16 * dp, largura = folhaR.width() - 32 * dp;
            float cw = (largura - gap * (colsT - 1)) / colsT, alt = 52 * dp;
            int linhas = (n + colsT - 1) / colsT;
            maxRolagemT = Math.max(0, linhas * alt - (baixo - y0));
            if (seguirT && linhaT < n) { // o teclado puxa a seleção para a vista
                float ly = (linhaT / colsT) * alt;
                if (ly < rolagemT) rolagemT = ly;
                if (ly + alt > rolagemT + (baixo - y0)) rolagemT = ly + alt - (baixo - y0);
            }
            seguirT = false;
            rolagemT = Math.max(0, Math.min(rolagemT, maxRolagemT));
            c.save();
            c.clipRect(folhaR.left, y0, folhaR.right, baixo);
            for (int i = 0; i < n; i++) {
                int col = i % colsT, row = i / colsT;
                float ly = y0 + row * alt - rolagemT, lx = x0 + col * (cw + gap);
                RectF r = new RectF(lx, ly, lx + cw, ly + alt - 6 * dp);
                if (r.bottom < y0 || r.top > baixo) { linhasT.add(new RectF()); continue; }
                linhasT.add(r);
                Trofeus.Trofeu tr = cj.lista.get(i);
                Paint f = new Paint(Paint.ANTI_ALIAS_FLAG);
                f.setColor(i == linhaT ? Estilo.SELECIONADO : Estilo.PREENCHIDO);
                c.drawPath(Estilo.squircle(r, 12 * dp), f);
                if (i == linhaT && usandoControle) {
                    Paint a = new Paint(Paint.ANTI_ALIAS_FLAG);
                    a.setStyle(Paint.Style.STROKE);
                    a.setStrokeWidth(1.5f * dp);
                    a.setColor(0xB3FFFFFF);
                    c.drawPath(Estilo.squircle(r, 12 * dp), a);
                }
                float is = 34 * dp;
                RectF ir = new RectF(r.left + 10 * dp, r.top + (r.height() - is) / 2, r.left + 10 * dp + is, r.top + (r.height() + is) / 2);
                Paint ip = new Paint(Paint.FILTER_BITMAP_FLAG | Paint.ANTI_ALIAS_FLAG);
                if (!tr.ganho) ip.setAlpha(70);
                if (tr.icone != null && (tr.ganho || !tr.oculto)) c.drawBitmap(tr.icone, null, ir, ip);
                else { Paint q = new Paint(Paint.ANTI_ALIAS_FLAG); q.setColor(0x22FFFFFF); c.drawRoundRect(ir, 6 * dp, 6 * dp, q); }
                int nivel = tr.tipo == 'P' ? 3 : tr.tipo == 'G' ? 2 : tr.tipo == 'S' ? 1 : 0;
                boolean mostra = tr.ganho || !tr.oculto;
                Paint nm = texto(14, true, tr.ganho ? 0xFFFFFFFF : 0xB3FFFFFF);
                Paint d = texto(11, false, tr.ganho ? 0xCCFFFFFF : 0x80FFFFFF);
                String rot = tr.ganho ? Tr.t("Ganho") : new String[]{Tr.t("Bronze"), Tr.t("Prata"), Tr.t("Ouro"), Tr.t("Platina")}[nivel];
                Paint u = texto(11, true, tr.ganho ? TINTA : COR_NIVEL[nivel]);
                float uw = u.measureText(rot) + 18 * dp, ux = r.right - 10 * dp - uw, uy = r.centerY();
                float tx = ir.right + 12 * dp, tw = ux - tx - 10 * dp;
                c.drawText(cortar(mostra ? tr.nome : Tr.t("Troféu oculto"), nm, tw), tx, r.top + 20 * dp, nm);
                c.drawText(cortar(mostra ? tr.detalhe : Tr.t("Continue jogando para descobrir"), d, tw), tx, r.top + 36 * dp, d);
                Paint ponto = new Paint(Paint.ANTI_ALIAS_FLAG);
                ponto.setColor(COR_NIVEL[nivel]);
                if (tr.ganho) c.drawRoundRect(new RectF(ux, uy - 10 * dp, ux + uw, uy + 10 * dp), 10 * dp, 10 * dp, ponto);
                else c.drawCircle(ux, uy, 3.5f * dp, ponto);
                c.drawText(rot, ux + 9 * dp, uy + u.getTextSize() * 0.35f, u);
            }
            c.restore();
            if (maxRolagemT > 0) { // barrinha de rolagem
                float trilho = baixo - y0, barra = Math.max(24 * dp, trilho * trilho / (trilho + maxRolagemT));
                float by = y0 + (trilho - barra) * rolagemT / maxRolagemT;
                Paint sb = new Paint(Paint.ANTI_ALIAS_FLAG);
                sb.setColor(0x55FFFFFF);
                c.drawRoundRect(new RectF(folhaR.right - 9 * dp, by, folhaR.right - 5 * dp, by + barra), 2 * dp, 2 * dp, sb);
            }
            if (n > 0 && cj.ganhos() >= n) { // tudo ganho (a pasta do PC): por que o aviso não aparece no jogo
                Paint m = texto(12, false, 0xB3FFFFFF);
                c.drawText(cortar(Tr.t("Todos já ganhos (vieram do PC): zere para ganhá-los de novo e ver o aviso no jogo"), m, w * 0.55f),
                        gx, folhaR.bottom - 24 * dp, m);
            }
            dicas(c, w, h, Tr.t("Selecionar"));
        }

        // ---------------------------------------------------------------- mods
        private boolean mods;
        private List<Mods.Mod> listaMods = new ArrayList<>();
        private final List<RectF> linhasM = new ArrayList<>();
        // a lista rola com o dedo (como a dos troféus); o toque só vale se o dedo não arrastou
        private float rolagemM, maxRolagemM, rolagemM0;
        private boolean arrastandoM, seguirM = true;
        private final RectF areaM = new RectF();

        void recarregarMods() {
            if (raiz != null) listaMods = Mods.listar(raiz);
            packPronto = raiz != null && Extras.completo(raiz, Extras.MODS);
            invalidate();
        }

        // um mod por linha (o toque troca a vaga) e, no fim, instalar de um .zip
        private void telaMods(Canvas c, int w, int h) {
            int ligados = 0, semVaga = 0;
            for (Mods.Mod m : listaMods) {
                if (m.estado != 0) ligados++;
                if (m.estado != 0 && m.vaga == 0) semVaga++;
            }
            String sub = listaMods.size() + Tr.t(" mods, ") + ligados + Tr.t(" ligados")
                    + (semVaga > 0 ? Tr.t("  ·  ") + semVaga + Tr.t(" sem vaga (o lutador já tem 2)") : "")
                    + Tr.t("  ·  a Original fica sempre  ·  pasta ") + Pastas.NOME + "/mods";
            float y0 = folha(c, w, h, false, Tr.t("Mods"), sub);
            float alt = 58 * dp, x = folhaR.left + 16 * dp, largura = folhaR.width() - 32 * dp, baixo = folhaR.bottom - 16 * dp;
            int n = listaMods.size() + 3; // 1ª linha: desligar todos; depois os mods; no fim: baixar o pack e instalar de um .zip
            areaM.set(x, y0, x + largura, baixo);
            maxRolagemM = Math.max(0, n * alt - (baixo - y0));
            if (seguirM) { // controle: a linha escolhida fica à vista
                float ly = escolhido * alt;
                if (ly < rolagemM) rolagemM = ly;
                if (ly + alt > rolagemM + (baixo - y0)) rolagemM = ly + alt - (baixo - y0);
            }
            rolagemM = Math.max(0, Math.min(rolagemM, maxRolagemM));
            linhasM.clear();
            c.save();
            c.clipRect(areaM);
            grupo(c, x, y0 - rolagemM, largura, n * alt);
            for (int i = 0; i < n; i++) {
                RectF r = new RectF(x, y0 + i * alt - rolagemM, x + largura, y0 + (i + 1) * alt - rolagemM);
                if (r.bottom < y0 || r.top > baixo) { linhasM.add(new RectF()); continue; }
                linhasM.add(r);
                if (i == 0) {
                    linhaLista(c, r, i == escolhido, false, Tr.t("Desligar todos"),
                            ligados == 0 ? Tr.t("Nenhum mod ligado: o jogo abre como o original")
                                    : Tr.t("Desliga os ") + ligados + Tr.t(" mods ligados (os arquivos ficam; dá para ligar de novo um por um)"),
                            null, Estilo.VERMELHO, false);
                } else if (i - 1 < listaMods.size()) {
                    Mods.Mod m = listaMods.get(i - 1);
                    String det = (m.grupo.isEmpty() ? "" : m.grupo + "  ·  ") + (m.lutadores.isEmpty() ? "" : m.lutadores + "  ·  ")
                            + (m.estado == 1 ? Tr.t("vaga automática") : m.estado == 0 ? Tr.t("toque para ligar") : Tr.t("vaga escolhida"));
                    String selo = m.estado == 0 ? Tr.t("Desligado") : m.vaga == 2 ? Tr.t("Trocada") : m.vaga == 3 ? Tr.t("Alternativa") : Tr.t("Sem vaga");
                    int cor = m.estado == 0 ? 0xFF8A8F98 : m.vaga == 0 ? Estilo.LARANJA : Estilo.AZUL;
                    linhaLista(c, r, i == escolhido, i == n - 1, m.nome, det, selo, cor, false);
                } else if (i == n - 2) {
                    boolean pronto = packPronto;
                    linhaLista(c, r, i == escolhido, false, Tr.t("Baixar o pack de mods"),
                            baixandoExtra && etapaAtu != null ? etapaAtu
                                    : pronto ? Tr.t("Já instalado (pasta mods/SFxT-Mods-Pack)")
                                    : Tr.t("Roupas prontas das releases do projeto: baixa e instala aqui"),
                            pronto ? Tr.t("Instalado") : null, pronto ? Estilo.VERDE : Estilo.AZUL, false);
                } else {
                    linhaLista(c, r, i == escolhido, true, Tr.t("Adicionar mod (.zip)"),
                            listaMods.isEmpty() ? Tr.t("Nenhum mod ainda: escolha o .zip do mod de PC ou copie a pasta para mods/")
                                    : Tr.t("Escolha o .zip do mod de PC (.7z: extraia no PC e copie a pasta)"),
                            null, Estilo.AZUL, true);
                }
            }
            c.restore();
            if (maxRolagemM > 0) { // barrinha de rolagem
                float trilho = baixo - y0, barra = Math.max(24 * dp, trilho * trilho / (trilho + maxRolagemM));
                float by = y0 + (trilho - barra) * rolagemM / maxRolagemM;
                Paint sb = new Paint(Paint.ANTI_ALIAS_FLAG);
                sb.setColor(0x55FFFFFF);
                c.drawRoundRect(new RectF(folhaR.right - 9 * dp, by, folhaR.right - 5 * dp, by + barra), 2 * dp, 2 * dp, sb);
            }
            blocoAviso(c, w, h);
            dicas(c, w, h, Tr.t("Trocar vaga / desligar"));
        }

        // ---------------------------------------------------------------- bloco de notas da tela de mods
        // Uma folha de bloco de notas à direita da lista, com o aviso sobre roupa alternativa e troca do personagem
        // principal: papel creme com pauta, margem vermelha, espiral no alto, um pouco inclinado; entra deslizando e flutua.
        private float avisoT = 99f;

        private static List<String> quebrarTexto(String txt, Paint p, float largura) {
            List<String> out = new ArrayList<>();
            StringBuilder lin = new StringBuilder();
            for (String pal : txt.split(" ")) {
                String tenta = lin.length() == 0 ? pal : lin + " " + pal;
                if (p.measureText(tenta) <= largura || lin.length() == 0) { lin.setLength(0); lin.append(tenta); }
                else { out.add(lin.toString()); lin.setLength(0); lin.append(pal); }
            }
            if (lin.length() > 0) out.add(lin.toString());
            return out;
        }

        private void blocoAviso(Canvas c, int w, int h) {
            float esq = folhaR.right + 26 * dp, dir = w - margem() - 6 * dp;
            float larg = Math.min(300 * dp, dir - esq);
            if (larg < 150 * dp) return; // tela estreita: não cabe ao lado da lista
            float x0 = esq + (dir - esq - larg) / 2, y0 = folhaR.top + 30 * dp;
            float limite = h - 22 * dp - 34 * dp - 20 * dp; // acima das dicas
            Paint corpo = Estilo.texto(dp, Estilo.T_NOTA, 0xFF3B3631);
            float pauta = 21 * dp, mx = 30 * dp; // a distância entre as linhas e a margem vermelha
            String titulo = Tr.t("Aviso"), texto = Tr.t("Alguns mods não funcionam em roupa alternativa ou com substituição do personagem principal, isso não é um problema do port, é uma limitação do jogo. Por favor, em caso de crash, mude o modo em que o mod é carregado.");
            List<String> linhasTxt = quebrarTexto(texto, corpo, larg - mx - 18 * dp);
            float topoTxt = 24 * dp + 34 * dp; // espiral + título
            float alt = topoTxt + linhasTxt.size() * pauta + 18 * dp;
            if (y0 + alt > limite) { // pouco espaço: o texto diminui até caber
                float k = Math.max(0.7f, (limite - y0 - topoTxt - 18 * dp) / (linhasTxt.size() * pauta));
                corpo.setTextSize(corpo.getTextSize() * k);
                pauta *= k;
                linhasTxt = quebrarTexto(texto, corpo, larg - mx - 18 * dp);
                alt = topoTxt + linhasTxt.size() * pauta + 18 * dp;
            }
            float ent = Math.min(1f, avisoT / 0.7f), e = saidaVolta(ent);
            RectF folha = new RectF(x0, y0, x0 + larg, y0 + alt);
            int cam = ent < 1f ? c.saveLayerAlpha(folha.left - 40 * dp, folha.top - 40 * dp, w, folha.bottom + 40 * dp, (int) (255 * ent)) : -1;
            c.save();
            c.translate((1f - e) * 70 * dp, (float) Math.sin(t * 1.1f) * 2.2f * dp); // entra da direita e flutua
            c.rotate(-2.4f + (1f - e) * 6f + (float) Math.sin(t * 0.8f) * 0.35f, folha.centerX(), folha.top);
            // sombra macia e a folha de papel (creme, um pouco mais escura embaixo)
            Estilo.sombra(c, folha, 6 * dp, dp, 0.55f);
            Paint papel = new Paint(Paint.ANTI_ALIAS_FLAG);
            papel.setShader(new LinearGradient(0, folha.top, 0, folha.bottom, 0xFFFFF9E6, 0xFFF4EACB, Shader.TileMode.CLAMP));
            c.drawRoundRect(folha, 6 * dp, 6 * dp, papel);
            c.save();
            c.clipRect(folha);
            // pauta azul e margem vermelha
            Paint lp = new Paint(Paint.ANTI_ALIAS_FLAG);
            lp.setStrokeWidth(Math.max(1f, 0.8f * dp));
            lp.setColor(0x4D3F7FD6);
            for (float ly = folha.top + topoTxt + pauta * 0.32f; ly < folha.bottom - 4 * dp; ly += pauta)
                c.drawLine(folha.left, ly, folha.right, ly, lp);
            lp.setColor(0x8CE0464E);
            c.drawLine(folha.left + mx - 8 * dp, folha.top + 20 * dp, folha.left + mx - 8 * dp, folha.bottom, lp);
            // a faixa do alto, onde fica a espiral
            Paint faixa = new Paint(Paint.ANTI_ALIAS_FLAG);
            faixa.setShader(new LinearGradient(0, folha.top, 0, folha.top + 20 * dp, 0x14000000, 0x00000000, Shader.TileMode.CLAMP));
            c.drawRect(folha.left, folha.top, folha.right, folha.top + 20 * dp, faixa);
            c.restore();
            // espiral: furos no papel e os aros de metal passando por cima
            Paint furo = new Paint(Paint.ANTI_ALIAS_FLAG);
            furo.setColor(0xFF2A2724);
            Paint aroM = new Paint(Paint.ANTI_ALIAS_FLAG);
            aroM.setStyle(Paint.Style.STROKE);
            aroM.setStrokeWidth(2.2f * dp);
            aroM.setStrokeCap(Paint.Cap.ROUND);
            aroM.setShader(new LinearGradient(0, folha.top - 9 * dp, 0, folha.top + 12 * dp, 0xFFF2F2F5, 0xFF8C9099, Shader.TileMode.CLAMP));
            int aneis = Math.max(6, (int) (larg / (17 * dp)));
            float passo = (larg - 24 * dp) / (aneis - 1);
            for (int i = 0; i < aneis; i++) {
                float cx = folha.left + 12 * dp + i * passo, cy = folha.top + 10 * dp;
                c.drawCircle(cx, cy, 2.6f * dp, furo);
                c.drawArc(new RectF(cx - 3.2f * dp, cy - 12 * dp, cx + 3.2f * dp, cy + 2.5f * dp), 180, 200, false, aroM);
            }
            // título com o triângulo de aviso e o texto na pauta
            float tx = folha.left + mx, ty = folha.top + 24 * dp + 22 * dp;
            Paint tri = new Paint(Paint.ANTI_ALIAS_FLAG);
            tri.setColor(0xFFE5482F);
            Path pt = new Path();
            float th = 15 * dp;
            pt.moveTo(tx + th * 0.58f, ty - th);
            pt.lineTo(tx + th * 1.16f, ty);
            pt.lineTo(tx, ty);
            pt.close();
            c.drawPath(pt, tri);
            Paint ex = new Paint(Paint.ANTI_ALIAS_FLAG);
            ex.setColor(0xFFFFF9E6);
            ex.setTypeface(Estilo.titulo);
            ex.setTextAlign(Paint.Align.CENTER);
            ex.setTextSize(th * 0.78f);
            c.drawText("!", tx + th * 0.58f, ty - th * 0.12f, ex);
            Paint tp = new Paint(Paint.ANTI_ALIAS_FLAG);
            tp.setTypeface(Estilo.titulo);
            tp.setColor(0xFFC23A26);
            tp.setTextSize(17 * dp);
            c.drawText(titulo, tx + th * 1.16f + 8 * dp, ty, tp);
            float by = folha.top + topoTxt + pauta * 0.32f - 4 * dp; // o texto assenta logo acima de cada linha da pauta
            for (String l : linhasTxt) { by += pauta; c.drawText(l, tx, by, corpo); }
            c.restore();
            if (cam >= 0) c.restoreToCount(cam);
        }

        private void desligarTodos() {
            int n = 0;
            for (Mods.Mod m : listaMods)
                if (m.estado != 0) {
                    m.estado = 0;
                    m.ligado = false;
                    Mods.definir(raiz, m.id, 0);
                    n++;
                }
            Mods.calcularVagas(listaMods);
            Toast.makeText(act, n == 0 ? Tr.t("Nenhum mod estava ligado")
                    : n + Tr.t(" mods desligados (vale na próxima abertura do jogo)"), Toast.LENGTH_SHORT).show();
            invalidate();
        }

        private String rotuloVaga(int v) {
            return v == 2 ? Tr.t("Trocada") : v == 3 ? Tr.t("Alternativa") : Tr.t("sem vaga");
        }

        // o toque passa por: automática -> Trocada -> Alternativa -> desligado -> automática
        private void escolherMod() {
            if (escolhido == 0) { desligarTodos(); return; }
            if (escolhido - 1 == listaMods.size()) { baixarPackMods(); return; }
            if (escolhido - 1 > listaMods.size()) { act.escolherZipMod(); return; }
            Mods.Mod m = listaMods.get(escolhido - 1);
            m.estado = m.estado == 1 ? 2 : m.estado == 2 ? 3 : m.estado == 3 ? 0 : 1;
            m.ligado = m.estado != 0;
            Mods.definir(raiz, m.id, m.estado);
            // lutador cheio: sai o mais antigo dele, para o novo entrar (nunca fica "sem vaga" por causa deste toque)
            List<String> fora = Mods.abrirVaga(raiz, listaMods, m);
            String r = m.estado == 0 ? Tr.t("desligado")
                    : m.vaga == 0 ? Tr.t("sem vaga: ") + m.lutadores + Tr.t(" já tem 2 mods ligados; desligue um deles")
                    : (m.estado == 1 ? Tr.t("vaga automática: ") : Tr.t("vaga ")) + rotuloVaga(m.vaga);
            if (!fora.isEmpty()) r += Tr.t("; desligado para abrir a vaga: ") + String.join(", ", fora);
            Toast.makeText(act, m.nome + ": " + r + Tr.t(" (vale na próxima abertura do jogo)"),
                    fora.isEmpty() ? Toast.LENGTH_SHORT : Toast.LENGTH_LONG).show();
            invalidate();
        }

        // ---------------------------------------------------------------- idioma
        private final List<RectF> linhasI = new ArrayList<>();

        private void telaIdiomas(Canvas c, int w, int h) {
            float y0 = folha(c, w, h, false, Tr.t("Idioma"), Tr.t("O jogo usa o idioma se tiver os textos dele; os troféus também"));
            float alt = 58 * dp, x = folhaR.left + 16 * dp, largura = folhaR.width() - 32 * dp;
            int n = Idioma.OPCOES.length;
            int vis = Math.max(2, (int) ((folhaR.bottom - 16 * dp - y0) / alt));
            int topoI = Math.max(0, Math.min(escolhido - vis + 1, n - vis));
            linhasI.clear();
            int atual = Idioma.atual(act), ult = Math.min(n, topoI + vis) - 1;
            grupo(c, x, y0, largura, (ult - topoI + 1) * alt);
            for (int i = 0; i < n; i++) {
                if (i < topoI || i > ult) { linhasI.add(new RectF()); continue; }
                RectF r = new RectF(x, y0 + (i - topoI) * alt, x + largura, y0 + (i - topoI + 1) * alt);
                linhasI.add(r);
                Object[] o = Idioma.OPCOES[i];
                linhaLista(c, r, i == escolhido, i == ult, (String) o[1],
                        (boolean) o[2] ? Tr.t("Jogo e troféus") : Tr.t("Jogo (os troféus ficam em inglês)"),
                        (int) o[0] == atual ? Tr.t("Em uso") : null, Estilo.AZUL, false);
            }
            dicas(c, w, h, Tr.t("Selecionar"));
        }

        // ---------------------------------------------------------------- tela: proporção
        private float proporcaoDaTela() {
            android.util.DisplayMetrics m = new android.util.DisplayMetrics();
            act.getWindowManager().getDefaultDisplay().getRealMetrics(m);
            return (float) Math.max(m.widthPixels, m.heightPixels) / Math.max(1, Math.min(m.widthPixels, m.heightPixels));
        }

        private void telaProporcao(Canvas c, int w, int h) {
            float tela = proporcaoDaTela();
            String desta = String.format(java.util.Locale.US, "%.2f", tela * 9).replace(".00", "").replace('.', ',') + ":9";
            float y0 = folha(c, w, h, false, Tr.t("Tela"), Tr.t("Este celular é ") + desta + Tr.t("  ·  vale na próxima abertura do jogo"));
            int n = Opcoes.PROPORCOES.length + 1; // + a linha das texturas HD
            float alt = 58 * dp, x = folhaR.left + 16 * dp, largura = folhaR.width() - 32 * dp;
            int vis = Math.max(2, (int) ((folhaR.bottom - 16 * dp - y0) / alt));
            int topoA = Math.max(0, Math.min(escolhido - vis + 1, n - vis));
            linhasA.clear();
            String asp = Opcoes.ler(raiz, Opcoes.PROPORCAO, Opcoes.PROPORCAO_PADRAO);
            int ult = Math.min(n, topoA + vis) - 1;
            grupo(c, x, y0, largura, (ult - topoA + 1) * alt);
            for (int i = 0; i < n; i++) {
                if (i < topoA || i > ult) { linhasA.add(new RectF()); continue; }
                RectF r = new RectF(x, y0 + (i - topoA) * alt, x + largura, y0 + (i - topoA + 1) * alt);
                linhasA.add(r);
                String nome, det, selo = null;
                int cor = Estilo.AZUL;
                if (i == n - 1) { // texturas HD: o pack do Vita3K copiado para a pasta (liga e desliga no menu do jogo)
                    if (texturasHd < 0) texCompletas = Instalador.instalado(raiz, Instalador.TEXTURAS);
                    if (texturasHd < 0) texturasHd = contarPng(new File(raiz, "data/texpack_vita3k/sfxt"), 100000);
                    nome = Tr.t("Texturas HD");
                    det = (baixandoExtra || rodandoInst) && etapaAtu != null ? etapaAtu
                            : texturasHd > 0 ? texturasHd + Tr.t(" texturas em data/texpack_vita3k/sfxt  ·  liga e desliga no menu do jogo")
                                    + (texCompletas ? "" : Tr.t("  ·  toque para conferir pelas releases"))
                            : Tr.t("Não instaladas: toque para baixar e instalar (quase 6 GB, use Wi-Fi)");
                    if (texturasHd > 0) { selo = Tr.t("Instaladas"); cor = Estilo.VERDE; }
                } else {
                    String[] o = Opcoes.PROPORCOES[i];
                    nome = Tr.t(o[1]);
                    det = Tr.t(o[2]);
                    if (o[0].equals(asp)) selo = Tr.t("Em uso");
                }
                linhaLista(c, r, i == escolhido, i == ult, nome, det, selo, cor, false);
            }
            dicas(c, w, h, Tr.t("Selecionar"));
        }

        // ---------------------------------------------------------------- texturas HD (pack do Vita3K na pasta do jogo)
        private int texturasHd = -1; // PNGs do pack (contados ao abrir a tela)

        private static int contarPng(File d, int limite) {
            File[] fs = d.listFiles();
            if (fs == null) return 0;
            int n = 0;
            for (File f : fs) {
                if (n >= limite) break;
                if (f.isDirectory()) n += contarPng(f, limite - n);
                else if (f.getName().toLowerCase().endsWith(".png")) n++;
            }
            return n;
        }

        private void escolherProporcao() {
            if (escolhido >= Opcoes.PROPORCOES.length) { baixarTexturas(); return; } // a linha das texturas HD
            Opcoes.gravar(raiz, Opcoes.PROPORCAO, Opcoes.PROPORCOES[escolhido][0]);
            Toast.makeText(act, Tr.t("Proporção: ") + Tr.t(Opcoes.PROPORCOES[escolhido][1]) + Tr.t(" (vale na próxima abertura do jogo)"), Toast.LENGTH_SHORT).show();
            invalidate();
        }

        private void escolherIdioma() {
            Object[] o = Idioma.OPCOES[escolhido];
            Idioma.definir(act, (int) o[0]);
            if (acesso && raiz != null) Opcoes.gravar(raiz, "language", Idioma.traducao((int) o[0]));
            Toast.makeText(act, Tr.t("Idioma: ") + o[1] + Tr.t(" (vale na próxima abertura do jogo)"), Toast.LENGTH_SHORT).show();
            invalidate();
        }

        private void montarDrivers() {
            String antes = escolhido < itens.size() ? itens.get(escolhido)[1] : null;
            itens.clear();
            GpuInfo g = GpuInfo.detectar(act);
            secaoGpu = DriverCatalog.secao(g);
            if (secaoAberta == null) secaoAberta = secaoGpu != null ? secaoGpu : DriverCatalog.Secao.ADRENO;
            gpuLinha = Tr.t("Detectada: ") + g.nome + (g.nome.equals(g.rotulo()) ? "" : "  ·  " + g.rotulo());
            boolean daGpu = secaoAberta == secaoGpu;
            boolean auto = Drivers.MODO_AUTO.equals(Drivers.modo(act));
            String and = Drivers.android(act);
            ativo = auto ? "#auto" : Drivers.SISTEMA.equals(and) ? Drivers.SISTEMA : "id:" + and;
            // o automático e o driver do aparelho valem para qualquer GPU: ficam no alto de todas as seções (antes só na
            // da GPU detectada, e uma GPU sem seção ficava sem nenhum dos dois)
            boolean minha = daGpu || secaoGpu == null;
            itens.add(new String[]{Tr.t("Automático"), "#auto", statusAuto.isEmpty() || !daGpu
                    ? Tr.t("Escolhe o driver certo para a ") + g.nome : statusAuto});
            itens.add(new String[]{Tr.t("Driver do aparelho"), Drivers.SISTEMA, daGpu ? Tr.t("O driver Vulkan que veio no celular")
                    : Tr.t("O driver Vulkan que veio no celular") + " (" + g.nome + ")"});
            if (!daGpu && !statusAuto.isEmpty() && consultando != null)
                itens.add(new String[]{Tr.t("Procurando…"), "#nada", statusAuto});
            DriverCatalog.Consulta q = DriverCatalog.guardada(act);
            java.util.Set<String> ruins = Drivers.ruins(act);
            DriverCatalog.Asset rec = daGpu ? DriverCatalog.recomendado(g, q, ruins) : null;
            java.util.Set<String> doCatalogo = new java.util.HashSet<>();
            List<String[]> outros = new ArrayList<>();
            int doCat = 0;
            for (DriverCatalog.Asset a : DriverCatalog.daSecao(q, secaoAberta)) {
                DriverCatalog.Fonte f = a.f();
                if (f == null) continue;
                doCat++;
                String inst = DriverCatalog.instalado(act, a);
                if (inst != null) doCatalogo.add(inst);
                boolean serve = daGpu && f.serve.de(g);
                if (!auto && inst != null && inst.equals(and)) ativo = "cat:" + a.fonte;
                StringBuilder d = new StringBuilder();
                if (rec != null && rec.fonte.equals(a.fonte)) d.append(Tr.t("Recomendado")).append("  ·  ");
                d.append(serve || !daGpu ? f.nota : Tr.t("Para ") + f.nota);
                if (f.experimental) d.append("  ·  ").append(Tr.t("experimental"));
                if (ruins.contains(a.liberacao())) d.append("  ·  ").append(Tr.t("não abriu o jogo antes"));
                d.append("  ·  ").append(Math.max(1, a.tamanho >> 20)).append(" MB");
                if (inst != null) d.append("  ·  ").append(Tr.t("instalado"));
                (serve ? itens : outros).add(new String[]{a.titulo(), (serve ? "cat:" : "x:") + a.fonte, d.toString()});
            }
            itens.addAll(outros);
            if (doCat == 0) {
                long quando = q.quando(secaoAberta);
                if (secaoAberta == DriverCatalog.Secao.POWERVR)
                    itens.add(new String[]{Tr.t("Nenhum driver da comunidade"), "#nada",
                            Tr.t("Ainda não há driver aberto publicado para as PowerVR de celular; fica o do aparelho")});
                else if (consultando == secaoAberta)
                    itens.add(new String[]{Tr.t("Procurando os drivers…"), "#nada", statusAuto});
                else
                    itens.add(new String[]{Tr.t("Lista ainda não baixada"), "#procurar", quando == 0
                            ? Tr.t("Toque para buscar os drivers desta GPU") : Tr.t("Nenhum driver publicado agora")});
            }
            if (daGpu && g.familia.adreno())
                for (String id : Drivers.EMBUTIDOS)
                    if (Drivers.temEmbutido(act, id))
                        itens.add(new String[]{Drivers.rotulo(act, id), "id:" + id, Tr.t("Turnip que vem no app, funciona sem internet")});
            if (minha)
                for (String id : Drivers.importados(act))
                    if (!doCatalogo.contains(id)) itens.add(new String[]{Drivers.rotulo(act, id), "id:" + id, Tr.t("Importado")});
            // importar, procurar atualizações e apagar ficam na barra fixa do alto (barraDrivers), não na lista
            podeImportar = minha;
            podeAtualizar = secaoAberta != DriverCatalog.Secao.POWERVR;
            podeApagar = !auto && !Drivers.SISTEMA.equals(and) && !Drivers.EMBUTIDOS.contains(and) && Drivers.instalado(act, and);
            // o driver em uso sempre no topo da lista
            for (int i = 1; i < itens.size(); i++)
                if (itens.get(i)[1].equals(ativo)) { itens.add(0, itens.remove(i)); break; }
            // trocou o driver em uso (escolhido agora, ou quando o download terminou): a lista sobe na hora até ele
            if (ativoVisto != null && !ativoVisto.equals(ativo)) { antes = ativo; topo = 0; listaLivre = false; }
            ativoVisto = ativo;
            escolhido = 0;
            String alvoAcao = antes != null ? antes : ativo;
            for (int i = 0; i < itens.size(); i++) if (itens.get(i)[1].equals(alvoAcao)) escolhido = i;
        }

        // troca a seção aberta (selos ou L1/R1); uma seção que nunca foi consultada é buscada na hora
        private void trocarSecao(DriverCatalog.Secao s) {
            if (s == null || s == secaoAberta) return;
            trocaDir = secaoAberta == null || s.ordinal() > secaoAberta.ordinal() ? 1 : -1;
            trocaD = 0f; // a lista nova entra deslizando do lado para onde se andou
            pularLista = true;
            seloAperto[s.ordinal()] = Math.max(seloAperto[s.ordinal()], 0.85f); // o selo afunda e volta subindo
            secaoAberta = s;
            escolhido = itens.size();
            topo = 0;
            listaLivre = false;
            if (s != secaoGpu) statusAuto = "";
            if (s != DriverCatalog.Secao.POWERVR && DriverCatalog.velha(act, s)) consultar(s);
            montarDrivers();
            invalidate();
        }

        private void andarSecao(int d) {
            DriverCatalog.Secao[] v = DriverCatalog.Secao.values();
            trocarSecao(v[(secaoAberta.ordinal() + d + v.length) % v.length]);
        }

        private void rodarAuto(boolean forcar) {
            if (autoRodando) return;
            autoRodando = true;
            new Thread(() -> {
                try {
                    Drivers.automatico(act, forcar, st -> post(() -> {
                        statusAuto = st;
                        if (drivers) montarDrivers();
                        invalidate();
                    }));
                } finally {
                    autoRodando = false;
                    post(() -> { if (drivers) montarDrivers(); invalidate(); });
                }
            }, "drivers-auto").start();
        }

        private void consultar(DriverCatalog.Secao s) {
            if (consultando != null) return;
            consultando = s;
            statusAuto = Tr.t("Procurando os drivers mais novos…");
            new Thread(() -> {
                String st;
                try {
                    DriverCatalog.atualizar(act, s);
                    st = "";
                } catch (Exception e) {
                    st = Tr.t("Não deu para consultar: ") + e.getMessage();
                }
                final String f = st;
                post(() -> { consultando = null; statusAuto = f; if (drivers) montarDrivers(); invalidate(); });
            }, "drivers-lista").start();
        }

        private void procurar() {
            if (secaoAberta == secaoGpu && Drivers.MODO_AUTO.equals(Drivers.modo(act))) { rodarAuto(true); return; }
            consultar(secaoAberta);
            montarDrivers();
        }

        private void usarDoCatalogo(String fonte) {
            DriverCatalog.Asset a = DriverCatalog.guardada(act).assets.get(fonte);
            if (a == null) return;
            new Thread(() -> {
                boolean ok = Drivers.instalar(act, a, false, st -> post(() -> { statusAuto = st; if (drivers) montarDrivers(); invalidate(); }));
                post(() -> {
                    if (ok) Toast.makeText(act, Tr.t("Em uso no próximo jogo: ") + a.titulo(), Toast.LENGTH_LONG).show();
                    if (drivers) montarDrivers();
                    invalidate();
                });
            }, "drivers-baixar").start();
        }

        private void acionarDriver() {
            if (escolhido >= itens.size()) return;
            String a = itens.get(escolhido)[1];
            switch (a) {
                case "#nada": return;
                case "#procurar": procurar(); return;
                case "#auto":
                    Drivers.voltarAoAutomatico(act);
                    statusAuto = "";
                    rodarAuto(false);
                    montarDrivers();
                    break;
                default:
                    if (a.startsWith("x:")) {
                        DriverCatalog.Fonte f = DriverCatalog.fonte(a.substring(2));
                        GpuInfo g = GpuInfo.detectar(act);
                        Toast.makeText(act, Tr.t("Driver para ") + (f == null ? "?" : f.nota) + Tr.t(", não para ") + g.nome,
                                Toast.LENGTH_LONG).show();
                        return;
                    }
                    if (a.startsWith("cat:")) { usarDoCatalogo(a.substring(4)); return; }
                    String id = a.startsWith("id:") ? a.substring(3) : a;
                    Drivers.escolherManual(act, id);
                    Toast.makeText(act, Tr.t("Em uso no próximo jogo: ") + itens.get(escolhido)[0], Toast.LENGTH_SHORT).show();
                    montarDrivers();
            }
            invalidate();
        }

        // ---------------------------------------------------------------- barra fixa dos drivers (pasta, atualizar, lixeira)
        // Três cápsulas de vidro com ícone e texto no alto da lista, fixas (não rolam). Pelo controle: da primeira linha,
        // para cima entra na barra; esquerda/direita andam; para baixo volta. Apagar pede um segundo toque (fica vermelho).
        private static final int B_IMPORTAR = 0, B_ATUALIZAR = 1, B_APAGAR = 2;
        private final RectF[] barraR = {new RectF(), new RectF(), new RectF()};
        private final float[] barraFoco = new float[3], barraAperto = new float[3];
        private int barraSel = -1, barraApertada = -1;
        private float altD() { return 48 * dp; } // altura das linhas da lista de drivers // barraSel >= 0: o foco do controle está na barra
        private boolean podeImportar, podeAtualizar, podeApagar;
        private float apagarAte = -1f; // até quando (t) o segundo toque apaga

        private void animarBarra(float dt) {
            for (int i = 0; i < 3; i++) {
                barraFoco[i] = Estilo.mola(barraFoco[i], drivers && barraSel == i && usandoControle ? 1f : 0f, dt, 16f);
                barraAperto[i] = Estilo.mola(barraAperto[i], i == barraApertada ? 1f : 0f, dt, i == barraApertada ? 30f : 12f);
            }
        }

        private boolean barraLigada(int i) { return i == B_IMPORTAR ? podeImportar : i == B_ATUALIZAR ? podeAtualizar : podeApagar; }

        // os três botões no alto da lista: cápsulas de vidro com ícone e texto, lado a lado; devolve a altura usada
        private float barraDrivers(Canvas c, float x, float y, float largura) {
            float alt = 32 * dp, gap = 8 * dp, bw = (largura - 2 * gap) / 3;
            boolean ocupado = autoRodando || consultando != null, armada = t < apagarAte;
            String[] nomes = {Tr.t("Importar"), ocupado ? Tr.t("Buscando…") : Tr.t("Atualizar"),
                    armada ? Tr.t("Toque de novo") : Tr.t("Apagar")};
            for (int i = 0; i < 3; i++) {
                RectF r = new RectF(x + i * (bw + gap), y, x + i * (bw + gap) + bw, y + alt);
                barraR[i].set(r);
                boolean liga = barraLigada(i), verm = i == B_APAGAR && armada;
                float ap = barraAperto[i], fo = barraFoco[i];
                float enc = 1f - 0.04f * ap; // o toque afunda e encolhe um pouco
                RectF q = new RectF(r.centerX() - r.width() / 2 * enc, r.centerY() - alt / 2 * enc + ap * 1.5f * dp,
                        r.centerX() + r.width() / 2 * enc, r.centerY() + alt / 2 * enc + ap * 1.5f * dp);
                Path pq = Estilo.capsula(q);
                vidroReal.painel(c, pq, q, 0.40f - 0.12f * Math.max(fo, ap), fo > 0.5f);
                if (verm) {
                    Paint vr = new Paint(Paint.ANTI_ALIAS_FLAG);
                    vr.setColor(0x55FF3B4E);
                    c.drawPath(pq, vr);
                }
                if (fo > 0.01f) aro(c, q, q.height() / 2, fo, true);
                // ícone + texto, centralizados juntos
                Paint tx = Estilo.texto(dp, Estilo.T_LEGENDA, verm ? 0xFFFFC2C8 : liga ? Estilo.TEXTO_1 : 0x66FFFFFF);
                tx.setTypeface(Estilo.semi);
                float tw = tx.measureText(nomes[i]), ic = 22 * dp, esp = 7 * dp;
                if (ic + esp + tw > q.width() - 20 * dp) tx.setTextSize(tx.getTextSize() * (q.width() - 20 * dp - ic - esp) / tw);
                tw = tx.measureText(nomes[i]);
                float x0 = q.centerX() - (ic + esp + tw) / 2, cy = q.centerY();
                Paint s = new Paint(Paint.ANTI_ALIAS_FLAG);
                s.setStyle(Paint.Style.STROKE);
                s.setStrokeWidth(1.6f * dp);
                s.setStrokeCap(Paint.Cap.ROUND);
                s.setStrokeJoin(Paint.Join.ROUND);
                s.setColor(verm ? 0xFFFF6B78 : liga ? 0xFFFFFFFF : 0x55FFFFFF);
                c.save();
                c.scale(0.78f, 0.78f, x0 + ic / 2, cy); // o ícone desenhado em 24 dp, mostrado em ~19
                iconeBarra(c, i, x0 + ic / 2, cy, s, armada, ocupado);
                c.restore();
                c.drawText(nomes[i], x0 + ic + esp, cy + tx.getTextSize() * 0.36f, tx);
            }
            return alt;
        }

        private void iconeBarra(Canvas c, int i, float cx, float cy, Paint s, boolean armada, boolean ocupado) {
            float u = dp;
            if (i == B_IMPORTAR) { // pastinha
                Path p = new Path();
                p.moveTo(cx - 10.5f * u, cy + 7.5f * u);
                p.lineTo(cx - 10.5f * u, cy - 7f * u);
                p.lineTo(cx - 4f * u, cy - 7f * u);
                p.lineTo(cx - 1.5f * u, cy - 4.2f * u);
                p.lineTo(cx + 10.5f * u, cy - 4.2f * u);
                p.lineTo(cx + 10.5f * u, cy + 7.5f * u);
                p.close();
                c.drawPath(p, s);
                c.drawLine(cx - 10.5f * u, cy - 0.8f * u, cx + 10.5f * u, cy - 0.8f * u, s);
            } else if (i == B_ATUALIZAR) { // seta circular, gira enquanto busca
                c.save();
                if (ocupado) c.rotate((t * 300f) % 360f, cx, cy);
                setaCircular(c, cx, cy, u, s);
                c.restore();
            } else { // lixeira; a tampa treme quando armada
                float ab = armada ? (float) Math.sin(t * 18f) * 1.2f * u : 0f;
                c.drawLine(cx - 10 * u, cy - 6.5f * u + ab, cx + 10 * u, cy - 6.5f * u - ab, s);
                Path al = new Path();
                al.moveTo(cx - 3.5f * u, cy - 6.5f * u);
                al.lineTo(cx - 3.5f * u, cy - 9.5f * u);
                al.lineTo(cx + 3.5f * u, cy - 9.5f * u);
                al.lineTo(cx + 3.5f * u, cy - 6.5f * u);
                c.drawPath(al, s);
                Path corpo = new Path();
                corpo.moveTo(cx - 7.5f * u, cy - 3.5f * u);
                corpo.lineTo(cx - 6.3f * u, cy + 9.5f * u);
                corpo.lineTo(cx + 6.3f * u, cy + 9.5f * u);
                corpo.lineTo(cx + 7.5f * u, cy - 3.5f * u);
                c.drawPath(corpo, s);
                c.drawLine(cx - 2.4f * u, cy - 0.5f * u, cx - 2.1f * u, cy + 6.3f * u, s);
                c.drawLine(cx + 2.4f * u, cy - 0.5f * u, cx + 2.1f * u, cy + 6.3f * u, s);
            }
        }

        private void acionarBarra(int i) {
            if (!barraLigada(i)) {
                if (i == B_APAGAR) Toast.makeText(act, Tr.t("Nenhum driver baixado em uso"), Toast.LENGTH_SHORT).show();
                else if (i == B_IMPORTAR) Toast.makeText(act, Tr.t("Importe na seção da sua GPU"), Toast.LENGTH_SHORT).show();
                return;
            }
            switch (i) {
                case B_IMPORTAR: act.escolherZip(); break;
                case B_ATUALIZAR: procurar(); break;
                default:
                    if (t >= apagarAte) { apagarAte = t + 3f; break; } // 1º toque: arma
                    apagarAte = -1f;
                    String and = Drivers.android(act), nome = Drivers.rotulo(act, and);
                    Drivers.remover(act, and);
                    Drivers.voltarAoAutomatico(act);
                    rodarAuto(false);
                    Toast.makeText(act, Tr.t("Apagado: ") + nome, Toast.LENGTH_SHORT).show();
                    montarDrivers();
            }
            invalidate();
        }

        // ---------------------------------------------------------------- selos das seções: placas de vidro 3D
        // Cada selo é uma placa de vidro com espessura: a face mostra o fundo desfocado (Estilo.Vidro) tingido na cor da
        // marca, a lateral embaixo é o vidro visto de frente (mais escuro, na cor da marca), a luz bate no alto (reflexo e
        // borda clara) e a cor atravessa o vidro e se espalha no painel. A sombra no chão diz a altura: a seção aberta
        // sobe com mola (sombra larga e macia), as outras ficam pousadas (sombra curta e firme). Ao tocar, a placa afunda.
        private static final float SELO_SOBE = 7f, SELO_ESPESSURA = 6f; // dp
        private final float[] seloSobe = new float[4], seloVel = new float[4], seloAperto = new float[4];
        private int seloApertado = -1;
        private float entradaD = 1f, trocaD = 1f;
        private float topoF, selF, selV; // a rolagem e o destaque da lista, suaves
        private boolean pularLista = true;
        private String ativoVisto; // o driver em uso da última montagem da lista
        private int trocaDir = 1;

        // passo das molas dos selos (chamado pelo relógio): a subida tem velocidade e passa um pouco do ponto
        private void animarSelos(float dt) {
            DriverCatalog.Secao[] sv = DriverCatalog.Secao.values();
            for (float resta = dt; resta > 1e-5f; resta -= 1f / 120) {
                float h = Math.min(resta, 1f / 120);
                for (int i = 0; i < 4; i++) {
                    float alvo = drivers && sv[i] == secaoAberta ? 1f : 0f;
                    seloVel[i] += ((alvo - seloSobe[i]) * 190f - seloVel[i] * 15f) * h;
                    seloSobe[i] += seloVel[i] * h;
                }
            }
            for (int i = 0; i < 4; i++)
                seloAperto[i] = Estilo.mola(seloAperto[i], i == seloApertado ? 1f : 0f, dt, i == seloApertado ? 34f : 11f);
            if (!arrastandoD) topoF = Estilo.mola(topoF, topo, dt, 14f);
            for (float resta = dt; resta > 1e-5f; resta -= 1f / 120) { // o destaque: mola com um quase nada de balanço
                float h = Math.min(resta, 1f / 120);
                selV += ((escolhido - selF) * 300f - selV * 30f) * h;
                selF += selV * h;
            }
            if (entradaD < 1f) entradaD = Math.min(1f, entradaD + dt / 0.75f);
            if (trocaD < 1f) trocaD = Math.min(1f, trocaD + dt / 0.30f);
        }

        private static int misturar(int a, int b, float f) {
            f = Math.max(0f, Math.min(1f, f));
            int r = 0;
            for (int s = 0; s <= 24; s += 8) {
                int ca = (a >>> s) & 0xFF, cb = (b >>> s) & 0xFF;
                r |= Math.round(ca + (cb - ca) * f) << s;
            }
            return r;
        }

        private static int alfaFixo(int cor, float a) {
            return ((int) (255 * Math.max(0f, Math.min(1f, a))) << 24) | (cor & 0xFFFFFF);
        }

        private static float saidaVolta(float x) { // ease-out-back: chega, passa um pouco e volta
            float c1 = 1.70158f, c3 = c1 + 1, u = x - 1;
            return 1 + c3 * u * u * u + c1 * u * u;
        }

        // base: o retângulo da face pousada; i: a posição do selo (escalonamento da entrada)
        private void selo(Canvas c, RectF base, int i, DriverCatalog.Secao s, boolean aberta, boolean daGpu) {
            float sobe = seloSobe[i], ap = seloAperto[i];
            float ent = Math.max(0f, Math.min(1f, (entradaD - i * 0.11f) / 0.5f));
            if (ent <= 0f) return;
            float e = saidaVolta(ent), luz = Math.max(0f, Math.min(1f, sobe));
            // a face: sobe com a seção aberta, afunda ao tocar, encolhe um pouco ao afundar e entra de baixo
            float esc = (1f - 0.045f * ap) * (0.86f + 0.14f * e);
            float dy = -sobe * SELO_SOBE * dp + ap * 3.5f * dp + (1f - e) * 22 * dp;
            float hw = base.width() / 2 * esc, hh = base.height() / 2 * esc;
            RectF face = new RectF(base.centerX() - hw, base.centerY() - hh + dy, base.centerX() + hw, base.centerY() + hh + dy);
            float raio = face.height() * 0.30f, esp = SELO_ESPESSURA * dp * esc;
            float chao = base.bottom + SELO_ESPESSURA * dp; // onde a placa pousa
            int camada = ent < 1f ? c.saveLayerAlpha(base.left - 30 * dp, base.top - 30 * dp, base.right + 30 * dp,
                    chao + 40 * dp, (int) (255 * ent)) : -1;

            // 1) sombras no painel: a de contato (curta, some quando a placa sobe) e a projetada (abre com a altura)
            float altura = Math.max(0f, -dy / dp + 0.0001f); // dp acima da posição pousada
            Paint sp = new Paint(Paint.ANTI_ALIAS_FLAG);
            sp.setColor(alfaFixo(0, 0.55f * (1f - Math.min(1f, altura / SELO_SOBE)) * (1f - 0.5f * ap)));
            sp.setMaskFilter(new BlurMaskFilter(3 * dp, BlurMaskFilter.Blur.NORMAL));
            RectF contato = new RectF(face.left + 3 * dp, chao - 4 * dp, face.right - 3 * dp, chao + 2 * dp);
            c.drawRoundRect(contato, 3 * dp, 3 * dp, sp);
            sp.setColor(alfaFixo(0, 0.42f + 0.12f * luz));
            sp.setMaskFilter(new BlurMaskFilter((7 + 9 * luz) * dp, BlurMaskFilter.Blur.NORMAL));
            float abre = (2 + 6 * luz) * dp;
            RectF proj = new RectF(face.left + 6 * dp - abre * 0.3f, face.top + (8 + 10 * luz) * dp,
                    face.right - 6 * dp + abre * 0.3f, chao + (4 + 9 * luz) * dp);
            c.drawPath(Estilo.squircle(proj, raio), sp);
            // a cor que atravessa o vidro e se espalha embaixo (só a seção aberta, com a altura)
            if (luz > 0.02f) {
                Paint brilho = new Paint(Paint.ANTI_ALIAS_FLAG);
                brilho.setColor(alfaFixo(s.cor2, 0.55f * luz));
                brilho.setMaskFilter(new BlurMaskFilter(16 * dp, BlurMaskFilter.Blur.NORMAL));
                c.drawPath(Estilo.squircle(new RectF(face.left + 8 * dp, face.bottom - 2 * dp, face.right - 8 * dp,
                        chao + 14 * dp), raio), brilho);
            }

            // 2) o corpo: a silhueta da placa inteira (face + espessura); a parte de baixo é a lateral do vidro
            RectF corpo = new RectF(face.left, face.top, face.right, face.bottom + esp);
            Path pCorpo = Estilo.squircle(corpo, raio);
            int lado = misturar(0xFF15151B, s.cor2, 0.30f + 0.55f * luz);
            Paint lat = new Paint(Paint.ANTI_ALIAS_FLAG);
            lat.setShader(new LinearGradient(0, face.bottom - raio, 0, corpo.bottom,
                    new int[]{alfaFixo(lado, 0.92f), alfaFixo(misturar(lado, 0xFF000000, 0.55f), 0.96f)}, null, Shader.TileMode.CLAMP));
            c.drawPath(pCorpo, lat);
            // filete de luz na quina de baixo (o vidro devolve a luz pela borda)
            Paint fil = new Paint(Paint.ANTI_ALIAS_FLAG);
            fil.setStyle(Paint.Style.STROKE);
            fil.setStrokeWidth(Math.max(1f, 0.9f * dp));
            fil.setShader(new LinearGradient(0, face.bottom, 0, corpo.bottom,
                    alfaFixo(0xFFFFFF, 0f), alfaFixo(misturar(s.cor1, 0xFFFFFFFF, 0.35f), 0.30f + 0.45f * luz), Shader.TileMode.CLAMP));
            c.drawPath(pCorpo, fil);

            // 3) a face de vidro: o fundo desfocado, o tom da marca e a luz de dentro vindo de baixo
            Path pFace = Estilo.squircle(face, raio);
            vidroReal.painel(c, pFace, face, 0.46f - 0.10f * luz, false);
            c.save();
            c.clipPath(pFace);
            Paint tom = new Paint(Paint.ANTI_ALIAS_FLAG);
            tom.setShader(new LinearGradient(0, face.top, 0, face.bottom,
                    alfaFixo(s.cor1, 0.06f + 0.10f * luz), alfaFixo(s.cor2, 0.12f + 0.20f * luz), Shader.TileMode.CLAMP));
            c.drawRect(face, tom);
            Paint dentro = new Paint(Paint.ANTI_ALIAS_FLAG);
            dentro.setShader(new LinearGradient(0, face.bottom, 0, face.bottom - face.height() * 0.6f,
                    alfaFixo(misturar(s.cor1, 0xFFFFFFFF, 0.2f), 0.08f + 0.26f * luz), 0x00FFFFFF, Shader.TileMode.CLAMP));
            c.drawRect(face, dentro);
            // reflexo do alto: a metade de cima clara, como vidro abaulado
            Paint ref = new Paint(Paint.ANTI_ALIAS_FLAG);
            RectF topo2 = new RectF(face.left + 2.5f * dp, face.top + 1.5f * dp, face.right - 2.5f * dp, face.top + face.height() * 0.50f);
            ref.setShader(new LinearGradient(0, topo2.top, 0, topo2.bottom, alfaFixo(0xFFFFFF, 0.20f + 0.18f * luz),
                    alfaFixo(0xFFFFFF, 0.02f), Shader.TileMode.CLAMP));
            c.drawPath(Estilo.squircle(topo2, raio * 0.8f), ref);
            // o brilho que passa pelo vidro da seção aberta (uma passada a cada 4 s)
            if (luz > 0.02f) {
                float ciclo = (t % 4f) / 2.2f;
                if (ciclo < 1f) {
                    float banda = face.width() * 0.32f, cx = face.left - banda + (face.width() + 2 * banda) * ciclo;
                    Paint pass = new Paint(Paint.ANTI_ALIAS_FLAG);
                    pass.setShader(new LinearGradient(cx - banda, face.bottom, cx + banda, face.top,
                            new int[]{0x00FFFFFF, alfaFixo(0xFFFFFF, 0.34f * luz), 0x00FFFFFF}, new float[]{0f, 0.5f, 1f},
                            Shader.TileMode.CLAMP));
                    c.drawRect(face, pass);
                }
            }
            c.restore();
            // borda: clara em cima (onde a luz bate), sumindo para baixo; a aberta mais nítida
            Paint borda = new Paint(Paint.ANTI_ALIAS_FLAG);
            borda.setStyle(Paint.Style.STROKE);
            borda.setStrokeWidth(Math.max(1f, (1f + 0.4f * luz) * dp));
            borda.setShader(new LinearGradient(0, face.top, 0, face.bottom, alfaFixo(0xFFFFFF, 0.45f + 0.40f * luz),
                    alfaFixo(s.cor1, 0.08f + 0.30f * luz), Shader.TileMode.CLAMP));
            c.drawPath(pFace, borda);
            if (usandoControle && aberta) aro(c, new RectF(face.left, face.top, face.right, corpo.bottom), raio, luz, false);

            // 4) o texto, com relevo (sombra para baixo): o nome em branco e "GPU" no degradê da marca
            float largura = face.width() - 16 * dp, alfaTxt = 0.62f + 0.38f * luz;
            Paint t1 = new Paint(Paint.ANTI_ALIAS_FLAG);
            t1.setTypeface(Estilo.titulo);
            t1.setTextAlign(Paint.Align.CENTER);
            t1.setLetterSpacing(0.06f);
            t1.setColor(alfaFixo(0xFFFFFF, alfaTxt));
            t1.setTextSize(face.height() * 0.29f);
            if (t1.measureText(s.nome) > largura) t1.setTextSize(t1.getTextSize() * largura / t1.measureText(s.nome));
            t1.setShadowLayer(1.6f * dp, 0, 1.3f * dp, alfaFixo(0, 0.75f));
            c.drawText(s.nome, face.centerX(), face.top + face.height() * 0.45f, t1);
            Paint t2 = new Paint(t1);
            t2.setLetterSpacing(0.22f);
            t2.setTextSize(face.height() * 0.30f);
            float base2 = face.top + face.height() * 0.83f;
            t2.setShader(new LinearGradient(0, base2 - t2.getTextSize() * 0.8f, 0, base2,
                    misturar(s.cor1, 0xFFFFFFFF, 0.55f * luz), misturar(s.cor2, s.cor1, 0.6f * luz), Shader.TileMode.CLAMP));
            t2.setAlpha((int) (255 * alfaTxt));
            c.drawText("GPU", face.centerX() + t2.getTextSize() * 0.11f, base2, t2);

            // 5) a GPU detectada: um ponto verde que pulsa no canto e a legenda embaixo
            if (daGpu) {
                float px = face.right - 13 * dp, py = face.top + 12 * dp, fase = (t % 1.6f) / 1.6f;
                Paint onda = new Paint(Paint.ANTI_ALIAS_FLAG);
                onda.setStyle(Paint.Style.STROKE);
                onda.setStrokeWidth(1.4f * dp);
                onda.setColor(alfaFixo(Estilo.VERDE, 0.8f * (1f - fase)));
                c.drawCircle(px, py, (3 + 7 * fase) * dp, onda);
                Paint halo = new Paint(Paint.ANTI_ALIAS_FLAG);
                halo.setColor(alfaFixo(Estilo.VERDE, 0.6f));
                halo.setMaskFilter(new BlurMaskFilter(4 * dp, BlurMaskFilter.Blur.NORMAL));
                c.drawCircle(px, py, 3.5f * dp, halo);
                Paint ponto = new Paint(Paint.ANTI_ALIAS_FLAG);
                ponto.setColor(Estilo.VERDE);
                c.drawCircle(px, py, 2.8f * dp, ponto);
                Paint m = Estilo.texto(dp, Estilo.T_SOBRE, Estilo.VERDE);
                m.setTextAlign(Paint.Align.CENTER);
                m.setLetterSpacing(0.12f);
                String txt = Tr.t("DETECTADA");
                if (m.measureText(txt) > base.width()) m.setTextSize(m.getTextSize() * base.width() / m.measureText(txt));
                c.drawText(txt, base.centerX(), chao + 12 * dp, m);
            }
            if (camada >= 0) c.restoreToCount(camada);
        }

        // os selos das quatro seções no alto e, embaixo, a lista da seção aberta (linhas de 58 dp, a escolhida clara,
        // a em uso com o selo "Em uso")
        private void telaDrivers(Canvas c, int w, int h) {
            float y0 = folha(c, w, h, false, Tr.t("Driver de vídeo"), gpuLinha);
            float x = folhaR.left + 16 * dp, largura = folhaR.width() - 32 * dp;
            DriverCatalog.Secao[] secoes = DriverCatalog.Secao.values();
            float gap = 14 * dp, bw = Math.min(136 * dp, (largura - gap * (secoes.length - 1)) / secoes.length), bh = Math.min(48 * dp, bw * 0.37f);
            float bx = x + (largura - (bw * secoes.length + gap * (secoes.length - 1))) / 2;
            float yf = y0 + SELO_SOBE * dp; // a face pousada; a aberta sobe até y0
            for (int i = 0; i < secoes.length; i++) {
                RectF base = new RectF(bx + i * (bw + gap), yf, bx + i * (bw + gap) + bw, yf + bh);
                selos[i].set(base.left, y0, base.right, base.bottom + SELO_ESPESSURA * dp);
                selo(c, base, i, secoes[i], secoes[i] == secaoAberta, secoes[i] == secaoGpu);
            }
            y0 = yf + bh + SELO_ESPESSURA * dp + 16 * dp;
            y0 += barraDrivers(c, x, y0, largura) + 6 * dp; // importar / atualizar / apagar, fixos no alto da lista
            float alt = altD(); // mais baixa que nas outras telas: os selos e a barra ocupam o alto
            boolean ocupado = autoRodando || consultando != null;
            float baixo = folhaR.bottom - (ocupado ? 30 : 6) * dp;
            int vis = Math.max(2, (int) ((baixo - y0) / alt));
            visD = vis;
            if (!listaLivre) { // pelo controle a escolhida fica sempre à vista; rolada com o dedo, a lista fica onde parou
                if (escolhido < topo) topo = escolhido;
                if (escolhido >= topo + vis) topo = escolhido - vis + 1;
            }
            topo = Math.max(0, Math.min(topo, Math.max(0, itens.size() - vis)));
            if (pularLista) { topoF = topo; selF = escolhido; selV = 0; pularLista = false; }
            linhas.clear();
            int nVis = Math.min(vis, itens.size());
            float area = nVis * alt;
            grupo(c, x, y0, largura, area);
            if (itens.size() > vis) { // a barrinha de rolagem acompanha a rolagem suave
                Paint b = new Paint(Paint.ANTI_ALIAS_FLAG);
                b.setColor(0x66FFFFFF);
                float hb = Math.max(18 * dp, area * vis / itens.size());
                float yb = y0 + (area - hb) * Math.max(0f, Math.min(1f, topoF / Math.max(1, itens.size() - vis)));
                c.drawRoundRect(new RectF(x + largura + 4 * dp, yb, x + largura + 7 * dp, yb + hb), 2 * dp, 2 * dp, b);
            }
            float tr = 1f - (1f - trocaD) * (1f - trocaD) * (1f - trocaD); // ease-out cúbico
            int camadaL = trocaD < 1f ? c.saveLayerAlpha(x - 60 * dp, y0, x + largura + 60 * dp, y0 + area,
                    (int) (255 * tr)) : -1;
            if (camadaL >= 0) { c.save(); c.translate((1f - tr) * trocaDir * 48 * dp, 0); }
            c.save();
            c.clipPath(Estilo.squircle(new RectF(x, y0, x + largura, y0 + area), 14 * dp));
            // o destaque desliza até a linha escolhida (mola) e estica um pouco com a velocidade
            if (escolhido < itens.size() && barraSel < 0) { // com o foco na barra do alto, a lista fica sem destaque
                float yh = y0 + (selF - topoF) * alt, estica = Math.min(0.22f, Math.abs(selV) * 0.018f);
                RectF q = new RectF(x + 4 * dp, yh + 3 * dp - alt * estica / 2, x + largura - 4 * dp, yh + alt - 3 * dp + alt * estica / 2);
                Path pq = Estilo.squircle(q, 11 * dp);
                Paint f = new Paint(Paint.ANTI_ALIAS_FLAG);
                f.setShader(new LinearGradient(q.left, 0, q.right, 0, new int[]{alfaFixo(secaoAberta.cor1, 0.16f), 0x2EFFFFFF, 0x1FFFFFFF},
                        new float[]{0f, 0.35f, 1f}, Shader.TileMode.CLAMP));
                c.drawPath(pq, f);
                Paint aroQ = new Paint(Paint.ANTI_ALIAS_FLAG);
                aroQ.setStyle(Paint.Style.STROKE);
                aroQ.setStrokeWidth((usandoControle ? 1.5f : 1f) * dp);
                aroQ.setShader(new LinearGradient(0, q.top, 0, q.bottom, usandoControle ? 0xCCFFFFFF : 0x55FFFFFF,
                        usandoControle ? 0x66FFFFFF : 0x10FFFFFF, Shader.TileMode.CLAMP));
                c.drawPath(pq, aroQ);
                // a barrinha da cor da seção, à esquerda, com brilho
                float bh2 = q.height() * 0.42f;
                RectF barra = new RectF(q.left + 6 * dp, q.centerY() - bh2 / 2, q.left + 9 * dp, q.centerY() + bh2 / 2);
                Paint gl = new Paint(Paint.ANTI_ALIAS_FLAG);
                gl.setColor(alfaFixo(secaoAberta.cor1, 0.7f));
                gl.setMaskFilter(new BlurMaskFilter(6 * dp, BlurMaskFilter.Blur.NORMAL));
                c.drawRoundRect(barra, 2 * dp, 2 * dp, gl);
                Paint br = new Paint(Paint.ANTI_ALIAS_FLAG);
                br.setShader(new LinearGradient(0, barra.top, 0, barra.bottom, secaoAberta.cor1, secaoAberta.cor2, Shader.TileMode.CLAMP));
                c.drawRoundRect(barra, 2 * dp, 2 * dp, br);
            }
            int primeira = Math.max(0, (int) Math.floor(topoF)), ultima = Math.min(itens.size() - 1, (int) Math.ceil(topoF) + vis);
            for (int i = 0; i < itens.size(); i++) {
                if (i < primeira || i > ultima) { linhas.add(new RectF()); continue; }
                RectF r = new RectF(x, y0 + (i - topoF) * alt, x + largura, y0 + (i - topoF + 1) * alt);
                linhas.add(r.top >= y0 + area - 1 || r.bottom <= y0 + 1 ? new RectF() : r);
                String acao = itens.get(i)[1];
                boolean apagada = acao.startsWith("x:") || acao.equals("#nada");
                String nome = itens.get(i)[0];
                float perto = Math.max(0f, 1f - Math.abs(i - selF)); // a escolhida anda um pouco para a direita
                c.save();
                c.translate(perto * 6 * dp, 0);
                linhaLista(c, r, false, i == itens.size() - 1, nome, itens.get(i)[2], acao.equals(ativo) ? Tr.t("Em uso") : null,
                        Estilo.AZUL, acao.startsWith("#") && !acao.equals("#auto") && !acao.equals("#nada"));
                c.restore();
                if (apagada) { // fora desta GPU: a linha fica velada
                    Paint v = new Paint();
                    v.setColor(0x66000000);
                    c.drawRect(r.left + 4 * dp, r.top + 3 * dp, r.right - 4 * dp, r.bottom - 3 * dp, v);
                }
            }
            c.restore();
            if (camadaL >= 0) c.restoreToCount(camadaL);
            if (ocupado) {
                Paint s = Estilo.texto(dp, Estilo.T_LEGENDA, Estilo.LARANJA);
                c.drawText(Tr.t("Verificando os drivers…"), folhaR.left + 28 * dp, folhaR.bottom - 12 * dp, s);
            }
            dicas(c, w, h, Tr.t("Selecionar"));
        }

        // ---------------------------------------------------------------- abertura
        // 1) o PS Vita animado no fundo azul com "Port feito e mantido exclusivamente por Luis Santos" (0 a 10,5 s);
        // 2) tela preta com o aviso contra cópias (toque pula depois de 0,8 s na tela);
        // 3) tela de 3 s com a imagem de alerta no preto; 4) fade para o lançador. Toque no logo adianta.
        private static final float FIM_LOGO = 10.5f, INICIO_AVISO = 10.8f, FIM_AVISO = 18.8f, INICIO_IMG = 19.1f,
                FIM_IMG = 22.1f, SAIDA = 0.5f; // INICIO_IMG..FIM_IMG = 3,0 s na tela da imagem
        private Bitmap imgAviso;
        private boolean imgAvisoLido;
        private boolean adulterado; // assinatura não confere: tela de bloqueio por cima de tudo

        void mostrarAdulterado() {
            adulterado = true;
            invalidate();
        }

        // Bloqueio em tela cheia: vermelho, a imagem e a mensagem. Cobre tudo e não deixa jogar; impossível de
        // confundir com um aviso comum do app.
        private void desenharAdulterado(Canvas c, int w, int h) {
            c.drawColor(0xFF2A0404);
            Bitmap bm = imagemAviso();
            float yBase = h * 0.5f;
            if (bm != null && bm.getWidth() > 0) {
                float maxW = Math.min(w - 2 * margem(), 460 * dp), maxH = h * 0.46f;
                float s = Math.min(maxW / bm.getWidth(), maxH / bm.getHeight());
                float iw = bm.getWidth() * s, ih = bm.getHeight() * s, ix = (w - iw) / 2f, iy = yBase - ih - 6 * dp;
                c.drawBitmap(bm, null, new RectF(ix, iy, ix + iw, iy + ih), new Paint(Paint.FILTER_BITMAP_FLAG));
            }
            android.text.TextPaint tp = new android.text.TextPaint(Paint.ANTI_ALIAS_FLAG);
            tp.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
            tp.setTextSize(Math.min(19 * dp, h * 0.046f));
            tp.setColor(0xFFFFFFFF);
            String msg = Seguranca.adulteradoMsg(act);
            int largura = (int) Math.min(w - 2 * margem(), 620 * dp);
            android.text.StaticLayout lay = android.text.StaticLayout.Builder.obtain(msg, 0, msg.length(), tp, largura)
                    .setAlignment(android.text.Layout.Alignment.ALIGN_CENTER).setLineSpacing(0, 1.3f).build();
            c.save();
            c.translate((w - largura) / 2f, yBase + 16 * dp);
            lay.draw(c);
            c.restore();
        }

        void comecarAbertura() {
            aberturaT = 0;
            invalidate();
        }

        private void avancarAbertura(float dt) {
            aberturaT += dt;
            if (aberturaT >= FIM_IMG + SAIDA) aberturaT = -1;
        }

        private void pularAbertura() {
            if (aberturaT < 0) return;
            if (aberturaT < FIM_LOGO) aberturaT = FIM_LOGO;
            else if (aberturaT >= INICIO_AVISO + 0.8f && aberturaT < FIM_AVISO) aberturaT = FIM_AVISO;
            else if (aberturaT >= INICIO_IMG + 0.8f && aberturaT < FIM_IMG) aberturaT = FIM_IMG;
            invalidate();
        }

        private static int comAlfa(int cor, float a) {
            int al = Math.round(((cor >>> 24) & 0xFF) * Math.max(0f, Math.min(1f, a)));
            return (cor & 0x00FFFFFF) | (al << 24);
        }

        private void abertura(Canvas c, int w, int h) {
            c.drawColor(0xFF000000);
            float T = aberturaT;
            if (T < FIM_LOGO) { aberturaVita(c, w, h, T); return; }
            if (T < INICIO_AVISO) return;
            if (T < INICIO_IMG) { // aviso de texto (entra em 0,6 s e sai nos 0,4 s finais, para o preto)
                float a = Math.min((T - INICIO_AVISO) / 0.6f, (FIM_AVISO - T) / 0.4f);
                if (a > 0f) telaAviso(c, w, h, suave(Math.min(1f, a)), T);
                return;
            }
            // tela da imagem (entra em 0,6 s; sai no SAIDA final para o lançador)
            float b = T > FIM_IMG ? Math.max(0f, 1f - (T - FIM_IMG) / SAIDA) : Math.min(1f, (T - INICIO_IMG) / 0.6f);
            telaImagem(c, w, h, suave(Math.max(0f, b)));
        }

        // aviso inicial contra cópias
        private void telaAviso(Canvas c, int w, int h, float a, float T) {
            // a letra do sistema do PS Vita não é livre: a Roboto Light é a mais parecida que o Android já traz
            android.text.TextPaint tp = new android.text.TextPaint(Paint.ANTI_ALIAS_FLAG);
            tp.setTypeface(Typeface.create("sans-serif-light", Typeface.NORMAL));
            tp.setTextSize(Math.min(19 * dp, h * 0.05f));
            tp.setColor(comAlfa(0xFFFFFFFF, a));
            String texto = Seguranca.aviso1(act) + "\n\n" + Seguranca.aviso2(act);
            int largura = (int) Math.min(w - 2 * margem(), 640 * dp);
            android.text.StaticLayout lay = android.text.StaticLayout.Builder.obtain(texto, 0, texto.length(), tp, largura)
                    .setAlignment(android.text.Layout.Alignment.ALIGN_CENTER).setLineSpacing(0, 1.3f).build();
            float y = (h - lay.getHeight()) / 2f - 14 * dp;
            c.save();
            c.translate((w - largura) / 2f, y);
            lay.draw(c);
            c.restore();
            Paint rod = new Paint(Paint.ANTI_ALIAS_FLAG);
            rod.setTypeface(Typeface.create("sans-serif-light", Typeface.NORMAL));
            rod.setTextAlign(Paint.Align.CENTER);
            rod.setTextSize(13 * dp);
            rod.setColor(comAlfa(0xB3FFFFFF, a));
            c.drawText(Seguranca.rodape(act), w / 2f, y + lay.getHeight() + 34 * dp, rod);
            if (T > INICIO_AVISO + 0.8f) dicaToque(c, w, h, a);
        }

        // imagem de alerta; sem ela, fica só o fundo preto
        private Bitmap imagemAviso() {
            if (!imgAvisoLido) {
                imgAvisoLido = true;
                try {
                    byte[] png = Seguranca.imagemBytes(act);
                    if (png != null) imgAviso = BitmapFactory.decodeByteArray(png, 0, png.length);
                } catch (Exception ignorada) {
                    // sem a imagem: só o preto
                }
            }
            return imgAviso;
        }

        // tela de 3 s depois do aviso: só a imagem de alerta (já vem com fundo preto) centralizada no preto
        private void telaImagem(Canvas c, int w, int h, float a) {
            Bitmap bm = imagemAviso();
            if (bm != null && bm.getWidth() > 0) {
                float maxW = w - 2 * margem(), maxH = h * 0.82f;
                float s = Math.min(maxW / bm.getWidth(), maxH / bm.getHeight());
                float iw = bm.getWidth() * s, ih = bm.getHeight() * s;
                float ix = (w - iw) / 2f, iy = (h - ih) / 2f;
                Paint ip = new Paint(Paint.FILTER_BITMAP_FLAG);
                ip.setAlpha(Math.round(255 * a));
                c.drawBitmap(bm, null, new RectF(ix, iy, ix + iw, iy + ih), ip);
            }
            if (aberturaT > INICIO_IMG + 0.8f) dicaToque(c, w, h, a);
        }

        private void dicaToque(Canvas c, int w, int h, float a) {
            Paint rod = new Paint(Paint.ANTI_ALIAS_FLAG);
            rod.setTypeface(Typeface.create("sans-serif-light", Typeface.NORMAL));
            rod.setTextAlign(Paint.Align.CENTER);
            rod.setTextSize(13 * dp);
            rod.setColor(comAlfa(0x73FFFFFF, a * (0.6f + 0.4f * (float) Math.sin(t * 3))));
            c.drawText(Tr.t("Toque para continuar"), w / 2f, h - 30 * dp, rod);
        }

        // ---------------------------------------------------------------- a animação do PS Vita (primeira parte da abertura)
        // Fundo azul com as faixas de luz ondulando (a onda dos menus do PlayStation) e partículas subindo; o console
        // sobe em perspectiva, endireita e balança de leve; a tela acende com as bolhas da LiveArea, os botões de face
        // acendem um por um e um reflexo atravessa o corpo. Tudo em vetor, nada de imagem de fora.
        private final android.graphics.Camera camera3d = new android.graphics.Camera();
        private final android.graphics.Matrix matriz3d = new android.graphics.Matrix();

        private static float faixa(float x, float a, float b) { return Math.max(0f, Math.min(1f, (x - a) / (b - a))); }

        private static float saidaCubica(float x) { float u = 1 - x; return 1 - u * u * u; }

        private static float salto(float x) { // passa um pouco e volta (easeOutBack)
            float c1 = 1.4f, c3 = c1 + 1, u = x - 1;
            return 1 + c3 * u * u * u + c1 * u * u;
        }

        private void aberturaVita(Canvas c, int w, int h, float T) {
            float geral = T < 0.5f ? T / 0.5f : T > FIM_LOGO - 0.6f ? (FIM_LOGO - T) / 0.6f : 1f; // entra e sai do preto
            geral = suave(Math.max(0f, Math.min(1f, geral)));
            fundoAzul(c, w, h, T);
            T *= 0.8f; // as etapas do console andam mais devagar que o relógio; depois dele, o console fica flutuando
            // o console: tamanho pela tela, centro um pouco acima do meio (a frase vai embaixo)
            float cw = Math.min(w * 0.50f, h * 1.10f), ch = cw * 0.445f, cx = w / 2f, cy = h * 0.44f;
            float p = saidaCubica(faixa(T, 0.15f, 1.35f));
            float sobe = (1 - p) * h * 0.42f, escala = 0.80f + 0.20f * salto(faixa(T, 0.15f, 1.35f));
            // entra deitado e virado; depois gira devagar de um lado para o outro (vitrine) para mostrar as laterais
            float rx = 48 * (1 - p) + 14 + 3 * (float) Math.sin(T * 0.9f);
            float ry = -42 * (1 - p) + p * 26 * (float) Math.sin(T * 0.75f - 1.1f);
            // sombra no "chão"
            Paint sombra = new Paint(Paint.ANTI_ALIAS_FLAG);
            sombra.setShader(new android.graphics.RadialGradient(cx, cy + ch * 0.85f, cw * 0.55f, 0x66000814, 0x00000814, Shader.TileMode.CLAMP));
            c.save();
            c.scale(1f, 0.18f, cx, cy + ch * 0.85f);
            sombra.setAlpha((int) (255 * p));
            c.drawCircle(cx, cy + ch * 0.85f, cw * 0.55f, sombra);
            c.restore();
            console3d(c, cx, cy, cw, ch, T, sobe, escala, rx, ry);
            // a frase: branca, maior, sobre uma cápsula de vidro azul-escura (legível em cima das ondas)
            float fa = suave(faixa(T, 1.9f, 2.5f));
            if (fa > 0) {
                String frase = Tr.t("Port feito e mantido exclusivamente por Luis Santos \"DESANTA\"");
                Paint sub = new Paint(Paint.ANTI_ALIAS_FLAG);
                sub.setTypeface(Typeface.create("sans-serif-medium", Typeface.NORMAL));
                sub.setTextAlign(Paint.Align.CENTER);
                sub.setTextSize(Math.min(21 * dp, w * 0.026f));
                sub.setLetterSpacing(0.02f);
                float fy = cy + ch * 0.5f + h * 0.17f + (1 - fa) * 10 * dp;
                float pw = sub.measureText(frase) + 56 * dp, ph = sub.getTextSize() * 2.3f;
                RectF pil = new RectF(cx - pw / 2, fy - ph / 2, cx + pw / 2, fy + ph / 2);
                Paint fundo = new Paint(Paint.ANTI_ALIAS_FLAG);
                fundo.setShader(new LinearGradient(0, pil.top, 0, pil.bottom, comAlfa(0xFF0B2A78, 0.78f * fa), comAlfa(0xFF041445, 0.88f * fa),
                        Shader.TileMode.CLAMP));
                fundo.setShadowLayer(14 * dp, 0, 4 * dp, comAlfa(0xFF000820, 0.6f * fa));
                c.drawRoundRect(pil, ph / 2, ph / 2, fundo);
                Paint borda = new Paint(Paint.ANTI_ALIAS_FLAG);
                borda.setStyle(Paint.Style.STROKE);
                borda.setStrokeWidth(1.2f * dp);
                borda.setShader(new LinearGradient(0, pil.top, 0, pil.bottom, comAlfa(0xFFFFFFFF, 0.55f * fa), comAlfa(0xFF9FD8FF, 0.15f * fa),
                        Shader.TileMode.CLAMP));
                c.drawRoundRect(pil, ph / 2, ph / 2, borda);
                sub.setColor(comAlfa(0xFFFFFFFF, fa));
                sub.setShadowLayer(3 * dp, 0, 1 * dp, comAlfa(0xFF000000, 0.7f * fa));
                c.drawText(frase, cx, fy + sub.getTextSize() * 0.36f, sub);
            }
            // entrada e saída pelo preto
            if (geral < 1f) {
                Paint v = new Paint();
                v.setColor(comAlfa(0xFF000000, 1 - geral));
                c.drawRect(0, 0, w, h, v);
            }
        }

        // azul profundo com luz no meio, três faixas de luz ondulando e partículas subindo
        private void fundoAzul(Canvas c, int w, int h, float T) {
            Paint f = new Paint(Paint.ANTI_ALIAS_FLAG);
            f.setShader(new android.graphics.RadialGradient(w * 0.5f, h * 0.42f, Math.max(w, h) * 0.75f,
                    new int[]{0xFF1E5EE8, 0xFF0B2F9E, 0xFF04154F, 0xFF020A28}, new float[]{0f, 0.35f, 0.72f, 1f}, Shader.TileMode.CLAMP));
            c.drawRect(0, 0, w, h, f);
            ondasVita(c, w, h, T, 1f);
            particulas(c, w, h, T);
        }

        // três faixas de luz ondulando (a onda dos menus do PlayStation); forca 0..1 na opacidade
        private void ondasVita(Canvas c, int w, int h, float T, float forca) {
            for (int k = 0; k < 3; k++) {
                Path onda = new Path();
                float base = h * (0.62f + 0.07f * k), amp = h * (0.06f + 0.02f * k), fase = T * (0.55f + 0.18f * k) + k * 1.7f;
                for (int i = 0; i <= 48; i++) {
                    float x = w * i / 48f;
                    float y = base + amp * (float) Math.sin(x / w * (2.2f + 0.5f * k) * Math.PI + fase)
                            + amp * 0.35f * (float) Math.sin(x / w * 5.3f * Math.PI - fase * 1.3f);
                    if (i == 0) onda.moveTo(x, y);
                    else onda.lineTo(x, y);
                }
                Paint brilho = new Paint(Paint.ANTI_ALIAS_FLAG);
                brilho.setStyle(Paint.Style.STROKE);
                brilho.setStrokeWidth(h * (0.05f - 0.012f * k));
                brilho.setColor(comAlfa(k == 1 ? 0x1E9FD8FF : 0x16FFFFFF, forca));
                brilho.setMaskFilter(new BlurMaskFilter(h * 0.03f, BlurMaskFilter.Blur.NORMAL));
                c.drawPath(onda, brilho);
                Paint fio = new Paint(Paint.ANTI_ALIAS_FLAG);
                fio.setStyle(Paint.Style.STROKE);
                fio.setStrokeWidth(Math.max(1f, 1.2f * dp));
                fio.setColor(comAlfa(k == 1 ? 0x669FD8FF : 0x40FFFFFF, forca));
                c.drawPath(onda, fio);
            }
        }

        private void particulas(Canvas c, int w, int h, float T) {
            Paint pt = new Paint(Paint.ANTI_ALIAS_FLAG); // partículas: posições fixas por índice, sobem em laço
            for (int i = 0; i < 26; i++) {
                float sx = (float) ((Math.sin(i * 12.9898) * 43758.5453) % 1 + 1) % 1, sv = 0.025f + 0.04f * ((i * 7) % 11) / 11f;
                float y = h * (1.05f - ((T * sv + i * 0.137f) % 1.1f)), x = w * sx + 12 * dp * (float) Math.sin(T * 0.8f + i);
                float r = (1.2f + (i % 3)) * dp, a = 0.25f + 0.35f * (float) Math.abs(Math.sin(T * 1.3f + i));
                pt.setColor(comAlfa(0xFFBFE3FF, a));
                c.drawCircle(x, y, r, pt);
            }
        }

        // o PS Vita (o primeiro modelo): corpo preto de pontas arredondadas com aro prata, tela 16:9 no meio, cruz e
        // analógico à esquerda, botões de face e analógico à direita, botão do meio embaixo à esquerda
        // ---------------------------------------------------------------- o PS Vita em 3D
        // O corpo é um sólido: fatias da silhueta empilhadas na profundidade da câmera 3D (de trás para a frente), com a
        // faixa prata no meio da espessura, como no primeiro modelo; os gatilhos saem do topo, atrás; cruz, botões,
        // botão do meio e analógicos saltam da face em alturas diferentes (o analógico tem haste e inclina). Girando, as
        // camadas andam com a perspectiva e as laterais aparecem.
        private float c3cx, c3cy, c3sobe, c3esc, c3rx, c3ry, c3dist;

        private void camada(Canvas c, float z) {
            camera3d.save();
            camera3d.setLocation(0, 0, -c3dist);
            camera3d.rotateX(c3rx);
            camera3d.rotateY(c3ry);
            camera3d.translate(0, 0, z);
            camera3d.getMatrix(matriz3d);
            camera3d.restore();
            matriz3d.preTranslate(-c3cx, -c3cy);
            matriz3d.postTranslate(c3cx, c3cy + c3sobe);
            matriz3d.postScale(c3esc, c3esc, c3cx, c3cy + c3sobe);
            c.concat(matriz3d);
        }

        private void console3d(Canvas c, float cx, float cy, float cw, float ch, float T, float sobe, float esc, float rx, float ry) {
            c3cx = cx; c3cy = cy; c3sobe = sobe; c3esc = esc; c3rx = rx; c3ry = ry;
            c3dist = cw * 2.4f / 72f; // a câmera a ~2,4 corpos de distância (a Camera conta em polegadas de 72 px)
            RectF corpo = new RectF(cx - cw / 2, cy - ch / 2, cx + cw / 2, cy + ch / 2);
            float rc = ch * 0.48f, D = ch * 0.24f;
            Path forma = new Path();
            forma.addRoundRect(corpo, rc, rc, Path.Direction.CW);
            float aL = aperto(T, 6), aR = aperto(T, 5);
            Paint pGat = new Paint(Paint.ANTI_ALIAS_FLAG);
            pGat.setShader(new LinearGradient(0, corpo.top - ch * 0.06f, 0, corpo.top + ch * 0.2f, 0xFF4A505A, 0xFF101216, Shader.TileMode.CLAMP));
            Paint pPrata = new Paint(Paint.ANTI_ALIAS_FLAG), pPreto = new Paint(Paint.ANTI_ALIAS_FLAG);
            pPrata.setShader(new LinearGradient(0, corpo.top, 0, corpo.bottom, new int[]{0xFFE2E6EC, 0xFF9BA2AD, 0xFF5F6670}, new float[]{0f, 0.5f, 1f},
                    Shader.TileMode.CLAMP));
            pPreto.setShader(new LinearGradient(0, corpo.top, 0, corpo.bottom, 0xFF2C3037, 0xFF050607, Shader.TileMode.CLAMP));
            final int N = 22;
            for (int i = N; i >= 1; i--) { // as fatias, de trás para a frente
                float t = i / (float) N, z = D * t;
                c.save();
                camada(c, z);
                if (t > 0.4f && t < 0.95f) { // os gatilhos L e R saem do topo na metade de trás
                    c.drawRoundRect(new RectF(corpo.left + cw * 0.06f, corpo.top - ch * 0.045f + aL * ch * 0.025f, corpo.left + cw * 0.22f,
                            corpo.top + ch * 0.2f), ch * 0.12f, ch * 0.12f, pGat);
                    c.drawRoundRect(new RectF(corpo.right - cw * 0.22f, corpo.top - ch * 0.045f + aR * ch * 0.025f, corpo.right - cw * 0.06f,
                            corpo.top + ch * 0.2f), ch * 0.12f, ch * 0.12f, pGat);
                }
                c.drawPath(forma, t > 0.32f && t < 0.68f ? pPrata : pPreto);
                c.restore();
            }
            // o brilho azul dos gatilhos apertados, no alto atrás
            for (int i = 0; i < 2; i++) {
                float a = i == 0 ? aL : aR;
                if (a <= 0) continue;
                c.save();
                camada(c, D * 0.7f);
                float gx = i == 0 ? corpo.left + cw * 0.14f : corpo.right - cw * 0.14f;
                Paint g = new Paint(Paint.ANTI_ALIAS_FLAG);
                g.setShader(new android.graphics.RadialGradient(gx, corpo.top, ch * 0.24f, comAlfa(0xFF6FB6FF, 0.75f * a), 0x006FB6FF, Shader.TileMode.CLAMP));
                c.drawCircle(gx, corpo.top, ch * 0.24f, g);
                c.restore();
            }
            // a face: preto brilhante, o brilho que acompanha o giro, o reflexo que passa, aro, tela, câmera
            c.save();
            camada(c, 0);
            Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
            p.setShader(new LinearGradient(0, corpo.top, 0, corpo.bottom, new int[]{0xFF33373F, 0xFF16181C, 0xFF07080A}, new float[]{0f, 0.45f, 1f},
                    Shader.TileMode.CLAMP));
            c.drawPath(forma, p);
            c.save();
            c.clipPath(forma);
            Paint topo = new Paint(Paint.ANTI_ALIAS_FLAG);
            topo.setShader(new LinearGradient(0, corpo.top, 0, corpo.top + ch * 0.35f, 0x40FFFFFF, 0x00FFFFFF, Shader.TileMode.CLAMP));
            c.drawRect(corpo.left, corpo.top, corpo.right, corpo.top + ch * 0.35f, topo);
            float bxGiro = cx - ry * cw * 0.03f; // a luz parada no mundo: ao girar, o brilho corre pela face
            Paint giro = new Paint(Paint.ANTI_ALIAS_FLAG);
            giro.setShader(new LinearGradient(bxGiro - cw * 0.25f, corpo.top, bxGiro + cw * 0.25f, corpo.bottom,
                    new int[]{0x00FFFFFF, 0x1CFFFFFF, 0x00FFFFFF}, new float[]{0f, 0.5f, 1f}, Shader.TileMode.CLAMP));
            c.drawRect(corpo, giro);
            float u = T < 1.25f ? 0f : ((T - 1.25f) % 2.6f);
            if (u > 0 && u < 1) {
                float bx = corpo.left - cw * 0.3f + (cw * 1.6f) * u;
                Paint ref = new Paint(Paint.ANTI_ALIAS_FLAG);
                ref.setShader(new LinearGradient(bx - cw * 0.12f, corpo.top, bx + cw * 0.12f, corpo.bottom,
                        new int[]{0x00FFFFFF, 0x38FFFFFF, 0x00FFFFFF}, new float[]{0f, 0.5f, 1f}, Shader.TileMode.CLAMP));
                c.drawRect(corpo, ref);
            }
            c.restore();
            Paint aro = new Paint(Paint.ANTI_ALIAS_FLAG);
            aro.setStyle(Paint.Style.STROKE);
            aro.setStrokeWidth(Math.max(1.5f, ch * 0.018f));
            aro.setShader(new LinearGradient(0, corpo.top, 0, corpo.bottom, new int[]{0xFFE6EAF0, 0xFF7C838E, 0xFFB9C0CA}, new float[]{0f, 0.55f, 1f},
                    Shader.TileMode.CLAMP));
            c.drawPath(forma, aro);
            float sw = cw * 0.585f, sh = sw * 9 / 16f;
            RectF tela = new RectF(cx - sw / 2, cy - sh / 2, cx + sw / 2, cy + sh / 2);
            Paint moldura = new Paint(Paint.ANTI_ALIAS_FLAG);
            moldura.setColor(0xFF050607);
            c.drawRoundRect(new RectF(tela.left - ch * 0.03f, tela.top - ch * 0.03f, tela.right + ch * 0.03f, tela.bottom + ch * 0.03f), ch * 0.03f, ch * 0.03f, moldura);
            telaVita(c, tela, T);
            Paint cam = new Paint(Paint.ANTI_ALIAS_FLAG);
            cam.setColor(0xFF1E2430);
            c.drawCircle(cx + cw * 0.37f, cy - ch * 0.395f, ch * 0.018f, cam);
            // as bases dos analógicos (buracos escuros) e o brilho do botão do meio ficam na face
            float vivo = faixa(T, 1.45f, 1.9f);
            float sl = cx - cw * 0.37f, sr = cx + cw * 0.37f, sy = cy + ch * 0.235f, sr0 = ch * 0.085f;
            Paint buraco = new Paint(Paint.ANTI_ALIAS_FLAG);
            buraco.setColor(0xFF030304);
            c.drawCircle(sl, sy, sr0 * 1.2f, buraco);
            c.drawCircle(sr, sy, sr0 * 1.2f, buraco);
            float psx = cx - cw * 0.37f, psy = cy + ch * 0.39f;
            float pulso = vivo * (0.5f + 0.5f * (float) Math.sin(T * 3.2f));
            if (pulso > 0) {
                Paint pg = new Paint(Paint.ANTI_ALIAS_FLAG);
                pg.setShader(new android.graphics.RadialGradient(psx, psy, ch * 0.11f, comAlfa(0xFF4FA3FF, 0.65f * pulso), 0x004FA3FF, Shader.TileMode.CLAMP));
                c.drawCircle(psx, psy, ch * 0.11f, pg);
            }
            c.restore();
            // o que salta da face, do mais baixo ao mais alto
            Paint lado = new Paint(Paint.ANTI_ALIAS_FLAG);
            lado.setColor(0xFF0B0C0F);
            // botão do meio, start e select: baixinhos
            float hb0 = ch * 0.014f;
            for (int k = 1; k <= 2; k++) {
                c.save();
                camada(c, -hb0 * k / 2f);
                c.drawCircle(psx, psy, ch * 0.044f, lado);
                for (int i = 0; i < 2; i++) {
                    float px = cx + cw * (i == 0 ? 0.335f : 0.405f), py = cy + ch * 0.385f;
                    c.drawRoundRect(new RectF(px - ch * 0.04f, py - ch * 0.016f, px + ch * 0.04f, py + ch * 0.016f), ch * 0.016f, ch * 0.016f, lado);
                }
                c.restore();
            }
            c.save();
            camada(c, -hb0);
            Paint ps = new Paint(Paint.ANTI_ALIAS_FLAG);
            ps.setShader(new android.graphics.RadialGradient(psx - ch * 0.01f, psy - ch * 0.01f, ch * 0.06f, 0xFF3A3F48, 0xFF0C0D10, Shader.TileMode.CLAMP));
            c.drawCircle(psx, psy, ch * 0.044f, ps);
            Paint psAro = new Paint(aro);
            psAro.setStrokeWidth(Math.max(1f, ch * 0.01f));
            c.drawCircle(psx, psy, ch * 0.044f, psAro);
            if (pulso > 0) {
                Paint pa = new Paint(Paint.ANTI_ALIAS_FLAG);
                pa.setStyle(Paint.Style.STROKE);
                pa.setStrokeWidth(Math.max(1f, ch * 0.008f));
                pa.setColor(comAlfa(0xFFBFE0FF, pulso));
                c.drawCircle(psx, psy, ch * 0.03f, pa);
            }
            for (int i = 0; i < 2; i++) {
                float px = cx + cw * (i == 0 ? 0.335f : 0.405f), py = cy + ch * 0.385f;
                Paint sel = new Paint(Paint.ANTI_ALIAS_FLAG);
                sel.setShader(new LinearGradient(0, py - ch * 0.016f, 0, py + ch * 0.016f, 0xFF464B55, 0xFF1C1F24, Shader.TileMode.CLAMP));
                c.drawRoundRect(new RectF(px - ch * 0.04f, py - ch * 0.016f, px + ch * 0.04f, py + ch * 0.016f), ch * 0.016f, ch * 0.016f, sel);
            }
            c.restore();
            // a cruz e os botões de face: corpo com altura, o topo é o desenho de antes
            float lx = cx - cw * 0.395f, rxb = cx + cw * 0.395f, yb = cy - ch * 0.15f, hb = ch * 0.038f;
            float s = ch * 0.115f, a = s * 0.36f;
            Path cruz = new Path();
            cruz.addRoundRect(new RectF(lx - s, yb - a, lx + s, yb + a), a * 0.4f, a * 0.4f, Path.Direction.CW);
            Path vert = new Path();
            vert.addRoundRect(new RectF(lx - a, yb - s, lx + a, yb + s), a * 0.4f, a * 0.4f, Path.Direction.CW);
            cruz.op(vert, Path.Op.UNION);
            float d = ch * 0.125f;
            float[][] pos = {{rxb, yb - d}, {rxb + d, yb}, {rxb, yb + d}, {rxb - d, yb}};
            int[] cores = {0xFF4DE3CB, 0xFFFF6E6E, 0xFF86B6FF, 0xFFF7A1DC};
            for (int k = 1; k <= 3; k++) {
                c.save();
                camada(c, -hb * k / 4f);
                c.drawPath(cruz, lado);
                for (int i = 0; i < 4; i++) {
                    float alt = 1 - 0.75f * aperto(T, i); // apertado afunda: a coluna fica mais baixa
                    if (k / 4f <= alt) c.drawCircle(pos[i][0], pos[i][1], ch * 0.058f, lado);
                }
                c.restore();
            }
            c.save();
            camada(c, -hb);
            cruzVita(c, lx, yb, s, T);
            c.restore();
            for (int i = 0; i < 4; i++) {
                float ap = aperto(T, i);
                c.save();
                camada(c, -hb * (1 - 0.75f * ap));
                float aceso = faixa(T, 1.55f + 0.12f * i, 1.7f + 0.12f * i) * (1 - 0.6f * faixa(T, 2.1f + 0.12f * i, 2.6f + 0.12f * i));
                botaoFaceVita(c, pos[i][0], pos[i][1], ch * 0.058f, i, cores[i], aceso, ap);
                c.restore();
            }
            // os analógicos: haste que inclina e a cúpula lá em cima
            float[][] incl = {{vivo * (float) Math.sin(T * 2.4f), vivo * 0.75f * (float) Math.cos(T * 2.4f)},
                    {vivo * (float) Math.sin(T * 1.8f + 1f), vivo * 0.7f * (float) Math.sin(T * 3.6f + 2f)}};
            float hs = ch * 0.085f;
            for (int j = 0; j < 2; j++) {
                float x0 = j == 0 ? sl : sr, ox = incl[j][0], oy = incl[j][1];
                for (int k = 1; k <= 5; k++) { // a haste e a lateral da cúpula
                    float f = k / 6f;
                    c.save();
                    camada(c, -hs * f);
                    Paint hp = new Paint(Paint.ANTI_ALIAS_FLAG);
                    hp.setColor(k >= 4 ? 0xFF15171B : 0xFF08090B);
                    c.drawCircle(x0 + ox * sr0 * 0.45f * f, sy + oy * sr0 * 0.45f * f, k >= 4 ? sr0 : sr0 * 0.55f, hp);
                    c.restore();
                }
                c.save();
                camada(c, -hs);
                float px = x0 + ox * sr0 * 0.45f, py = sy + oy * sr0 * 0.45f;
                float m = (float) Math.min(1, Math.hypot(ox, oy));
                Paint cup = new Paint(Paint.ANTI_ALIAS_FLAG);
                cup.setShader(new android.graphics.RadialGradient(px - sr0 * 0.3f - ox * sr0 * 0.1f, py - sr0 * 0.35f - oy * sr0 * 0.1f, sr0 * 1.4f,
                        new int[]{0xFF555B66, 0xFF20232A, 0xFF0A0B0D}, new float[]{0f, 0.6f, 1f}, Shader.TileMode.CLAMP));
                c.drawCircle(px, py, sr0, cup);
                Paint borda = new Paint(Paint.ANTI_ALIAS_FLAG);
                borda.setStyle(Paint.Style.STROKE);
                borda.setStrokeWidth(Math.max(1f, sr0 * 0.08f));
                borda.setColor(comAlfa(0xFF8CC4FF, 0.2f + 0.5f * m));
                c.drawCircle(px, py, sr0 * 0.7f, borda);
                c.restore();
            }
        }

        // a tela: apagada (vidro escuro com reflexo), clarão ao ligar, depois o azul com as bolhas da LiveArea
        private void telaVita(Canvas c, RectF r, float T) {
            float liga = faixa(T, 1.05f, 1.4f);
            Paint f = new Paint(Paint.ANTI_ALIAS_FLAG);
            f.setColor(0xFF07090D);
            c.drawRect(r, f);
            if (liga > 0) {
                Paint azul = new Paint(Paint.ANTI_ALIAS_FLAG);
                azul.setShader(new LinearGradient(r.left, r.top, r.right, r.bottom, new int[]{0xFF2F7DFF, 0xFF1546C8, 0xFF0A2A86},
                        new float[]{0f, 0.55f, 1f}, Shader.TileMode.CLAMP));
                azul.setAlpha((int) (255 * liga));
                c.drawRect(r, azul);
                c.save();
                c.clipRect(r);
                float[][] bolhas = {{0.18f, 0.32f, 0.11f}, {0.38f, 0.30f, 0.11f}, {0.58f, 0.32f, 0.11f}, {0.78f, 0.30f, 0.11f},
                        {0.28f, 0.68f, 0.11f}, {0.48f, 0.70f, 0.11f}, {0.68f, 0.68f, 0.11f}};
                int[] cores = {0xFFFFFFFF, 0xFFFFC94D, 0xFF6EE7B7, 0xFFFF8FA3, 0xFF9FD0FF, 0xFFD4B5FF, 0xFFFFFFFF};
                for (int i = 0; i < bolhas.length; i++) {
                    float e = faixa(T, 1.35f + 0.09f * i, 1.65f + 0.09f * i);
                    if (e <= 0) continue;
                    float bx = r.left + r.width() * bolhas[i][0], by = r.top + r.height() * bolhas[i][1] + 2 * dp * (float) Math.sin(T * 2 + i);
                    float br = r.height() * bolhas[i][2] * salto(e);
                    Paint b = new Paint(Paint.ANTI_ALIAS_FLAG);
                    b.setShader(new android.graphics.RadialGradient(bx - br * 0.35f, by - br * 0.4f, br * 1.4f, 0xFFFFFFFF, cores[i], Shader.TileMode.CLAMP));
                    c.drawCircle(bx, by, br, b);
                    Paint brilho = new Paint(Paint.ANTI_ALIAS_FLAG); // o brilho de bolha
                    brilho.setColor(0x99FFFFFF);
                    c.drawOval(new RectF(bx - br * 0.55f, by - br * 0.8f, bx + br * 0.15f, by - br * 0.35f), brilho);
                }
                c.restore();
            }
            float flash = liga > 0 && liga < 1 ? (float) Math.sin(liga * Math.PI) : 0; // o clarão de ligar
            if (flash > 0) {
                Paint fl = new Paint(Paint.ANTI_ALIAS_FLAG);
                fl.setColor(comAlfa(0xFFFFFFFF, flash * 0.85f));
                c.drawRect(r, fl);
            }
            Paint vidro = new Paint(Paint.ANTI_ALIAS_FLAG); // o reflexo do vidro da tela
            vidro.setShader(new LinearGradient(r.left, r.top, r.left + r.width() * 0.6f, r.bottom, 0x26FFFFFF, 0x00FFFFFF, Shader.TileMode.CLAMP));
            Path diag = new Path();
            diag.moveTo(r.left, r.top);
            diag.lineTo(r.left + r.width() * 0.55f, r.top);
            diag.lineTo(r.left + r.width() * 0.25f, r.bottom);
            diag.lineTo(r.left, r.bottom);
            diag.close();
            c.drawPath(diag, vidro);
        }

        // O combo que os botões tocam depois de acesos, num laço de 2,4 s: índices 0 △, 1 ○, 2 ✕, 3 □, 5 R, 6 L.
        // Devolve 0..1 (quanto o botão está afundado agora).
        private static final float[][] COMBO = {{0.00f, 3}, {0.22f, 3}, {0.44f, 0}, {0.80f, 2}, {1.05f, 6}, {1.20f, 1}, {1.55f, 5}, {1.75f, 2}, {1.95f, 0}};

        private static float aperto(float T, int qual) {
            if (T < 2.3f) return 0;
            float t = (T - 2.3f) % 2.4f, a = 0;
            for (float[] e : COMBO) {
                if ((int) e[1] != qual) continue;
                float d = t - e[0];
                if (d >= 0 && d < 0.16f) a = Math.max(a, d < 0.04f ? d / 0.04f : 1 - (d - 0.04f) / 0.12f);
            }
            return a;
        }

        // a cruz: cada braço afunda e acende por vez (cima, direita, baixo, esquerda), num laço de 2,4 s
        private void cruzVita(Canvas c, float x, float y, float s, float T) {
            Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
            p.setShader(new LinearGradient(0, y - s, 0, y + s, 0xFF3A3F48, 0xFF14161A, Shader.TileMode.CLAMP));
            float a = s * 0.36f;
            float tc = T < 2.1f ? -1 : (T - 2.1f) % 2.4f;
            for (int i = 0; i < 4; i++) {
                float d = tc - (0.1f + 0.3f * i), ap = tc < 0 || d < 0 || d > 0.2f ? 0 : (d < 0.05f ? d / 0.05f : 1 - (d - 0.05f) / 0.15f);
                c.save();
                c.rotate(90 * i, x, y);
                if (ap > 0) { // o braço apertado: azul por baixo, mais claro
                    Paint g = new Paint(Paint.ANTI_ALIAS_FLAG);
                    g.setShader(new android.graphics.RadialGradient(x, y - s * 0.65f, s * 0.7f, comAlfa(0xFF6FB6FF, 0.75f * ap), 0x006FB6FF, Shader.TileMode.CLAMP));
                    c.drawCircle(x, y - s * 0.65f, s * 0.7f, g);
                }
                float k = 1 - 0.08f * ap;
                c.save();
                c.scale(k, k, x, y - s * 0.6f);
                c.drawRoundRect(new RectF(x - a, y - s, x + a, y - a * 0.6f), a * 0.4f, a * 0.4f, p);
                c.restore();
                Paint seta = new Paint(Paint.ANTI_ALIAS_FLAG);
                seta.setColor(ap > 0 ? comAlfa(0xFFFFFFFF, 0.4f + 0.6f * ap) : 0xFF5B616C);
                Path t = new Path();
                t.moveTo(x, y - s * 0.82f);
                t.lineTo(x + a * 0.45f, y - s * 0.6f);
                t.lineTo(x - a * 0.45f, y - s * 0.6f);
                t.close();
                c.drawPath(t, seta);
                c.restore();
            }
        }

        private void botaoFaceVita(Canvas c, float x, float y, float r, int qual, int cor, float aceso, float apertado) {
            aceso = Math.max(aceso, apertado);
            r *= 1 - 0.12f * apertado; // afunda
            if (aceso > 0) {
                Paint g = new Paint(Paint.ANTI_ALIAS_FLAG);
                g.setShader(new android.graphics.RadialGradient(x, y, r * 2.6f, comAlfa(cor, 0.75f * aceso), comAlfa(cor, 0), Shader.TileMode.CLAMP));
                c.drawCircle(x, y, r * 2.6f, g);
            }
            Paint b = new Paint(Paint.ANTI_ALIAS_FLAG);
            b.setShader(new android.graphics.RadialGradient(x - r * 0.3f, y - r * 0.35f, r * 1.5f, 0xFF3C414A, 0xFF101216, Shader.TileMode.CLAMP));
            c.drawCircle(x, y, r, b);
            Paint s = new Paint(Paint.ANTI_ALIAS_FLAG);
            s.setStyle(Paint.Style.STROKE);
            s.setStrokeWidth(Math.max(1f, r * 0.16f));
            s.setStrokeCap(Paint.Cap.ROUND);
            s.setStrokeJoin(Paint.Join.ROUND);
            int base = comAlfa(cor, 0.55f + 0.45f * aceso);
            s.setColor(aceso > 0.5f ? comAlfa(0xFFFFFFFF, aceso) : base);
            float k = r * 0.5f;
            switch (qual) {
                case 0: { Path t = new Path(); t.moveTo(x, y - k); t.lineTo(x + k * 0.95f, y + k * 0.7f); t.lineTo(x - k * 0.95f, y + k * 0.7f); t.close(); c.drawPath(t, s); break; }
                case 1: c.drawCircle(x, y, k * 0.82f, s); break;
                case 2: c.drawLine(x - k * 0.72f, y - k * 0.72f, x + k * 0.72f, y + k * 0.72f, s); c.drawLine(x + k * 0.72f, y - k * 0.72f, x - k * 0.72f, y + k * 0.72f, s); break;
                default: c.drawRect(x - k * 0.68f, y - k * 0.68f, x + k * 0.68f, y + k * 0.68f, s);
            }
        }

        // ---------------------------------------------------------------- apoie o projeto
        private void telaApoio(Canvas c, int w, int h) {
            float y0 = folha(c, w, h, true, Tr.t("Apoie o projeto"),
                    Tr.t("O port é gratuito e feito por uma pessoa só. Se ele te divertiu, ajude a mantê-lo vivo."));
            float gx = folhaR.left + 16 * dp;
            float qrLado = qr != null ? Math.min(folhaR.bottom - y0 - 70 * dp, 210 * dp) : 0;
            float qrW = qr != null ? qrLado * qr.getWidth() / qr.getHeight() : 0;
            float colW = Math.min(folhaR.width() - 32 * dp - (qr != null ? qrW + 56 * dp : 0), 460 * dp);
            String[][] op = {{"LivePix (Pix)", Tr.t("Pix na hora; a sua mensagem aparece na live"), "livepix.gg/luisxl15"},
                    {"PayPal", Tr.t("Cartão ou saldo do PayPal, de qualquer país"), "paypal.com"}};
            int[] cor = {0xFF00C2A8, 0xFF3B82F6};
            float alt = 76 * dp;
            for (int i = 0; i < 2; i++) {
                RectF r = new RectF(gx, y0 + i * (alt + 12 * dp), gx + colW, y0 + i * (alt + 12 * dp) + alt);
                cartaoApoio[i].set(r);
                boolean sel = i == escolhido;
                Paint f = new Paint(Paint.ANTI_ALIAS_FLAG);
                f.setColor(sel ? Estilo.SELECIONADO : Estilo.PREENCHIDO);
                c.drawPath(Estilo.squircle(r, 16 * dp), f);
                if (sel && usandoControle) aro(c, r, 16 * dp, 1f, false);
                // ícone: quadrado de canto contínuo na cor do serviço, com a inicial
                RectF ic = new RectF(r.left + 16 * dp, r.centerY() - 20 * dp, r.left + 56 * dp, r.centerY() + 20 * dp);
                Paint fi = new Paint(Paint.ANTI_ALIAS_FLAG);
                fi.setShader(new LinearGradient(0, ic.top, 0, ic.bottom, cor[i] | 0xFF000000, (cor[i] & 0x00FFFFFF) | 0xC0000000, Shader.TileMode.CLAMP));
                c.drawPath(Estilo.squircle(ic, 10 * dp), fi);
                Paint li = Estilo.texto(dp, Estilo.T_TITULO, Estilo.BRANCO);
                li.setTextAlign(Paint.Align.CENTER);
                c.drawText(i == 0 ? "P" : "$", ic.centerX(), ic.centerY() + li.getTextSize() * 0.36f, li);
                float tx = ic.right + 14 * dp, tw = r.right - 40 * dp - tx;
                c.drawText(op[i][0], tx, r.top + 27 * dp, Estilo.texto(dp, Estilo.T_CABECA, Estilo.TEXTO_1));
                Paint d = Estilo.texto(dp, Estilo.T_NOTA, Estilo.TEXTO_2);
                c.drawText(cortar(op[i][1], d, tw), tx, r.top + 46 * dp, d);
                c.drawText(op[i][2], tx, r.top + 64 * dp, Estilo.texto(dp, Estilo.T_LEGENDA, cor[i]));
                Paint s = new Paint(Paint.ANTI_ALIAS_FLAG);
                s.setStyle(Paint.Style.STROKE);
                s.setStrokeWidth(1.8f * dp);
                s.setStrokeCap(Paint.Cap.ROUND);
                s.setStrokeJoin(Paint.Join.ROUND);
                s.setColor(Estilo.TEXTO_3);
                Path ch = new Path();
                float sx = r.right - 18 * dp, sy = r.centerY();
                ch.moveTo(sx - 5 * dp, sy - 6 * dp);
                ch.lineTo(sx, sy);
                ch.lineTo(sx - 5 * dp, sy + 6 * dp);
                c.drawPath(ch, s);
            }
            if (qr != null) { // o QR do LivePix, para doar de outro aparelho
                float qx = gx + colW + 40 * dp, qy = y0;
                RectF fq = new RectF(qx - 10 * dp, qy - 10 * dp, qx + qrW + 10 * dp, qy + qrLado + 10 * dp);
                Estilo.sombra(c, fq, 18 * dp, dp, 0.4f);
                Paint fundo = new Paint(Paint.ANTI_ALIAS_FLAG);
                fundo.setColor(0xFFFFFFFF);
                c.drawPath(Estilo.squircle(fq, 18 * dp), fundo);
                c.drawBitmap(qr, null, new RectF(qx, qy, qx + qrW, qy + qrLado), new Paint(Paint.FILTER_BITMAP_FLAG));
                Paint leg = Estilo.texto(dp, Estilo.T_LEGENDA, Estilo.TEXTO_2);
                leg.setTextAlign(Paint.Align.CENTER);
                c.drawText(Tr.t("Ou leia o QR code com outro aparelho"), qx + qrW / 2, fq.bottom + 22 * dp, leg);
            }
            dicas(c, w, h, Tr.t("Abrir"));
        }

        // ---------------------------------------------------------------- navegação pelo controle: duas fileiras
        private static int indice(int[] fileira, int f) {
            for (int i = 0; i < fileira.length; i++) if (fileira[i] == f) return i;
            return -1;
        }

        private void andar(int passo) {
            int[] fileira = indice(ALTO, foco) >= 0 ? ALTO : BAIXO;
            int i = indice(fileira, foco);
            if (i < 0) { focar(F_JOGAR); return; }
            int j = Math.max(0, Math.min(fileira.length - 1, i + passo));
            focar(fileira[j]);
        }


        private static String cortar(String s, Paint p, float max) {
            if (p.measureText(s) <= max) return s;
            int n = p.breakText(s, true, max - p.measureText("…"), null);
            return s.substring(0, Math.max(0, n)) + "…";
        }

        // ---------------------------------------------------------------- entrada
        @Override
        protected void onAttachedToWindow() {
            super.onAttachedToWindow();
            relogio.start();
            requestFocus(); // sem foco, o controle e o Enter do teclado não chegavam aqui
        }

        @Override
        protected void onDetachedFromWindow() {
            relogio.cancel();
            super.onDetachedFromWindow();
        }

        @Override
        public boolean onTouchEvent(MotionEvent e) {
            if (adulterado) return true; // tela de bloqueio: consome tudo, não dá para sair nem jogar
            usandoControle = false; // o aro de foco some com o dedo
            if (e.getActionMasked() == MotionEvent.ACTION_DOWN && !painel()) {
                apertado = -1;
                for (int i = 0; i < alvo.length; i++) if (alvo[i].contains(e.getX(), e.getY())) apertado = i;
            } else if (e.getActionMasked() == MotionEvent.ACTION_UP || e.getActionMasked() == MotionEvent.ACTION_CANCEL) {
                apertado = -1;
            }
            if (aberturaT >= 0) {
                if (e.getActionMasked() == MotionEvent.ACTION_UP) pularAbertura();
                return true;
            }
            if (apoio && e.getActionMasked() == MotionEvent.ACTION_UP && !tocarDica(e.getX(), e.getY())) {
                for (int i = 0; i < cartaoApoio.length; i++)
                    if (cartaoApoio[i].contains(e.getX(), e.getY())) { escolhido = i; act.abrirLink(i == 0 ? URL_LIVEPIX : URL_PAYPAL); }
                invalidate();
                return true;
            }
            if (drivers) { // a lista rola com o dedo (antes só andava pelo controle e as linhas de cima ficavam fora)
                switch (e.getActionMasked()) {
                    case MotionEvent.ACTION_DOWN:
                        toqueY0 = e.getY();
                        topoD0 = topo;
                        arrastandoD = false;
                        seloApertado = -1;
                        for (int i = 0; i < selos.length; i++) if (selos[i].contains(e.getX(), e.getY())) seloApertado = i;
                        barraApertada = -1;
                        for (int i = 0; i < 3; i++) if (barraR[i].contains(e.getX(), e.getY())) barraApertada = i;
                        return true;
                    case MotionEvent.ACTION_MOVE:
                        if (!arrastandoD && Math.abs(e.getY() - toqueY0) > 10 * dp) arrastandoD = true;
                        if (seloApertado >= 0 && !selos[seloApertado].contains(e.getX(), e.getY())) seloApertado = -1;
                        if (arrastandoD) {
                            listaLivre = true;
                            topoF = Math.max(0f, Math.min(Math.max(0, itens.size() - visD), topoD0 - (e.getY() - toqueY0) / altD()));
                            topo = Math.round(topoF); // ao soltar, a lista assenta na linha mais perto
                            invalidate();
                        }
                        return true;
                    case MotionEvent.ACTION_UP:
                        seloApertado = -1;
                        barraApertada = -1;
                        if (arrastandoD) { arrastandoD = false; return true; }
                        break;
                    default:
                        seloApertado = -1;
                        barraApertada = -1;
                        return true;
                }
            }
            if (trofeus) {
                switch (e.getActionMasked()) {
                    case MotionEvent.ACTION_DOWN:
                        toqueX0 = e.getX();
                        toqueY0 = e.getY();
                        rolagemT0 = rolagemT;
                        arrastandoT = false;
                        return true;
                    case MotionEvent.ACTION_MOVE:
                        if (!arrastandoT && Math.abs(e.getY() - toqueY0) > 10 * dp && areaT.contains(toqueX0, toqueY0)) arrastandoT = true;
                        if (arrastandoT) {
                            rolagemT = Math.max(0, Math.min(maxRolagemT, rolagemT0 - (e.getY() - toqueY0)));
                            invalidate();
                        }
                        return true;
                    case MotionEvent.ACTION_UP:
                        if (arrastandoT) { arrastandoT = false; return true; }
                        break;
                    default:
                        return true;
                }
            }
            if (mods) {
                switch (e.getActionMasked()) {
                    case MotionEvent.ACTION_DOWN:
                        toqueX0 = e.getX();
                        toqueY0 = e.getY();
                        rolagemM0 = rolagemM;
                        arrastandoM = false;
                        return true;
                    case MotionEvent.ACTION_MOVE:
                        if (!arrastandoM && Math.abs(e.getY() - toqueY0) > 10 * dp && areaM.contains(toqueX0, toqueY0)) {
                            arrastandoM = true;
                            seguirM = false;
                        }
                        if (arrastandoM) {
                            rolagemM = Math.max(0, Math.min(maxRolagemM, rolagemM0 - (e.getY() - toqueY0)));
                            invalidate();
                        }
                        return true;
                    case MotionEvent.ACTION_UP:
                        if (arrastandoM) { arrastandoM = false; return true; } // arrastar não troca a vaga de ninguém
                        seguirM = false;
                        break;
                    default:
                        return true;
                }
            }
            if (e.getAction() != MotionEvent.ACTION_UP) return true;
            float x = e.getX(), y = e.getY();
            if (tocarDica(x, y)) return true;
            if (drivers) {
                DriverCatalog.Secao[] sv = DriverCatalog.Secao.values();
                for (int i = 0; i < 3; i++)
                    if (barraR[i].contains(x, y)) { barraSel = -1; acionarBarra(i); return true; }
                for (int i = 0; i < sv.length; i++)
                    if (selos[i].contains(x, y)) { trocarSecao(sv[i]); return true; }
                for (int i = 0; i < linhas.size(); i++)
                    if (linhas.get(i).contains(x, y)) { escolhido = i; acionarDriver(); return true; }
                return true;
            }
            if (trofeus) {
                for (int i = 0; i < abas.size(); i++)
                    if (abas.get(i).contains(x, y)) { aba = i; linhaT = 0; rolagemT = 0; confirmarZerar = false; invalidate(); return true; }
                if (aba < conjuntos.size() && zerarR.contains(x, y)) {
                    linhaT = conjuntos.get(aba).lista.size();
                    zerarAba();
                    invalidate();
                    return true;
                }
                if (areaT.contains(x, y))
                    for (int i = 0; i < linhasT.size(); i++)
                        if (linhasT.get(i).contains(x, y)) { linhaT = i; confirmarZerar = false; invalidate(); return true; }
                return true;
            }
            if (telaOp) {
                for (int i = 0; i < linhasA.size(); i++)
                    if (linhasA.get(i).contains(x, y)) { escolhido = i; escolherProporcao(); return true; }
                return true;
            }
            if (instalar) {
                for (int i = 0; i < linhasN.size(); i++)
                    if (linhasN.get(i).contains(x, y)) { escolhido = i; escolherInstalar(); return true; }
                return true;
            }
            if (idiomas) {
                for (int i = 0; i < linhasI.size(); i++)
                    if (linhasI.get(i).contains(x, y)) { escolhido = i; escolherIdioma(); return true; }
                return true;
            }
            if (mods) {
                if (areaM.contains(x, y))
                    for (int i = 0; i < linhasM.size(); i++)
                        if (linhasM.get(i).contains(x, y)) { escolhido = i; escolherMod(); return true; }
                return true;
            }
            for (int i = 0; i < alvo.length; i++)
                if (alvo[i].contains(x, y)) {
                    if (i < NOMES.length && i != jogo) { focar(i); return true; } // primeiro toque escolhe, o segundo joga
                    foco = i;
                    acionar(i);
                    return true;
                }
            return true;
        }

        @Override
        public boolean onKeyDown(int k, KeyEvent e) {
            // controle ou teclado de verdade: aparece o aro de foco (a dica tocada simula o ✕ pelo teclado virtual)
            // volume: sempre do sistema (antes a abertura engolia a tecla)
            if (k == KeyEvent.KEYCODE_VOLUME_UP || k == KeyEvent.KEYCODE_VOLUME_DOWN || k == KeyEvent.KEYCODE_VOLUME_MUTE)
                return false;
            if (e.getDeviceId() != android.view.KeyCharacterMap.VIRTUAL_KEYBOARD) usandoControle = true;
            // B/Esc/voltar segurados: as repetições da tecla não voltam mais nada (a 1ª fechou a aba; as seguintes, já na
            // tela principal, viravam o "voltar" do Android e fechavam o app)
            if ((k == KeyEvent.KEYCODE_BUTTON_B || k == KeyEvent.KEYCODE_ESCAPE || k == KeyEvent.KEYCODE_BACK) && e.getRepeatCount() > 0)
                return true;
            if (aberturaT >= 0) { pularAbertura(); return true; }
            if (apoio) {
                switch (k) {
                    case KeyEvent.KEYCODE_DPAD_UP: case KeyEvent.KEYCODE_DPAD_DOWN: case KeyEvent.KEYCODE_DPAD_LEFT: case KeyEvent.KEYCODE_DPAD_RIGHT:
                        escolhido = 1 - Math.max(0, Math.min(1, escolhido)); invalidate(); return true;
                    case KeyEvent.KEYCODE_BUTTON_A: case KeyEvent.KEYCODE_DPAD_CENTER: case KeyEvent.KEYCODE_ENTER:
                        act.abrirLink(escolhido == 0 ? URL_LIVEPIX : URL_PAYPAL); return true;
                    case KeyEvent.KEYCODE_BUTTON_B: case KeyEvent.KEYCODE_ESCAPE: return voltar();
                    default: return super.onKeyDown(k, e);
                }
            }
            if (drivers && barraSel >= 0) { // o foco na barra do alto
                switch (k) {
                    case KeyEvent.KEYCODE_DPAD_LEFT: barraSel = Math.max(0, barraSel - 1); invalidate(); return true;
                    case KeyEvent.KEYCODE_DPAD_RIGHT: barraSel = Math.min(2, barraSel + 1); invalidate(); return true;
                    case KeyEvent.KEYCODE_DPAD_UP: return true;
                    case KeyEvent.KEYCODE_DPAD_DOWN: barraSel = -1; apagarAte = -1f; invalidate(); return true;
                    case KeyEvent.KEYCODE_BUTTON_L1: barraSel = -1; andarSecao(-1); return true;
                    case KeyEvent.KEYCODE_BUTTON_R1: barraSel = -1; andarSecao(1); return true;
                    case KeyEvent.KEYCODE_BUTTON_A: case KeyEvent.KEYCODE_DPAD_CENTER: case KeyEvent.KEYCODE_ENTER:
                        barraApertada = barraSel;
                        postDelayed(() -> { barraApertada = -1; }, 120);
                        acionarBarra(barraSel); return true;
                    case KeyEvent.KEYCODE_BUTTON_B: case KeyEvent.KEYCODE_ESCAPE: barraSel = -1; apagarAte = -1f; invalidate(); return true;
                    default: return super.onKeyDown(k, e);
                }
            }
            if (drivers) {
                int n = Math.max(1, itens.size());
                switch (k) {
                    case KeyEvent.KEYCODE_DPAD_UP:
                        listaLivre = false;
                        if (escolhido == 0) { barraSel = podeApagar ? B_APAGAR : B_IMPORTAR; invalidate(); return true; } // sobe para a barra
                        escolhido = (escolhido + n - 1) % n; invalidate(); return true;
                    case KeyEvent.KEYCODE_DPAD_DOWN: listaLivre = false; escolhido = (escolhido + 1) % n; invalidate(); return true;
                    case KeyEvent.KEYCODE_DPAD_LEFT: case KeyEvent.KEYCODE_BUTTON_L1: andarSecao(-1); return true;
                    case KeyEvent.KEYCODE_DPAD_RIGHT: case KeyEvent.KEYCODE_BUTTON_R1: andarSecao(1); return true;
                    case KeyEvent.KEYCODE_BUTTON_A: case KeyEvent.KEYCODE_DPAD_CENTER: case KeyEvent.KEYCODE_ENTER:
                        acionarDriver(); return true;
                    case KeyEvent.KEYCODE_BUTTON_B: case KeyEvent.KEYCODE_ESCAPE: return voltar();
                    default: return super.onKeyDown(k, e);
                }
            }
            if (trofeus) {
                int n = aba < conjuntos.size() ? conjuntos.get(aba).lista.size() + 1 : 1; // o último é o zerar
                int ult = n - 2; // último troféu
                switch (k) {
                    case KeyEvent.KEYCODE_DPAD_UP: // sobe uma linha da grade; da primeira linha vai para o zerar
                        linhaT = linhaT == n - 1 ? Math.max(0, ult) : linhaT - colsT < 0 ? n - 1 : linhaT - colsT;
                        seguirT = true; confirmarZerar = false; invalidate(); return true;
                    case KeyEvent.KEYCODE_DPAD_DOWN: // desce uma linha; da última vai para o zerar, do zerar para o começo
                        linhaT = linhaT == n - 1 ? 0 : linhaT + colsT > ult ? n - 1 : linhaT + colsT;
                        seguirT = true; confirmarZerar = false; invalidate(); return true;
                    case KeyEvent.KEYCODE_DPAD_LEFT:
                        if (colsT > 1 && linhaT < n - 1 && linhaT % colsT > 0) linhaT--;
                        else if (!conjuntos.isEmpty()) { aba = (aba + conjuntos.size() - 1) % conjuntos.size(); linhaT = 0; rolagemT = 0; confirmarZerar = false; }
                        seguirT = true; invalidate(); return true;
                    case KeyEvent.KEYCODE_DPAD_RIGHT:
                        if (colsT > 1 && linhaT < ult && linhaT % colsT < colsT - 1) linhaT++;
                        else if (!conjuntos.isEmpty()) { aba = (aba + 1) % conjuntos.size(); linhaT = 0; rolagemT = 0; confirmarZerar = false; }
                        seguirT = true; invalidate(); return true;
                    case KeyEvent.KEYCODE_BUTTON_L1:
                        if (!conjuntos.isEmpty()) { aba = (aba + conjuntos.size() - 1) % conjuntos.size(); linhaT = 0; rolagemT = 0; confirmarZerar = false; }
                        invalidate(); return true;
                    case KeyEvent.KEYCODE_BUTTON_R1:
                        if (!conjuntos.isEmpty()) { aba = (aba + 1) % conjuntos.size(); linhaT = 0; rolagemT = 0; confirmarZerar = false; }
                        invalidate(); return true;
                    case KeyEvent.KEYCODE_BUTTON_A: case KeyEvent.KEYCODE_DPAD_CENTER: case KeyEvent.KEYCODE_ENTER:
                        if (linhaT == n - 1) zerarAba();
                        return true;
                    case KeyEvent.KEYCODE_BUTTON_B: case KeyEvent.KEYCODE_ESCAPE: return voltar();
                    default: return super.onKeyDown(k, e);
                }
            }
            if (instalar) {
                int n = linhasInstalar().length;
                switch (k) {
                    case KeyEvent.KEYCODE_DPAD_UP: escolhido = (escolhido + n - 1) % n; invalidate(); return true;
                    case KeyEvent.KEYCODE_DPAD_DOWN: escolhido = (escolhido + 1) % n; invalidate(); return true;
                    case KeyEvent.KEYCODE_BUTTON_A: case KeyEvent.KEYCODE_DPAD_CENTER: case KeyEvent.KEYCODE_ENTER:
                        escolherInstalar(); return true;
                    case KeyEvent.KEYCODE_BUTTON_B: case KeyEvent.KEYCODE_ESCAPE: return voltar();
                    default: return super.onKeyDown(k, e);
                }
            }
            if (telaOp) {
                int n = Opcoes.PROPORCOES.length + 1;
                switch (k) {
                    case KeyEvent.KEYCODE_DPAD_UP: escolhido = (escolhido + n - 1) % n; invalidate(); return true;
                    case KeyEvent.KEYCODE_DPAD_DOWN: escolhido = (escolhido + 1) % n; invalidate(); return true;
                    case KeyEvent.KEYCODE_BUTTON_A: case KeyEvent.KEYCODE_DPAD_CENTER: case KeyEvent.KEYCODE_ENTER:
                        escolherProporcao(); return true;
                    case KeyEvent.KEYCODE_BUTTON_B: case KeyEvent.KEYCODE_ESCAPE: return voltar();
                    default: return super.onKeyDown(k, e);
                }
            }
            if (mods) {
                int n = listaMods.size() + 3;
                switch (k) {
                    case KeyEvent.KEYCODE_DPAD_UP: escolhido = (escolhido + n - 1) % n; seguirM = true; invalidate(); return true;
                    case KeyEvent.KEYCODE_DPAD_DOWN: escolhido = (escolhido + 1) % n; seguirM = true; invalidate(); return true;
                    case KeyEvent.KEYCODE_BUTTON_A: case KeyEvent.KEYCODE_DPAD_CENTER: case KeyEvent.KEYCODE_ENTER:
                        escolherMod(); return true;
                    case KeyEvent.KEYCODE_BUTTON_B: case KeyEvent.KEYCODE_ESCAPE: return voltar();
                    default: return super.onKeyDown(k, e);
                }
            }
            if (idiomas) {
                int n = Idioma.OPCOES.length;
                switch (k) {
                    case KeyEvent.KEYCODE_DPAD_UP: escolhido = (escolhido + n - 1) % n; invalidate(); return true;
                    case KeyEvent.KEYCODE_DPAD_DOWN: escolhido = (escolhido + 1) % n; invalidate(); return true;
                    case KeyEvent.KEYCODE_BUTTON_A: case KeyEvent.KEYCODE_DPAD_CENTER: case KeyEvent.KEYCODE_ENTER:
                        escolherIdioma(); return true;
                    case KeyEvent.KEYCODE_BUTTON_B: case KeyEvent.KEYCODE_ESCAPE: return voltar();
                    default: return super.onKeyDown(k, e);
                }
            }
            switch (k) {
                case KeyEvent.KEYCODE_DPAD_LEFT:
                    andar(-1);
                    return true;
                case KeyEvent.KEYCODE_DPAD_RIGHT:
                    andar(1);
                    return true;
                case KeyEvent.KEYCODE_DPAD_DOWN:
                    if (indice(ALTO, foco) >= 0) focar(F_JOGAR);
                    return true;
                case KeyEvent.KEYCODE_DPAD_UP:
                    if (indice(BAIXO, foco) >= 0) focar(jogo);
                    return true;
                case KeyEvent.KEYCODE_BUTTON_A: case KeyEvent.KEYCODE_DPAD_CENTER: case KeyEvent.KEYCODE_ENTER:
                    acionar(foco);
                    return true;
                case KeyEvent.KEYCODE_BUTTON_B: case KeyEvent.KEYCODE_ESCAPE:
                    act.voltarDoSistema();
                    return true;
                default:
                    return super.onKeyDown(k, e);
            }
        }
    }

    // seta circular (atualizar): arco de 300° aberto em cima à direita, a ponta cheia no fim do arco, no alto,
    // apontando no sentido horário para a abertura
    static void setaCircular(Canvas c, float cx, float cy, float k, Paint traco) {
        float r = 8.5f * k;
        c.drawArc(new RectF(cx - r, cy - r, cx + r, cy + r), -30, 300, false, traco);
        float ex = cx, ey = cy - r; // fim do arco (-90°): a tangente horária aponta para a direita
        Path p = new Path();
        p.moveTo(ex + 5f * k, ey);
        p.lineTo(ex - 1f * k, ey - 4.2f * k);
        p.lineTo(ex - 1f * k, ey + 4.2f * k);
        p.close();
        Paint f = new Paint(Paint.ANTI_ALIAS_FLAG);
        f.setColor(traco.getColor());
        c.drawPath(p, f);
    }
}

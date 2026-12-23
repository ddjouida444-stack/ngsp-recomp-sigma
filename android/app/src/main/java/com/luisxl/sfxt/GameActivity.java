package com.luisxl.sfxt;

import android.app.Activity;
import android.content.Intent;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.RectF;
import android.media.AudioAttributes;
import android.media.MediaPlayer;
import android.media.RingtoneManager;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.os.Process;
import android.util.Log;
import android.view.InputDevice;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.View;
import android.view.WindowInsets;
import android.view.WindowInsetsController;
import android.view.WindowManager;
import android.widget.FrameLayout;
import android.widget.Toast;

import java.io.File;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.StandardCopyOption;
import java.util.ArrayList;
import java.util.List;

// O jogo: SurfaceView com o Vulkan do vitart e os controles por cima. Roda no processo ":jogo" porque o LoadExec
// do Vita troca o processo inteiro, como no console.
public final class GameActivity extends Activity implements SurfaceHolder.Callback, ControlesView.Saida {
    static final String EXTRA_PRINCIPAL = "principal"; // biblioteca do módulo principal (libvt_eboot.so...)
    static final String PREVIA = "previa"; // no lugar da biblioteca: só os controles, para arrumar antes de jogar

    static native void nativeSetenv(String k, String v);

    // o vitart apresentou ~10 s de jogo: o driver em teste serve (vt::droid::session_ready, thread do jogo)
    @SuppressWarnings("unused")
    static void sessaoPronta(String nada) {
        GameActivity a = ativa;
        if (a != null) Drivers.sessaoPronta(a.getApplicationContext());
    }
    static native void nativeStart(String[] args, String cwd);
    static native void nativeSurface(Object surface);
    static native void nativeSurfaceSize(int w, int h);
    static native void nativeVisible(boolean on);
    static native void nativeLog(String s); // linha no vitart.log (eventos do Android)
    static native void nativeRefreshRate(int hz);
    static native void nativePad(int buttons, int lx, int ly, int rx, int ry, int active);
    static native void nativeTouch(boolean down, float nx, float ny);
    static native void nativeKey(int vk, boolean down);
    static native boolean nativeTrophyTouch(int x, int y);
    static native void nativeGraficos(int escala, int ampliacao); // ampliação: 0 desativada, 1 pixel, 2 FSR
    static native void nativeMenuGraficos(); // abre o menu de opções gráficas dentro do jogo
    static native void nativeSetCheats(int mask); // PCSE00021 v1.00 cheats (bit0=HP, bit1=Ki, bit2=Essence)
    static void aplicarCheats(int mask) {
        try { nativeSetCheats(mask); } catch (Throwable ignored) {}
    }
    static native void nativeMenuToque(int item, int acao); // toque no painel: item e -1/+1 (setas) ou 0 (nome)
    static native float[] nativeMenuRetangulo(); // painel aberto: [x, y, largura, altura] em frações da tela
    // geometria do último painel desenhado (renderMenu): largura, altura, topo dos itens, altura da linha, itens,
    // x da seta da esquerda, x da seta da direita
    static volatile int[] menuGeometria;
    static native void nativeTrophyTop(float frac);
    static native int nativeContexto();
    static native String nativeArabicText(); // contexto dos controles: -1 desconhecido, 0 menu, 1 seleção, 2 luta
    static native float[] nativeMonitor(); // [ligado, quadros na tela/s, pior intervalo ms, quadros do jogo/s]
    static native int[] nativeShaders();   // compilação antes do jogo: [feitos, total, compilando]

    // ControlesView consulta algumas vezes por segundo; sem a biblioteca (prévia do lançador) = desconhecido
    static int contexto() {
        try { return nativeContexto(); } catch (Throwable t) { return -1; }
    }

    // onde acabam os controles do alto (fração da altura): o aviso de troféu desce para baixo deles (e o monitor)
    static void topoLivreTrofeu(float frac) {
        GameActivity a = ativa;
        if (a != null && a.monitor != null) a.monitor.topo(frac * a.getWindow().getDecorView().getHeight());
        try {
            nativeTrophyTop(frac);
        } catch (UnsatisfiedLinkError e) {
            // prévia dos controles: sem o jogo carregado
        }
    }

    static boolean tocarTrofeu(float x, float y) {
        try {
            return nativeTrophyTouch(Math.round(x), Math.round(y));
        } catch (UnsatisfiedLinkError e) {
            return false;
        }
    }

    private static GameActivity ativa;
    private boolean bloqueado; // tela de bloqueio no lugar do jogo: a biblioteca nativa não foi carregada
    private ControlesView controles;
    private Monitor.MonitorView monitor;
    private Drivers.Driver driverDoJogo; // o driver Vulkan pedido ao shim (null = o do sistema), para o cabeçalho do log
    private final Handler ui = new Handler(Looper.getMainLooper());

    // o que a tela e o controle físico pedem, somados em enviar()
    private int telaBotoes, telaLx = 128, telaLy = 128, telaRx = 128, telaRy = 128;
    private int fisBotoes;
    private float fisLx, fisLy, fisRx, fisRy, fisL2, fisR2;
    private int hatBotoes;

    // Online na mesma rede: a busca de salas sai e chega em broadcast UDP (hle_np.cpp, C_LAN_BUSCA); vários celulares
    // (Samsung entre eles) descartam broadcast do Wi-Fi para economizar bateria se ninguém segura esta trava.
    private android.net.wifi.WifiManager.MulticastLock travaRede;

    @Override
    protected void onDestroy() {
        if (travaRede != null && travaRede.isHeld()) travaRede.release();
        if (monitor != null) monitor.parar();
        pararDeOuvir();
        super.onDestroy();
    }

    @Override
    protected void onCreate(Bundle b) {
        super.onCreate(b);
        try {
            android.net.wifi.WifiManager wm = (android.net.wifi.WifiManager) getApplicationContext().getSystemService(WIFI_SERVICE);
            if (wm != null) {
                travaRede = wm.createMulticastLock("sfxt-online");
                travaRede.setReferenceCounted(false);
                travaRede.acquire();
            }
        } catch (Exception ignorada) {
            // sem a trava: a busca na rede local pode não chegar neste aparelho
        }
        // SFxT: sem o lançador, a permissão de arquivos é pedida aqui (a pasta do jogo fica no armazenamento comum)
        if (Build.VERSION.SDK_INT >= 30 && !android.os.Environment.isExternalStorageManager()) {
            try {
                startActivity(new Intent(android.provider.Settings.ACTION_MANAGE_APP_ALL_FILES_ACCESS_PERMISSION,
                        android.net.Uri.parse("package:" + getPackageName())));
            } catch (Exception e) {
                startActivity(new Intent(android.provider.Settings.ACTION_MANAGE_ALL_FILES_ACCESS_PERMISSION));
            }
            Toast.makeText(this, "Permita o acesso a todos os arquivos e abra o jogo de novo", Toast.LENGTH_LONG).show();
            finish();
            return;
        }
        ativa = this;
        // confere a instalação antes de carregar o jogo
        if (!Seguranca.integro(this)) { bloqueado = true; mostrarAdulterado(); return; }
        // driver Vulkan: o libvulkan.so do APK (runtime/vkshim) lê isto no próprio carregamento, que é o do vitart
        // (Drivers.paraJogo; a abertura conta para o teste de um driver novo)
        try {
            Drivers.Driver d = Drivers.paraJogo(this);
            driverDoJogo = d;
            if (d != null) Drivers.jogoIniciando(this, d.pasta);
            android.system.Os.setenv("VITART_VK_LIBDIR", getApplicationInfo().nativeLibraryDir + "/", true);
            android.system.Os.setenv("VITART_VK_DRIVER_DIR", d != null ? new File(Drivers.base(this), d.pasta).getPath() + "/" : "", true);
            android.system.Os.setenv("VITART_VK_DRIVER", d != null ? d.biblioteca : "", true);
        } catch (Exception ignorada) {
            // sem as variáveis o shim usa o driver do aparelho
        }
        System.loadLibrary("vitart");
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        if (Build.VERSION.SDK_INT >= 28) {
            WindowManager.LayoutParams lp = getWindow().getAttributes();
            lp.layoutInDisplayCutoutMode = WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_SHORT_EDGES;
            getWindow().setAttributes(lp);
        }
        FrameLayout raiz = new FrameLayout(this);
        String principal = getIntent().getStringExtra(EXTRA_PRINCIPAL);
        boolean previa = PREVIA.equals(principal);
        if (Build.VERSION.SDK_INT >= 33) // o voltar pelo sistema novo: mesmo tratamento do onBackPressed
            getOnBackInvokedDispatcher().registerOnBackInvokedCallback(android.window.OnBackInvokedDispatcher.PRIORITY_DEFAULT, this::voltarDoSistema);
        Pastas.carregar(this);
        File pasta = Pastas.raiz();
        Fundo fundo = previa ? new Fundo(this) : null;
        if (previa) raiz.addView(fundo);
        else {
            SurfaceView sv = new SurfaceView(this);
            sv.getHolder().addCallback(this);
            raiz.addView(sv);
        }
        controles = new ControlesView(this, this);
        Estilo.carregar(this);
        controles.previa(previa);
        if (fundo != null) controles.fundoPrevia(fundo.img);
        raiz.addView(controles);
        if (!previa) {
            monitor = new Monitor.MonitorView(this);
            final ControlesView cv = controles;
            monitor.menuAberto = () -> cv.menuAberto() || nativeMenuRetangulo() != null;
            raiz.addView(monitor);
            raiz.addView(new Monitor.CompilandoView(this));
        }
        raiz.addView(new ArabicTextOverlay(this), ArabicTextOverlay.params());
        setContentView(raiz);
        LauncherActivity.semEscuroForcado(this);
        telaCheia();
        nativeRefreshRate(Math.round(getWindowManager().getDefaultDisplay().getRefreshRate()));
        if (!previa) {
            ouvirEventos();
            iniciar(pasta, principal);
        }
    }

    // Cabeçalho do vitart.log: o aparelho, o Android, a GPU e o driver pedido, uma linha por assunto ("\n" entre elas).
    // Cada parte em try próprio: um dado que o fabricante esconde não pode derrubar o resto (nem o jogo).
    private String infoDoAparelho(File raiz) {
        List<String> l = new ArrayList<>();
        try {
            android.content.pm.PackageInfo pi = getPackageManager().getPackageInfo(getPackageName(), 0);
            long cod = Build.VERSION.SDK_INT >= 28 ? pi.getLongVersionCode() : pi.versionCode;
            l.add("app: versão " + pi.versionName + " (" + cod + ")");
        } catch (Exception e) { l.add("app: ?"); }
        l.add("aparelho: " + Build.MANUFACTURER + " " + Build.MODEL + " (" + Build.DEVICE + ", " + Build.PRODUCT + ")");
        l.add("Android: " + Build.VERSION.RELEASE + " (SDK " + Build.VERSION.SDK_INT + "), build " + Build.DISPLAY
                + (Build.VERSION.SDK_INT >= 23 ? ", patch de segurança " + Build.VERSION.SECURITY_PATCH : ""));
        String soc = Build.VERSION.SDK_INT >= 31 ? Build.SOC_MANUFACTURER + " " + Build.SOC_MODEL + " | " : "";
        l.add("SoC: " + soc + "hardware " + Build.HARDWARE + ", placa " + Build.BOARD);
        try {
            int n = Runtime.getRuntime().availableProcessors();
            java.util.TreeSet<Integer> mhz = new java.util.TreeSet<>();
            for (int i = 0; i < n; i++) {
                File f = new File("/sys/devices/system/cpu/cpu" + i + "/cpufreq/cpuinfo_max_freq");
                if (f.canRead()) mhz.add(Integer.parseInt(new String(Files.readAllBytes(f.toPath())).trim()) / 1000);
            }
            StringBuilder b = new StringBuilder();
            for (int m : mhz) b.append(b.length() == 0 ? "" : " / ").append(String.format(java.util.Locale.US, "%.2f", m / 1000.0));
            l.add("CPU: " + n + " núcleos, ABI " + Build.SUPPORTED_ABIS[0] + (b.length() > 0 ? ", máx " + b + " GHz" : ""));
        } catch (Exception e) { l.add("CPU: " + Runtime.getRuntime().availableProcessors() + " núcleos"); }
        try {
            android.app.ActivityManager am = (android.app.ActivityManager) getSystemService(ACTIVITY_SERVICE);
            android.app.ActivityManager.MemoryInfo mi = new android.app.ActivityManager.MemoryInfo();
            am.getMemoryInfo(mi);
            l.add(String.format(java.util.Locale.US, "memória: %.1f GB, livre %.1f GB%s, limite do app %d MB", mi.totalMem / 1073741824.0,
                    mi.availMem / 1073741824.0, mi.lowMemory ? " (POUCA MEMÓRIA)" : "", am.getLargeMemoryClass()));
        } catch (Exception e) { l.add("memória: ?"); }
        try {
            android.util.DisplayMetrics dm = new android.util.DisplayMetrics();
            getWindowManager().getDefaultDisplay().getRealMetrics(dm);
            l.add("tela: " + dm.widthPixels + "x" + dm.heightPixels + " a " + Math.round(getWindowManager().getDefaultDisplay().getRefreshRate())
                    + " Hz, " + dm.densityDpi + " dpi");
        } catch (Exception e) { l.add("tela: ?"); }
        try {
            android.os.StatFs st = new android.os.StatFs(raiz.getPath());
            l.add(String.format(java.util.Locale.US, "armazenamento: %.1f GB livres de %.1f GB na pasta do jogo", st.getAvailableBytes() / 1073741824.0,
                    st.getTotalBytes() / 1073741824.0));
        } catch (Exception e) { l.add("armazenamento: ?"); }
        try {
            GpuInfo g = GpuInfo.detectar(this);
            l.add("GPU (lançador): " + g.nome + " (" + g.rotulo() + (g.origem.isEmpty() ? "" : ", pelo " + g.origem) + ")");
        } catch (Exception e) { l.add("GPU (lançador): ?"); }
        try {
            Drivers.Driver d = driverDoJogo;
            l.add("driver pedido: " + (d == null ? "o do sistema" : d.nome + " " + d.versao + " [" + d.pasta + "/" + d.biblioteca + "]")
                    + ", modo " + Drivers.modo(this) + " (o que carregou de fato: linha \"Vulkan em\" abaixo)");
        } catch (Exception e) { l.add("driver pedido: ?"); }
        try {
            l.add("idioma: lançador " + Idioma.nome(Idioma.atual(this)) + ", sistema " + java.util.Locale.getDefault().toLanguageTag());
        } catch (Exception e) { l.add("idioma: ?"); }
        try {
            android.os.PowerManager pm = (android.os.PowerManager) getSystemService(POWER_SERVICE);
            String t = Build.VERSION.SDK_INT >= 29 ? "térmico " + pm.getCurrentThermalStatus() + " (0 normal ... 6 desligando)" : "";
            android.content.Intent bat = registerReceiver(null, new android.content.IntentFilter(android.content.Intent.ACTION_BATTERY_CHANGED));
            String b = "";
            if (bat != null) {
                int nv = bat.getIntExtra(android.os.BatteryManager.EXTRA_LEVEL, -1), esc = bat.getIntExtra(android.os.BatteryManager.EXTRA_SCALE, 100);
                int temp = bat.getIntExtra(android.os.BatteryManager.EXTRA_TEMPERATURE, 0);
                boolean carga = bat.getIntExtra(android.os.BatteryManager.EXTRA_PLUGGED, 0) != 0;
                b = "bateria " + (nv * 100 / Math.max(1, esc)) + "% a " + temp / 10.0 + " °C" + (carga ? ", carregando" : "");
            }
            l.add("energia: " + b + (t.isEmpty() || b.isEmpty() ? "" : ", ") + t + (pm.isPowerSaveMode() ? ", ECONOMIA DE ENERGIA LIGADA" : ""));
        } catch (Exception e) { l.add("energia: ?"); }
        try {
            List<String> pads = new ArrayList<>();
            for (int id : InputDevice.getDeviceIds()) {
                InputDevice d = InputDevice.getDevice(id);
                if (d != null && doControle(d)) {
                    pads.add(descreverControle(d));
                    padsVistos.put(id, descreverControle(d));
                }
            }
            l.add("controles: " + (pads.isEmpty() ? "nenhum físico (só a tela)" : String.join("; ", pads)));
        } catch (Exception e) { l.add("controles: ?"); }
        return String.join("\n", l);
    }

    private static String descreverControle(InputDevice d) {
        return d.getName() + String.format(java.util.Locale.US, " (%04x:%04x)", d.getVendorId(), d.getProductId());
    }

    // Eventos no vitart.log com o mesmo relógio das linhas do jogo: o sistema pedindo memória de volta, o aparelho
    // esquentando (o Android corta a frequência: queda de FPS sem culpa do jogo) e controle ligado/desligado.
    private static void logApp(String s) {
        try { nativeLog(s); } catch (Throwable ignorada) { /* prévia: sem a biblioteca */ }
    }

    private final java.util.Map<Integer, String> padsVistos = new java.util.concurrent.ConcurrentHashMap<>();
    private android.os.PowerManager.OnThermalStatusChangedListener ouvinteTermico;
    private final android.hardware.input.InputManager.InputDeviceListener ouvinteControles =
            new android.hardware.input.InputManager.InputDeviceListener() {
                @Override public void onInputDeviceAdded(int id) {
                    InputDevice d = InputDevice.getDevice(id);
                    if (d != null && doControle(d)) {
                        padsVistos.put(id, descreverControle(d));
                        logApp("controle ligado: " + descreverControle(d));
                    }
                }
                @Override public void onInputDeviceRemoved(int id) {
                    String n = padsVistos.remove(id);
                    if (n != null) logApp("controle desligado: " + n);
                }
                @Override public void onInputDeviceChanged(int id) { }
            };

    private void ouvirEventos() {
        try {
            ((android.hardware.input.InputManager) getSystemService(INPUT_SERVICE)).registerInputDeviceListener(ouvinteControles, ui);
        } catch (Exception ignorada) { }
        if (Build.VERSION.SDK_INT >= 29) {
            try {
                ouvinteTermico = st -> {
                    final String[] nomes = {"normal", "leve", "moderado", "severo", "crítico", "emergência", "desligando"};
                    logApp("temperatura do aparelho: " + (st >= 0 && st < nomes.length ? nomes[st] : String.valueOf(st))
                            + (st >= 2 ? " (o Android reduz a velocidade da CPU/GPU)" : ""));
                };
                ((android.os.PowerManager) getSystemService(POWER_SERVICE)).addThermalStatusListener(ouvinteTermico);
            } catch (Exception ignorada) { }
        }
    }

    private void pararDeOuvir() {
        try {
            ((android.hardware.input.InputManager) getSystemService(INPUT_SERVICE)).unregisterInputDeviceListener(ouvinteControles);
        } catch (Exception ignorada) { }
        if (Build.VERSION.SDK_INT >= 29 && ouvinteTermico != null) {
            try {
                ((android.os.PowerManager) getSystemService(POWER_SERVICE)).removeThermalStatusListener(ouvinteTermico);
            } catch (Exception ignorada) { }
        }
    }

    @Override
    public void onTrimMemory(int nivel) {
        super.onTrimMemory(nivel);
        String n = nivel >= 80 ? "o app pode ser fechado" : nivel >= 60 ? "moderado" : nivel >= 40 ? "app no fundo"
                : nivel >= 20 ? "interface escondida" : nivel >= 15 ? "CRÍTICO com o jogo aberto"
                : nivel >= 10 ? "baixo com o jogo aberto" : "moderado com o jogo aberto";
        if (nivel != 20) logApp("o sistema pediu memória de volta: nível " + nivel + " (" + n + ")");
    }

    @Override
    public void onLowMemory() {
        super.onLowMemory();
        logApp("memória do aparelho esgotada (onLowMemory): o Android pode fechar o jogo");
    }

    // a mesma linha de comando do vitart.exe do PC, com a pasta copiada do PC no armazenamento do celular
    private void iniciar(File raiz, String principal) {
        String libs = getApplicationInfo().nativeLibraryDir;
        if (principal == null || principal.isEmpty()) principal = libs + "/libvt_eboot.so";
        else if (!principal.startsWith("/")) principal = libs + "/" + principal;
        File logs = new File(raiz, "logs");
        //noinspection ResultOfMethodCallIgnored
        logs.mkdirs();
        nativeSetenv("VITART_VULKAN", "1");
        nativeSetenv("VITART_INFO", infoDoAparelho(raiz)); // cabeçalho do vitart.log (core.cpp)
        nativeSetenv("VITART_LANG", String.valueOf(Idioma.atual(this))); // o idioma do lançador (jogo e troféus)
        textoDoJogo(raiz, Idioma.atual(this) == 17); // textos do jogo em pt-BR ou inglês conforme o idioma
        // o language= do ini manda no jogo (e nos menus do vitart, que vêm da tradução): segue o do lançador a cada
        // abertura, senão trocar o idioma do Android ou do lançador deixava o jogo no idioma da instalação
        Opcoes.gravar(raiz, "language", Idioma.traducao(Idioma.atual(this)));
        nativeSetenv("VITART_SPV_DIR", new File(raiz, "shaders").getPath());
        listasDeShaders(logs);
        limitesDoPack(); // antes do vitart_env.txt: ele pode mudar
        // diagnóstico: <pasta>/vitart_env.txt com CHAVE=valor por linha (as variáveis VITART_* do PC)
        File env = new File(raiz, "vitart_env.txt");
        if (env.isFile()) {
            try {
                for (String l : java.nio.file.Files.readAllLines(env.toPath())) {
                    int eq = l.indexOf('=');
                    if (eq > 0 && !l.startsWith("#")) nativeSetenv(l.substring(0, eq).trim(), l.substring(eq + 1).trim());
                }
            } catch (Exception ignorada) {
                // arquivo ilegível: segue sem
            }
        }
        List<String> a = new ArrayList<>();
        a.add("--app"); a.add(new File(raiz, "game/PCSE00021").getPath());
        a.add("--data"); a.add(new File(raiz, "data").getPath());
        a.add("--hle-vars"); a.add(extrair("link.hlevars.txt").getPath());
        a.add("--log"); a.add(new File(logs, "vitart.log").getPath());
        a.add(principal);
        a.add(libs + "/libvt_libc.so");
        a.add(libs + "/libvt_libfios2.so");
        a.add(libs + "/libvt_libult.so");
        nativeStart(a.toArray(new String[0]), getFilesDir().getPath());
    }

    // Pipelines para compilar antes do jogo: a lista do APK (vk_semente_*.bin, juntada de aparelhos de teste) vai para a
    // pasta do jogo nativo, que a lê junto com a deste aparelho (gxm_vk.cpp, pre::comeca). A deste aparelho é copiada
    // para <pasta>/logs, onde dá para juntá-la à lista do APK seguinte.
    private void listasDeShaders(File logs) {
        for (String n : new String[]{"vk_semente_shaders.bin", "vk_semente_pipelines.bin"}) {
            File f = new File(getFilesDir(), n);
            try (InputStream in = getAssets().open(n); FileOutputStream out = new FileOutputStream(f)) {
                byte[] buf = new byte[65536];
                int k;
                while ((k = in.read(buf)) > 0) out.write(buf, 0, k);
            } catch (Exception e) {
                //noinspection ResultOfMethodCallIgnored
                f.delete(); // o APK não traz a lista
            }
        }
        for (String n : new String[]{"vk_shaders.bin", "vk_pipelines.bin"}) {
            File f = new File(getFilesDir(), n);
            if (!f.isFile()) continue;
            try {
                Files.copy(f.toPath(), new File(logs, n).toPath(), StandardCopyOption.REPLACE_EXISTING);
            } catch (Exception ignorada) {
                // sem a cópia: só não dá para juntar à lista do APK
            }
        }
    }

    // o link.hlevars.txt vai no APK (casa com as bibliotecas desta versão)
    private File extrair(String nome) {
        File f = new File(getFilesDir(), nome);
        try (InputStream in = getAssets().open(nome); FileOutputStream out = new FileOutputStream(f)) {
            byte[] buf = new byte[16384];
            int n;
            while ((n = in.read(buf)) > 0) out.write(buf, 0, n);
        } catch (Exception e) {
            Toast.makeText(this, Tr.t("Falta ") + nome + Tr.t(" no APK"), Toast.LENGTH_LONG).show();
        }
        return f;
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
                    | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
                    | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION);
        }
    }

    @Override
    public void onWindowFocusChanged(boolean foco) {
        super.onWindowFocusChanged(foco);
        if (foco) telaCheia();
    }

    @Override
    protected void onResume() {
        super.onResume();
        if (!bloqueado) nativeVisible(true);
    }

    @Override
    protected void onPause() {
        if (!bloqueado) nativeVisible(false);
        super.onPause();
    }

    // ---------------------------------------------------------------- superfície
    @Override
    public void surfaceCreated(SurfaceHolder h) { nativeSurface(h.getSurface()); }

    @Override
    public void surfaceChanged(SurfaceHolder h, int f, int w, int hh) { nativeSurfaceSize(w, hh); }

    @Override
    public void surfaceDestroyed(SurfaceHolder h) { nativeSurface(null); } // espera o Vulkan soltar

    // ---------------------------------------------------------------- controles da tela
    @Override
    public void controles(int botoes, int lx, int ly, int rx, int ry) {
        telaBotoes = botoes; telaLx = lx; telaLy = ly; telaRx = rx; telaRy = ry;
        enviar(0);
    }

    @Override
    public void toque(boolean dedo, float nx, float ny) { nativeTouch(dedo, nx, ny); }

    // O pack de texturas HD na medida do aparelho (hle_gxm.cpp: VITART_TEXPACK_MAX, VITART_TEXPACK_MB). Cada PNG do
    // pack vira RGBA8 na CPU e na GPU: até 4 GB de RAM, no máximo 1024 px e 384 MB; até 6 GB, 2048 px e 640 MB; até 8 GB,
    // 1024 MB; acima, o do PC (1,5 GB). Mali e PowerVR (menos banda de memória) ficam em no máximo 2048 px.
    private void limitesDoPack() {
        long ram = 0;
        try {
            android.app.ActivityManager am = (android.app.ActivityManager) getSystemService(ACTIVITY_SERVICE);
            android.app.ActivityManager.MemoryInfo mi = new android.app.ActivityManager.MemoryInfo();
            am.getMemoryInfo(mi);
            ram = mi.totalMem;
        } catch (Exception ignorada) {
            // sem a conta: os limites do meio
        }
        long gb = ram >> 30;
        int lado, mb;
        if (ram == 0 || gb < 5) { lado = 1024; mb = 384; }
        else if (gb < 7) { lado = 2048; mb = 640; }
        else if (gb < 9) { lado = 0; mb = 1024; }
        else { lado = 0; mb = 1536; }
        try {
            GpuInfo g = GpuInfo.detectar(this);
            if ((g.familia.mali() || g.familia == GpuInfo.Familia.POWERVR) && (lado == 0 || lado > 2048)) lado = 2048;
        } catch (Exception ignorada) {
            // GPU desconhecida: fica o da RAM
        }
        nativeSetenv("VITART_TEXPACK_MAX", String.valueOf(lado));
        nativeSetenv("VITART_TEXPACK_MB", String.valueOf(mb));
        android.util.Log.i("vitart", "pack HD: " + gb + " GB de RAM -> lado máximo " + (lado == 0 ? "o do PNG" : lado + " px") + ", " + mb + " MB");
    }

    // chamado pelo vitart (jni.cpp, "Quit to Desktop" do menu de pausa): volta ao lançador
    @SuppressWarnings("unused")
    static void sairDoJogo(String ignorado) {
        GameActivity a = ativa;
        if (a != null) a.ui.post(a::voltarAoLancador);
    }

    // "Fechar o jogo" do menu ≡: fecha tudo
    @Override
    public void sair() {
        finishAndRemoveTask();
        Process.killProcess(Process.myPid());
    }

    // O jogo e a prévia abrem numa tarefa nova (que fecha a do lançador): sem reabrir o lançador, sair caía na tela
    // inicial do Android. Abre o lançador (sem a abertura de novo) e mata este processo; o do lançador é outro.
    @Override
    public void voltarAoLancador() {
        try {
            Intent i = new Intent(this, LauncherActivity.class);
            i.putExtra(LauncherActivity.EXTRA_SEM_ABERTURA, true);
            i.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_CLEAR_TASK);
            startActivity(i);
            overridePendingTransition(android.R.anim.fade_in, android.R.anim.fade_out);
        } catch (Exception e) {
            android.util.Log.w("vitart", "não reabriu o lançador", e);
        }
        finish();
        ui.postDelayed(() -> Process.killProcess(Process.myPid()), 300);
    }

    @Override
    public void onBackPressed() {
        voltarDoSistema();
    }

    // o voltar do sistema sai do modo de mudar posições e fecha o menu do ≡; fora disso, no jogo não fecha nada
    // sem querer (use o menu do ≡); na prévia, volta ao lançador
    private void voltarDoSistema() {
        if (controles != null && controles.voltar()) return;
        if (PREVIA.equals(getIntent().getStringExtra(EXTRA_PRINCIPAL))) voltarAoLancador();
    }

    // fundo da prévia: a arte-chave do jogo escurecida, ou pedra
    private static final class Fundo extends View {
        private Bitmap img;

        Fundo(android.content.Context c) {
            super(c);
            File f = new File(Pastas.raiz(), "data/ui-arte/chave.jpg");
            if (f.isFile()) {
                BitmapFactory.Options op = new BitmapFactory.Options();
                op.inSampleSize = 2;
                img = BitmapFactory.decodeFile(f.getPath(), op);
            }
        }

        @Override
        protected void onDraw(Canvas c) {
            Paint p = new Paint(Paint.FILTER_BITMAP_FLAG);
            if (img != null) {
                c.drawBitmap(img, null, new RectF(0, 0, getWidth(), getHeight()), p);
            } else {
                p.setShader(new android.graphics.LinearGradient(0, 0, getWidth(), getHeight(), 0xFF0B0B10, 0xFF2A0D08,
                        android.graphics.Shader.TileMode.CLAMP));
                c.drawRect(0, 0, getWidth(), getHeight(), p);
            }
            Paint v = new Paint();
            v.setColor(0x66000000);
            c.drawRect(0, 0, getWidth(), getHeight(), v);
        }
    }

    // botões somados; analógico: o mais inclinado entre a tela e o controle
    private void enviar(int ativo) {
        int b = telaBotoes | fisBotoes | hatBotoes;
        if (fisL2 > 0.5f) b |= ControlesView.L2;
        if (fisR2 > 0.5f) b |= ControlesView.R2;
        int lx = telaLx, ly = telaLy, rx = telaRx, ry = telaRy;
        if (Math.hypot(fisLx, fisLy) * 127 > Math.hypot(lx - 128, ly - 128)) {
            lx = eixo(fisLx); ly = eixo(fisLy);
        }
        if (Math.hypot(fisRx, fisRy) * 127 > Math.hypot(rx - 128, ry - 128)) {
            rx = eixo(fisRx); ry = eixo(fisRy);
        }
        nativePad(b, lx, ly, rx, ry, ativo);
    }

    private static int eixo(float v) { return Math.max(0, Math.min(255, Math.round(128 + v * 127))); }

    // ---------------------------------------------------------------- controle físico
    private static boolean doControle(InputDevice d) {
        if (d == null) return false;
        int s = d.getSources();
        return (s & InputDevice.SOURCE_GAMEPAD) == InputDevice.SOURCE_GAMEPAD
                || (s & InputDevice.SOURCE_JOYSTICK) == InputDevice.SOURCE_JOYSTICK;
    }

    private static int botaoDoControle(int k) {
        switch (k) {
            case KeyEvent.KEYCODE_BUTTON_A: return ControlesView.CRUZ;
            case KeyEvent.KEYCODE_BUTTON_B: return ControlesView.CIRCULO;
            case KeyEvent.KEYCODE_BUTTON_X: return ControlesView.QUADRADO;
            case KeyEvent.KEYCODE_BUTTON_Y: return ControlesView.TRIANGULO;
            case KeyEvent.KEYCODE_BUTTON_L1: return ControlesView.L1;
            case KeyEvent.KEYCODE_BUTTON_R1: return ControlesView.R1;
            case KeyEvent.KEYCODE_BUTTON_L2: return ControlesView.L2;
            case KeyEvent.KEYCODE_BUTTON_R2: return ControlesView.R2;
            case KeyEvent.KEYCODE_BUTTON_THUMBL: return ControlesView.L3;
            case KeyEvent.KEYCODE_BUTTON_THUMBR: return ControlesView.R3;
            case KeyEvent.KEYCODE_BUTTON_START: return ControlesView.START;
            case KeyEvent.KEYCODE_BUTTON_SELECT: return ControlesView.SELECT;
            case KeyEvent.KEYCODE_DPAD_UP: return ControlesView.CIMA;
            case KeyEvent.KEYCODE_DPAD_DOWN: return ControlesView.BAIXO;
            case KeyEvent.KEYCODE_DPAD_LEFT: return ControlesView.ESQUERDA;
            case KeyEvent.KEYCODE_DPAD_RIGHT: return ControlesView.DIREITA;
            default: return 0;
        }
    }

    // teclado físico nos códigos VK_ do Windows, que é como o mapa de teclado do jogo está escrito
    private static int tecla(int k) {
        if (k >= KeyEvent.KEYCODE_A && k <= KeyEvent.KEYCODE_Z) return 'A' + (k - KeyEvent.KEYCODE_A);
        if (k >= KeyEvent.KEYCODE_0 && k <= KeyEvent.KEYCODE_9) return '0' + (k - KeyEvent.KEYCODE_0);
        switch (k) {
            case KeyEvent.KEYCODE_SPACE: return 0x20;
            case KeyEvent.KEYCODE_ENTER: return 0x0D;
            case KeyEvent.KEYCODE_ESCAPE: return 0x1B;
            case KeyEvent.KEYCODE_DEL: return 0x08;
            case KeyEvent.KEYCODE_TAB: return 0x09;
            case KeyEvent.KEYCODE_SHIFT_LEFT: case KeyEvent.KEYCODE_SHIFT_RIGHT: return 0x10;
            case KeyEvent.KEYCODE_CTRL_LEFT: return 0xA2;
            case KeyEvent.KEYCODE_CTRL_RIGHT: return 0xA3;
            case KeyEvent.KEYCODE_DPAD_UP: return 0x26;
            case KeyEvent.KEYCODE_DPAD_DOWN: return 0x28;
            case KeyEvent.KEYCODE_DPAD_LEFT: return 0x25;
            case KeyEvent.KEYCODE_DPAD_RIGHT: return 0x27;
            default: return 0;
        }
    }

    @Override
    public boolean dispatchKeyEvent(KeyEvent e) {
        if (bloqueado) return super.dispatchKeyEvent(e);
        int k = e.getKeyCode();
        if (k == KeyEvent.KEYCODE_VOLUME_UP || k == KeyEvent.KEYCODE_VOLUME_DOWN || k == KeyEvent.KEYCODE_VOLUME_MUTE)
            return super.dispatchKeyEvent(e);
        boolean desce = e.getAction() == KeyEvent.ACTION_DOWN;
        if (e.getAction() != KeyEvent.ACTION_DOWN && e.getAction() != KeyEvent.ACTION_UP) return super.dispatchKeyEvent(e);
        boolean doCtrl = doControle(e.getDevice()) || KeyEvent.isGamepadButton(k);
        // o menu ≡ pelo controle: Home (BUTTON_MODE) ou L3+R3 juntos abrem e fecham; com ele aberto o controle só anda nele
        if (k == KeyEvent.KEYCODE_BUTTON_MODE) {
            if (desce && e.getRepeatCount() == 0) abrirFecharMenu();
            return true;
        }
        if (doCtrl && desce && e.getRepeatCount() == 0 && (k == KeyEvent.KEYCODE_BUTTON_THUMBL || k == KeyEvent.KEYCODE_BUTTON_THUMBR)) {
            int outro = k == KeyEvent.KEYCODE_BUTTON_THUMBL ? ControlesView.R3 : ControlesView.L3;
            if ((fisBotoes & outro) != 0) { abrirFecharMenu(); return true; }
        }
        // prévia dos controles (sem jogo rodando): o ○/B ou o voltar do controle voltam ao lançador
        if (doCtrl && PREVIA.equals(getIntent().getStringExtra(EXTRA_PRINCIPAL)) && (controles == null || !controles.menuAberto())
                && (k == KeyEvent.KEYCODE_BUTTON_B || k == KeyEvent.KEYCODE_BACK)) {
            if (!desce && e.getRepeatCount() == 0) voltarDoSistema();
            return true;
        }
        if (controles != null && controles.menuAberto() && (doCtrl || ehDirecional(k))) {
            if (desce && (e.getRepeatCount() == 0 || ehDirecional(k))) controles.teclaMenu(k);
            return true;
        }
        if (doCtrl) {
            int bit = k == KeyEvent.KEYCODE_BACK ? ControlesView.SELECT : botaoDoControle(k);
            if (bit != 0) {
                fisBotoes = desce ? fisBotoes | bit : fisBotoes & ~bit;
                controles.controleFisico();
                enviar(2);
                return true;
            }
        }
        int vk = tecla(k);
        if (vk != 0) {
            nativeKey(vk, desce);
            if (vk == 0xA2 || vk == 0xA3) nativeKey(0x11, desce);
            return true;
        }
        return super.dispatchKeyEvent(e);
    }

    private static boolean ehDirecional(int k) {
        return k == KeyEvent.KEYCODE_DPAD_UP || k == KeyEvent.KEYCODE_DPAD_DOWN || k == KeyEvent.KEYCODE_DPAD_LEFT
                || k == KeyEvent.KEYCODE_DPAD_RIGHT || k == KeyEvent.KEYCODE_DPAD_CENTER || k == KeyEvent.KEYCODE_ENTER;
    }

    // abre/fecha o menu ≡ e solta o que o jogo achava que estava apertado
    private void abrirFecharMenu() {
        if (controles == null) return;
        controles.alternarMenu();
        fisBotoes = 0;
        hatBotoes = 0;
        fisLx = fisLy = fisRx = fisRy = 0;
        fisL2 = fisR2 = 0;
        enviar(2);
    }

    private int direcaoMenu; // a direção do analógico/cruz (eixos) no menu: anda uma vez por inclinação

    // eixos de um controle com o menu aberto: cruz em eixo (HAT) ou analógico esquerdo viram cima/baixo/esquerda/direita
    private void eixosNoMenu(MotionEvent e) {
        float hx = e.getAxisValue(MotionEvent.AXIS_HAT_X), hy = e.getAxisValue(MotionEvent.AXIS_HAT_Y);
        float x = e.getAxisValue(MotionEvent.AXIS_X), y = e.getAxisValue(MotionEvent.AXIS_Y);
        if (Math.abs(hx) < 0.5f && Math.abs(hy) < 0.5f) { hx = Math.abs(x) > 0.6f ? x : 0; hy = Math.abs(y) > 0.6f ? y : 0; }
        int d = Math.abs(hy) >= Math.abs(hx) ? (hy < -0.5f ? KeyEvent.KEYCODE_DPAD_UP : hy > 0.5f ? KeyEvent.KEYCODE_DPAD_DOWN : 0)
                : (hx < -0.5f ? KeyEvent.KEYCODE_DPAD_LEFT : hx > 0.5f ? KeyEvent.KEYCODE_DPAD_RIGHT : 0);
        if (d != direcaoMenu && d != 0) controles.teclaMenu(d);
        direcaoMenu = d;
    }

    // Repouso de cada eixo por aparelho (o primeiro valor visto): gatilho que descansa em -1 (Z/RZ em vários controles)
    // ou um sensor do celular que se apresenta como joystick não contam como "o controle mexeu" e não escondem os botões
    private final java.util.Map<Integer, float[]> repouso = new java.util.HashMap<>();

    private boolean mexeu(MotionEvent e) {
        int[] eixos = {MotionEvent.AXIS_X, MotionEvent.AXIS_Y, MotionEvent.AXIS_Z, MotionEvent.AXIS_RZ, MotionEvent.AXIS_LTRIGGER,
                MotionEvent.AXIS_RTRIGGER, MotionEvent.AXIS_BRAKE, MotionEvent.AXIS_GAS, MotionEvent.AXIS_HAT_X, MotionEvent.AXIS_HAT_Y};
        float[] base = repouso.get(e.getDeviceId());
        if (base == null) {
            base = new float[eixos.length];
            for (int i = 0; i < eixos.length; i++) base[i] = e.getAxisValue(eixos[i]);
            repouso.put(e.getDeviceId(), base);
            return false;
        }
        float soma = 0;
        for (int i = 0; i < eixos.length; i++) soma += Math.abs(e.getAxisValue(eixos[i]) - base[i]);
        return soma > 0.6f;
    }

    @Override
    public boolean dispatchGenericMotionEvent(MotionEvent e) {
        if (bloqueado) return super.dispatchGenericMotionEvent(e);
        if (doControle(e.getDevice()) && e.getAction() == MotionEvent.ACTION_MOVE && controles != null && controles.menuAberto()) {
            eixosNoMenu(e);
            return true;
        }
        if (doControle(e.getDevice()) && e.getAction() == MotionEvent.ACTION_MOVE) {
            InputDevice d = e.getDevice();
            fisLx = zona(e, d, MotionEvent.AXIS_X);
            fisLy = zona(e, d, MotionEvent.AXIS_Y);
            fisRx = zona(e, d, MotionEvent.AXIS_Z);
            fisRy = zona(e, d, MotionEvent.AXIS_RZ);
            fisL2 = Math.max(e.getAxisValue(MotionEvent.AXIS_LTRIGGER), e.getAxisValue(MotionEvent.AXIS_BRAKE));
            fisR2 = Math.max(e.getAxisValue(MotionEvent.AXIS_RTRIGGER), e.getAxisValue(MotionEvent.AXIS_GAS));
            float hx = e.getAxisValue(MotionEvent.AXIS_HAT_X), hy = e.getAxisValue(MotionEvent.AXIS_HAT_Y);
            hatBotoes = (hx < -0.5f ? ControlesView.ESQUERDA : 0) | (hx > 0.5f ? ControlesView.DIREITA : 0)
                    | (hy < -0.5f ? ControlesView.CIMA : 0) | (hy > 0.5f ? ControlesView.BAIXO : 0);
            if (mexeu(e)) controles.controleFisico();
            enviar(2);
            return true;
        }
        if (e.isFromSource(InputDevice.SOURCE_MOUSE)) { // botões do mouse para o mapa de teclado/mouse do jogo
            int bs = e.getButtonState();
            nativeKey(0x01, (bs & MotionEvent.BUTTON_PRIMARY) != 0);
            nativeKey(0x02, (bs & MotionEvent.BUTTON_SECONDARY) != 0);
            nativeKey(0x04, (bs & MotionEvent.BUTTON_TERTIARY) != 0);
        }
        return super.dispatchGenericMotionEvent(e);
    }

    private static float zona(MotionEvent e, InputDevice d, int eixo) {
        float v = e.getAxisValue(eixo);
        InputDevice.MotionRange r = d.getMotionRange(eixo, e.getSource());
        float z = r != null ? Math.max(r.getFlat(), 0.12f) : 0.12f;
        if (Math.abs(v) < z) return 0;
        return Math.signum(v) * (Math.abs(v) - z) / (1 - z);
    }

    // ---------------------------------------------------------------- chamado pelo vitart (jni.cpp)
    @SuppressWarnings("unused")
    static void playSound(String wav) {
        try {
            MediaPlayer mp = new MediaPlayer();
            mp.setAudioAttributes(new AudioAttributes.Builder().setUsage(AudioAttributes.USAGE_GAME).build());
            if (wav != null && !wav.isEmpty() && new File(wav).isFile()) mp.setDataSource(wav);
            else if (ativa != null)
                mp.setDataSource(ativa, RingtoneManager.getDefaultUri(RingtoneManager.TYPE_NOTIFICATION));
            mp.setOnCompletionListener(MediaPlayer::release);
            mp.prepare();
            mp.start();
        } catch (Exception ignorada) {
            // sem som de troféu não é motivo para cair
        }
    }

    @SuppressWarnings("unused")
    static void notifyText(String s) {
        GameActivity a = ativa;
        if (a != null && s != null && !s.isEmpty())
            a.ui.post(() -> Toast.makeText(a, s.replace('\n', ' '), Toast.LENGTH_LONG).show());
    }

    // Painel do menu de opções gráficas (runtime/vitart/menu_opcoes.h), igual ao do PC: caixa escura com friso
    // laranja, itens com o valor entre setas, o escolhido numa faixa laranja e a dica dele embaixo.
    // Volta [largura, altura, raio, pixels ARGB...].
    // Os textos do jogo no Android: data/eaf/ENG-pt.eaf (pt-BR) ou ENG-en.eaf (os outros idiomas), os dois com o
    // aviso de onde baixar no lugar da Loja do Menu Principal. O vitart lê data/app0/archive/ENG/ENG.eaf no lugar do
    // original, então o do idioma é copiado para lá quando muda (data/eaf/atual.txt guarda qual está).
    private static void textoDoJogo(File raiz, boolean pt) {
        File dir = new File(raiz, "data/eaf"), src = new File(dir, pt ? "ENG-pt.eaf" : "ENG-en.eaf");
        File dst = new File(raiz, "data/app0/archive/ENG/ENG.eaf"), marca = new File(dir, "atual.txt");
        if (!src.isFile()) return; // pacote antigo: fica o ENG.eaf que estiver lá
        String qual = (pt ? "pt " : "en ") + src.length() + " " + src.lastModified();
        try {
            if (dst.isFile() && marca.isFile()
                    && qual.equals(new String(Files.readAllBytes(marca.toPath()), StandardCharsets.UTF_8).trim()))
                return;
            //noinspection ResultOfMethodCallIgnored
            dst.getParentFile().mkdirs();
            File tmp = new File(dst.getPath() + ".tmp");
            Files.copy(src.toPath(), tmp.toPath(), StandardCopyOption.REPLACE_EXISTING);
            Files.move(tmp.toPath(), dst.toPath(), StandardCopyOption.REPLACE_EXISTING);
            Files.write(marca.toPath(), qual.getBytes(StandardCharsets.UTF_8));
        } catch (Exception e) {
            Log.w("vitart", "textos do jogo: " + e);
        }
    }

    // Tela vermelha em cheio com a mensagem; não entra no jogo.
    private void mostrarAdulterado() {
        android.widget.TextView tv = new android.widget.TextView(this);
        tv.setText(Seguranca.adulteradoMsg(this));
        tv.setTextColor(0xFFFFFFFF);
        tv.setBackgroundColor(0xFF2A0404);
        tv.setGravity(android.view.Gravity.CENTER);
        int pd = Math.round(28 * getResources().getDisplayMetrics().density);
        tv.setPadding(pd, pd, pd, pd);
        tv.setTextSize(20);
        setContentView(tv);
        telaCheia();
    }

    // SHA-256 do certificado que assinou este APK (maiúsculo, sem ':'), lido pelo código nativo.
    @SuppressWarnings("unused")
    static String certHash() {
        try {
            GameActivity a = ativa;
            if (a == null) return "";
            android.content.pm.SigningInfo si = a.getPackageManager()
                    .getPackageInfo(a.getPackageName(), android.content.pm.PackageManager.GET_SIGNING_CERTIFICATES)
                    .signingInfo;
            android.content.pm.Signature[] sigs = si.getApkContentsSigners();
            byte[] d = java.security.MessageDigest.getInstance("SHA-256").digest(sigs[0].toByteArray());
            StringBuilder sb = new StringBuilder(64);
            for (byte b : d) sb.append(String.format("%02X", b));
            return sb.toString();
        } catch (Exception e) {
            return "";
        }
    }

    // Faixa fixa embaixo do painel, só no Android.
    @SuppressWarnings("unused")
    // Tamanho de letra para o texto caber em max (nunca maior que tam; as traduções têm larguras bem diferentes).
    static void cabe(Paint p, String s, float max, float tam) {
        p.setTextSize(tam);
        float l = p.measureText(s);
        if (l > max && l > 0) p.setTextSize(tam * max / l);
    }

    // Quantas linhas a quebra por palavra da dica do menu usa com a letra atual.
    static int linhas(Paint p, String s, float max) {
        int n = 0;
        while (!s.isEmpty()) {
            int q = p.breakText(s, true, max, null);
            if (q < s.length()) { int sp = s.lastIndexOf(' ', q); if (sp > 0) q = sp; }
            if (q <= 0) q = 1;
            s = s.substring(q).trim();
            n++;
        }
        return n;
    }

    // Quebra o texto por palavra na largura max, até `limite` linhas (devolve o que couber). Usada pela faixa de aviso,
    // que precisa mostrar a mensagem inteira (a de adulteração é longa) em vez de cortar em duas linhas fixas.
    static java.util.List<String> quebrar(Paint p, String s, float max, int limite) {
        java.util.List<String> out = new java.util.ArrayList<>();
        s = s == null ? "" : s.trim();
        while (!s.isEmpty() && out.size() < limite) {
            int q = p.breakText(s, true, max, null);
            if (q < s.length()) { int sp = s.lastIndexOf(' ', q); if (sp > 0) q = sp; }
            if (q <= 0) q = 1;
            out.add(s.substring(0, q).trim());
            s = s.substring(q).trim();
        }
        return out;
    }

    static int[] renderMenu(String titulo, String[] nomes, String[] valores, String dica, String aviso, int sel, int alturaTela) {
        // No estilo das telas de menu do SFxT (igual ao painel do PC, trophy_banner.cpp): título grande em branco
        // com a faixa dourada embaixo, faixa dourada no item escolhido com texto escuro, valores entre setas laranja,
        // frisos finos laranja-avermelhados e a faixa de descrição embaixo.
        // escala pela altura da tela, limitada para o painel inteiro caber (com a faixa do aviso, 196 + 36 por item
        // unidades; sem o limite ele passava da tela e não aparecia)
        float k = Math.min(Math.max(0.75f, alturaTela / 544f), alturaTela * 0.94f / (196f + 36f * nomes.length));
        int w = Math.round(600 * k), pad = Math.round(22 * k), linha = Math.round(36 * k);
        int tituloH = Math.round(62 * k), dicaH = Math.round(58 * k);
        int yItens = tituloH + Math.round(10 * k);
        // Faixa de aviso de baixo: encolhe a fonte e usa quantas linhas precisar (até 4) para o texto aparecer INTEIRO
        // em qualquer resolução (antes cortava nas duas linhas fixas). Sem contexto, mostra o aviso normal.
        GameActivity ctx = ativa;
        boolean adulterado = ctx != null && !Seguranca.integro(ctx);
        String avisoTxt = ctx == null ? "" : (adulterado ? Seguranca.adulteradoMsg(ctx) : Seguranca.avisoJogo(ctx));
        avisoTxt = avisoTxt == null ? "" : avisoTxt.trim();
        float avisoMax = w - 2 * pad - 10 * k;
        Paint pa = new Paint(Paint.ANTI_ALIAS_FLAG);
        pa.setTypeface(android.graphics.Typeface.create("sans-serif", android.graphics.Typeface.BOLD));
        float avisoTam = 15.5f;
        java.util.List<String> avisoLinhas;
        for (; ; avisoTam -= 0.5f) {
            pa.setTextSize(avisoTam * k);
            avisoLinhas = quebrar(pa, avisoTxt, avisoMax, 8);
            if (avisoLinhas.size() <= 4 || avisoTam <= 10.5f) break;
        }
        if (avisoLinhas.size() > 4) avisoLinhas = avisoLinhas.subList(0, 4);
        int avisoNL = Math.max(1, avisoLinhas.size());
        int avisoH = Math.round((16f + avisoNL * avisoTam * 1.35f + 12f) * k);
        int h = yItens + linha * nomes.length + Math.round(10 * k) + dicaH + avisoH, raio = Math.round(6 * k);
        float friso = Math.max(2f, 2 * k);
        Bitmap bmp = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888);
        Canvas c = new Canvas(bmp);
        Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
        p.setShader(new android.graphics.LinearGradient(0, 0, 0, h, 0xFF0B0B10, 0xFF1C0A0A, android.graphics.Shader.TileMode.CLAMP));
        c.drawRoundRect(new RectF(0, 0, w, h), raio, raio, p);
        p.setShader(null);
        p.setColor(0xFFE2501C);
        c.drawRect(raio, 0, w - raio, friso, p);
        c.drawRect(raio, h - friso, w - raio, h, p);
        int[] ouro = {0xFFFFE27A, 0xFFF3A51C, 0xFFD9561A, 0x00D9561A};
        float[] pos = {0f, 0.45f, 0.8f, 1f};
        p.setShader(new android.graphics.LinearGradient(0, 0, w * 0.62f, 0, ouro, pos, android.graphics.Shader.TileMode.CLAMP));
        c.drawRect(0, tituloH - 12 * k, w * 0.62f, tituloH - 4 * k, p);
        int y0 = yItens + linha * sel;
        p.setShader(new android.graphics.LinearGradient(0, 0, w, 0, ouro, pos, android.graphics.Shader.TileMode.CLAMP));
        c.drawRect(0, y0 + 2 * k, w, y0 + linha - 2 * k, p);
        p.setShader(null);
        float yDica = yItens + linha * nomes.length + 10 * k;
        p.setColor(0xFFB83A18);
        c.drawRect(0, yDica, w, yDica + friso, p);
        float yAviso = h - avisoH;
        p.setColor(0xFF0D0D12);
        c.drawRect(0, yDica + friso, w, yAviso, p);
        // adulteração: faixa em vermelho forte para não se confundir com um aviso comum do app
        p.setColor(adulterado ? 0xFFFF2A1A : 0xFFE2501C);
        c.drawRect(0, yAviso, w, yAviso + friso, p);
        p.setColor(adulterado ? 0xFF3A0705 : 0xFF2A0D08);
        c.drawRect(0, yAviso + friso, w, h - friso, p);
        p.setTypeface(android.graphics.Typeface.create("sans-serif-black", android.graphics.Typeface.BOLD));
        p.setTextSize(33 * k);
        p.setColor(0xFFFFFFFF);
        Paint.FontMetrics fm = p.getFontMetrics();
        c.drawText(titulo, pad, (4 * k + tituloH - 12 * k) / 2f - (fm.ascent + fm.descent) / 2f, p);
        p.setTypeface(android.graphics.Typeface.create("sans-serif", android.graphics.Typeface.BOLD));
        p.setTextSize(22 * k);
        fm = p.getFontMetrics();
        float xa = w / 2f + 40 * k, xb = w - pad;
        for (int i = 0; i < nomes.length; i++) {
            boolean s_ = i == sel;
            float base = yItens + linha * i + linha / 2f - (fm.ascent + fm.descent) / 2f;
            p.setColor(s_ ? 0xFF180E06 : 0xFFFFFFFF);
            p.setTextAlign(Paint.Align.LEFT);
            cabe(p, nomes[i], xa - 10 * k - pad, 22 * k);
            c.drawText(nomes[i], pad, base, p);
            p.setTextSize(22 * k);
            if (valores[i] == null || valores[i].isEmpty()) continue;
            p.setColor(s_ ? 0xFF962800 : 0xFFFF781E);
            c.drawText("◀", xa, base, p);
            p.setTextAlign(Paint.Align.RIGHT);
            c.drawText("▶", xb, base, p);
            p.setColor(s_ ? 0xFF180E06 : 0xFFFFFFFF);
            p.setTextAlign(Paint.Align.CENTER);
            cabe(p, valores[i], xb - xa - 52 * k, 22 * k);
            c.drawText(valores[i], (xa + xb) / 2f, base, p);
            p.setTextSize(22 * k);
        }
        p.setTextAlign(Paint.Align.LEFT);
        p.setTypeface(android.graphics.Typeface.create("sans-serif", android.graphics.Typeface.NORMAL));
        p.setColor(0xFFEBEBF0);
        float max = w - 2 * pad - 10 * k, yy = yDica + friso + 24 * k;
        String resto = dica == null ? "" : dica.trim();
        float tam = 15.5f;
        for (; tam > 12.5f; tam -= 0.5f) { p.setTextSize(tam * k); if (linhas(p, resto, max) <= 2) break; }
        p.setTextSize(tam * k);
        for (int l = 0; l < 2 && !resto.isEmpty(); l++) {
            int n = p.breakText(resto, true, max, null);
            if (n < resto.length()) { int sp = resto.lastIndexOf(' ', n); if (sp > 0) n = sp; }
            c.drawText(resto.substring(0, n).trim(), pad + 10 * k, yy, p);
            resto = resto.substring(n).trim();
            yy += 19 * k;
        }
        pa.setColor(adulterado ? 0xFFFFE24A : 0xFFFFC94A);
        pa.setTextSize(avisoTam * k);
        float stepA = avisoTam * 1.35f * k;
        yy = yAviso + friso + (avisoTam * 1.15f + 7f) * k;
        for (String ln : avisoLinhas) { c.drawText(ln, pad + 10 * k, yy, pa); yy += stepA; }
        menuGeometria = new int[]{w, h, yItens, linha, nomes.length, Math.round(xa - 12 * k), Math.round(xb + 4 * k)};
        int[] out = new int[3 + w * h];
        out[0] = w; out[1] = h; out[2] = raio;
        bmp.getPixels(out, 3, w, 0, 0, w, h);
        bmp.recycle();
        return out;
    }

    // Aviso de troféu no tema do SFxT (o mesmo do PC, trophy_banner.cpp): faixa inclinada de jogo de luta, preto puxando
    // para o vinho com riscos diagonais, friso laranja em cima e na cor do nível embaixo, barra inclinada na cor do nível,
    // ícone emoldurado, "TROFÉU DESBLOQUEADO" em itálico sobre a faixa dourada, o nível à direita e o nome grande.
    // Aberto (tocaram no aviso): a descrição embaixo, em até 3 linhas. Volta [largura, altura, raio, pixels ARGB...];
    // raio = metade da altura: o renderizador usa os trechos de cada linha (a inclinação) em todas.
    @SuppressWarnings("unused")
    static int[] renderTrophy(byte[] icone, char nivel, String nome, String detalhe, int alturaTela) {
        float k = Math.max(0.75f, alturaTela / 544f);
        int w = Math.round(430 * k), hBase = Math.round(74 * k), inc = Math.round(18 * k), ic = Math.round(52 * k);
        java.util.List<String> linhas = new java.util.ArrayList<>();
        Paint pd = new Paint(Paint.ANTI_ALIAS_FLAG);
        pd.setTypeface(android.graphics.Typeface.create("sans-serif", android.graphics.Typeface.NORMAL));
        pd.setTextSize(13f * k);
        if (detalhe != null && !detalhe.isEmpty()) {
            float max = w - inc - 40 * k;
            String resto = detalhe.trim();
            while (!resto.isEmpty() && linhas.size() < 3) {
                int n = pd.breakText(resto, true, max, null);
                if (n < resto.length()) { int sp = resto.lastIndexOf(' ', n); if (sp > 0) n = sp; }
                String l = resto.substring(0, n).trim();
                resto = resto.substring(n).trim();
                if (linhas.size() == 2 && !resto.isEmpty()) l = l + "…";
                linhas.add(l);
            }
        }
        int h = hBase + (linhas.isEmpty() ? 0 : Math.round(linhas.size() * 17 * k + 10 * k));
        h &= ~1; // par: com raio = h/2 não sobra linha do meio copiada inteira
        final int H = h;
        int cor;
        switch (nivel) {
            case 'P': cor = 0xFF9FC6F0; break;
            case 'G': cor = 0xFFF0C24A; break;
            case 'S': cor = 0xFFC9CED6; break;
            default: cor = 0xFFD6884A;
        }
        Bitmap bmp = Bitmap.createBitmap(w, H, Bitmap.Config.ARGB_8888);
        Canvas c = new Canvas(bmp);
        Paint p = new Paint(Paint.ANTI_ALIAS_FLAG | Paint.FILTER_BITMAP_FLAG);
        // forma inclinada: a borda esquerda desce da direita para a esquerda, a direita idem
        android.graphics.Path forma = new android.graphics.Path();
        forma.moveTo(inc, 0); forma.lineTo(w, 0); forma.lineTo(w - inc, H); forma.lineTo(0, H); forma.close();
        c.save();
        c.clipPath(forma);
        p.setShader(new android.graphics.LinearGradient(0, 0, w, H, 0xFF0B0B10, 0xFF2A0D08, android.graphics.Shader.TileMode.CLAMP));
        c.drawRect(0, 0, w, H, p);
        p.setShader(null);
        // riscos diagonais de velocidade, mais fortes à direita
        Paint risco = new Paint(Paint.ANTI_ALIAS_FLAG);
        risco.setStrokeWidth(3 * k);
        for (float x = w * 0.5f; x < w + H; x += 46 * k) {
            float f = Math.min(1f, (x - w * 0.5f) / (w * 0.5f));
            risco.setColor(((int) (0x55 * f) << 24) | 0x5A1A0C);
            c.drawLine(x, 0, x - H, H, risco);
        }
        float friso = Math.max(2f, 2 * k);
        p.setColor(0xFFE2501C);
        c.drawRect(0, 0, w, friso, p);
        p.setColor(cor);
        c.drawRect(0, H - friso, w, H, p);
        // barra inclinada na cor do nível, colada à borda esquerda
        float barra = 7 * k;
        android.graphics.Path b = new android.graphics.Path();
        b.moveTo(inc, 0); b.lineTo(inc + barra, 0); b.lineTo(barra, H); b.lineTo(0, H); b.close();
        p.setShader(new android.graphics.LinearGradient(0, 0, 0, H, mistura(cor, 0xFFFFFFFF, 0.25f), cor, android.graphics.Shader.TileMode.CLAMP));
        c.drawPath(b, p);
        p.setShader(null);
        // ícone emoldurado
        float ix = inc + barra + 10 * k, iy = (hBase - ic) / 2f, mold = Math.max(2f, 2 * k);
        p.setColor(cor);
        c.drawRect(ix - mold, iy - mold, ix + ic + mold, iy + ic + mold, p);
        p.setColor(0xFF14090A);
        c.drawRect(ix, iy, ix + ic, iy + ic, p);
        if (icone != null && icone.length > 0) {
            Bitmap ib = BitmapFactory.decodeByteArray(icone, 0, icone.length);
            if (ib != null) {
                c.drawBitmap(ib, null, new RectF(ix, iy, ix + ic, iy + ic), p);
                ib.recycle();
            }
        }
        // faixa dourada sob o título
        float tx = ix + ic + 14 * k, fy0 = 30 * k, fy1 = fy0 + Math.max(2f, 3 * k), fx1 = w - 16 * k;
        int[] ouro = {0xFFFFE27A, 0xFFF3A51C, 0xFFD9561A, 0x00D9561A};
        float[] pos = {0f, 0.45f, 0.8f, 1f};
        p.setShader(new android.graphics.LinearGradient(tx, 0, fx1, 0, ouro, pos, android.graphics.Shader.TileMode.CLAMP));
        c.drawRect(tx, fy0, fx1, fy1, p);
        p.setShader(null);
        // textos (itálico de jogo de luta)
        p.setTextSkewX(-0.18f);
        p.setTypeface(android.graphics.Typeface.create("sans-serif-black", android.graphics.Typeface.BOLD));
        p.setTextSize(14 * k);
        p.setColor(0xFFFFFFFF);
        c.drawText(Tr.t("Troféu desbloqueado").toUpperCase(), tx, fy0 - 5 * k, p);
        String nn = nivel == 'P' ? Tr.t("Platina") : nivel == 'G' ? Tr.t("Ouro") : nivel == 'S' ? Tr.t("Prata") : Tr.t("Bronze");
        p.setTextSize(13 * k);
        p.setColor(cor);
        p.setTextAlign(Paint.Align.RIGHT);
        c.drawText(nn.toUpperCase(), fx1, fy0 - 5 * k, p);
        p.setTextAlign(Paint.Align.LEFT);
        p.setTypeface(android.graphics.Typeface.create("sans-serif", android.graphics.Typeface.BOLD));
        p.setTextSize(20 * k);
        p.setColor(0xFFFFF6EC);
        String n = nome == null ? "" : nome;
        float max = w - tx - 14 * k - inc * 0.5f;
        while (n.length() > 1 && p.measureText(n) > max) n = n.substring(0, n.length() - 2) + "…";
        c.drawText(n, tx, fy1 + 26 * k, p);
        if (!linhas.isEmpty()) { // descrição, com um filete dourado separando
            p.setTextSkewX(0);
            Paint f = new Paint();
            f.setColor(0x66F3A51C);
            c.drawRect(ix, hBase, w - inc - 14 * k, hBase + Math.max(1, Math.round(k)), f);
            pd.setColor(0xFFE8E0D8);
            for (int li = 0; li < linhas.size(); li++)
                c.drawText(linhas.get(li), ix, hBase + (li + 1) * 17 * k, pd);
        }
        c.restore();
        int[] out = new int[3 + w * H];
        out[0] = w; out[1] = H; out[2] = H / 2;
        bmp.getPixels(out, 3, w, 0, 0, w, H);
        bmp.recycle();
        // o renderizador copia as linhas sem misturar: dentro da faixa tudo opaco
        for (int q = 3; q < out.length; q++) if ((out[q] >>> 24) >= 128) out[q] |= 0xFF000000; else out[q] = 0;
        return out;
    }

    private static int mistura(int a, int b, float t) {
        int ar = (a >> 16) & 0xFF, ag = (a >> 8) & 0xFF, ab = a & 0xFF, br = (b >> 16) & 0xFF, bg = (b >> 8) & 0xFF, bb = b & 0xFF;
        return 0xFF000000 | (Math.round(ar + (br - ar) * t) << 16) | (Math.round(ag + (bg - ag) * t) << 8) | Math.round(ab + (bb - ab) * t);
    }

    // LoadExec: processo novo com outro módulo principal. O RelaunchActivity espera este morrer e abre o jogo de novo.
    @SuppressWarnings("unused")
    static void relaunch(String principal) {
        GameActivity a = ativa;
        if (a == null) return;
        Intent i = new Intent(a, RelaunchActivity.class);
        i.putExtra(EXTRA_PRINCIPAL, principal);
        i.putExtra(RelaunchActivity.EXTRA_PID, Process.myPid());
        i.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
        a.startActivity(i);
        a.overridePendingTransition(0, 0);
        Process.killProcess(Process.myPid());
    }

    @SuppressWarnings("unused")
    static void onGameExit(String ignorado) {
        GameActivity a = ativa;
        if (a != null) a.ui.post(a::sair);
    }
}

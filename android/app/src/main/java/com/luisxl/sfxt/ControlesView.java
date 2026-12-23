package com.luisxl.sfxt;

import android.content.Context;
import android.content.SharedPreferences;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.RadialGradient;
import android.graphics.RectF;
import android.graphics.Shader;
import android.graphics.Typeface;
import android.os.Build;
import android.os.VibrationEffect;
import android.os.Vibrator;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;

import java.io.InputStream;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.Deque;
import java.util.HashMap;
import java.util.List;
import java.util.Map;

/**
 * Custom Ninja Gaiden Sigma Plus touch controls overlay.
 * Features:
 * - High-DPI transparent PNG assets loaded from assets/ngpad/
 * - Linked PPSSPP-style D-Pad and Combat clusters (shared move, scale, and inner spacing)
 * - Per-button colored radial glow on touch + subtle press scale feedback
 * - PS Vita-like multi-touch responsiveness with smooth D-Pad & combat slide/roll (including diagonals)
 * - Invisible right-half camera analog stick (empty area on right half drives rx/ry)
 * - Top gear button opens customization & game menu (scale, opacity, spacing, camera sens, edit mode, etc.)
 * - Full compatibility with existing GameActivity.java
 */
final class ControlesView extends View {
    // SceCtrlData button bits (host_input.cpp in vitart)
    static final int SELECT = 0x1, L3 = 0x2, R3 = 0x4, START = 0x8,
            CIMA = 0x10, DIREITA = 0x20, BAIXO = 0x40, ESQUERDA = 0x80,
            L2 = 0x100, R2 = 0x200, L1 = 0x400, R1 = 0x800,
            TRIANGULO = 0x1000, CIRCULO = 0x2000, CRUZ = 0x4000, QUADRADO = 0x8000;

    interface Saida {
        void controles(int botoes, int lx, int ly, int rx, int ry);
        void toque(boolean dedo, float nx, float ny);
        void sair();
        void voltarAoLancador();
    }

    private static final String PREFS = "ngpad_prefs";
    private static final String ASSET_DIR = "ngpad/";

    // Control node types
    private enum Tipo { BTN, DPAD_CLUSTER, FACE_CLUSTER, STICK, GEAR }

    private static final class Nodo {
        final String id;
        final Tipo tipo;
        final int bits;          // for single BTN
        final int glowColor;     // ARGB base glow color (alpha ignored)
        final int ax, ay;        // anchor: 0=left/top, 1=center, 2=right/bottom
        final float dx0, dy0;    // default offset in dp from anchor
        final float w0, h0;      // default half-width / half-height in dp (for BTN/GEAR) or radius in dp (for clusters/stick)
        final String assetKey;   // PNG base name (without .png)

        float dx, dy;            // current offset in dp from anchor
        float nodeScale = 1.0f;  // independent PPSSPP-style scale per button/cluster
        boolean pressed;
        int dpadMask;            // bits: 1=UP, 2=RIGHT, 4=DOWN, 8=LEFT
        int faceMask;            // bits: 1=TRI, 2=CIR, 4=CROSS, 8=SQ
        float kx, ky;            // stick offset -1..1
        long lastTapMs;

        Nodo(String id, Tipo tipo, int bits, int glowColor, int ax, int ay,
             float dx0, float dy0, float w0, float h0, String assetKey) {
            this.id = id;
            this.tipo = tipo;
            this.bits = bits;
            this.glowColor = glowColor;
            this.ax = ax;
            this.ay = ay;
            this.dx0 = dx0;
            this.dy0 = dy0;
            this.w0 = w0;
            this.h0 = h0;
            this.assetKey = assetKey;
            this.dx = dx0;
            this.dy = dy0;
        }
    }

    // Active pointer tracking
    private static final class Dedo {
        final int pointerId;
        final boolean isCam;     // true if driving invisible right-half camera analog stick
        final float startX, startY;
        Nodo nodo;
        Dedo(int id, boolean isCam, float x, float y, Nodo nodo) {
            this.pointerId = id;
            this.isCam = isCam;
            this.startX = x;
            this.startY = y;
            this.nodo = nodo;
        }
    }

    private final Context ctx;
    private final Saida saida;
    private final SharedPreferences prefs;
    private final Vibrator vibrator;
    private float dp = 1f;
    private int W, H;

    // Loaded bitmaps
    private final Map<String, Bitmap> bmps = new HashMap<>();

    // Layout nodes
    private final List<Nodo> nodos = new ArrayList<>();
    private final Map<Integer, Dedo> dedos = new HashMap<>();

    // Settings
    private float opacidade = 0.85f;
    private float escala = 1.00f;
    private float dpadGap = 1.00f;    // spacing multiplier inside D-Pad cluster (0.70..1.60)
    private float faceGap = 1.00f;    // spacing multiplier inside Combat cluster (0.70..1.60)
    private float camSens = 1.35f;    // invisible right-half camera sensitivity (0.50..2.50)
    private boolean vibrar = true;
    private boolean escondidos = false;

    // Modes & state
    private boolean previa = false;
    private Bitmap fundoPrevia = null;
    private boolean controleFisico = false;
    private boolean menuAberto = false;
    private boolean cheatsSubmenu = false;
    private boolean editando = false;
    private boolean editResizeMode = false; // false = Move, true = Resize (PPSSPP-style)
    private int menuSel = 0;

    // Cheats bitmask (PCSE00021 v1.00)
    // bit 0 (0x1): Infinite Health | bit 1 (0x2): Infinite Ninpo/Ki | bit 2 (0x4): Infinite Essence
    private static final int CHEAT_HP = 0x1;
    private static final int CHEAT_KI = 0x2;
    private static final int CHEAT_ESSENCE = 0x4;
    private int cheatMask = 0;

    // Edit drag/resize state
    private int editPointerId = -1;
    private Nodo editNodo = null;
    private Nodo selectedNodo = null;
    private float editOffX, editOffY;
    private float resizeStartX, resizeStartScale = 1.0f;
    private final Deque<String> undoStack = new ArrayDeque<>();

    // Output state
    private int outBotoes = 0;
    private int outLx = 128, outLy = 128, outRx = 128, outRy = 128;

    // Paints
    private final Paint pBmp = new Paint(Paint.ANTI_ALIAS_FLAG | Paint.FILTER_BITMAP_FLAG);
    private final Paint pGlow = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint pDim = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint pCard = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint pStroke = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint pText = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint pSub = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint pBtn = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint pBtnTxt = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final RectF tmpRect = new RectF();
    private final RectF menuBox = new RectF();
    private final List<MenuItem> menuItems = new ArrayList<>();

    // Edit banner hitboxes
    private final RectF bannerDone = new RectF();
    private final RectF bannerUndo = new RectF();
    private final RectF bannerReset = new RectF();
    private final RectF bannerMode = new RectF();
    private final RectF bannerSizeMinus = new RectF();
    private final RectF bannerSizePlus = new RectF();

    // Invisible camera touch visual hint (subtle ring only when actively dragging)
    private boolean camActive = false;
    private float camAnchorX, camAnchorY, camCurX, camCurY;

    // Glow colors per button
    private static final int GLOW_RED    = 0xFFFF2E2E;
    private static final int GLOW_BLUE   = 0xFF2EA8FF;
    private static final int GLOW_GOLD   = 0xFFFFCA28;
    private static final int GLOW_GREEN  = 0xFF28E882;
    private static final int GLOW_DPAD   = 0xFFFF3838;
    private static final int GLOW_SILVER = 0xFFE2E8F0;

    // Menu item model
    private static final class MenuItem {
        final int id;
        final String label;
        final String value;
        final boolean hasStepper;
        final boolean danger;
        final RectF rect = new RectF();
        final RectF minusRect = new RectF();
        final RectF plusRect = new RectF();

        MenuItem(int id, String label, String value, boolean hasStepper, boolean danger) {
            this.id = id;
            this.label = label;
            this.value = value;
            this.hasStepper = hasStepper;
            this.danger = danger;
        }
    }

    private static final int M_CONTINUE = 0;
    private static final int M_EDIT = 1;
    private static final int M_OPACITY = 2;
    private static final int M_SCALE = 3;
    private static final int M_DPAD_GAP = 4;
    private static final int M_FACE_GAP = 5;
    private static final int M_CAM_SENS = 6;
    private static final int M_VIBRATE = 7;
    private static final int M_HIDE = 8;
    private static final int M_CHEATS = 9;
    private static final int M_GRAPHICS = 10;
    private static final int M_RESET = 11;
    private static final int M_LAUNCHER = 12;
    private static final int M_QUIT = 13;
    private static final int M_CH_BACK = 100;
    private static final int M_CH_HP = 101;
    private static final int M_CH_KI = 102;
    private static final int M_CH_ESSENCE = 103;

    ControlesView(Context ctx, Saida saida) {
        super(ctx);
        this.ctx = ctx;
        this.saida = saida;
        this.dp = ctx.getResources().getDisplayMetrics().density;
        this.prefs = ctx.getSharedPreferences(PREFS, Context.MODE_PRIVATE);
        this.vibrator = (Vibrator) ctx.getSystemService(Context.VIBRATOR_SERVICE);

        setFocusable(true);
        setFocusableInTouchMode(true);
        setClickable(true);

        pText.setTypeface(Typeface.create(Typeface.SANS_SERIF, Typeface.BOLD));
        pSub.setTypeface(Typeface.create(Typeface.SANS_SERIF, Typeface.NORMAL));
        pBtnTxt.setTypeface(Typeface.create(Typeface.SANS_SERIF, Typeface.BOLD));

        carregarAssets();
        criarNodos();
        carregarPrefs();
    }

    // ---- Public/package-private API expected by GameActivity ----

    void previa(boolean p) {
        this.previa = p;
        invalidate();
    }

    void fundoPrevia(Bitmap img) {
        this.fundoPrevia = img;
        invalidate();
    }

    void controleFisico() {
        if (!controleFisico) {
            controleFisico = true;
            invalidate();
        }
    }

    boolean menuAberto() {
        return menuAberto;
    }

    void alternarMenu() {
        if (editando) {
            editando = false;
            salvarPrefs();
            invalidate();
            return;
        }
        menuAberto = !menuAberto;
        cheatsSubmenu = false;
        if (menuAberto) {
            soltarTudo();
            menuSel = 0;
        }
        invalidate();
    }

    boolean voltar() {
        if (editando) {
            editando = false;
            salvarPrefs();
            invalidate();
            return true;
        }
        if (menuAberto) {
            if (cheatsSubmenu) {
                cheatsSubmenu = false;
                menuSel = 0;
            } else {
                menuAberto = false;
            }
            invalidate();
            return true;
        }
        return false;
    }

    void teclaMenu(int k) {
        if (!menuAberto) return;
        construirMenu();
        if (menuItems.isEmpty()) return;
        switch (k) {
            case KeyEvent.KEYCODE_DPAD_UP:
                menuSel = (menuSel - 1 + menuItems.size()) % menuItems.size();
                invalidate();
                break;
            case KeyEvent.KEYCODE_DPAD_DOWN:
                menuSel = (menuSel + 1) % menuItems.size();
                invalidate();
                break;
            case KeyEvent.KEYCODE_DPAD_LEFT:
                acionarStepper(menuItems.get(menuSel).id, -1);
                break;
            case KeyEvent.KEYCODE_DPAD_RIGHT:
                acionarStepper(menuItems.get(menuSel).id, +1);
                break;
            case KeyEvent.KEYCODE_BUTTON_A:
            case KeyEvent.KEYCODE_ENTER:
            case KeyEvent.KEYCODE_DPAD_CENTER:
                acionarItem(menuItems.get(menuSel).id);
                break;
            case KeyEvent.KEYCODE_BUTTON_B:
            case KeyEvent.KEYCODE_BACK:
                menuAberto = false;
                invalidate();
                break;
        }
    }

    int botoes() {
        return outBotoes;
    }

    // ---- Assets & Layout ----

    private void carregarAssets() {
        String[] keys = {
                "btn_l", "btn_gear", "btn_r", "btn_fire",
                "dpad_up", "dpad_down", "dpad_left", "dpad_right",
                "btn_tri", "btn_sq", "btn_cir", "btn_cross",
                "stick_base", "stick_knob", "btn_select", "btn_start"
        };
        for (String k : keys) {
            try (InputStream is = ctx.getAssets().open(ASSET_DIR + k + ".png")) {
                Bitmap b = BitmapFactory.decodeStream(is);
                if (b != null) bmps.put(k, b);
            } catch (Throwable ignored) {
                // Graceful fallback if an asset is missing
            }
        }
    }

    private void criarNodos() {
        nodos.clear();
        // Top shoulder & gear
        nodos.add(new Nodo("l1",     Tipo.BTN,          L2,                 GLOW_SILVER, 0, 0,  76,  32, 54, 20, "btn_l"));
        nodos.add(new Nodo("gear",   Tipo.GEAR,         0,                  GLOW_SILVER, 1, 0,   0,  32, 34, 19, "btn_gear"));
        nodos.add(new Nodo("r1",     Tipo.BTN,          R2,                 GLOW_SILVER, 2, 0,  76,  32, 54, 20, "btn_r"));

        // Linked D-Pad cluster (left middle)
        nodos.add(new Nodo("dpad",   Tipo.DPAD_CLUSTER, 0,                  GLOW_DPAD,   0, 1,  86, -24, 62, 62, null));

        // Left analog stick (bottom left)
        nodos.add(new Nodo("stick",  Tipo.STICK,        0,                  GLOW_RED,    0, 2,  86,  72, 50, 50, null));

        // Ninpo / Fire (upper right)
        nodos.add(new Nodo("fire",   Tipo.BTN,          TRIANGULO | CIRCULO, GLOW_RED,   2, 1,  66, -68, 29, 29, "btn_fire"));

        // Linked Combat face cluster (right lower)
        nodos.add(new Nodo("face",   Tipo.FACE_CLUSTER, 0,                  GLOW_RED,    2, 2,  98,  92, 66, 66, null));

        // Select / Start (bottom center)
        nodos.add(new Nodo("select", Tipo.BTN,          SELECT,             GLOW_SILVER, 1, 2, -48,  28, 36, 16, "btn_select"));
        nodos.add(new Nodo("start",  Tipo.BTN,          START,              GLOW_SILVER, 1, 2,  48,  28, 36, 16, "btn_start"));
    }

    private float cx(Nodo n) {
        if (n.ax == 0) return n.dx * dp;
        if (n.ax == 1) return W * 0.5f + n.dx * dp;
        return W - n.dx * dp;
    }

    private float cy(Nodo n) {
        if (n.ay == 0) return n.dy * dp;
        if (n.ay == 1) return H * 0.5f + n.dy * dp;
        return H - n.dy * dp;
    }

    private void setCenter(Nodo n, float x, float y) {
        x = clamp(x, 24 * dp, Math.max(24 * dp, W - 24 * dp));
        y = clamp(y, 20 * dp, Math.max(20 * dp, H - 20 * dp));
        if (n.ax == 0) n.dx = x / dp;
        else if (n.ax == 1) n.dx = (x - W * 0.5f) / dp;
        else n.dx = (W - x) / dp;

        if (n.ay == 0) n.dy = y / dp;
        else if (n.ay == 1) n.dy = (y - H * 0.5f) / dp;
        else n.dy = (H - y) / dp;
    }

    private float sc(Nodo n) {
        return escala * n.nodeScale;
    }

    private float clamp(float v, float lo, float hi) {
        return Math.max(lo, Math.min(hi, v));
    }

    // ---- Persistence ----

    private String serializarPosicoes() {
        StringBuilder sb = new StringBuilder();
        for (Nodo n : nodos) {
            if (sb.length() > 0) sb.append(';');
            sb.append(n.id).append(',').append(n.dx).append(',').append(n.dy).append(',').append(n.nodeScale);
        }
        return sb.toString();
    }

    private void restaurarPosicoes(String data) {
        if (data == null || data.isEmpty()) return;
        String[] parts = data.split(";");
        for (String p : parts) {
            String[] kv = p.split(",");
            if (kv.length < 3) continue;
            for (Nodo n : nodos) {
                if (n.id.equals(kv[0])) {
                    try {
                        n.dx = Float.parseFloat(kv[1]);
                        n.dy = Float.parseFloat(kv[2]);
                        if (kv.length >= 4) {
                            n.nodeScale = clamp(Float.parseFloat(kv[3]), 0.55f, 1.85f);
                        }
                    } catch (NumberFormatException ignored) {}
                }
            }
        }
    }

    private void carregarPrefs() {
        opacidade = clamp(prefs.getFloat("opacidade", 0.85f), 0.25f, 1.0f);
        escala = clamp(prefs.getFloat("escala", 1.0f), 0.60f, 1.50f);
        dpadGap = clamp(prefs.getFloat("dpadGap", 1.0f), 0.70f, 1.60f);
        faceGap = clamp(prefs.getFloat("faceGap", 1.0f), 0.70f, 1.60f);
        camSens = clamp(prefs.getFloat("camSens", 1.35f), 0.50f, 2.50f);
        vibrar = prefs.getBoolean("vibrar", true);
        escondidos = prefs.getBoolean("escondidos", false);
        cheatMask = prefs.getInt("cheatMask", 0);
        restaurarPosicoes(prefs.getString("posicoes", null));
        notificarCheats();
    }

    private void salvarPrefs() {
        prefs.edit()
                .putFloat("opacidade", opacidade)
                .putFloat("escala", escala)
                .putFloat("dpadGap", dpadGap)
                .putFloat("faceGap", faceGap)
                .putFloat("camSens", camSens)
                .putBoolean("vibrar", vibrar)
                .putBoolean("escondidos", escondidos)
                .putInt("cheatMask", cheatMask)
                .putString("posicoes", serializarPosicoes())
                .apply();
    }

    private void resetarPadroes() {
        undoStack.push(serializarPosicoes());
        for (Nodo n : nodos) {
            n.dx = n.dx0;
            n.dy = n.dy0;
            n.nodeScale = 1.0f;
        }
        opacidade = 0.85f;
        escala = 1.00f;
        dpadGap = 1.00f;
        faceGap = 1.00f;
        camSens = 1.35f;
        salvarPrefs();
        invalidate();
    }

    // ---- Drawing ----

    @Override
    protected void onSizeChanged(int w, int h, int oldw, int oldh) {
        super.onSizeChanged(w, h, oldw, oldh);
        W = w;
        H = h;
    }

    @Override
    protected void onDraw(Canvas c) {
        if (W <= 0 || H <= 0) return;

        // Preview background (used when launched from settings)
        if (previa && fundoPrevia != null && !fundoPrevia.isRecycled()) {
            tmpRect.set(0, 0, W, H);
            c.drawBitmap(fundoPrevia, null, tmpRect, null);
        } else if (previa) {
            c.drawColor(0xFF101318);
        }

        // Draw subtle right-half camera anchor indicator while actively dragging camera
        if (camActive && !editando && !menuAberto) {
            pGlow.setShader(new RadialGradient(
                    camAnchorX, camAnchorY, 46 * dp,
                    new int[]{0x44FFFFFF, 0x11FFFFFF, 0x00FFFFFF},
                    new float[]{0f, 0.5f, 1f}, Shader.TileMode.CLAMP));
            c.drawCircle(camAnchorX, camAnchorY, 46 * dp, pGlow);
            pGlow.setShader(null);
            pStroke.setStyle(Paint.Style.STROKE);
            pStroke.setStrokeWidth(1.5f * dp);
            pStroke.setColor(0x66FFFFFF);
            c.drawCircle(camCurX, camCurY, 16 * dp, pStroke);
        }

        // Draw controls
        if (!escondidos || editando || menuAberto || previa) {
            int alpha = Math.round((editando ? Math.max(opacidade, 0.85f) : opacidade) * 255f);
            pBmp.setAlpha(alpha);
            for (Nodo n : nodos) {
                if (controleFisico && !editando && !menuAberto && !previa && n.tipo != Tipo.GEAR) {
                    continue;
                }
                desenharNodo(c, n, alpha);
            }
            pBmp.setAlpha(255);
        } else {
            // Always keep gear visible so user can bring controls back
            for (Nodo n : nodos) {
                if (n.tipo == Tipo.GEAR) {
                    desenharNodo(c, n, Math.round(Math.max(0.55f, opacidade) * 255f));
                }
            }
        }

        // Edit mode banner & outlines
        if (editando) {
            desenharBannerEdicao(c);
        }

        // Gear settings menu
        if (menuAberto) {
            desenharMenu(c);
        }
    }

    private void desenharNodo(Canvas c, Nodo n, int alpha) {
        float x = cx(n);
        float y = cy(n);
        float sNode = sc(n);

        if (editando) {
            boolean isSel = (editNodo == n) || (editResizeMode && selectedNodo == n);
            float r = (n.tipo == Tipo.DPAD_CLUSTER || n.tipo == Tipo.FACE_CLUSTER || n.tipo == Tipo.STICK)
                    ? n.w0 * dp * sNode * (n.tipo == Tipo.DPAD_CLUSTER ? Math.max(1f, dpadGap)
                        : n.tipo == Tipo.FACE_CLUSTER ? Math.max(1f, faceGap) : 1f)
                    : Math.max(n.w0, n.h0) * dp * sNode * 1.1f;
            pStroke.setStyle(Paint.Style.STROKE);
            pStroke.setStrokeWidth(isSel ? 2.2f * dp : 1.4f * dp);
            pStroke.setColor(isSel ? (editResizeMode ? 0xFFFF4A4A : 0xFFFFCA28) : 0x77FFFFFF);
            if (n.tipo == Tipo.BTN || n.tipo == Tipo.GEAR) {
                float hw = n.w0 * dp * sNode * 1.08f;
                float hh = n.h0 * dp * sNode * 1.12f;
                tmpRect.set(x - hw, y - hh, x + hw, y + hh);
                c.drawRoundRect(tmpRect, 12 * dp, 12 * dp, pStroke);
            } else {
                c.drawCircle(x, y, r, pStroke);
            }
            if (editResizeMode && selectedNodo == n) {
                String pct = Math.round(n.nodeScale * 100) + "%";
                float bw = 46 * dp, bh = 20 * dp;
                RectF badge = new RectF(x - bw * 0.5f, y - bh * 0.5f, x + bw * 0.5f, y + bh * 0.5f);
                desenharPillMetalico(c, badge, pct, 0xE67D191E, 0xFFFF5252, 0xFFFFFFFF);
            }
        }

        switch (n.tipo) {
            case BTN:
            case GEAR: {
                float s = n.pressed ? 0.93f : 1.0f;
                float hw = n.w0 * dp * sNode * s;
                float hh = n.h0 * dp * sNode * s;
                if (n.pressed) {
                    desenharGlow(c, x, y, Math.max(hw, hh) * 1.65f, n.glowColor, 0.72f);
                }
                desenharImagem(c, n.assetKey, x, y, hw, hh, alpha, n.pressed);
                break;
            }
            case DPAD_CLUSTER: {
                float step = 31f * dp * sNode * dpadGap;
                float aw = 22f * dp * sNode;
                float ah = 27f * dp * sNode;

                boolean pUp = (n.dpadMask & 1) != 0;
                if (pUp) desenharGlow(c, x, y - step, 38 * dp * sNode, GLOW_DPAD, 0.72f);
                desenharImagem(c, "dpad_up", x, y - step, aw * (pUp ? 0.92f : 1f), ah * (pUp ? 0.92f : 1f), alpha, pUp);

                boolean pDown = (n.dpadMask & 4) != 0;
                if (pDown) desenharGlow(c, x, y + step, 38 * dp * sNode, GLOW_DPAD, 0.72f);
                desenharImagem(c, "dpad_down", x, y + step, aw * (pDown ? 0.92f : 1f), ah * (pDown ? 0.92f : 1f), alpha, pDown);

                boolean pLeft = (n.dpadMask & 8) != 0;
                if (pLeft) desenharGlow(c, x - step, y, 38 * dp * sNode, GLOW_DPAD, 0.72f);
                desenharImagem(c, "dpad_left", x - step, y, ah * (pLeft ? 0.92f : 1f), aw * (pLeft ? 0.92f : 1f), alpha, pLeft);

                boolean pRight = (n.dpadMask & 2) != 0;
                if (pRight) desenharGlow(c, x + step, y, 38 * dp * sNode, GLOW_DPAD, 0.72f);
                desenharImagem(c, "dpad_right", x + step, y, ah * (pRight ? 0.92f : 1f), aw * (pRight ? 0.92f : 1f), alpha, pRight);
                break;
            }
            case FACE_CLUSTER: {
                float step = 38f * dp * sNode * faceGap;
                float r = 27f * dp * sNode;

                boolean pTri = (n.faceMask & 1) != 0;
                if (pTri) desenharGlow(c, x, y - step, r * 1.9f, GLOW_RED, 0.80f);
                desenharImagem(c, "btn_tri", x, y - step, r * (pTri ? 0.92f : 1f), r * (pTri ? 0.92f : 1f), alpha, pTri);

                boolean pSq = (n.faceMask & 8) != 0;
                if (pSq) desenharGlow(c, x - step, y, r * 1.9f, GLOW_BLUE, 0.80f);
                desenharImagem(c, "btn_sq", x - step, y, r * (pSq ? 0.92f : 1f), r * (pSq ? 0.92f : 1f), alpha, pSq);

                boolean pCir = (n.faceMask & 2) != 0;
                if (pCir) desenharGlow(c, x + step, y, r * 1.9f, GLOW_GOLD, 0.80f);
                desenharImagem(c, "btn_cir", x + step, y, r * (pCir ? 0.92f : 1f), r * (pCir ? 0.92f : 1f), alpha, pCir);

                boolean pCr = (n.faceMask & 4) != 0;
                if (pCr) desenharGlow(c, x, y + step, r * 1.9f, GLOW_GREEN, 0.80f);
                desenharImagem(c, "btn_cross", x, y + step, r * (pCr ? 0.92f : 1f), r * (pCr ? 0.92f : 1f), alpha, pCr);
                break;
            }
            case STICK: {
                float rBase = n.w0 * dp * sNode;
                float rKnob = rBase * 0.56f;
                float travel = rBase * 0.52f;
                float kxPx = x + n.kx * travel;
                float kyPx = y + n.ky * travel;
                if (n.pressed) {
                    desenharGlow(c, kxPx, kyPx, rKnob * 1.85f, GLOW_RED, 0.65f);
                }
                desenharImagem(c, "stick_base", x, y, rBase, rBase, alpha, false);
                desenharImagem(c, "stick_knob", kxPx, kyPx,
                        rKnob * (n.pressed ? 1.04f : 1f),
                        rKnob * (n.pressed ? 1.04f : 1f), alpha, n.pressed);
                break;
            }
        }
    }

    private void desenharGlow(Canvas c, float x, float y, float radius, int color, float intensity) {
        int aCenter = Math.round(clamp(intensity, 0f, 1f) * 210f);
        int aMid = Math.round(aCenter * 0.45f);
        int rgb = color & 0x00FFFFFF;
        pGlow.setShader(new RadialGradient(
                x, y, radius,
                new int[]{(aCenter << 24) | rgb, (aMid << 24) | rgb, rgb},
                new float[]{0f, 0.52f, 1f},
                Shader.TileMode.CLAMP));
        c.drawCircle(x, y, radius, pGlow);
        pGlow.setShader(null);
    }

    private void desenharImagem(Canvas c, String key, float x, float y, float hw, float hh, int alpha, boolean boost) {
        Bitmap b = bmps.get(key);
        if (b == null || b.isRecycled()) {
            // Simple fallback circle if PNG is missing
            pCard.setColor((alpha << 24) | 0x22262E);
            tmpRect.set(x - hw, y - hh, x + hw, y + hh);
            c.drawRoundRect(tmpRect, Math.min(hw, hh), Math.min(hw, hh), pCard);
            pStroke.setStyle(Paint.Style.STROKE);
            pStroke.setStrokeWidth(1.5f * dp);
            pStroke.setColor((alpha << 24) | 0xCCCCCC);
            c.drawRoundRect(tmpRect, Math.min(hw, hh), Math.min(hw, hh), pStroke);
            return;
        }
        // Preserve aspect ratio within box
        float bw = b.getWidth();
        float bh = b.getHeight();
        float maxW = hw * 2f;
        float maxH = hh * 2f;
        float fit = Math.min(maxW / bw, maxH / bh);
        float dw = bw * fit * 0.5f;
        float dh = bh * fit * 0.5f;
        tmpRect.set(x - dw, y - dh, x + dw, y + dh);
        pBmp.setAlpha(boost ? Math.min(255, alpha + 45) : alpha);
        c.drawBitmap(b, null, tmpRect, pBmp);
    }

    // ---- Edit Banner (Metallic Glass Ninja Theme) ----

    private void desenharBannerEdicao(Canvas c) {
        float bw = Math.min(W * 0.96f, 620 * dp);
        float bh = 48 * dp;
        float bx = (W - bw) * 0.5f;
        float by = 10 * dp;

        tmpRect.set(bx, by, bx + bw, by + bh);
        desenharPainelMetalico(c, tmpRect, 24 * dp, true);

        float btnH = 30 * dp;
        float btnY = by + (bh - btnH) * 0.5f;

        // Right-side action pills: Save, Undo, Reset
        bannerDone.set(bx + bw - 68 * dp, btnY, bx + bw - 10 * dp, btnY + btnH);
        bannerUndo.set(bannerDone.left - 60 * dp, btnY, bannerDone.left - 6 * dp, btnY + btnH);
        bannerReset.set(bannerUndo.left - 68 * dp, btnY, bannerUndo.left - 6 * dp, btnY + btnH);

        // Left-side mode toggle: Move / Resize (PPSSPP-style)
        bannerMode.set(bx + 10 * dp, btnY, bx + 112 * dp, btnY + btnH);

        desenharPillMetalico(c, bannerMode,
                editResizeMode ? "وضع: الحجم" : "وضع: التحريك",
                editResizeMode ? 0xFF7D191E : 0xFF1E324A,
                editResizeMode ? 0xFFFF5252 : 0xFF5FA8FF,
                0xFFFFFFFF);

        if (editResizeMode && selectedNodo != null) {
            bannerSizeMinus.set(bannerMode.right + 8 * dp, btnY, bannerMode.right + 38 * dp, btnY + btnH);
            bannerSizePlus.set(bannerSizeMinus.right + 44 * dp, btnY, bannerSizeMinus.right + 74 * dp, btnY + btnH);
            desenharPillMetalico(c, bannerSizeMinus, "−", 0xFF232833, 0xFFFF4A4A, 0xFFFFFFFF);
            desenharPillMetalico(c, bannerSizePlus, "+", 0xFF232833, 0xFFFF4A4A, 0xFFFFFFFF);
            pSub.setColor(0xFFFFFFFF);
            pSub.setTextSize(12 * dp);
            pSub.setTextAlign(Paint.Align.CENTER);
            c.drawText(Math.round(selectedNodo.nodeScale * 100) + "%",
                    (bannerSizeMinus.right + bannerSizePlus.left) * 0.5f, by + 28 * dp, pSub);
        } else {
            bannerSizeMinus.setEmpty();
            bannerSizePlus.setEmpty();
            pText.setColor(0xFFEAEFF7);
            pText.setTextSize(12 * dp);
            pText.setTextAlign(Paint.Align.LEFT);
            c.drawText(editResizeMode ? "اضغط زرًا لتغيير حجمه" : "اسحب أي زر أو مجموعة",
                    bannerMode.right + 12 * dp, by + 28 * dp, pText);
        }

        desenharPillMetalico(c, bannerDone, "حفظ", 0xFF7D191E, 0xFFFF5252, 0xFFFFFFFF);
        desenharPillMetalico(c, bannerUndo, "تراجع", 0xFF1D222B, 0xFF6B778C, undoStack.isEmpty() ? 0x66FFFFFF : 0xFFEAEFF7);
        desenharPillMetalico(c, bannerReset, "افتراضي", 0xFF1D222B, 0xFF6B778C, 0xFFEAEFF7);
    }

    private void desenharPainelMetalico(Canvas c, RectF r, float corner, boolean redGlowTop) {
        // Subtle outer drop glow
        if (redGlowTop) {
            pGlow.setShader(new RadialGradient(
                    r.centerX(), r.top + 18 * dp, r.width() * 0.55f,
                    new int[]{0x44FF2E2E, 0x14FF2E2E, 0x00FF2E2E},
                    new float[]{0f, 0.45f, 1f}, Shader.TileMode.CLAMP));
            c.drawRoundRect(new RectF(r.left - 8 * dp, r.top - 6 * dp, r.right + 8 * dp, r.bottom + 8 * dp),
                    corner + 6 * dp, corner + 6 * dp, pGlow);
            pGlow.setShader(null);
        }

        // Deep obsidian glass body gradient
        pCard.setShader(new android.graphics.LinearGradient(
                0, r.top, 0, r.bottom,
                new int[]{0xF2202631, 0xF511141B, 0xFA0A0C10},
                new float[]{0f, 0.35f, 1f}, Shader.TileMode.CLAMP));
        c.drawRoundRect(r, corner, corner, pCard);
        pCard.setShader(null);

        // Top glass sheen highlight
        RectF sheen = new RectF(r.left + 2 * dp, r.top + 2 * dp, r.right - 2 * dp, r.top + Math.min(r.height() * 0.32f, 52 * dp));
        pCard.setShader(new android.graphics.LinearGradient(
                0, sheen.top, 0, sheen.bottom,
                new int[]{0x28FFFFFF, 0x00FFFFFF},
                new float[]{0f, 1f}, Shader.TileMode.CLAMP));
        c.drawRoundRect(sheen, Math.max(4 * dp, corner - 2 * dp), Math.max(4 * dp, corner - 2 * dp), pCard);
        pCard.setShader(null);

        // Outer chrome metallic bezel
        pStroke.setStyle(Paint.Style.STROKE);
        pStroke.setStrokeWidth(1.9f * dp);
        pStroke.setShader(new android.graphics.LinearGradient(
                r.left, r.top, r.right, r.bottom,
                new int[]{0xFFD8E0EC, 0xFF5D6778, 0xFFAEB8C9, 0xFF434A57},
                new float[]{0f, 0.35f, 0.7f, 1f}, Shader.TileMode.CLAMP));
        c.drawRoundRect(r, corner, corner, pStroke);
        pStroke.setShader(null);

        // Inner hairline accent rim
        RectF inner = new RectF(r.left + 2.8f * dp, r.top + 2.8f * dp, r.right - 2.8f * dp, r.bottom - 2.8f * dp);
        pStroke.setStrokeWidth(0.9f * dp);
        pStroke.setColor(redGlowTop ? 0x55FF3B3B : 0x33FFFFFF);
        c.drawRoundRect(inner, Math.max(4 * dp, corner - 2.5f * dp), Math.max(4 * dp, corner - 2.5f * dp), pStroke);
    }

    private void desenharPillMetalico(Canvas c, RectF r, String txt, int bgTop, int rimColor, int fg) {
        int bgBot = Color.argb(
                Color.alpha(bgTop),
                Math.max(0, Color.red(bgTop) - 18),
                Math.max(0, Color.green(bgTop) - 18),
                Math.max(0, Color.blue(bgTop) - 18));
        pBtn.setShader(new android.graphics.LinearGradient(
                0, r.top, 0, r.bottom,
                new int[]{bgTop, bgBot}, null, Shader.TileMode.CLAMP));
        c.drawRoundRect(r, r.height() * 0.5f, r.height() * 0.5f, pBtn);
        pBtn.setShader(null);

        pStroke.setStyle(Paint.Style.STROKE);
        pStroke.setStrokeWidth(1.1f * dp);
        pStroke.setColor(rimColor);
        c.drawRoundRect(r, r.height() * 0.5f, r.height() * 0.5f, pStroke);

        pBtnTxt.setColor(fg);
        pBtnTxt.setTextSize(12 * dp);
        pBtnTxt.setTextAlign(Paint.Align.CENTER);
        c.drawText(txt, r.centerX(), r.centerY() + 4.2f * dp, pBtnTxt);
    }

    // ---- Gear Menu (Luxury Metallic Glass Theme matching buttons) ----

    private void construirMenu() {
        menuItems.clear();
        if (cheatsSubmenu) {
            menuItems.add(new MenuItem(M_CH_BACK,    "‹ رجوع إلى الإعدادات", null, false, false));
            menuItems.add(new MenuItem(M_CH_HP,      "دم لا نهائي (HP)",       (cheatMask & CHEAT_HP) != 0 ? "مفعّل" : "معطّل", false, false));
            menuItems.add(new MenuItem(M_CH_KI,      "سحر نينبو لا نهائي",    (cheatMask & CHEAT_KI) != 0 ? "مفعّل" : "معطّل", false, false));
            menuItems.add(new MenuItem(M_CH_ESSENCE, "أموال لا نهائية (Essence)", (cheatMask & CHEAT_ESSENCE) != 0 ? "مفعّل" : "معطّل", false, false));
            return;
        }
        menuItems.add(new MenuItem(M_CONTINUE,  "متابعة اللعب", null, false, false));
        menuItems.add(new MenuItem(M_EDIT,      "تعديل الأزرار (مكان / حجم)", null, false, false));
        menuItems.add(new MenuItem(M_CHEATS,    "أكواد الغش (Cheats)", cheatMask != 0 ? "مفعّل" : "PCSE00021", false, false));
        menuItems.add(new MenuItem(M_OPACITY,   "الشفافية", Math.round(opacidade * 100) + "%", true, false));
        menuItems.add(new MenuItem(M_SCALE,     "الحجم العام", Math.round(escala * 100) + "%", true, false));
        menuItems.add(new MenuItem(M_DPAD_GAP,  "تباعد الأسهم", Math.round(dpadGap * 100) + "%", true, false));
        menuItems.add(new MenuItem(M_FACE_GAP,  "تباعد أزرار القتال", Math.round(faceGap * 100) + "%", true, false));
        menuItems.add(new MenuItem(M_CAM_SENS,  "حساسية الكاميرا", String.format(java.util.Locale.US, "%.1fx", camSens), true, false));
        menuItems.add(new MenuItem(M_VIBRATE,   "الاهتزاز", vibrar ? "مفعّل" : "معطّل", false, false));
        menuItems.add(new MenuItem(M_HIDE,      escondidos ? "إظهار الأزرار" : "إخفاء الأزرار", null, false, false));
        menuItems.add(new MenuItem(M_GRAPHICS,  "إعدادات الرسوميات", null, false, false));
        menuItems.add(new MenuItem(M_RESET,     "استعادة الافتراضي", null, false, false));
        menuItems.add(new MenuItem(M_LAUNCHER,  "العودة إلى اللانشر", null, false, true));
        menuItems.add(new MenuItem(M_QUIT,      "إغلاق اللعبة", null, false, true));
    }

    private void desenharMenu(Canvas c) {
        construirMenu();
        pDim.setColor(0xB805070B);
        c.drawRect(0, 0, W, H, pDim);

        float mw = Math.min(W * 0.86f, 390 * dp);
        float rowH = Math.min(35 * dp, (H - 86 * dp) / menuItems.size());
        float headH = 54 * dp;
        float mh = headH + menuItems.size() * rowH + 16 * dp;
        float mx = (W - mw) * 0.5f;
        float my = (H - mh) * 0.5f;
        menuBox.set(mx, my, mx + mw, my + mh);

        desenharPainelMetalico(c, menuBox, 22 * dp, true);

        // Header gear emblem + title + crimson separator line
        Bitmap gearBmp = bmps.get("btn_gear");
        float titleCenterY = my + 28 * dp;
        if (gearBmp != null && !gearBmp.isRecycled()) {
            RectF gr = new RectF(mx + 18 * dp, my + 12 * dp, mx + 64 * dp, my + 40 * dp);
            pBmp.setAlpha(255);
            c.drawBitmap(gearBmp, null, gr, pBmp);
        }

        // Small crimson triangular accent corners (matching L/R buttons)
        pCard.setColor(0xFFFF2E2E);
        c.drawCircle(menuBox.right - 22 * dp, titleCenterY, 3.2f * dp, pCard);
        pStroke.setStyle(Paint.Style.STROKE);
        pStroke.setStrokeWidth(1.0f * dp);
        pStroke.setColor(0x66FFFFFF);
        c.drawCircle(menuBox.right - 22 * dp, titleCenterY, 6.2f * dp, pStroke);

        pText.setColor(0xFFF6F8FC);
        pText.setTextSize(15.5f * dp);
        pText.setTextAlign(Paint.Align.CENTER);
        c.drawText(cheatsSubmenu ? "Cheats · PCSE00021 v1.00" : "إعدادات التحكم", menuBox.centerX(), titleCenterY + 5 * dp, pText);

        // Glowing crimson divider under header
        float divY = my + headH - 6 * dp;
        pStroke.setStrokeWidth(1.3f * dp);
        pStroke.setShader(new android.graphics.LinearGradient(
                mx + 18 * dp, divY, mx + mw - 18 * dp, divY,
                new int[]{0x00FF2E2E, 0xCCFF3B3B, 0xFFD0D8E4, 0xCCFF3B3B, 0x00FF2E2E},
                new float[]{0f, 0.25f, 0.5f, 0.75f, 1f}, Shader.TileMode.CLAMP));
        c.drawLine(mx + 18 * dp, divY, mx + mw - 18 * dp, divY, pStroke);
        pStroke.setShader(null);

        float y = my + headH;
        for (int i = 0; i < menuItems.size(); i++) {
            MenuItem it = menuItems.get(i);
            it.rect.set(mx + 12 * dp, y, mx + mw - 12 * dp, y + rowH - 3 * dp);

            // Subtle row container (metallic pill feel)
            boolean sel = (i == menuSel);
            if (it.id == M_CONTINUE || it.id == M_CH_BACK) {
                desenharPillMetalico(c, it.rect, "", sel ? 0xFF8C1C22 : 0xFF5A161A, 0xFFFF4A4A, 0xFFFFFFFF);
            } else if (sel) {
                pBtn.setShader(new android.graphics.LinearGradient(
                        it.rect.left, 0, it.rect.right, 0,
                        new int[]{0x38FF3B3B, 0x223B4352, 0x38FF3B3B},
                        null, Shader.TileMode.CLAMP));
                c.drawRoundRect(it.rect, 11 * dp, 11 * dp, pBtn);
                pBtn.setShader(null);
                pStroke.setStyle(Paint.Style.STROKE);
                pStroke.setStrokeWidth(1.0f * dp);
                pStroke.setColor(0x99FF5252);
                c.drawRoundRect(it.rect, 11 * dp, 11 * dp, pStroke);
            } else if (i % 2 == 1) {
                pBtn.setColor(0x16FFFFFF);
                c.drawRoundRect(it.rect, 10 * dp, 10 * dp, pBtn);
            }

            // Section divider lines (subtle silver)
            if (it.id == M_OPACITY || it.id == M_VIBRATE || it.id == M_LAUNCHER) {
                pStroke.setStyle(Paint.Style.STROKE);
                pStroke.setStrokeWidth(0.7f * dp);
                pStroke.setColor(0x28FFFFFF);
                c.drawLine(mx + 22 * dp, y - 1.5f * dp, mx + mw - 22 * dp, y - 1.5f * dp, pStroke);
            }

            if (it.hasStepper) {
                float bw = 30 * dp;
                float bh = Math.max(21 * dp, rowH - 9 * dp);
                float by = it.rect.centerY() - bh * 0.5f;
                it.plusRect.set(it.rect.right - bw - 5 * dp, by, it.rect.right - 5 * dp, by + bh);
                it.minusRect.set(it.plusRect.left - bw - 50 * dp, by, it.plusRect.left - 50 * dp, by + bh);

                int accent = 0xFF7D899E;
                if (it.id == M_DPAD_GAP) accent = 0xFFFF4A4A;
                else if (it.id == M_FACE_GAP) accent = 0xFFFFCA28;

                desenharPillMetalico(c, it.minusRect, "−", 0xFF232833, accent, 0xFFFFFFFF);
                desenharPillMetalico(c, it.plusRect, "+", 0xFF232833, accent, 0xFFFFFFFF);

                pSub.setColor(0xFFF0F4FA);
                pSub.setTextSize(12.2f * dp);
                pSub.setTextAlign(Paint.Align.CENTER);
                c.drawText(it.value, (it.minusRect.right + it.plusRect.left) * 0.5f, it.rect.centerY() + 4.2f * dp, pSub);
            } else if (it.value != null) {
                boolean activeOn = (it.id == M_VIBRATE && vibrar)
                        || (it.id == M_CHEATS && cheatMask != 0)
                        || (it.id == M_CH_HP && (cheatMask & CHEAT_HP) != 0)
                        || (it.id == M_CH_KI && (cheatMask & CHEAT_KI) != 0)
                        || (it.id == M_CH_ESSENCE && (cheatMask & CHEAT_ESSENCE) != 0);
                pSub.setColor(activeOn ? 0xFF3EF09A : 0xFFB0BACB);
                pSub.setTextSize(12.2f * dp);
                pSub.setTextAlign(Paint.Align.RIGHT);
                c.drawText(it.value, it.rect.right - 14 * dp, it.rect.centerY() + 4.2f * dp, pSub);
            }

            // Left label
            pText.setColor(it.danger ? 0xFFFF6E6E : (it.id == M_CONTINUE ? 0xFFFFFFFF : 0xFFECEFF6));
            pText.setTextSize(12.8f * dp);
            pText.setTextAlign(Paint.Align.LEFT);
            c.drawText(it.label, it.rect.left + 14 * dp, it.rect.centerY() + 4.2f * dp, pText);

            y += rowH;
        }
    }

    private void acionarStepper(int id, int dir) {
        switch (id) {
            case M_OPACITY:
                opacidade = clamp(opacidade + dir * 0.05f, 0.25f, 1.0f);
                break;
            case M_SCALE:
                escala = clamp(escala + dir * 0.05f, 0.60f, 1.50f);
                break;
            case M_DPAD_GAP:
                dpadGap = clamp(dpadGap + dir * 0.05f, 0.70f, 1.60f);
                break;
            case M_FACE_GAP:
                faceGap = clamp(faceGap + dir * 0.05f, 0.70f, 1.60f);
                break;
            case M_CAM_SENS:
                camSens = clamp(camSens + dir * 0.1f, 0.50f, 2.50f);
                break;
        }
        salvarPrefs();
        invalidate();
    }

    private void acionarItem(int id) {
        switch (id) {
            case M_CONTINUE:
                menuAberto = false;
                break;
            case M_EDIT:
                menuAberto = false;
                editando = true;
                selectedNodo = null;
                break;
            case M_CHEATS:
                cheatsSubmenu = true;
                menuSel = 0;
                break;
            case M_CH_BACK:
                cheatsSubmenu = false;
                menuSel = 0;
                break;
            case M_CH_HP:
                cheatMask ^= CHEAT_HP;
                salvarPrefs();
                notificarCheats();
                break;
            case M_CH_KI:
                cheatMask ^= CHEAT_KI;
                salvarPrefs();
                notificarCheats();
                break;
            case M_CH_ESSENCE:
                cheatMask ^= CHEAT_ESSENCE;
                salvarPrefs();
                notificarCheats();
                break;
            case M_VIBRATE:
                vibrar = !vibrar;
                salvarPrefs();
                break;
            case M_HIDE:
                escondidos = !escondidos;
                salvarPrefs();
                break;
            case M_GRAPHICS:
                menuAberto = false;
                GameActivity.nativeMenuGraficos();
                break;
            case M_RESET:
                resetarPadroes();
                break;
            case M_LAUNCHER:
                menuAberto = false;
                saida.voltarAoLancador();
                break;
            case M_QUIT:
                menuAberto = false;
                saida.sair();
                break;
            default:
                break;
        }
        invalidate();
    }

    private void notificarCheats() {
        try {
            java.lang.reflect.Method m = GameActivity.class.getDeclaredMethod("aplicarCheats", int.class);
            m.setAccessible(true);
            m.invoke(null, cheatMask);
        } catch (Throwable ignored) {
            // Will activate once GameActivity.aplicarCheats(int) + vitart C++ hook are added
        }
    }

    // ---- Touch Handling ----

    @Override
    public boolean onTouchEvent(MotionEvent e) {
        int action = e.getActionMasked();
        int idx = e.getActionIndex();
        int pid = e.getPointerId(idx);

        // 1) Gear menu interaction
        if (menuAberto) {
            if (action == MotionEvent.ACTION_DOWN) {
                float tx = e.getX(idx), ty = e.getY(idx);
                if (!menuBox.contains(tx, ty)) {
                    menuAberto = false;
                    cheatsSubmenu = false;
                    invalidate();
                    return true;
                }
                for (int i = 0; i < menuItems.size(); i++) {
                    MenuItem it = menuItems.get(i);
                    if (it.hasStepper) {
                        if (hitRect(it.minusRect, tx, ty, 6 * dp)) {
                            menuSel = i;
                            acionarStepper(it.id, -1);
                            return true;
                        }
                        if (hitRect(it.plusRect, tx, ty, 6 * dp)) {
                            menuSel = i;
                            acionarStepper(it.id, +1);
                            return true;
                        }
                    } else if (it.rect.contains(tx, ty)) {
                        menuSel = i;
                        acionarItem(it.id);
                        return true;
                    }
                }
            }
            return true;
        }

        // 2) Edit mode drag interaction
        if (editando) {
            return handleEditTouch(e, action, idx, pid);
        }

        // 3) Normal gameplay multi-touch + invisible right-half camera stick
        switch (action) {
            case MotionEvent.ACTION_DOWN:
            case MotionEvent.ACTION_POINTER_DOWN: {
                float tx = e.getX(idx), ty = e.getY(idx);
                // Gear button always checked first
                Nodo hit = findNodoAt(tx, ty);
                if (hit != null && hit.tipo == Tipo.GEAR) {
                    hit.pressed = true;
                    dedos.put(pid, new Dedo(pid, false, tx, ty, hit));
                    tocarVibracao(14);
                    invalidate();
                    return true;
                }
                if (hit != null && !escondidos && !controleFisico) {
                    Dedo d = new Dedo(pid, false, tx, ty, hit);
                    dedos.put(pid, d);
                    atualizarDedo(d, tx, ty, true);
                    enviarSaida();
                    invalidate();
                    return true;
                }
                // Empty area on RIGHT HALF -> invisible camera analog stick
                if (tx >= W * 0.5f && !camActive && !previa) {
                    camActive = true;
                    camAnchorX = tx;
                    camAnchorY = ty;
                    camCurX = tx;
                    camCurY = ty;
                    dedos.put(pid, new Dedo(pid, true, tx, ty, null));
                    enviarSaida();
                    invalidate();
                    return true;
                }
                // Otherwise pass touch to Vita front screen (game menus)
                saida.toque(true, clamp(tx / Math.max(1f, W), 0f, 1f), clamp(ty / Math.max(1f, H), 0f, 1f));
                return true;
            }
            case MotionEvent.ACTION_MOVE: {
                boolean changed = false;
                for (int i = 0; i < e.getPointerCount(); i++) {
                    int id = e.getPointerId(i);
                    Dedo d = dedos.get(id);
                    if (d == null) continue;
                    float tx = e.getX(i), ty = e.getY(i);
                    if (d.isCam) {
                        atualizarCamera(tx, ty);
                        changed = true;
                    } else if (d.nodo != null) {
                        atualizarDedo(d, tx, ty, false);
                        changed = true;
                    }
                }
                if (changed) {
                    enviarSaida();
                    invalidate();
                } else {
                    float tx = e.getX(0), ty = e.getY(0);
                    saida.toque(true, clamp(tx / Math.max(1f, W), 0f, 1f), clamp(ty / Math.max(1f, H), 0f, 1f));
                }
                return true;
            }
            case MotionEvent.ACTION_UP:
            case MotionEvent.ACTION_POINTER_UP:
            case MotionEvent.ACTION_CANCEL: {
                if (action == MotionEvent.ACTION_CANCEL) {
                    soltarTudo();
                    invalidate();
                    return true;
                }
                Dedo d = dedos.remove(pid);
                if (d != null) {
                    if (d.isCam) {
                        camActive = false;
                        outRx = 128;
                        outRy = 128;
                    } else if (d.nodo != null) {
                        if (d.nodo.tipo == Tipo.GEAR) {
                            d.nodo.pressed = false;
                            menuAberto = true;
                            cheatsSubmenu = false;
                            menuSel = 0;
                        } else {
                            soltarNodo(d.nodo);
                        }
                    }
                    enviarSaida();
                    invalidate();
                    return true;
                }
                saida.toque(false, clamp(e.getX(idx) / Math.max(1f, W), 0f, 1f), clamp(e.getY(idx) / Math.max(1f, H), 0f, 1f));
                return true;
            }
        }
        return true;
    }

    private boolean handleEditTouch(MotionEvent e, int action, int idx, int pid) {
        float tx = e.getX(idx), ty = e.getY(idx);
        switch (action) {
            case MotionEvent.ACTION_DOWN:
                if (bannerMode.contains(tx, ty)) {
                    editResizeMode = !editResizeMode;
                    tocarVibracao(12);
                    invalidate();
                    return true;
                }
                if (editResizeMode && selectedNodo != null) {
                    if (hitRect(bannerSizeMinus, tx, ty, 6 * dp)) {
                        undoStack.push(serializarPosicoes());
                        selectedNodo.nodeScale = clamp(selectedNodo.nodeScale - 0.05f, 0.55f, 1.85f);
                        salvarPrefs();
                        invalidate();
                        return true;
                    }
                    if (hitRect(bannerSizePlus, tx, ty, 6 * dp)) {
                        undoStack.push(serializarPosicoes());
                        selectedNodo.nodeScale = clamp(selectedNodo.nodeScale + 0.05f, 0.55f, 1.85f);
                        salvarPrefs();
                        invalidate();
                        return true;
                    }
                }
                if (bannerDone.contains(tx, ty)) {
                    editando = false;
                    editNodo = null;
                    salvarPrefs();
                    invalidate();
                    return true;
                }
                if (bannerUndo.contains(tx, ty)) {
                    if (!undoStack.isEmpty()) {
                        restaurarPosicoes(undoStack.pop());
                        salvarPrefs();
                        invalidate();
                    }
                    return true;
                }
                if (bannerReset.contains(tx, ty)) {
                    resetarPadroes();
                    return true;
                }
                editNodo = findNodoAt(tx, ty);
                if (editNodo != null) {
                    undoStack.push(serializarPosicoes());
                    selectedNodo = editNodo;
                    editPointerId = pid;
                    if (editResizeMode) {
                        resizeStartX = tx;
                        resizeStartScale = editNodo.nodeScale;
                    } else {
                        editOffX = tx - cx(editNodo);
                        editOffY = ty - cy(editNodo);
                    }
                    invalidate();
                }
                return true;
            case MotionEvent.ACTION_MOVE:
                if (editNodo != null && pid == editPointerId) {
                    if (editResizeMode) {
                        float delta = (tx - resizeStartX) / (130f * dp);
                        editNodo.nodeScale = clamp(resizeStartScale + delta, 0.55f, 1.85f);
                    } else {
                        setCenter(editNodo, tx - editOffX, ty - editOffY);
                    }
                    invalidate();
                }
                return true;
            case MotionEvent.ACTION_UP:
            case MotionEvent.ACTION_CANCEL:
                if (editNodo != null) {
                    salvarPrefs();
                }
                editNodo = null;
                editPointerId = -1;
                invalidate();
                return true;
        }
        return true;
    }

    private boolean hitRect(RectF r, float x, float y, float pad) {
        return x >= r.left - pad && x <= r.right + pad && y >= r.top - pad && y <= r.bottom + pad;
    }

    private Nodo findNodoAt(float x, float y) {
        // Check from top (last drawn) to bottom
        for (int i = nodos.size() - 1; i >= 0; i--) {
            Nodo n = nodos.get(i);
            float nx = cx(n), ny = cy(n);
            float sNode = sc(n);
            if (n.tipo == Tipo.BTN || n.tipo == Tipo.GEAR) {
                float hw = n.w0 * dp * sNode * 1.25f;
                float hh = n.h0 * dp * sNode * 1.32f;
                if (x >= nx - hw && x <= nx + hw && y >= ny - hh && y <= ny + hh) {
                    return n;
                }
            } else {
                float r;
                if (n.tipo == Tipo.DPAD_CLUSTER) r = (31f * dpadGap + 34f) * dp * sNode;
                else if (n.tipo == Tipo.FACE_CLUSTER) r = (38f * faceGap + 34f) * dp * sNode;
                else r = n.w0 * dp * sNode * 1.22f;
                float dx = x - nx, dy = y - ny;
                if (dx * dx + dy * dy <= r * r) {
                    return n;
                }
            }
        }
        return null;
    }

    private void atualizarDedo(Dedo d, float tx, float ty, boolean isDown) {
        Nodo n = d.nodo;
        float nx = cx(n), ny = cy(n);

        switch (n.tipo) {
            case BTN:
                if (isDown && !n.pressed) tocarVibracao(14);
                n.pressed = true;
                break;
            case DPAD_CLUSTER: {
                int old = n.dpadMask;
                float dx = tx - nx, dy = ty - ny;
                float dist = (float) Math.hypot(dx, dy);
                float dead = 12f * dp * sc(n);
                int mask = 0;
                if (dist > dead) {
                    // 8-way Vita-style smooth roll (supports diagonals!)
                    double ang = Math.toDegrees(Math.atan2(dy, dx)); // -180..180
                    if (ang >= -157.5 && ang < -22.5) mask |= 1;  // UP
                    if (ang >= 22.5 && ang < 157.5)   mask |= 4;  // DOWN
                    if (ang >= -67.5 && ang < 67.5)   mask |= 2;  // RIGHT
                    if (ang >= 112.5 || ang < -112.5) mask |= 8;  // LEFT
                }
                n.dpadMask = mask;
                n.pressed = mask != 0;
                if (mask != 0 && mask != old && isDown) tocarVibracao(10);
                break;
            }
            case FACE_CLUSTER: {
                int old = n.faceMask;
                float step = 38f * dp * sc(n) * faceGap;
                float hitR = 34f * dp * sc(n);
                float hitR2 = hitR * hitR;
                int mask = 0;
                if (dist2(tx, ty, nx, ny - step) <= hitR2) mask |= 1; // TRI (Red Sword)
                if (dist2(tx, ty, nx + step, ny) <= hitR2) mask |= 2; // CIR (Gold Shuriken)
                if (dist2(tx, ty, nx, ny + step) <= hitR2) mask |= 4; // CROSS (Green Ninja)
                if (dist2(tx, ty, nx - step, ny) <= hitR2) mask |= 8; // SQ (Blue Katana)
                n.faceMask = mask;
                n.pressed = mask != 0;
                if (mask != 0 && mask != old) tocarVibracao(14);
                break;
            }
            case STICK: {
                float rBase = n.w0 * dp * sc(n);
                float travel = Math.max(1f, rBase * 0.55f);
                float dx = tx - nx, dy = ty - ny;
                float dist = (float) Math.hypot(dx, dy);
                if (dist > travel) {
                    dx = dx / dist * travel;
                    dy = dy / dist * travel;
                }
                n.kx = clamp(dx / travel, -1f, 1f);
                n.ky = clamp(dy / travel, -1f, 1f);
                if (isDown) {
                    long now = System.currentTimeMillis();
                    if (now - n.lastTapMs < 260) {
                        tocarVibracao(18);
                    }
                    n.lastTapMs = now;
                }
                n.pressed = true;
                break;
            }
            default:
                break;
        }
    }

    private float dist2(float x1, float y1, float x2, float y2) {
        float dx = x1 - x2, dy = y1 - y2;
        return dx * dx + dy * dy;
    }

    private void atualizarCamera(float tx, float ty) {
        float maxDrag = 72f * dp;
        float dx = (tx - camAnchorX) * camSens;
        float dy = (ty - camAnchorY) * camSens;
        float dist = (float) Math.hypot(dx, dy);
        if (dist > maxDrag) {
            dx = dx / dist * maxDrag;
            dy = dy / dist * maxDrag;
        }
        camCurX = camAnchorX + dx / Math.max(0.5f, camSens);
        camCurY = camAnchorY + dy / Math.max(0.5f, camSens);
        outRx = Math.round(clamp(128f + (dx / maxDrag) * 127f, 0f, 255f));
        outRy = Math.round(clamp(128f + (dy / maxDrag) * 127f, 0f, 255f));
    }

    private void soltarNodo(Nodo n) {
        n.pressed = false;
        n.dpadMask = 0;
        n.faceMask = 0;
        n.kx = 0f;
        n.ky = 0f;
    }

    private void soltarTudo() {
        dedos.clear();
        camActive = false;
        for (Nodo n : nodos) {
            soltarNodo(n);
        }
        outBotoes = 0;
        outLx = 128;
        outLy = 128;
        outRx = 128;
        outRy = 128;
        saida.controles(0, 128, 128, 128, 128);
    }

    private void enviarSaida() {
        int b = 0;
        int lx = 128, ly = 128;
        for (Nodo n : nodos) {
            switch (n.tipo) {
                case BTN:
                    if (n.pressed) b |= n.bits;
                    break;
                case DPAD_CLUSTER:
                    if ((n.dpadMask & 1) != 0) b |= CIMA;
                    if ((n.dpadMask & 2) != 0) b |= DIREITA;
                    if ((n.dpadMask & 4) != 0) b |= BAIXO;
                    if ((n.dpadMask & 8) != 0) b |= ESQUERDA;
                    break;
                case FACE_CLUSTER:
                    if ((n.faceMask & 1) != 0) b |= TRIANGULO;
                    if ((n.faceMask & 2) != 0) b |= CIRCULO;
                    if ((n.faceMask & 4) != 0) b |= CRUZ;
                    if ((n.faceMask & 8) != 0) b |= QUADRADO;
                    break;
                case STICK:
                    lx = Math.round(clamp(128f + n.kx * 127f, 0f, 255f));
                    ly = Math.round(clamp(128f + n.ky * 127f, 0f, 255f));
                    break;
                default:
                    break;
            }
        }
        outBotoes = b;
        outLx = lx;
        outLy = ly;
        saida.controles(outBotoes, outLx, outLy, outRx, outRy);
    }

    private void tocarVibracao(int ms) {
        if (!vibrar || vibrator == null || !vibrator.hasVibrator()) return;
        try {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
                vibrator.vibrate(VibrationEffect.createOneShot(ms, VibrationEffect.DEFAULT_AMPLITUDE));
            } else {
                vibrator.vibrate(ms);
            }
        } catch (Throwable ignored) {}
    }
}

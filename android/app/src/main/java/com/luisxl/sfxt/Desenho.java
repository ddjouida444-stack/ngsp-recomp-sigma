package com.luisxl.sfxt;

import android.graphics.Bitmap;

// O que os visuais dos controles (DesenhoAero, DesenhoMinimal) dividem: os selos do PlayStation, a cor dos botões de
// sistema, a folga em volta do desenho e o bitmap novo.
final class Desenho {
    static final int TRIANGULO = 0, CIRCULO = 1, CRUZ = 2, QUADRADO = 3;
    static final int CINZA = 0xFF8A8F99;

    // folga em volta para a sombra, o brilho e o selo não cortarem
    static float folga(float r) { return r * 0.6f; }

    static Bitmap novo(float w, float h) {
        return Bitmap.createBitmap(Math.max(1, (int) Math.ceil(w)), Math.max(1, (int) Math.ceil(h)), Bitmap.Config.ARGB_8888);
    }

    private Desenho() {}
}

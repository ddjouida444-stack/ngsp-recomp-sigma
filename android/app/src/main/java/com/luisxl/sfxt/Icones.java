package com.luisxl.sfxt;

import android.graphics.Path;

// Ícones dos botões de sistema, em vetor numa caixa de -1 a 1 (centro 0,0, y para baixo). NENHUM = só o rótulo.
final class Icones {
    static final int NENHUM = 0, PAUSA = 1, INICIAR = 2;

    // os que saem melhor só no contorno
    static boolean traco(int i) { return false; }

    static Path de(int i, float cx, float cy, float s) {
        Path p = new Path();
        switch (i) {
            case PAUSA:
                p.addRoundRect(-0.52f, -0.62f, -0.16f, 0.62f, 0.08f, 0.08f, Path.Direction.CW);
                p.addRoundRect(0.16f, -0.62f, 0.52f, 0.62f, 0.08f, 0.08f, Path.Direction.CW);
                break;
            case INICIAR: // triângulo de tocar
                p.moveTo(-0.42f, -0.66f);
                p.lineTo(0.62f, 0);
                p.lineTo(-0.42f, 0.66f);
                p.close();
                break;
            default:
                break;
        }
        android.graphics.Matrix m = new android.graphics.Matrix();
        m.setScale(s, s);
        m.postTranslate(cx, cy);
        p.transform(m);
        return p;
    }

    private Icones() {}
}

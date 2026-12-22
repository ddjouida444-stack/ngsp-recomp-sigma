package com.luisxl.sfxt;

import android.graphics.Bitmap;
import android.graphics.BitmapFactory;

import java.io.File;
import java.io.FileOutputStream;
import java.io.RandomAccessFile;
import java.nio.charset.StandardCharsets;
import java.util.zip.Inflater;

// A logo do jogo para o lançador, tirada da cópia do próprio usuário (nada do jogo vai no APK): a tela de título
// (ui\advertise\title\title.emz no archive/CMN/CMN.eaf) traz a logo numa textura DDS de 32 bits com transparência.
// Formatos conferidos no dump: EAF = "#EAF", número de entradas em +0x10, registros de 0x120 bytes a partir de 0x80
// (nome de 256 bytes, deslocamento u64, tamanho u64); EMZ = "#EMZ", tamanho descomprimido em +8, deflate cru a partir
// de +0x10; EMB = "#EMB", número de entradas em +0x0C, tabela em +0x20 de pares (deslocamento relativo à própria
// entrada, tamanho). Extraída uma vez e guardada em data/ui-arte/logo_jogo.png.
final class LogoDoJogo {
    private LogoDoJogo() {}

    static Bitmap obter(File jogo, File cache) {
        if (cache.isFile()) {
            Bitmap b = BitmapFactory.decodeFile(cache.getPath());
            if (b != null) return b;
        }
        Bitmap b = extrair(new File(jogo, "archive/CMN/CMN.eaf"));
        if (b == null) return null;
        File d = cache.getParentFile();
        if (d != null) d.mkdirs();
        try (FileOutputStream o = new FileOutputStream(cache)) {
            b.compress(Bitmap.CompressFormat.PNG, 100, o);
        } catch (Exception ignorada) {
            // sem gravar: extrai de novo na próxima abertura
        }
        return b;
    }

    private static int le32(byte[] b, int o) {
        return (b[o] & 0xFF) | (b[o + 1] & 0xFF) << 8 | (b[o + 2] & 0xFF) << 16 | (b[o + 3] & 0xFF) << 24;
    }

    private static long le64(byte[] b, int o) {
        return (le32(b, o) & 0xFFFFFFFFL) | (long) le32(b, o + 4) << 32;
    }

    private static boolean magica(byte[] b, int o, String m) {
        if (o < 0 || o + m.length() > b.length) return false;
        for (int i = 0; i < m.length(); i++) if (b[o + i] != (byte) m.charAt(i)) return false;
        return true;
    }

    static Bitmap extrair(File eaf) {
        if (!eaf.isFile()) return null;
        try (RandomAccessFile f = new RandomAccessFile(eaf, "r")) {
            byte[] h = new byte[0x80];
            f.readFully(h);
            if (!magica(h, 0, "#EAF")) return null;
            int n = le32(h, 0x10);
            if (n <= 0 || n > 200000) return null;
            byte[] tab = new byte[0x120 * n];
            f.readFully(tab);
            long off = -1, tam = 0;
            for (int i = 0; i < n && off < 0; i++) {
                int e = i * 0x120, fim = e;
                while (fim < e + 0x100 && tab[fim] != 0) fim++;
                String nome = new String(tab, e, fim - e, StandardCharsets.ISO_8859_1);
                if (nome.equalsIgnoreCase("ui\\advertise\\title\\title.emz")) {
                    off = le64(tab, e + 0x100);
                    tam = le64(tab, e + 0x108);
                }
            }
            if (off < 0 || tam < 16 || tam > (16 << 20)) return null;
            byte[] emz = new byte[(int) tam];
            f.seek(off);
            f.readFully(emz);
            if (!magica(emz, 0, "#EMZ")) return null;
            int usz = le32(emz, 8);
            if (usz <= 0 || usz > (64 << 20)) return null;
            byte[] emb = new byte[usz];
            Inflater inf = new Inflater(true);
            try {
                inf.setInput(emz, 16, emz.length - 16);
                int got = 0;
                while (got < usz && !inf.finished()) {
                    int k = inf.inflate(emb, got, usz - got);
                    if (k == 0 && (inf.needsInput() || inf.needsDictionary())) break;
                    got += k;
                }
                if (got < usz) return null;
            } finally {
                inf.end();
            }
            if (!magica(emb, 0, "#EMB")) return null;
            int cnt = le32(emb, 0x0C);
            // a maior textura DDS de 32 bits (BGRA, máscaras do ARGB) é a logo
            int melhor = -1, mw = 0, mh = 0;
            for (int i = 0; i < cnt && i < 256; i++) {
                int ent = 0x20 + 8 * i;
                if (ent + 8 > emb.length) break;
                int abs = ent + le32(emb, ent), sz = le32(emb, ent + 4);
                if (sz < 128 || abs + sz > emb.length || !magica(emb, abs, "DDS ")) continue;
                int alt = le32(emb, abs + 12), larg = le32(emb, abs + 16), bits = le32(emb, abs + 88);
                if (bits != 32 || le32(emb, abs + 84) != 0 || le32(emb, abs + 92) != 0xFF0000 || le32(emb, abs + 104) != 0xFF000000) continue;
                if (larg <= 0 || alt <= 0 || 128 + (long) larg * alt * 4 > sz) continue;
                if ((long) larg * alt > (long) mw * mh) { melhor = abs; mw = larg; mh = alt; }
            }
            if (melhor < 0) return null;
            int[] px = new int[mw * mh];
            int base = melhor + 128, x0 = mw, y0 = mh, x1 = -1, y1 = -1;
            for (int y = 0; y < mh; y++)
                for (int x = 0; x < mw; x++) {
                    int c = le32(emb, base + 4 * (y * mw + x)); // A8R8G8B8 em little-endian: já é o ARGB do Android
                    px[y * mw + x] = c;
                    if ((c >>> 24) > 10) {
                        if (x < x0) x0 = x;
                        if (x > x1) x1 = x;
                        if (y < y0) y0 = y;
                        if (y > y1) y1 = y;
                    }
                }
            if (x1 < 0) return null;
            Bitmap tudo = Bitmap.createBitmap(px, mw, mh, Bitmap.Config.ARGB_8888);
            int m = Math.max(2, (x1 - x0) / 60); // margem pequena em volta do recorte
            x0 = Math.max(0, x0 - m);
            y0 = Math.max(0, y0 - m);
            x1 = Math.min(mw - 1, x1 + m);
            y1 = Math.min(mh - 1, y1 + m);
            return Bitmap.createBitmap(tudo, x0, y0, x1 - x0 + 1, y1 - y0 + 1);
        } catch (Exception e) {
            return null;
        }
    }
}

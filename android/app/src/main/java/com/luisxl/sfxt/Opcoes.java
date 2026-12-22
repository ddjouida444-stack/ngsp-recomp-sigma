package com.luisxl.sfxt;

import java.io.File;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.List;

// Linhas do <pasta>/data/vitart_options.ini que o lançador mexe (o jogo lê ao abrir: runtime/vitart/menu_opcoes.cpp).
final class Opcoes {
    // Proporção da imagem na tela (chave "proporcao"; o renderizador lê em gxm_vk.cpp e o menu de opções do jogo muda):
    // {valor no ini, rótulo, detalhe}. Os rótulos passam pelo Tr.
    static final String PROPORCAO = "proporcao", PROPORCAO_PADRAO = "original";
    static final String[][] PROPORCOES = {
            {"original", "Original (Vita)", "A imagem do jogo sem distorção, com faixas pretas nas laterais"},
            {"tela", "Tela do aparelho (nativa)", "Na luta o jogo desenha na largura desta tela, com mais cenário dos lados"},
            {"18:9", "18:9 (nativa)", "Na luta o jogo desenha mais largo, com mais cenário dos lados"},
            {"19.5:9", "19,5:9 (nativa)", "Na luta o jogo desenha mais largo, com mais cenário dos lados"},
            {"20:9", "20:9 (nativa)", "Na luta o jogo desenha mais largo, com mais cenário dos lados"},
            {"21:9", "21:9 (nativa)", "Na luta o jogo desenha mais largo, com mais cenário dos lados"},
            {"4:3", "4:3", "Mais estreita, como numa TV antiga"},
            {"esticar", "Tela cheia (esticada)", "Ocupa a tela inteira; a imagem fica mais larga"},
            {"preencher", "Preencher (corta em cima e embaixo)", "Ocupa a tela inteira sem distorcer, cortando as bordas"},
    };

    static String rotulo(String valor) {
        for (String[] o : PROPORCOES) if (o[0].equals(valor)) return Tr.t(o[1]);
        return Tr.t(PROPORCOES[0][1]);
    }

    static File ini(File raiz) { return new File(raiz, "data/vitart_options.ini"); }

    static String ler(File raiz, String chave, String padrao) {
        try {
            for (String l : Files.readAllLines(ini(raiz).toPath(), StandardCharsets.UTF_8))
                if (l.startsWith(chave + "=")) return l.substring(chave.length() + 1).trim();
        } catch (Exception ignorada) {
            // sem ini: o padrão
        }
        return padrao;
    }

    static boolean gravar(File raiz, String chave, String valor) {
        try {
            File f = ini(raiz);
            List<String> ls = f.isFile() ? new ArrayList<>(Files.readAllLines(f.toPath(), StandardCharsets.UTF_8)) : new ArrayList<>();
            boolean achou = false;
            for (int i = 0; i < ls.size(); i++)
                if (ls.get(i).startsWith(chave + "=")) { ls.set(i, chave + "=" + valor); achou = true; }
            if (!achou) ls.add(chave + "=" + valor);
            //noinspection ResultOfMethodCallIgnored
            f.getParentFile().mkdirs();
            DriverCatalog.escrever(f, String.join("\n", ls) + "\n");
            return true;
        } catch (Exception e) {
            return false;
        }
    }

    private Opcoes() {}
}

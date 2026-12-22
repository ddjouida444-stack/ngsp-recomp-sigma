package com.luisxl.sfxt;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.BufferedInputStream;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileOutputStream;
import java.io.FilterInputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.Collections;
import java.util.HashSet;
import java.util.List;
import java.util.Set;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

// Pacote extra das releases do GitHub em claro (o pack de mods; as texturas HD vêm cifradas pelo Instalador), baixado e
// extraído direto na pasta do jogo, sem guardar o .zip. Vale a release mais nova que traga o pacote: uma release só com o APK
// continua usando os pacotes da anterior. Cada parte terminada fica anotada em data/vitart_extras.txt: se a internet
// cair, a próxima tentativa pula as partes prontas e, dentro da parte, os arquivos que já estão inteiros.
final class Extras {
    static final String MODS = "SFxT-Mods-Pack";
    private static final String ANOTACOES = "data/vitart_extras.txt";

    // as partes do pacote (ordenadas pelo nome) na release mais nova que o tenha; null = não achou (motivo em erro[0])
    static List<Atualizador.Asset> achar(String prefixo, String[] erro) {
        try {
            HttpURLConnection h = (HttpURLConnection) new URL("https://api.github.com/repos/" + Atualizador.REPO + "/releases?per_page=30").openConnection();
            h.setRequestProperty("Accept", "application/vnd.github+json");
            h.setRequestProperty("User-Agent", "SFxT-android");
            h.setConnectTimeout(15000);
            h.setReadTimeout(30000);
            final int cod = h.getResponseCode();
            if (cod == 404) { // ainda sem release, ou o repositório é privado
                erro[0] = Tr.t("nenhuma versão publicada para baixar");
                return null;
            }
            if (cod != 200) {
                erro[0] = "GitHub " + cod;
                return null;
            }
            JSONArray rs;
            try (InputStream in = h.getInputStream()) {
                rs = new JSONArray(new String(lerTudo(in), StandardCharsets.UTF_8));
            }
            for (int i = 0; i < rs.length(); i++) { // a API manda da mais nova para a mais velha
                JSONObject r = rs.getJSONObject(i);
                if (r.optBoolean("draft")) continue;
                JSONArray as = r.optJSONArray("assets");
                List<Atualizador.Asset> achados = new ArrayList<>();
                if (as != null)
                    for (int k = 0; k < as.length(); k++) {
                        JSONObject a = as.getJSONObject(k);
                        String nome = a.optString("name");
                        if (!nome.startsWith(prefixo) || !nome.toLowerCase(java.util.Locale.ROOT).endsWith(".zip")) continue;
                        Atualizador.Asset x = new Atualizador.Asset();
                        x.nome = nome;
                        x.url = a.optString("browser_download_url");
                        x.tamanho = a.optLong("size");
                        achados.add(x);
                    }
                if (!achados.isEmpty()) {
                    Collections.sort(achados, (a, b) -> a.nome.compareTo(b.nome));
                    return achados;
                }
            }
            erro[0] = Tr.t("o pacote ainda não está nas releases");
            return null;
        } catch (Exception e) {
            erro[0] = Tr.t("sem conexão com o GitHub");
            return null;
        }
    }

    // partes já baixadas por inteiro ("nome tamanho" por linha)
    static Set<String> anotadas(File raiz) {
        Set<String> s = new HashSet<>();
        try {
            for (String l : Files.readAllLines(new File(raiz, ANOTACOES).toPath(), StandardCharsets.UTF_8))
                if (!l.trim().isEmpty()) s.add(l.trim());
        } catch (Exception ignorada) {
            // sem o arquivo: nada baixado por aqui ainda
        }
        return s;
    }

    static boolean anotada(File raiz, Atualizador.Asset a) {
        return anotadas(raiz).contains(a.nome + " " + a.tamanho);
    }

    // o pacote inteiro (todas as partes) terminou
    static boolean completo(File raiz, String prefixo) {
        return anotadas(raiz).contains(prefixo + " completo");
    }

    static synchronized void marcarCompleto(File raiz, String prefixo) throws IOException {
        File f = new File(raiz, ANOTACOES);
        //noinspection ResultOfMethodCallIgnored
        f.getParentFile().mkdirs();
        try (OutputStream o = new FileOutputStream(new File(raiz, ANOTACOES), true)) {
            o.write((prefixo + " completo\n").getBytes(StandardCharsets.UTF_8));
        }
    }

    private static synchronized void anotar(File raiz, Atualizador.Asset a) throws IOException {
        File f = new File(raiz, ANOTACOES);
        //noinspection ResultOfMethodCallIgnored
        f.getParentFile().mkdirs();
        try (OutputStream o = new FileOutputStream(f, true)) {
            o.write((a.nome + " " + a.tamanho + "\n").getBytes(StandardCharsets.UTF_8));
        }
    }

    // o tamanho do que já está numa pasta (para não pedir espaço de novo pelo que já foi extraído)
    static long tamanhoDe(File d) {
        File[] fs = d.listFiles();
        if (fs == null) return d.isFile() ? d.length() : 0;
        long t = 0;
        for (File f : fs) t += f.isDirectory() ? tamanhoDe(f) : f.length();
        return t;
    }

    // Baixa uma parte e extrai em destino enquanto chega. feito[0] soma os bytes baixados de todas as partes (a barra).
    // Devolve quantos arquivos gravou (os que já estavam inteiros são pulados).
    static int baixarExtrair(File raiz, Atualizador.Asset a, File destino, long[] feito, long total, Atualizador.Progresso p)
            throws Exception {
        //noinspection ResultOfMethodCallIgnored
        destino.mkdirs();
        if (!destino.isDirectory()) throw new Exception(Tr.t("não deu para criar ") + destino.getPath());
        HttpURLConnection h = (HttpURLConnection) new URL(a.url).openConnection();
        h.setRequestProperty("User-Agent", "SFxT-android");
        h.setConnectTimeout(15000);
        h.setReadTimeout(60000);
        h.setInstanceFollowRedirects(true);
        if (h.getResponseCode() != 200) throw new Exception("GitHub " + h.getResponseCode());
        final long inicio = feito[0];
        InputStream contado = new FilterInputStream(h.getInputStream()) {
            long avisado;

            private void soma(long n) {
                if (n <= 0) return;
                feito[0] += n;
                if (feito[0] - avisado >= (1 << 20)) { // a barra anda a cada 1 MB
                    avisado = feito[0];
                    p.andou(feito[0], total);
                }
            }

            @Override
            public int read() throws IOException {
                int b = super.read();
                if (b >= 0) soma(1);
                return b;
            }

            @Override
            public int read(byte[] b, int o, int n) throws IOException {
                int r = super.read(b, o, n);
                soma(r);
                return r;
            }
        };
        String canon = destino.getCanonicalPath() + File.separator;
        int n = 0;
        byte[] buf = new byte[1 << 16];
        try (ZipInputStream z = new ZipInputStream(new BufferedInputStream(contado, 1 << 16))) {
            for (ZipEntry e; (e = z.getNextEntry()) != null; ) {
                File f = new File(destino, e.getName());
                if (!f.getCanonicalPath().startsWith(canon)) throw new Exception(Tr.t("zip com caminho fora da pasta"));
                if (e.isDirectory()) {
                    //noinspection ResultOfMethodCallIgnored
                    f.mkdirs();
                    continue;
                }
                if (e.getSize() >= 0 && f.isFile() && f.length() == e.getSize()) continue; // já está aqui inteiro
                //noinspection ResultOfMethodCallIgnored
                f.getParentFile().mkdirs();
                File tmp = new File(f.getPath() + ".baixando");
                try (OutputStream o = new FileOutputStream(tmp)) {
                    for (int r; (r = z.read(buf)) > 0; ) o.write(buf, 0, r);
                }
                if (e.getSize() >= 0 && tmp.length() != e.getSize())
                    throw new Exception(Tr.t("arquivo incompleto: ") + e.getName());
                //noinspection ResultOfMethodCallIgnored
                f.delete();
                if (!tmp.renameTo(f)) throw new Exception(Tr.t("não deu para gravar ") + f.getName());
                n++;
            }
            // o ZipInputStream para no diretório central, que fica no fim: lê o resto para conferir que veio tudo
            while (contado.read(buf) > 0) { /* só conta */ }
        }
        if (a.tamanho > 0 && feito[0] - inicio < a.tamanho) throw new Exception(Tr.t("download incompleto"));
        anotar(raiz, a);
        p.andou(feito[0], total);
        return n;
    }

    private static byte[] lerTudo(InputStream in) throws Exception {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        byte[] b = new byte[1 << 14];
        int n;
        while ((n = in.read(b)) > 0) o.write(b, 0, n);
        return o.toByteArray();
    }

    private Extras() {}
}

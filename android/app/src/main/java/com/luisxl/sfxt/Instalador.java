package com.luisxl.sfxt;

import android.content.Context;
import android.os.Environment;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.BufferedReader;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.Collections;
import java.util.HashSet;
import java.util.List;
import java.util.Set;
import java.util.zip.Inflater;

import javax.crypto.Cipher;
import javax.crypto.Mac;
import javax.crypto.spec.IvParameterSpec;
import javax.crypto.spec.SecretKeySpec;

// A primeira instalação, no molde do porte do GoW: o app do Vita sai do PKG americano de quem instala
// (libpfs_extrair.so, o extrator do PFS) e o resto (shaders traduzidos, textos em português, texturas HD) vem das
// releases do GitHub, cifrado com uma chave que só sai do work.bin e do PKG dessa pessoa:
//   K = SHA-256("vitart-sfxt-instalador|" + chave do conteúdo do work.bin (+0x50) + SHA-256 do PKG)
// <grupo>__manifesto.bin = "VTPK1\n" + u32 LE tamanho + cabeçalho JSON em claro + manifesto JSON (deflate cru,
// AES-256-CTR com IV de "manifesto"); cada arquivo: AES-256-CTR com IV = SHA-256(K + "|iv|" + caminho)[0..16), deflate
// cru se c = 1, no deslocamento o do fluxo lógico (as partes <grupo>__sfxt-NN.bin uma depois da outra). Os pacotes
// saem do tools/empacotar_instalador.py.
// Diferente do GoW, nada é baixado antes: o fluxo vem da rede (ou de uma pasta com as partes baixadas à mão) e cada
// arquivo é decifrado e gravado enquanto chega, então as texturas HD (5,7 GB) não pedem o dobro de espaço. Se a
// internet cair, os arquivos prontos ficam anotados e a próxima tentativa recomeça (com Range) no primeiro que falta.
final class Instalador {
    static final String CONTENT_ID = "UP0102-PCSE00005_00-SFXTGAMEUS000000";
    static final long PKG_TAMANHO = 2242146448L;
    static final String DADOS = "dados", TEXTURAS = "opcional-texturas_hd";

    interface Aviso {
        // etapa (texto para a tela), feito/total (bytes; total 0 = sem barra)
        void andou(String etapa, long feito, long total);
    }

    interface Cancelar {
        void conferir() throws Erro;
    }

    static final class Erro extends Exception {
        Erro(String m) { super(m); }
    }

    // ------------------------------------------------------------------ achar os arquivos
    static File acharPkg() {
        for (File d : lugares()) {
            File[] fs = d.listFiles((dir, n) -> n.toLowerCase(java.util.Locale.ROOT).endsWith(".pkg"));
            if (fs != null) for (File f : fs) if (f.length() == PKG_TAMANHO) return f;
        }
        return null;
    }

    static File acharLicenca() {
        for (File d : lugares()) {
            File[] fs = d.listFiles();
            if (fs != null)
                for (File f : fs)
                    if (f.isFile() && f.length() == 512)
                        try {
                            lerLicenca(f);
                            return f;
                        } catch (Exception ignorada) {
                            // outro arquivo de 512 bytes
                        }
        }
        return null;
    }

    private static List<File> lugares() {
        List<File> l = new ArrayList<>();
        File raiz = Environment.getExternalStorageDirectory();
        l.add(new File(raiz, Pastas.NOME));
        l.add(Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_DOWNLOADS));
        l.add(Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_DOCUMENTS));
        l.add(raiz);
        return l;
    }

    // ------------------------------------------------------------------ chaves
    static byte[] lerLicenca(File rif) throws Exception {
        if (rif.length() != 512) throw new Erro(Tr.t("O work.bin precisa ter 512 bytes"));
        byte[] b = lerArquivo(rif);
        String cid = new String(b, 0x10, 0x30, StandardCharsets.ISO_8859_1);
        int z = cid.indexOf('\0');
        if (z >= 0) cid = cid.substring(0, z);
        if (!CONTENT_ID.equals(cid)) throw new Erro(Tr.t("work.bin de outro jogo: ") + cid);
        byte[] k = new byte[16];
        System.arraycopy(b, 0x50, k, 0, 16);
        return k;
    }

    static void conferirPkg(File pkg) throws Exception {
        if (pkg.length() != PKG_TAMANHO) throw new Erro(Tr.t("O PKG não é o americano (PCSE00005) ou está incompleto"));
        byte[] h = new byte[0x60];
        try (FileInputStream in = new FileInputStream(pkg)) {
            if (in.read(h) != h.length) throw new Erro(Tr.t("PKG ilegível"));
        }
        if (h[0] != 0x7f || h[1] != 'P' || h[2] != 'K' || h[3] != 'G') throw new Erro(Tr.t("Não é um PKG"));
        String cid = new String(h, 0x30, 36, StandardCharsets.ISO_8859_1);
        if (!CONTENT_ID.equals(cid)) throw new Erro(Tr.t("PKG de outro jogo: ") + cid);
    }

    static byte[] sha256Pkg(File pkg, Aviso av, Cancelar c) throws Exception {
        MessageDigest md = MessageDigest.getInstance("SHA-256");
        byte[] buf = new byte[8 << 20];
        long feito = 0, total = pkg.length();
        try (FileInputStream in = new FileInputStream(pkg)) {
            int n;
            while ((n = in.read(buf)) > 0) {
                c.conferir();
                md.update(buf, 0, n);
                feito += n;
                av.andou(Tr.t("Conferindo o PKG"), feito, total);
            }
        }
        return md.digest();
    }

    static byte[] derivar(byte[] klic, byte[] shaPkg) throws Exception {
        MessageDigest md = MessageDigest.getInstance("SHA-256");
        md.update("vitart-sfxt-instalador|".getBytes(StandardCharsets.US_ASCII));
        md.update(klic);
        md.update(shaPkg);
        return md.digest();
    }

    static String verificaChave(byte[] K) throws Exception {
        Mac m = Mac.getInstance("HmacSHA256");
        m.init(new SecretKeySpec(K, "HmacSHA256"));
        return hex(m.doFinal("verifica".getBytes(StandardCharsets.US_ASCII)));
    }

    static byte[] ivDe(byte[] K, String nome) throws Exception {
        MessageDigest md = MessageDigest.getInstance("SHA-256");
        md.update(K);
        md.update(("|iv|" + nome).getBytes(StandardCharsets.UTF_8));
        byte[] iv = new byte[16];
        System.arraycopy(md.digest(), 0, iv, 0, 16);
        return iv;
    }

    static String hex(byte[] b) {
        StringBuilder s = new StringBuilder();
        for (byte x : b) s.append(String.format("%02x", x & 0xff));
        return s.toString();
    }

    // a chave fica guardada no app (files/chave): as texturas HD e as atualizações de dados abrem com ela depois
    static void guardarChave(Context c, byte[] K) throws Exception {
        try (FileOutputStream o = new FileOutputStream(new File(c.getFilesDir(), "chave"))) { o.write(K); }
    }

    static byte[] chaveGuardada(Context c) {
        File f = new File(c.getFilesDir(), "chave");
        if (f.length() != 32) return null;
        try {
            return lerArquivo(f);
        } catch (Exception e) {
            return null;
        }
    }

    // ------------------------------------------------------------------ onde estão as partes de um grupo
    static final class Fonte {
        String grupo, versao = "";
        File pasta;                                                     // partes baixadas à mão
        Atualizador.Asset manifesto;                                    // ou na release
        final List<Atualizador.Asset> partes = new ArrayList<>();

        String nomeParte(int i) { return String.format(java.util.Locale.ROOT, "%s__sfxt-%02d.bin", grupo, i + 1); }
    }

    // as partes já baixadas à mão (numa pasta, com os nomes da release) valem no lugar do download
    static Fonte acharLocal(String grupo, File... pastas) {
        for (File d : pastas) {
            if (d == null || !new File(d, grupo + "__manifesto.bin").isFile()) continue;
            Fonte f = new Fonte();
            f.grupo = grupo;
            f.pasta = d;
            return f;
        }
        return null;
    }

    // A release mais nova que traz o grupo: uma release só com o APK novo não leva os pacotes outra vez.
    static Fonte acharNaRede(String grupo) throws Exception {
        HttpURLConnection h = abrirUrl("https://api.github.com/repos/" + Atualizador.REPO + "/releases?per_page=30", 0);
        h.setRequestProperty("Accept", "application/vnd.github+json");
        int cod = h.getResponseCode();
        if (cod == 404) throw new Erro(Tr.t("nenhuma versão publicada para baixar"));
        if (cod != 200) throw new Erro("GitHub " + cod);
        JSONArray rs;
        try (InputStream in = h.getInputStream()) {
            rs = new JSONArray(new String(lerTudo(in), StandardCharsets.UTF_8));
        }
        for (int i = 0; i < rs.length(); i++) { // da mais nova para a mais antiga
            JSONObject r = rs.getJSONObject(i);
            if (r.optBoolean("draft") || r.optBoolean("prerelease")) continue;
            JSONArray as = r.optJSONArray("assets");
            if (as == null) continue;
            Fonte f = new Fonte();
            f.grupo = grupo;
            f.versao = r.optString("tag_name");
            for (int k = 0; k < as.length(); k++) {
                JSONObject a = as.getJSONObject(k);
                Atualizador.Asset x = new Atualizador.Asset();
                x.nome = a.optString("name");
                x.url = a.optString("browser_download_url");
                x.tamanho = a.optLong("size");
                if (x.nome.equals(grupo + "__manifesto.bin")) f.manifesto = x;
                else if (x.nome.startsWith(grupo + "__sfxt-")) f.partes.add(x);
            }
            if (f.manifesto != null) {
                Collections.sort(f.partes, (a, b) -> a.nome.compareTo(b.nome));
                return f;
            }
        }
        return null;
    }

    // ------------------------------------------------------------------ pacote
    static final class Pacote {
        JSONObject cab, man;
        String id; // SHA-256 do manifesto: muda quando o pacote muda (as anotações de arquivos prontos recomeçam)
    }

    static Pacote abrir(Fonte f, byte[] K) throws Exception {
        byte[] b;
        if (f.pasta != null) b = lerArquivo(new File(f.pasta, f.grupo + "__manifesto.bin"));
        else {
            HttpURLConnection h = abrirUrl(f.manifesto.url, 0);
            if (h.getResponseCode() != 200) throw new Erro("GitHub " + h.getResponseCode());
            try (InputStream in = h.getInputStream()) { b = lerTudo(in); }
        }
        if (b.length < 10 || !new String(b, 0, 6, StandardCharsets.US_ASCII).equals("VTPK1\n")) throw new Erro(Tr.t("manifesto ruim"));
        int n = (b[6] & 0xff) | (b[7] & 0xff) << 8 | (b[8] & 0xff) << 16 | (b[9] & 0xff) << 24;
        Pacote p = new Pacote();
        p.cab = new JSONObject(new String(b, 10, n, StandardCharsets.UTF_8));
        if (!verificaChave(K).equals(p.cab.optString("verifica_chave")))
            throw new Erro(Tr.t("A chave não confere: o PKG ou o work.bin não são os do jogo americano"));
        Cipher c = ctr(K, ivDe(K, "manifesto"));
        p.man = new JSONObject(new String(inflar(c.doFinal(b, 10 + n, b.length - 10 - n)), StandardCharsets.UTF_8));
        p.id = hex(MessageDigest.getInstance("SHA-256").digest(b));
        JSONArray t = p.man.getJSONArray("partes");
        if (f.pasta == null && f.partes.size() != t.length())
            throw new Erro(Tr.t("A release não tem todas as partes de ") + f.grupo);
        return p;
    }

    // o fluxo lógico (as partes uma depois da outra), a partir de um deslocamento, da rede ou da pasta
    static final class Fluxo extends InputStream {
        private final Fonte f;
        private final long[] inicio;
        private int parte = -1;
        private InputStream atual;
        long pos;

        Fluxo(Fonte f, Pacote p, long pos) throws Exception {
            this.f = f;
            JSONArray t = p.man.getJSONArray("partes");
            inicio = new long[t.length() + 1];
            for (int i = 0; i < t.length(); i++) inicio[i + 1] = inicio[i] + t.getLong(i);
            this.pos = pos;
            abrirParte();
        }

        private void abrirParte() throws IOException {
            if (atual != null) atual.close();
            atual = null;
            parte = 0;
            while (parte + 1 < inicio.length && pos >= inicio[parte + 1]) parte++;
            if (parte >= inicio.length - 1) return; // fim do fluxo
            long dentro = pos - inicio[parte];
            if (f.pasta != null) {
                File a = new File(f.pasta, f.nomeParte(parte));
                if (a.length() != inicio[parte + 1] - inicio[parte]) throw new IOException(Tr.t("Parte incompleta: ") + a.getName());
                FileInputStream in = new FileInputStream(a);
                in.getChannel().position(dentro);
                atual = in;
                return;
            }
            HttpURLConnection h = abrirUrl(f.partes.get(parte).url, dentro);
            int cod = h.getResponseCode();
            if (cod != 200 && cod != 206) throw new IOException(Tr.t("Download falhou: ") + cod);
            InputStream in = h.getInputStream();
            if (cod == 200 && dentro > 0) { // o servidor ignorou o Range: pula até o ponto
                long pular = dentro;
                byte[] lixo = new byte[1 << 16];
                while (pular > 0) {
                    int n = in.read(lixo, 0, (int) Math.min(lixo.length, pular));
                    if (n <= 0) throw new IOException(Tr.t("download incompleto"));
                    pular -= n;
                }
            }
            atual = in;
        }

        @Override
        public int read() throws IOException {
            byte[] b = new byte[1];
            return read(b, 0, 1) <= 0 ? -1 : b[0] & 0xff;
        }

        @Override
        public int read(byte[] b, int o, int n) throws IOException {
            while (true) {
                if (atual == null) return -1;
                int r = atual.read(b, o, (int) Math.min(n, inicio[parte + 1] - pos));
                if (r > 0) {
                    pos += r;
                    if (pos >= inicio[parte + 1]) abrirParte(); // a próxima parte
                    return r;
                }
                if (pos < inicio[parte + 1]) throw new IOException(Tr.t("download incompleto"));
                abrirParte();
            }
        }

        void lerTudo(byte[] b, int n) throws IOException {
            for (int o = 0; o < n; ) {
                int r = read(b, o, n - o);
                if (r <= 0) throw new IOException(Tr.t("Pacote cortado"));
                o += r;
            }
        }

        @Override
        public void close() throws IOException {
            if (atual != null) atual.close();
        }
    }

    // ------------------------------------------------------------------ instalar
    private static File anotacoes(File destino, String grupo) { return new File(destino, "data/vitart_instalado_" + grupo + ".txt"); }

    // o grupo foi instalado por inteiro nesta pasta?
    static boolean instalado(File destino, String grupo) {
        try {
            List<String> l = Files.readAllLines(anotacoes(destino, grupo).toPath(), StandardCharsets.UTF_8);
            return !l.isEmpty() && "completo".equals(l.get(l.size() - 1));
        } catch (Exception e) {
            return false;
        }
    }

    // Decifra e grava cada arquivo do pacote em destino enquanto o fluxo chega, conferindo o SHA-256 de cada um.
    static void instalar(Fonte f, Pacote p, byte[] K, File destino, String etapa, Aviso av, Cancelar c) throws Exception {
        JSONArray arqs = p.man.getJSONArray("arquivos");
        long total = p.man.optLong("original", 0), feito = 0;
        // arquivos já prontos de uma tentativa anterior com o MESMO pacote
        File anot = anotacoes(destino, p.cab.optString("grupo", f.grupo));
        //noinspection ResultOfMethodCallIgnored
        anot.getParentFile().mkdirs();
        Set<String> prontos = new HashSet<>();
        boolean mesmo = false;
        try {
            List<String> l = Files.readAllLines(anot.toPath(), StandardCharsets.UTF_8);
            mesmo = !l.isEmpty() && l.get(0).equals("pacote " + p.id);
            if (mesmo) prontos.addAll(l);
        } catch (Exception ignorada) {
            // primeira tentativa
        }
        if (!mesmo) try (OutputStream o = new FileOutputStream(anot)) {
            o.write(("pacote " + p.id + "\n").getBytes(StandardCharsets.UTF_8));
        }
        byte[] buf = new byte[1 << 20], out = new byte[1 << 20];
        Fluxo fl = null;
        try (OutputStream anotar = new FileOutputStream(anot, true)) {
            for (int i = 0; i < arqs.length(); i++) {
                c.conferir();
                JSONObject a = arqs.getJSONObject(i);
                String rel = a.getString("p");
                long n = a.optLong("n", -1), z = a.getLong("z"), o = a.getLong("o");
                File alvo = new File(destino, rel);
                if (!alvo.getCanonicalPath().startsWith(destino.getCanonicalPath() + File.separator))
                    throw new Erro(Tr.t("caminho fora da pasta: ") + rel);
                if (prontos.contains(rel) && alvo.isFile() && (n < 0 || alvo.length() == n)) { // pronto antes
                    feito += Math.max(0, n);
                    av.andou(etapa, feito, total);
                    continue;
                }
                // o fluxo vai em frente; buraco grande (arquivos já prontos) = reabrir no ponto (Range)
                if (fl == null || fl.pos > o || o - fl.pos > (16 << 20)) {
                    if (fl != null) fl.close();
                    fl = new Fluxo(f, p, o);
                }
                while (fl.pos < o) fl.lerTudo(buf, (int) Math.min(buf.length, o - fl.pos));
                //noinspection ResultOfMethodCallIgnored
                alvo.getParentFile().mkdirs();
                File tmp = new File(alvo.getPath() + ".instalando");
                Cipher dec = ctr(K, ivDe(K, rel));
                MessageDigest md = MessageDigest.getInstance("SHA-256");
                Inflater inf = a.optInt("c") == 1 ? new Inflater(true) : null;
                long gravado = 0;
                try (OutputStream os = new FileOutputStream(tmp)) {
                    for (long lido = 0; lido < z; ) {
                        c.conferir();
                        int k = (int) Math.min(buf.length, z - lido);
                        fl.lerTudo(buf, k);
                        lido += k;
                        byte[] claro = dec.update(buf, 0, k);
                        if (claro == null) continue;
                        if (inf == null) {
                            md.update(claro);
                            os.write(claro);
                            gravado += claro.length;
                            feito += claro.length;
                        } else {
                            inf.setInput(claro);
                            int r;
                            while ((r = inf.inflate(out)) > 0) {
                                md.update(out, 0, r);
                                os.write(out, 0, r);
                                gravado += r;
                                feito += r;
                            }
                        }
                        av.andou(etapa, feito, total);
                    }
                } finally {
                    if (inf != null) inf.end();
                }
                if (!hex(md.digest()).equals(a.getString("h")) || (n >= 0 && gravado != n)) {
                    //noinspection ResultOfMethodCallIgnored
                    tmp.delete();
                    throw new Erro(Tr.t("Arquivo corrompido: ") + rel);
                }
                //noinspection ResultOfMethodCallIgnored
                alvo.delete();
                if (!tmp.renameTo(alvo)) throw new Erro(Tr.t("não deu para gravar ") + rel);
                //noinspection ResultOfMethodCallIgnored
                alvo.setLastModified(a.optLong("m", System.currentTimeMillis()));
                anotar.write((rel + "\n").getBytes(StandardCharsets.UTF_8));
                anotar.flush();
            }
            JSONArray vaz = p.man.optJSONArray("vazias");
            if (vaz != null) for (int i = 0; i < vaz.length(); i++) //noinspection ResultOfMethodCallIgnored
                new File(destino, vaz.getString(i)).mkdirs();
            anotar.write("completo\n".getBytes(StandardCharsets.UTF_8));
        } finally {
            if (fl != null) fl.close();
        }
    }

    // ------------------------------------------------------------------ app do Vita (PKG + work.bin)
    static void extrairApp(Context ctx, File pkg, File rif, File destinoGame, Aviso av, Cancelar c) throws Exception {
        //noinspection ResultOfMethodCallIgnored
        destinoGame.mkdirs();
        String exe = ctx.getApplicationInfo().nativeLibraryDir + "/libpfs_extrair.so";
        Process pr = new ProcessBuilder(exe, pkg.getPath(), rif.getPath(), destinoGame.getPath()).redirectErrorStream(true).start();
        String etapa = Tr.t("Tirando o jogo do PKG"), erro = null, pronto = null;
        try (BufferedReader r = new BufferedReader(new InputStreamReader(pr.getInputStream(), StandardCharsets.UTF_8))) {
            String l;
            while ((l = r.readLine()) != null) {
                try {
                    c.conferir();
                } catch (Erro e) {
                    pr.destroy();
                    throw e;
                }
                if (l.startsWith("etapa ")) etapa = l.endsWith("pfs") ? Tr.t("Decifrando o jogo (PFS)") : Tr.t("Tirando o jogo do PKG");
                else if (l.startsWith("progresso ")) {
                    String[] v = l.substring(10).trim().split(" ");
                    if (v.length == 2) av.andou(etapa, Long.parseLong(v[0]), Long.parseLong(v[1]));
                } else if (l.startsWith("pronto ")) pronto = l.substring(7);
                else if (l.startsWith("erro ")) erro = l.substring(5);
            }
        }
        int code = pr.waitFor();
        if (code != 0 || pronto == null)
            throw new Erro(Tr.t("Não deu para tirar o jogo do PKG: ") + (erro != null ? erro : Tr.t("código ") + code));
    }

    // ------------------------------------------------------------------ apoio
    static HttpURLConnection abrirUrl(String url, long desde) throws IOException {
        HttpURLConnection h = (HttpURLConnection) new URL(url).openConnection();
        h.setRequestProperty("User-Agent", "SFxT-android");
        h.setInstanceFollowRedirects(true);
        h.setConnectTimeout(20000);
        h.setReadTimeout(60000);
        if (desde > 0) h.setRequestProperty("Range", "bytes=" + desde + "-");
        return h;
    }

    static Cipher ctr(byte[] K, byte[] iv) throws Exception {
        Cipher c = Cipher.getInstance("AES/CTR/NoPadding");
        c.init(Cipher.DECRYPT_MODE, new SecretKeySpec(K, "AES"), new IvParameterSpec(iv));
        return c;
    }

    static byte[] inflar(byte[] z) throws Exception {
        Inflater inf = new Inflater(true);
        inf.setInput(z);
        ByteArrayOutputStream o = new ByteArrayOutputStream(z.length * 4);
        byte[] buf = new byte[1 << 16];
        while (!inf.finished()) {
            int n = inf.inflate(buf);
            if (n == 0 && (inf.needsInput() || inf.needsDictionary())) break;
            o.write(buf, 0, n);
        }
        inf.end();
        return o.toByteArray();
    }

    static byte[] lerArquivo(File f) throws Exception {
        byte[] b = new byte[(int) f.length()];
        try (FileInputStream in = new FileInputStream(f)) {
            int o = 0, n;
            while (o < b.length && (n = in.read(b, o, b.length - o)) > 0) o += n;
        }
        return b;
    }

    static byte[] lerTudo(InputStream in) throws Exception {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        byte[] b = new byte[1 << 16];
        int n;
        while ((n = in.read(b)) > 0) o.write(b, 0, n);
        return o.toByteArray();
    }

    private Instalador() {}
}

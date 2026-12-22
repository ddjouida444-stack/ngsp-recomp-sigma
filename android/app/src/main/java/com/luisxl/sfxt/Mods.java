package com.luisxl.sfxt;

import java.io.File;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.TreeSet;
import java.util.zip.ZipEntry;
import java.util.zip.ZipInputStream;

// Mods de PC (pasta "mods" ao lado de data/). A adaptação para o Vita é do nativo, na abertura do jogo
// (games/sfxt/mods.cpp); aqui só a lista, o estado (mods/vitart_mods.txt) e instalar de um .zip.
// A roupa do mod não substitui a original: vai para a vaga de DLC "Trocada" ou "Alternativa" do lutador (2 por lutador).
// A mesma regra do nativo: um mod é uma pasta com arquivos dentro; as de cima só agrupam (um pacote com vários).
final class Mods {
    static final String ARQ = "vitart_mods.txt";

    static final class Mod {
        String id;        // caminho dentro de mods/, com '/'
        String nome;      // a última pasta
        String grupo;     // as de cima (o pacote), ou ""
        String alvos;     // o que ele troca, pelos nomes dos arquivos (CNL_01, ...)
        int arquivos;
        boolean ligado;
        int estado;       // 0 desligado, 1 vaga automática, 2 Trocada, 3 Alternativa
        int vaga;         // a vaga que o jogo vai dar (2 ou 3), 0 = nenhuma (desligado ou o lutador já tem 2)
        String lutadores = ""; // RYU, KAZ ... (de alvos)
    }

    // A mesma regra do nativo (games/sfxt/mods.cpp): os de vaga escolhida primeiro, a automática pega a que sobrar;
    // por lutador cabem 2 (Trocada e Alternativa). Serve para a tela mostrar o que vai acontecer de verdade.
    static void calcularVagas(List<Mod> mods) {
        Map<String, java.util.Set<Integer>> ocupadas = new java.util.HashMap<>();
        List<Mod> ordem = new ArrayList<>();
        for (Mod m : mods) {
            m.vaga = 0;
            TreeSet<String> l = new TreeSet<>();
            for (String a : m.alvos.split(", ")) if (a.length() >= 3) l.add(a.substring(0, 3));
            m.lutadores = String.join(", ", l);
            if (m.estado != 0) ordem.add(m);
        }
        for (int passo = 0; passo < 2; passo++) // 1º os de vaga escolhida, depois os automáticos
            for (Mod m : ordem) {
                if ((m.estado > 1) != (passo == 0) || m.lutadores.isEmpty()) continue;
                int vaga = 0;
                for (String lut : m.lutadores.split(", ")) {
                    java.util.Set<Integer> o = ocupadas.computeIfAbsent(lut, k -> new java.util.HashSet<>());
                    int v = 0;
                    for (int c : new int[]{2, 3}) {
                        if (m.estado > 1 && c != m.estado) continue;
                        if (!o.contains(c)) { v = c; break; }
                    }
                    if (v != 0) o.add(v);
                    if (vaga == 0) vaga = v;
                }
                m.vaga = vaga;
            }
    }

    static File pasta(File raiz) { return new File(raiz, "mods"); }

    static List<Mod> listar(File raiz) {
        List<Mod> out = new ArrayList<>();
        File base = pasta(raiz);
        if (!base.isDirectory()) return out;
        Map<String, Integer> estado = estados(raiz);
        achar(base, base, out);
        for (Mod m : out) {
            Integer e = estado.get(m.id);
            m.estado = e == null ? 1 : e; // mod novo começa ligado, na vaga automática
            m.ligado = m.estado != 0;
        }
        calcularVagas(out);
        return out;
    }

    private static void achar(File base, File p, List<Mod> out) {
        File[] fs = p.listFiles();
        if (fs == null) return;
        Arrays.sort(fs);
        boolean tem = false;
        for (File f : fs) if (f.isFile() && !f.getName().equals(ARQ)) tem = true;
        if (!tem) {
            for (File f : fs) if (f.isDirectory()) achar(base, f, out);
            return;
        }
        Mod m = new Mod();
        m.id = base.toURI().relativize(p.toURI()).getPath();
        if (m.id.endsWith("/")) m.id = m.id.substring(0, m.id.length() - 1);
        int b = m.id.lastIndexOf('/');
        m.nome = b < 0 ? m.id : m.id.substring(b + 1);
        m.grupo = b < 0 ? "" : m.id.substring(0, b);
        TreeSet<String> alvos = new TreeSet<>();
        m.arquivos = contar(p, alvos);
        StringBuilder s = new StringBuilder();
        for (String a : alvos) s.append(s.length() > 0 ? ", " : "").append(a);
        m.alvos = s.toString();
        out.add(m);
    }

    // arquivos do mod (as subpastas são variantes: contam, mas o nome do alvo vem de todos)
    private static int contar(File p, TreeSet<String> alvos) {
        int n = 0;
        File[] fs = p.listFiles();
        if (fs == null) return 0;
        for (File f : fs) {
            if (f.isDirectory()) continue;
            n++;
            String nm = f.getName();
            // CNL_01.obj.emb -> CNL_01 (personagem e roupa); outros arquivos ficam só na contagem
            if (nm.length() >= 6 && nm.charAt(3) == '_' && Character.isLetterOrDigit(nm.charAt(4)) && Character.isLetterOrDigit(nm.charAt(5)))
                alvos.add(nm.substring(0, 6).toUpperCase(java.util.Locale.ROOT));
        }
        return n;
    }

    static Map<String, Integer> estados(File raiz) {
        Map<String, Integer> m = new LinkedHashMap<>();
        File f = new File(pasta(raiz), ARQ);
        if (!f.isFile()) return m;
        try {
            for (String l : new String(java.nio.file.Files.readAllBytes(f.toPath()), StandardCharsets.UTF_8).split("\r?\n"))
                if (l.length() > 2 && l.charAt(0) >= '0' && l.charAt(0) <= '3' && l.charAt(1) == ' ') m.put(l.substring(2), l.charAt(0) - '0');
        } catch (Exception ignored) {
        }
        return m;
    }

    // Ligar um mod num lutador que já tem as 2 vagas tomadas: desliga o mais antigo dele (o que está há mais tempo
    // sem ser mexido; o arquivo guarda a ordem: definir() põe o último mexido no fim; quem nunca foi mexido é o mais antigo).
    // Se o mod pediu uma vaga certa (Trocada/Alternativa), sai quem está nela. Devolve os nomes desligados.
    static List<String> abrirVaga(File raiz, List<Mod> mods, Mod m) {
        List<String> fora = new ArrayList<>();
        calcularVagas(mods);
        for (int volta = 0; volta < 4 && m.estado != 0 && m.vaga == 0 && !m.lutadores.isEmpty(); volta++) {
            List<String> ordem = new ArrayList<>(estados(raiz).keySet());
            java.util.Set<String> meus = new java.util.HashSet<>(Arrays.asList(m.lutadores.split(", ")));
            Mod velho = null;
            int idadeVelho = Integer.MAX_VALUE;
            for (Mod o : mods) {
                if (o == m || o.estado == 0 || o.vaga == 0) continue;
                if (m.estado > 1 && o.vaga != m.estado) continue;
                boolean mesmo = false;
                for (String l : o.lutadores.split(", ")) if (meus.contains(l)) mesmo = true;
                if (!mesmo) continue;
                int idade = ordem.indexOf(o.id); // -1 = nunca mexido = o mais antigo
                if (velho == null || idade < idadeVelho) { velho = o; idadeVelho = idade; }
            }
            if (velho == null) break;
            // se ainda há outra vaga livre (ex.: o mod trocou de Trocada para Alternativa), o velho só muda de vaga
            if (velho.estado > 1) {
                int antes = velho.estado;
                velho.estado = 1;
                calcularVagas(mods);
                if (velho.vaga != 0 && m.vaga != 0) { definir(raiz, velho.id, 1); break; }
                velho.estado = antes;
                calcularVagas(mods);
            }
            velho.estado = 0;
            velho.ligado = false;
            definir(raiz, velho.id, 0);
            fora.add(velho.nome);
            calcularVagas(mods);
        }
        return fora;
    }

    static void definir(File raiz, String id, int estado) {
        Map<String, Integer> m = estados(raiz);
        m.remove(id); // o último mexido vai para o fim (a ordem diz quem é o mais antigo)
        m.put(id, estado);
        StringBuilder s = new StringBuilder();
        for (Map.Entry<String, Integer> e : m.entrySet()) s.append(e.getValue()).append(' ').append(e.getKey()).append('\n');
        File base = pasta(raiz);
        //noinspection ResultOfMethodCallIgnored
        base.mkdirs();
        try (OutputStream o = new FileOutputStream(new File(base, ARQ))) {
            o.write(s.toString().getBytes(StandardCharsets.UTF_8));
        } catch (Exception ignored) {
        }
    }

    // .zip baixado do PC -> mods/<nome do zip>/ como veio (as pastas de dentro viram mods ou grupos pela regra acima)
    static String instalarZip(File raiz, InputStream in, String nomeArquivo) throws Exception {
        String nome = nomeArquivo == null ? "mod" : nomeArquivo;
        int b = Math.max(nome.lastIndexOf('/'), nome.lastIndexOf(':'));
        if (b >= 0) nome = nome.substring(b + 1);
        String baixo = nome.toLowerCase(java.util.Locale.ROOT);
        if (baixo.endsWith(".7z") || baixo.endsWith(".rar"))
            throw new Exception(Tr.t("o celular só abre .zip; extraia no PC e copie a pasta para ") + "mods/");
        if (baixo.endsWith(".zip")) nome = nome.substring(0, nome.length() - 4);
        nome = nome.replaceAll("[\\\\/:*?\"<>|]", "_").trim();
        if (nome.isEmpty()) nome = "mod";
        File destino = new File(pasta(raiz), nome);
        for (int i = 2; destino.exists(); i++) destino = new File(pasta(raiz), nome + " (" + i + ")");
        String canon = destino.getCanonicalPath() + File.separator;
        int n = 0;
        byte[] buf = new byte[1 << 16];
        try (ZipInputStream z = new ZipInputStream(in)) {
            for (ZipEntry e; (e = z.getNextEntry()) != null; ) {
                File f = new File(destino, e.getName());
                if (!f.getCanonicalPath().startsWith(canon)) throw new Exception(Tr.t("zip com caminho fora da pasta"));
                if (e.isDirectory()) {
                    //noinspection ResultOfMethodCallIgnored
                    f.mkdirs();
                    continue;
                }
                //noinspection ResultOfMethodCallIgnored
                f.getParentFile().mkdirs();
                try (OutputStream o = new FileOutputStream(f)) {
                    for (int r; (r = z.read(buf)) > 0; ) o.write(buf, 0, r);
                }
                n++;
            }
        }
        if (n == 0) throw new Exception(Tr.t("zip vazio"));
        return destino.getName();
    }
}

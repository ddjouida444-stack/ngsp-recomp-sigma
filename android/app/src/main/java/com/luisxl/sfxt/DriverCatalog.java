package com.luisxl.sfxt;

import android.content.Context;
import android.os.Build;
import android.util.Log;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.HashMap;
import java.util.HashSet;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.Set;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

// Os drivers Vulkan por GPU: cada seção (Adreno, Xclipse, Mali, PowerVR) tem as suas fontes no GitHub, e de cada fonte
// vale só o arquivo mais novo que casa com o padrão e tem sha256 publicado. A seção da GPU do aparelho é consultada
// sozinha; as outras só quando abertas na tela. Pacotes no formato AdrenoTools (meta.json + .so) ou o zip de par
// (manifest.json com a metade android), que o Drivers.instalarZip desmonta.
final class DriverCatalog {
    private static final String TAG = "DriverCatalog";
    static final long INTERVALO_MS = 3_600_000L;

    // ---------------------------------------------------------------- seções
    enum Secao {
        ADRENO("ADRENO", 0xFF34E06A, 0xFF1FB34E), XCLIPSE("XCLIPSE", 0xFF35B8FF, 0xFF1E7EE8),
        MALI("MALI", 0xFFFFB21F, 0xFFFF7A00), POWERVR("POWERVR", 0xFFC15CFF, 0xFF4D8BFF);

        final String nome;
        final int cor1, cor2; // a palavra GPU do selo, em degradê de cima para baixo

        Secao(String n, int c1, int c2) { nome = n; cor1 = c1; cor2 = c2; }
    }

    static Secao secao(GpuInfo g) {
        if (g.familia.adreno()) return Secao.ADRENO;
        if (g.xclipse()) return Secao.XCLIPSE;
        if (g.familia.mali()) return Secao.MALI;
        if (g.familia == GpuInfo.Familia.POWERVR) return Secao.POWERVR;
        return null;
    }

    // ---------------------------------------------------------------- fontes
    interface Serve { boolean de(GpuInfo g); }

    interface Versao { String de(String nome, String tag); }

    static final class Fonte {
        final String id, rotulo, repo, nota;
        final Secao secao;
        final Pattern arquivo;
        final boolean prerelease, experimental;
        final Serve serve;
        final Versao versao;

        Fonte(String id, Secao s, String rotulo, String repo, String padrao, boolean pre, boolean exp, String nota, Serve serve, Versao v) {
            this.id = id; secao = s; this.rotulo = rotulo; this.repo = repo; arquivo = Pattern.compile(padrao);
            prerelease = pre; experimental = exp; this.nota = nota; this.serve = serve; versao = v;
        }
    }

    private static final Versao DATA = (nome, tag) -> ""; // tag fixa (pacotes de par): vale a data da publicação

    private static final Versao DA_TAG = (nome, tag) -> tag.replaceFirst("^[vV](?=\\d)", "");

    private static Versao doNome(String regex) {
        Pattern p = Pattern.compile(regex);
        return (nome, tag) -> {
            Matcher m = p.matcher(nome);
            return m.find() ? m.group(1) : DA_TAG.de(nome, tag);
        };
    }

    private static Versao daTagNumero() {
        Pattern p = Pattern.compile("(\\d+(?:\\.\\d+)+)");
        return (nome, tag) -> {
            Matcher m = p.matcher(tag);
            return m.find() ? m.group(1) : tag;
        };
    }

    private static Set<Integer> nums(int... n) {
        Set<Integer> s = new HashSet<>();
        for (int x : n) s.add(x);
        return s;
    }

    private static Serve mali(Set<Integer> modelos) {
        return g -> {
            if (!g.familia.mali()) return false;
            Integer n = GpuInfo.numeroMali(g.nome);
            return n != null && modelos.contains(n);
        };
    }

    // Adreno onde o Turnip desenha: as 6xx de entrada (605-614) ficam de fora
    static boolean adrenoTurnip(GpuInfo g) {
        return g.familia.adreno() && !(g.familia == GpuInfo.Familia.A6XX && g.modelo >= 600 && g.modelo < 615);
    }

    private static final String NAO_ADRENO = "The412Banner/droiddeck-nonadreno-drivers";
    static final Set<Integer> MALI_SX2 = nums(31, 51, 52, 76, 57, 68, 77, 78, 310, 510, 610, 710, 615, 715, 620, 720);
    static final Set<Integer> PANVK_KBASE = nums(57, 68, 77, 78, 310, 510, 610, 710);

    static final List<Fonte> FONTES = Arrays.asList(
            // ---- Adreno: Turnip enxutos (um arquivo por versão)
            new Fonte("tu-unificado", Secao.ADRENO, "Turnip unificado", "MrPurple666/purple-turnip",
                    "^turnip_mrpurple_T\\d+.*\\.adpkg\\.zip$", false, false, Tr.t("Adreno 6xx/7xx/8xx · Android 11+"),
                    g -> adrenoTurnip(g) && g.familia != GpuInfo.Familia.A7XX_BAIXO && Build.VERSION.SDK_INT >= 30,
                    doNome("_(T\\d+)")),
            new Fonte("tu-mainline", Secao.ADRENO, "Turnip mainline", "whitebelyash/freedreno_turnip-CI",
                    "^mainline-turnip-V\\d+\\.zip$", false, false, Tr.t("Adreno 6xx/7xx · Mesa sem mudanças"),
                    g -> adrenoTurnip(g) && g.familia != GpuInfo.Familia.A8XX, doNome("-(V\\d+)\\.zip$")),
            new Fonte("tu-r", Secao.ADRENO, "Turnip", "K11MCH1/AdrenoToolsDrivers",
                    "^Turnip_v[\\d.]+_R\\d+\\.zip$", false, false, "Adreno 6xx/7xx",
                    g -> adrenoTurnip(g) && g.familia != GpuInfo.Familia.A8XX, doNome("^Turnip_v([\\d.]+_R\\d+)")),
            new Fonte("tu-r-a8xx", Secao.ADRENO, "Turnip A8xx", "K11MCH1/AdrenoToolsDrivers",
                    "^turnip_a8xx\\.zip$", false, false, "Adreno 8xx",
                    g -> g.familia == GpuInfo.Familia.A8XX, DA_TAG),
            new Fonte("tu-6x7x", Secao.ADRENO, "Turnip", "The412Banner/Banners-Turnip",
                    "^Turnip-v[\\d.]+-\\d+\\.zip$", false, false, "Adreno 6xx/7xx",
                    g -> adrenoTurnip(g) && (g.familia == GpuInfo.Familia.A6XX || g.familia == GpuInfo.Familia.A7XX
                            || g.familia == GpuInfo.Familia.ADRENO_DESCONHECIDO), doNome("^Turnip-v([\\d.]+-\\d{8})")),
            new Fonte("tu-8xx", Secao.ADRENO, "Turnip A8xx", "The412Banner/Banners-Turnip",
                    "^Turnip-v[\\d.]+-\\d+-A8xx\\.zip$", false, false, "Adreno 8xx",
                    g -> g.familia == GpuInfo.Familia.A8XX, doNome("^Turnip-v([\\d.]+-\\d{8})")),
            new Fonte("tu-710", Secao.ADRENO, "Turnip A710/A720", "The412Banner/Banners-Turnip",
                    "^Turnip-v[\\d.]+-\\d+-710-720-Test\\.zip$", false, true, Tr.t("Adreno 710/720/722 (teste)"),
                    g -> g.familia == GpuInfo.Familia.A7XX_BAIXO, doNome("^Turnip-v([\\d.]+-\\d{8})")),
            new Fonte("tu-oneui", Secao.ADRENO, "Turnip One UI", "The412Banner/Banners-Turnip",
                    "^Turnip-v[\\d.]+-\\d+-8G2-OneUI\\.zip$", false, false, Tr.t("Snapdragon 8 Gen 2 com One UI"),
                    g -> g.oneUi8Gen2, doNome("^Turnip-v([\\d.]+-\\d{8})")),
            // ---- Xclipse (Samsung, RDNA): RADV
            new Fonte("radv", Secao.XCLIPSE, "RADV Xclipse", NAO_ADRENO, "^RADV-Xclipse-Pair\\.zip$", true, true,
                    "Xclipse 920/930/940", GpuInfo::xclipse, DATA),
            new Fonte("radv-upstream", Secao.XCLIPSE, "RADV Xclipse upstream", NAO_ADRENO, "^RADV-Xclipse-upstream-Pair\\.zip$", true, true,
                    Tr.t("Xclipse 950/960 e mais novas"), GpuInfo::xclipse, DATA),
            // ---- Mali: MaliSX2 e PanVK (kbase, o driver de kernel que os celulares trazem)
            new Fonte("malisx2", Secao.MALI, "MaliSX2", "bmdhacks/malisx2", "^malisx2-[\\d.]+-[0-9a-f]+\\.zip$", false, true,
                    "Mali G31-G78, G310-G720", mali(MALI_SX2), doNome("^malisx2-([\\d.]+)-")),
            new Fonte("panvk", Secao.MALI, "PanVK kbase", "faux123/panvk-faux123-driver-rg556", "^panvk_faux123_v[\\d.]+\\.adpkg\\.zip$",
                    false, true, "Mali G57/G68/G77/G78, G310-G710", mali(PANVK_KBASE), doNome("_v([\\d.]+)\\.adpkg")),
            new Fonte("panvk-g57", Secao.MALI, "PanVK G57", "HaziqDanish211/ZyqDriversMali", "^(mali-panvk|zyqdriversmali)-g57-.*\\.adpkg\\.zip$",
                    false, true, "Mali-G57", mali(nums(57)), DA_TAG),
            new Fonte("panvk-g76", Secao.MALI, "PanVK G76", "soulexit/panvk-kirin990", "^panvk-g76-kirin990-[\\d.]+\\.zip$",
                    true, true, "Mali-G76", mali(nums(76)), doNome("-([\\d.]+)\\.zip$")),
            new Fonte("panvk-g615", Secao.MALI, "PanVK G615", NAO_ADRENO, "^PanVK-Mali-G615-Pair\\.zip$", true, true,
                    "Mali-G615", mali(nums(615)), DATA),
            new Fonte("panvk-g720", Secao.MALI, "PanVK G720", NAO_ADRENO, "^PanVK-Mali-G720-Pair\\.zip$", true, true,
                    "Mali-G720", mali(nums(720)), DATA),
            new Fonte("panvk-g925", Secao.MALI, "PanVK G925", "adesyaefull/panvk-kbase-android-g925-release",
                    "^PanVK-Kbase-Android-g925-.*\\.adpkg\\.zip$", false, true, "Mali-G925", mali(nums(925)), daTagNumero()));
    // (PowerVR: nenhuma fonte; não há driver da comunidade publicado para as PowerVR dos celulares)

    static Fonte fonte(String id) {
        for (Fonte f : FONTES) if (f.id.equals(id)) return f;
        return null;
    }

    static List<Fonte> daSecao(Secao s) {
        List<Fonte> l = new ArrayList<>();
        for (Fonte f : FONTES) if (f.secao == s) l.add(f);
        return l;
    }

    // ---------------------------------------------------------------- arquivos publicados
    static final class Asset {
        String fonte, tag, nome, url, sha256, versao, publicado;
        long tamanho;

        Fonte f() { return fonte(fonte); }

        String titulo() { Fonte f = f(); return (f == null ? fonte : f.rotulo) + " " + versao; }

        String liberacao() { return fonte + "@" + versao; } // o que o teste de driver novo marca como ruim

        JSONObject json() throws Exception {
            return new JSONObject().put("source", fonte).put("tag", tag).put("name", nome).put("url", url).put("size", tamanho)
                    .put("sha256", sha256).put("version", versao).put("published", publicado);
        }

        static Asset de(JSONObject a) {
            Asset x = new Asset();
            x.fonte = a.optString("source"); x.tag = a.optString("tag"); x.nome = a.optString("name"); x.url = a.optString("url");
            x.tamanho = a.optLong("size"); x.sha256 = a.optString("sha256"); x.versao = a.optString("version");
            x.publicado = a.optString("published");
            return x;
        }
    }

    // ---------------------------------------------------------------- consulta guardada (files/drivers/.catalogo2.json)
    static final class Consulta {
        final Map<String, Asset> assets = new LinkedHashMap<>(); // id da fonte -> o mais novo
        final Map<String, Long> quando = new HashMap<>();         // seção -> hora da consulta
        final List<String> falharam = new ArrayList<>();

        long quando(Secao s) { Long q = quando.get(s.name()); return q == null ? 0 : q; }
    }

    private static File arq(Context c, String n) {
        File d = Drivers.base(c);
        //noinspection ResultOfMethodCallIgnored
        d.mkdirs();
        return new File(d, n);
    }

    static synchronized Consulta guardada(Context c) {
        Consulta q = new Consulta();
        try {
            JSONObject j = new JSONObject(new String(Files.readAllBytes(arq(c, ".catalogo2.json").toPath()), StandardCharsets.UTF_8));
            JSONObject a = j.getJSONObject("assets");
            for (java.util.Iterator<String> it = a.keys(); it.hasNext(); ) {
                String k = it.next();
                if (fonte(k) != null) q.assets.put(k, Asset.de(a.getJSONObject(k)));
            }
            JSONObject w = j.optJSONObject("checked");
            for (java.util.Iterator<String> it = w == null ? null : w.keys(); it != null && it.hasNext(); ) {
                String k = it.next();
                q.quando.put(k, w.getLong(k));
            }
            JSONArray f = j.optJSONArray("failed");
            for (int i = 0; f != null && i < f.length(); i++) q.falharam.add(f.getString(i));
        } catch (Exception ignorada) {
            // ainda não consultou
        }
        return q;
    }

    private static synchronized void guardar(Context c, Consulta q) throws IOException {
        try {
            JSONObject a = new JSONObject(), w = new JSONObject();
            for (Map.Entry<String, Asset> e : q.assets.entrySet()) a.put(e.getKey(), e.getValue().json());
            for (Map.Entry<String, Long> e : q.quando.entrySet()) w.put(e.getKey(), e.getValue());
            escrever(arq(c, ".catalogo2.json"), new JSONObject().put("assets", a).put("checked", w)
                    .put("failed", new JSONArray(q.falharam)).toString());
        } catch (Exception e) {
            throw new IOException(e.getMessage(), e);
        }
    }

    static boolean velha(Context c, Secao s) {
        return s != null && System.currentTimeMillis() - guardada(c).quando(s) > INTERVALO_MS;
    }

    // consulta as fontes da seção (um pedido por repositório) e guarda o mais novo de cada fonte
    static Consulta atualizar(Context c, Secao s) throws IOException {
        Consulta q = guardada(c);
        Map<String, List<Fonte>> porRepo = new LinkedHashMap<>();
        for (Fonte f : daSecao(s)) porRepo.computeIfAbsent(f.repo, k -> new ArrayList<>()).add(f);
        if (porRepo.isEmpty()) { q.quando.put(s.name(), System.currentTimeMillis()); guardar(c, q); return q; }
        IOException ultimo = null;
        int falhas = 0;
        for (Map.Entry<String, List<Fonte>> e : porRepo.entrySet()) {
            for (Fonte f : e.getValue()) q.falharam.remove(f.id);
            try {
                int porPagina = e.getKey().equals(NAO_ADRENO) ? 100 : 20;
                JSONArray rels = new JSONArray(baixarTexto("https://api.github.com/repos/" + e.getKey() + "/releases?per_page=" + porPagina));
                Set<String> achou = new HashSet<>();
                for (int i = 0; i < rels.length(); i++) { // a API devolve do mais novo para o mais velho
                    JSONObject r = rels.getJSONObject(i);
                    if (r.optBoolean("draft")) continue;
                    String tag = r.optString("tag_name");
                    JSONArray lista = r.optJSONArray("assets");
                    for (int k = 0; lista != null && k < lista.length(); k++) {
                        JSONObject a = lista.getJSONObject(k);
                        String nome = a.optString("name");
                        for (Fonte f : e.getValue()) {
                            if (achou.contains(f.id) || !f.arquivo.matcher(nome).find()) continue;
                            if (r.optBoolean("prerelease") && !f.prerelease) continue;
                            String sha = sha256GitHub(a.optString("digest"));
                            if (sha == null) continue; // sem soma publicada fica de fora
                            Asset x = new Asset();
                            x.fonte = f.id; x.tag = tag; x.nome = nome; x.url = a.optString("browser_download_url");
                            x.tamanho = a.optLong("size"); x.sha256 = sha; x.publicado = r.optString("published_at");
                            x.versao = f.versao.de(nome, tag).replace('_', ' ');
                            if (x.versao.isEmpty()) x.versao = x.publicado.length() >= 10 ? x.publicado.substring(0, 10) : tag;
                            q.assets.put(f.id, x);
                            achou.add(f.id);
                        }
                    }
                }
                for (Fonte f : e.getValue()) if (!achou.contains(f.id)) q.assets.remove(f.id);
            } catch (Exception ex) {
                falhas++;
                for (Fonte f : e.getValue()) q.falharam.add(f.id);
                ultimo = ex instanceof IOException ? (IOException) ex : new IOException(ex.getMessage(), ex);
                Log.w(TAG, e.getKey() + ": " + ex.getMessage());
            }
        }
        if (falhas == porRepo.size()) throw ultimo != null ? ultimo : new IOException(Tr.t("nenhuma fonte respondeu"));
        q.quando.put(s.name(), System.currentTimeMillis());
        guardar(c, q);
        return q;
    }

    // os drivers da seção já consultados, na ordem das fontes
    static List<Asset> daSecao(Consulta q, Secao s) {
        List<Asset> l = new ArrayList<>();
        for (Fonte f : daSecao(s)) { Asset a = q.assets.get(f.id); if (a != null) l.add(a); }
        return l;
    }

    // ---------------------------------------------------------------- escolha automática
    // As fontes, em ordem de preferência, para a GPU; vazio = o driver do aparelho. Mali e PowerVR ficam no do aparelho
    // no automático (os drivers abertos do Mali são experimentais); no Mali eles aparecem para escolher à mão.
    static List<String> preferencias(GpuInfo g) {
        Secao s = secao(g);
        if (s == Secao.XCLIPSE) {
            Matcher m = Pattern.compile("(?i)xclipse\\s*(\\d{3})\\b").matcher(g.nome);
            boolean novo = !m.find() || Integer.parseInt(m.group(1)) >= 950; // 950/960 dão pane no build antigo
            return novo ? Arrays.asList("radv-upstream", "radv") : Arrays.asList("radv", "radv-upstream");
        }
        if (s != Secao.ADRENO || !adrenoTurnip(g)) return new ArrayList<>();
        if (g.familia == GpuInfo.Familia.A7XX_BAIXO) return Arrays.asList("tu-710");
        List<String> l = new ArrayList<>();
        if (g.oneUi8Gen2) l.add("tu-oneui");
        if (Build.VERSION.SDK_INT >= 30 && g.familia != GpuInfo.Familia.ADRENO_DESCONHECIDO) l.add("tu-unificado");
        l.add(g.familia == GpuInfo.Familia.A8XX ? "tu-8xx" : "tu-6x7x");
        return l;
    }

    // o primeiro preferido que está publicado e não falhou antes
    static Asset recomendado(GpuInfo g, Consulta q, Set<String> ruins) {
        for (String id : preferencias(g)) {
            Asset a = q.assets.get(id);
            Fonte f = fonte(id);
            if (a != null && f != null && f.serve.de(g) && !ruins.contains(a.liberacao())) return a;
        }
        return null;
    }

    // ---------------------------------------------------------------- download
    static String sha256GitHub(String digest) {
        if (digest == null || !digest.startsWith("sha256:")) return null;
        String h = digest.substring(7).toLowerCase(Locale.US);
        return h.matches("[0-9a-f]{64}") ? h : null;
    }

    static String baixarTexto(String url) throws IOException {
        HttpURLConnection c = (HttpURLConnection) new URL(url).openConnection();
        c.setConnectTimeout(15_000);
        c.setReadTimeout(20_000);
        c.setRequestProperty("Accept", "application/vnd.github+json");
        c.setRequestProperty("User-Agent", "SFxT-android");
        try {
            int cod = c.getResponseCode();
            if (cod == 403 || cod == 429) throw new IOException(Tr.t("o GitHub limitou as consultas; tente de novo em alguns minutos"));
            if (cod != 200) throw new IOException(Tr.t("o GitHub respondeu ") + cod);
            try (InputStream in = c.getInputStream()) {
                return new String(lerTudo(in), StandardCharsets.UTF_8);
            }
        } finally {
            c.disconnect();
        }
    }

    interface Progresso { void em(int pct); }

    // baixa o arquivo para o cache e confere o sha256 publicado
    static File baixar(Context c, Asset a, Progresso pr) throws IOException {
        if (a.sha256 == null || a.sha256.isEmpty()) throw new IOException(Tr.t("o arquivo não tem soma de verificação publicada"));
        File alvo = new File(c.getCacheDir(), a.nome);
        HttpURLConnection h = (HttpURLConnection) new URL(a.url).openConnection();
        h.setConnectTimeout(15_000);
        h.setReadTimeout(30_000);
        h.setRequestProperty("User-Agent", "SFxT-android");
        try {
            if (h.getResponseCode() != 200) throw new IOException(Tr.t("download respondeu ") + h.getResponseCode());
            long total = h.getContentLengthLong() > 0 ? h.getContentLengthLong() : a.tamanho;
            MessageDigest md = MessageDigest.getInstance("SHA-256");
            try (InputStream in = h.getInputStream(); FileOutputStream out = new FileOutputStream(alvo)) {
                byte[] buf = new byte[1 << 16];
                long feito = 0;
                for (int n; (n = in.read(buf)) > 0; ) {
                    out.write(buf, 0, n);
                    md.update(buf, 0, n);
                    feito += n;
                    if (pr != null && total > 0) pr.em((int) (feito * 100 / total));
                }
            }
            StringBuilder hex = new StringBuilder();
            for (byte b : md.digest()) hex.append(String.format(Locale.US, "%02x", b));
            if (!hex.toString().equalsIgnoreCase(a.sha256)) {
                //noinspection ResultOfMethodCallIgnored
                alvo.delete();
                throw new IOException(Tr.t("a soma de verificação não confere: download corrompido"));
            }
            return alvo;
        } catch (java.security.NoSuchAlgorithmException e) {
            throw new IOException(e);
        } finally {
            h.disconnect();
        }
    }

    // ---------------------------------------------------------------- o que já foi baixado (sha256 -> id instalado)
    static String instalado(Context c, Asset a) {
        String id = baixados(c).optString("sha256:" + a.sha256, "");
        return !id.isEmpty() && Drivers.instalado(c, id) ? id : null;
    }

    static void registrar(Context c, Asset a, String id) {
        try {
            escrever(arq(c, ".baixados.json"), baixados(c).put("sha256:" + a.sha256, id).toString());
        } catch (Exception ignorada) {
            // baixa de novo na próxima
        }
    }

    static void esquecer(Context c, String id) {
        try {
            JSONObject d = baixados(c);
            List<String> ks = new ArrayList<>();
            for (java.util.Iterator<String> it = d.keys(); it.hasNext(); ) { String k = it.next(); if (id.equals(d.optString(k))) ks.add(k); }
            for (String k : ks) d.remove(k);
            escrever(arq(c, ".baixados.json"), d.toString());
        } catch (Exception ignorada) {
            // nada a esquecer
        }
    }

    private static JSONObject baixados(Context c) {
        try {
            return new JSONObject(new String(Files.readAllBytes(arq(c, ".baixados.json").toPath()), StandardCharsets.UTF_8));
        } catch (Exception e) {
            return new JSONObject();
        }
    }

    static void escrever(File f, String s) throws IOException {
        File t = new File(f.getPath() + ".tmp");
        try (FileOutputStream o = new FileOutputStream(t)) {
            o.write(s.getBytes(StandardCharsets.UTF_8));
        }
        if (!t.renameTo(f)) throw new IOException("não gravou " + f);
    }

    static byte[] lerTudo(InputStream in) throws IOException {
        java.io.ByteArrayOutputStream b = new java.io.ByteArrayOutputStream();
        byte[] buf = new byte[1 << 16];
        for (int n; (n = in.read(buf)) > 0; ) b.write(buf, 0, n);
        return b.toByteArray();
    }

    private DriverCatalog() {}
}

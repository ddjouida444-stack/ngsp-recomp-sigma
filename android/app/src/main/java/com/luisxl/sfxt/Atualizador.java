package com.luisxl.sfxt;

import android.app.Activity;
import android.app.PendingIntent;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageInstaller;
import android.net.Uri;
import android.os.Build;
import android.provider.Settings;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;

// Atualização pelas releases do GitHub (REPO), no molde do porte do GoW: a release mais nova que a versão instalada traz
// o APK (qualquer asset .apk); baixa com progresso e instala pelo PackageInstaller (do Android 12 em diante sem pedir
// confirmação quando este app foi quem instalou a versão atual; senão o Android mostra a tela de instalar).
// Enquanto o repositório for privado, o GitHub responde 404 sem login: a busca diz que não deu para verificar.
final class Atualizador {
    static final String REPO = "luisxl15/STREET-FIGHTER-X-TEKKEN-ANDROID-PORT";
    static final String ACAO_INSTALOU = "com.luisxl.sfxt.INSTALOU";

    static final class Asset {
        String nome, url;
        long tamanho;
    }

    static final class Release {
        String tag, notas;
        List<Asset> assets = new ArrayList<>();
    }

    interface Progresso {
        void andou(long feito, long total);
    }

    // sem release, repositório privado ou fora do ar: null (e o motivo em erro[0])
    static Release ultimaRelease(String[] erro) {
        try {
            HttpURLConnection h = (HttpURLConnection) new URL("https://api.github.com/repos/" + REPO + "/releases/latest").openConnection();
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
            JSONObject j;
            try (InputStream in = h.getInputStream()) {
                j = new JSONObject(new String(lerTudo(in), StandardCharsets.UTF_8));
            }
            Release r = new Release();
            r.tag = j.optString("tag_name");
            r.notas = j.optString("body");
            JSONArray as = j.optJSONArray("assets");
            if (as != null)
                for (int i = 0; i < as.length(); i++) {
                    JSONObject a = as.getJSONObject(i);
                    Asset x = new Asset();
                    x.nome = a.optString("name");
                    x.url = a.optString("browser_download_url");
                    x.tamanho = a.optLong("size");
                    r.assets.add(x);
                }
            return r;
        } catch (Exception e) {
            erro[0] = Tr.t("sem conexão com o GitHub");
            return null;
        }
    }

    // "v0.3.0", "android-v1.2" -> números para comparar
    static int[] versao(String s) {
        String[] p = s.replaceAll("[^0-9.]", "").replaceAll("^\\.+", "").split("\\.");
        int[] v = new int[3];
        for (int i = 0; i < 3 && i < p.length; i++) try { v[i] = Integer.parseInt(p[i]); } catch (Exception ignorada) { /* 0 */ }
        return v;
    }

    static boolean maisNova(String tag, String atual) {
        int[] a = versao(tag), b = versao(atual);
        for (int i = 0; i < 3; i++) if (a[i] != b[i]) return a[i] > b[i];
        return false;
    }

    static String versaoInstalada(Context c) {
        try {
            return c.getPackageManager().getPackageInfo(c.getPackageName(), 0).versionName;
        } catch (Exception e) {
            return "0";
        }
    }

    static Asset apkDe(Release r) {
        for (Asset a : r.assets) if (a.nome.toLowerCase(java.util.Locale.ROOT).endsWith(".apk")) return a;
        return null;
    }

    // o Android só deixa o app instalar outro APK com a permissão de "instalar apps desconhecidos"
    static boolean podeInstalar(Activity a) {
        if (Build.VERSION.SDK_INT < 26 || a.getPackageManager().canRequestPackageInstalls()) return true;
        try {
            a.startActivity(new Intent(Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES, Uri.parse("package:" + a.getPackageName())));
        } catch (Exception ignorada) {
            // sem a tela: o Android pergunta na hora de instalar
        }
        return false;
    }

    static File baixarApk(Context c, Asset a, Progresso p) throws Exception {
        File f = new File(c.getExternalCacheDir() != null ? c.getExternalCacheDir() : c.getCacheDir(), a.nome);
        HttpURLConnection h = (HttpURLConnection) new URL(a.url).openConnection();
        h.setRequestProperty("User-Agent", "SFxT-android");
        h.setConnectTimeout(15000);
        h.setReadTimeout(30000);
        h.setInstanceFollowRedirects(true);
        if (h.getResponseCode() != 200) throw new Exception("GitHub " + h.getResponseCode());
        final long total = a.tamanho > 0 ? a.tamanho : h.getContentLengthLong();
        long feito = 0;
        try (InputStream in = h.getInputStream(); OutputStream o = new FileOutputStream(f)) {
            byte[] b = new byte[1 << 16];
            int n;
            while ((n = in.read(b)) > 0) {
                o.write(b, 0, n);
                feito += n;
                p.andou(feito, total);
            }
        }
        if (total > 0 && f.length() != total) throw new Exception(Tr.t("download incompleto"));
        return f;
    }

    // entrega o APK ao PackageInstaller; o resultado volta à LauncherActivity (ACAO_INSTALOU)
    static void instalarApk(Activity act, File apk) throws Exception {
        PackageInstaller pi = act.getPackageManager().getPackageInstaller();
        PackageInstaller.SessionParams sp = new PackageInstaller.SessionParams(PackageInstaller.SessionParams.MODE_FULL_INSTALL);
        if (Build.VERSION.SDK_INT >= 31) sp.setRequireUserAction(PackageInstaller.SessionParams.USER_ACTION_NOT_REQUIRED);
        sp.setAppPackageName(act.getPackageName());
        int id = pi.createSession(sp);
        try (PackageInstaller.Session s = pi.openSession(id)) {
            try (InputStream in = new FileInputStream(apk); OutputStream o = s.openWrite("app.apk", 0, apk.length())) {
                byte[] b = new byte[1 << 20];
                int n;
                while ((n = in.read(b)) > 0) o.write(b, 0, n);
                s.fsync(o);
            }
            Intent i = new Intent(act, LauncherActivity.class).setAction(ACAO_INSTALOU).addFlags(Intent.FLAG_ACTIVITY_SINGLE_TOP);
            int fl = PendingIntent.FLAG_UPDATE_CURRENT | (Build.VERSION.SDK_INT >= 31 ? PendingIntent.FLAG_MUTABLE : 0);
            s.commit(PendingIntent.getActivity(act, 7, i, fl).getIntentSender());
        }
    }

    // o resultado da sessão: pedir confirmação ao usuário quando o Android exige
    static boolean tratar(Activity act, Intent it) {
        if (it == null || !ACAO_INSTALOU.equals(it.getAction())) return false;
        int st = it.getIntExtra(PackageInstaller.EXTRA_STATUS, PackageInstaller.STATUS_FAILURE);
        if (st == PackageInstaller.STATUS_PENDING_USER_ACTION) {
            Intent conf = it.getParcelableExtra(Intent.EXTRA_INTENT);
            if (conf != null) act.startActivity(conf.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK));
        } else if (st != PackageInstaller.STATUS_SUCCESS) {
            String m = it.getStringExtra(PackageInstaller.EXTRA_STATUS_MESSAGE);
            android.widget.Toast.makeText(act, Tr.t("A atualização não instalou: ") + (m != null ? m : st), android.widget.Toast.LENGTH_LONG).show();
        }
        return true;
    }

    private static byte[] lerTudo(InputStream in) throws Exception {
        ByteArrayOutputStream o = new ByteArrayOutputStream();
        byte[] b = new byte[1 << 14];
        int n;
        while ((n = in.read(b)) > 0) o.write(b, 0, n);
        return o.toByteArray();
    }

    private Atualizador() {}
}

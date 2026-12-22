package com.luisxl.sfxt;

import android.app.ActivityManager;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.os.BatteryManager;
import android.os.Build;
import android.os.PowerManager;

import java.io.File;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.ArrayList;
import java.util.Collections;
import java.util.HashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;

// O que o monitor de desempenho mostra além dos quadros: nome do chip e da GPU, frequência de cada grupo de núcleos,
// uso e frequência da GPU, temperaturas, RAM e bateria. Cada leitura do sistema (/sys) pode estar fechada para apps
// neste aparelho: o que não abre fica -1 e o monitor não mostra (nada inventado).
final class Sensores {
    // ---------------------------------------------------------------- fixo (lido uma vez)
    final String cpuNome, gpuNome, driver;
    private final List<String> politicas = new ArrayList<>(); // /sys/devices/system/cpu/cpufreq/policyN, do mais rápido ao mais lento
    private final List<String> zonasCpu = new ArrayList<>(), zonasGpu = new ArrayList<>();
    private String arqGpuUso, arqGpuFreq;
    private final Context ctx;

    // ---------------------------------------------------------------- variável (ler())
    float[] cpuGhz = new float[0];     // por grupo de núcleos
    float cpuTemp = -1, gpuTemp = -1;  // °C
    int gpuUso = -1;                   // %
    int gpuMhz = -1;
    float bateriaTemp = -1;            // °C
    int bateria = -1;                  // %
    float ramUsada = -1, ramTotal = -1; // GB
    int termico = -1;                  // PowerManager.THERMAL_STATUS_*

    Sensores(Context c) {
        ctx = c.getApplicationContext();
        cpuNome = nomeDoChip();
        String g;
        try {
            g = GpuInfo.detectar(c).nome;
        } catch (Exception e) {
            g = "";
        }
        gpuNome = g == null || g.trim().isEmpty() ? "GPU" : g.trim();
        String d = "";
        try {
            Drivers.Driver dr = Drivers.paraJogo(c);
            if (dr != null) d = Drivers.rotulo(c, dr.pasta);
        } catch (Exception ignorada) {
            // sem a informação: driver do aparelho
        }
        driver = d == null ? "" : d;
        acharPoliticas();
        acharZonas();
        for (String a : new String[]{"/sys/class/kgsl/kgsl-3d0/gpu_busy_percentage", "/sys/kernel/gpu/gpu_busy",
                "/sys/kernel/ged/hal/gpu_utilization", "/sys/class/misc/mali0/device/utilization"})
            if (inteiro(ler(a)) >= 0) { arqGpuUso = a; break; }
        for (String a : new String[]{"/sys/class/kgsl/kgsl-3d0/devfreq/cur_freq", "/sys/class/kgsl/kgsl-3d0/gpuclk",
                "/sys/kernel/gpu/gpu_clock", "/sys/kernel/ged/hal/current_freqency", "/sys/class/misc/mali0/device/clock"})
            if (inteiro(ler(a)) > 0) { arqGpuFreq = a; break; }
    }

    // Snapdragon/Dimensity/Exynos/Tensor pelo modelo do chip (SOC_MODEL, Android 12+); senão o modelo cru ou o hardware
    private static String nomeDoChip() {
        String fab = Build.VERSION.SDK_INT >= 31 ? Build.SOC_MANUFACTURER : "";
        String mod = Build.VERSION.SDK_INT >= 31 ? Build.SOC_MODEL : "";
        if (mod == null || mod.isEmpty() || "unknown".equalsIgnoreCase(mod)) mod = prop("ro.soc.model");
        if (mod == null || mod.isEmpty()) mod = prop("ro.board.platform");
        if (mod == null || mod.isEmpty()) mod = Build.HARDWARE;
        String chave = mod == null ? "" : mod.trim().toUpperCase(Locale.US);
        String nome = CHIPS.get(chave);
        if (nome != null) return nome;
        if (chave.startsWith("MT")) return "MediaTek " + chave;
        if (chave.startsWith("SM") || chave.startsWith("SDM")) return "Snapdragon " + chave;
        if (fab != null && !fab.isEmpty() && !"unknown".equalsIgnoreCase(fab)) return fab + " " + mod;
        return mod == null || mod.isEmpty() ? "CPU" : mod;
    }

    private static final Map<String, String> CHIPS = new HashMap<>();
    static {
        String[][] t = {
                {"SM8850", "Snapdragon 8 Elite Gen 5"}, {"SM8750", "Snapdragon 8 Elite"}, {"SM8650", "Snapdragon 8 Gen 3"},
                {"SM8635", "Snapdragon 8s Gen 3"}, {"SM8550", "Snapdragon 8 Gen 2"}, {"SM8475", "Snapdragon 8+ Gen 1"},
                {"SM8450", "Snapdragon 8 Gen 1"}, {"SM8350", "Snapdragon 888"}, {"SM8250", "Snapdragon 865"},
                {"SM8150", "Snapdragon 855"}, {"SDM845", "Snapdragon 845"}, {"SM7675", "Snapdragon 7+ Gen 3"},
                {"SM7550", "Snapdragon 7 Gen 3"}, {"SM7475", "Snapdragon 7+ Gen 2"}, {"SM7450", "Snapdragon 7 Gen 1"},
                {"SM7435", "Snapdragon 7s Gen 2"}, {"SM7325", "Snapdragon 778G"}, {"SM7250", "Snapdragon 765G"},
                {"SM7150", "Snapdragon 732G"}, {"SM6450", "Snapdragon 6 Gen 1"}, {"SM6375", "Snapdragon 695"},
                {"SM6225", "Snapdragon 680"}, {"SM6115", "Snapdragon 662"}, {"SM4450", "Snapdragon 4 Gen 2"},
                {"SM4375", "Snapdragon 4 Gen 1"},
                {"MT6993", "Dimensity 9500"}, {"MT6991", "Dimensity 9400"}, {"MT6989", "Dimensity 9300"},
                {"MT6985", "Dimensity 9200"}, {"MT6983", "Dimensity 9000"}, {"MT6899", "Dimensity 8400"},
                {"MT6897", "Dimensity 8300"}, {"MT6896", "Dimensity 8200"}, {"MT6895", "Dimensity 8100"},
                {"MT6886", "Dimensity 7200"}, {"MT6878", "Dimensity 7300"}, {"MT6877", "Dimensity 900"},
                {"MT6893", "Dimensity 1200"}, {"MT6891", "Dimensity 1100"}, {"MT6885", "Dimensity 1000"},
                {"MT6855", "Dimensity 7020"}, {"MT6853", "Dimensity 720"}, {"MT6835", "Dimensity 6100+"},
                {"MT6833", "Dimensity 700"}, {"MT6789", "Helio G99"}, {"MT6785", "Helio G90T"}, {"MT6781", "Helio G96"},
                {"MT6769", "Helio G85"}, {"MT6768", "Helio G85"}, {"MT6765", "Helio G35"},
                {"S5E9955", "Exynos 2500"}, {"S5E9945", "Exynos 2400"}, {"S5E9925", "Exynos 2200"},
                {"S5E8855", "Exynos 1580"}, {"S5E8845", "Exynos 1480"}, {"S5E8835", "Exynos 1380"}, {"S5E8825", "Exynos 1280"},
                {"GS101", "Google Tensor"}, {"GS201", "Google Tensor G2"}, {"ZUMA", "Google Tensor G3"},
                {"ZUMAPRO", "Google Tensor G4"}};
        for (String[] r : t) CHIPS.put(r[0], r[1]);
    }

    private void acharPoliticas() {
        File[] ps = new File("/sys/devices/system/cpu/cpufreq").listFiles((d, n) -> n.startsWith("policy"));
        if (ps == null) return;
        List<long[]> v = new ArrayList<>(); // {máximo, índice}
        for (int i = 0; i < ps.length; i++) {
            long mx = inteiro(ler(ps[i].getPath() + "/cpuinfo_max_freq"));
            if (inteiro(ler(ps[i].getPath() + "/scaling_cur_freq")) > 0) v.add(new long[]{mx, i});
        }
        Collections.sort(v, (a, b) -> Long.compare(b[0], a[0]));
        for (long[] p : v) politicas.add(ps[(int) p[1]].getPath());
    }

    private void acharZonas() {
        File[] zs = new File("/sys/class/thermal").listFiles((d, n) -> n.startsWith("thermal_zone"));
        if (zs == null) return;
        for (File z : zs) {
            String tipo = ler(z.getPath() + "/type");
            if (tipo == null || inteiro(ler(z.getPath() + "/temp")) == Long.MIN_VALUE) continue;
            String t = tipo.trim().toLowerCase(Locale.US);
            if (t.startsWith("cpu") || t.contains("cpu_big") || t.contains("mtktscpu") || t.equals("big") || t.equals("little")
                    || t.startsWith("cpuss") || t.contains("soc_thermal")) zonasCpu.add(z.getPath() + "/temp");
            else if (t.startsWith("gpu") || t.contains("gpuss") || t.contains("mali") || t.equals("g3d")) zonasGpu.add(z.getPath() + "/temp");
        }
        if (zonasGpu.isEmpty() && inteiro(ler("/sys/class/kgsl/kgsl-3d0/temp")) != Long.MIN_VALUE)
            zonasGpu.add("/sys/class/kgsl/kgsl-3d0/temp");
    }

    // ---------------------------------------------------------------- leitura (fora da thread da tela)
    void ler() {
        float[] g = new float[politicas.size()];
        for (int i = 0; i < g.length; i++) g[i] = inteiro(ler(politicas.get(i) + "/scaling_cur_freq")) / 1e6f;
        cpuGhz = g;
        cpuTemp = maior(zonasCpu);
        gpuTemp = maior(zonasGpu);
        gpuUso = arqGpuUso == null ? -1 : (int) Math.max(-1, Math.min(100, inteiro(ler(arqGpuUso))));
        if (arqGpuFreq != null) {
            long f = inteiro(ler(arqGpuFreq));
            gpuMhz = f <= 0 ? -1 : (int) (f > 10_000_000 ? f / 1_000_000 : f > 10_000 ? f / 1000 : f);
        }
        try {
            Intent b = ctx.registerReceiver(null, new IntentFilter(Intent.ACTION_BATTERY_CHANGED));
            if (b != null) {
                int nivel = b.getIntExtra(BatteryManager.EXTRA_LEVEL, -1), escala = b.getIntExtra(BatteryManager.EXTRA_SCALE, 100);
                bateria = nivel < 0 ? -1 : Math.round(100f * nivel / Math.max(1, escala));
                int t = b.getIntExtra(BatteryManager.EXTRA_TEMPERATURE, Integer.MIN_VALUE);
                bateriaTemp = t == Integer.MIN_VALUE ? -1 : t / 10f;
            }
        } catch (Exception ignorada) {
            // sem bateria (TV) ou bloqueado
        }
        try {
            ActivityManager am = (ActivityManager) ctx.getSystemService(Context.ACTIVITY_SERVICE);
            ActivityManager.MemoryInfo mi = new ActivityManager.MemoryInfo();
            am.getMemoryInfo(mi);
            ramTotal = mi.totalMem / 1073741824f;
            ramUsada = (mi.totalMem - mi.availMem) / 1073741824f;
        } catch (Exception ignorada) {
            // sem a conta
        }
        if (Build.VERSION.SDK_INT >= 29) {
            try {
                PowerManager pm = (PowerManager) ctx.getSystemService(Context.POWER_SERVICE);
                termico = pm.getCurrentThermalStatus();
            } catch (Exception ignorada) {
                termico = -1;
            }
        }
    }

    private static float maior(List<String> arqs) {
        float m = -1;
        for (String a : arqs) {
            long v = inteiro(ler(a));
            if (v == Long.MIN_VALUE) continue;
            float c = v > 1000 ? v / 1000f : v; // milésimos de grau (o comum) ou graus
            if (c > 0 && c < 150) m = Math.max(m, c);
        }
        return m;
    }

    // "9 %", "1363200", "32600": o primeiro número da linha
    private static long inteiro(String s) {
        if (s == null) return Long.MIN_VALUE;
        s = s.trim();
        int i = 0;
        boolean neg = false;
        if (i < s.length() && s.charAt(i) == '-') { neg = true; i++; }
        long v = 0;
        int dig = 0;
        for (; i < s.length() && Character.isDigit(s.charAt(i)); i++, dig++) v = v * 10 + (s.charAt(i) - '0');
        return dig == 0 ? Long.MIN_VALUE : neg ? -v : v;
    }

    private static String ler(String caminho) {
        try {
            byte[] b = Files.readAllBytes(new File(caminho).toPath());
            return new String(b, StandardCharsets.US_ASCII);
        } catch (Exception e) {
            return null; // fechado para apps neste aparelho
        }
    }

    private static String prop(String nome) {
        try {
            Class<?> sp = Class.forName("android.os.SystemProperties");
            return (String) sp.getMethod("get", String.class).invoke(null, nome);
        } catch (Exception e) {
            return "";
        }
    }
}

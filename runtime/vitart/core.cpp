// Núcleo do vitart: memória do guest, carga dos módulos recompilados, ligação de imports, threads
// e a sequência de partida do Vita (module_start das bibliotecas, depois a thread principal).
#include "vitart.h"
#include "gxm_vk.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#else
#include "plat.h"
#include <dlfcn.h>
#include <signal.h>
#include <sys/mman.h>
#endif
#ifdef __ANDROID__
#include <android/log.h>
#include "android/droid.h"
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <sstream>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#ifndef _WIN32
extern char **environ; // as variáveis VITART_* no cabeçalho do log
#endif

extern "C" {
#include "arc_host.h"
}

namespace vt {

// ======================================================================= log
static std::mutex g_log_mutex;
static FILE *g_logfile;

void logf(const char *fmt, ...) {
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    const std::lock_guard<std::mutex> lock(g_log_mutex);
#ifdef __ANDROID__
    __android_log_write(ANDROID_LOG_INFO, "vitart", buf);
#else
    fputs(buf, stderr);
    fputc('\n', stderr);
#endif
    if (g_logfile) {
        // tempo desde o início em cada linha: mostra o que aconteceu junto (travada, pausa, troca de tela)
        static const auto t0 = std::chrono::steady_clock::now();
        const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        fprintf(g_logfile, "[%7.1fs] %s\n", t, buf);
        fflush(g_logfile);
    }
}

static std::string g_data; // pasta de dados (--data); declarada aqui porque o ini_flag lê o ini dela
static std::map<std::string, std::string> &ini_kv();
bool ini_flag(const char *key, bool def) {
    auto &kv = ini_kv();
    auto it = kv.find(key);
    return it == kv.end() ? def : it->second != "0";
}
std::string ini_str(const char *key, const char *def) {
    auto &kv = ini_kv();
    auto it = kv.find(key);
    return it == kv.end() ? std::string(def) : it->second;
}
static std::map<std::string, std::string> &ini_kv() {
    static std::map<std::string, std::string> kv;
    static bool lido = false;
    if (!lido && !g_data.empty()) {
        lido = true;
        if (FILE *f = fopen((g_data + "/vitart_options.ini").c_str(), "r")) {
            char line[1024];
            while (fgets(line, sizeof line, f)) {
                std::string l = line;
                while (!l.empty() && (unsigned char)l.back() <= 32) l.pop_back();
                const size_t eq = l.find('=');
                if (eq != std::string::npos && l[0] != '#') kv[l.substr(0, eq)] = l.substr(eq + 1);
            }
            fclose(f);
        }
    }
    return kv;
}

// ---- log enxuto. VITART_LOG_DETALHADO=1 (ou log_detalhado=1 no ini) volta tudo linha a linha; sem ele os repetidos
// viram resumo (sceIoOpen, prints do jogo, estatísticas a cada 10 s, travadas).
bool log_detalhado() {
    static const bool d = [] {
        const char *e = getenv("VITART_LOG_DETALHADO");
        return (e && *e && *e != '0') || ini_flag("log_detalhado", false);
    }();
    return d;
}

// Linha do jogo ([jogo] ...): as parecidas (só os números mudam, como os 245 "[DLC] add content path") aparecem 3
// vezes, a 3ª com o aviso; as próximas ficam de fora.
std::string sem_numeros(const std::string &s); // hle_io.cpp
void log_jogo(const std::string &s) {
    static std::mutex m;
    static std::unordered_map<std::string, uint32_t> vistas;
    uint32_t n;
    {
        std::lock_guard<std::mutex> lk(m);
        n = ++vistas[sem_numeros(s)];
    }
    if (n <= 2 || log_detalhado()) logf("[jogo] %s", s.c_str());
    else if (n == 3) logf("[jogo] %s  (as próximas parecidas ficam de fora)", s.c_str());
}

// Cabeçalho: quando, o aparelho (VITART_INFO, montado pela GameActivity), as opções do ini e as variáveis VITART_*.
static void log_cabecalho() {
    char quando[64] = "?";
    const time_t t = time(nullptr);
    if (const struct tm *tm = localtime(&t)) strftime(quando, sizeof quando, "%Y-%m-%d %H:%M:%S", tm);
    logf("======== vitart: diagnóstico (%s) ========", quando);
    if (const char *info = getenv("VITART_INFO"); info && *info) {
        std::string s = info;
        for (size_t p = 0; p <= s.size();) {
            const size_t q = (std::min)(s.find('\n', p), s.size());
            if (q > p) logf("  %s", s.substr(p, q - p).c_str());
            p = q + 1;
        }
    } else {
#ifdef _WIN32
        logf("  PC (Windows)");
#endif
    }
    std::string op;
    for (auto &[k, v] : ini_kv()) op += (op.empty() ? "" : ", ") + k + "=" + v;
    logf("  opções: %s", op.empty() ? "(vitart_options.ini vazio ou ausente)" : op.c_str());
#ifndef _WIN32
    std::string ev;
    for (char **e = ::environ; e && *e; e++)
        if (!strncmp(*e, "VITART_", 7) && strncmp(*e, "VITART_INFO=", 12)) ev += (ev.empty() ? "" : ", ") + std::string(*e);
    if (!ev.empty()) logf("  variáveis: %s", ev.c_str());
#endif
    logf("  log %s (VITART_LOG_DETALHADO=1 mostra tudo linha a linha)", log_detalhado() ? "DETALHADO" : "enxuto");
    logf("==========================================================");
}

// Grava chave=valor no vitart_options.ini (troca a linha ou acrescenta) e no mapa em memória.
void ini_set(const char *key, const std::string &value) {
    auto &kv = ini_kv();
    const auto velho = kv.find(key);
    if (velho == kv.end() || velho->second != value) // menu de gráficos, lançador, proporção: o que mudou e quando
        logf("vitart: opção %s = %s%s%s", key, value.c_str(), velho == kv.end() ? "" : " (era ",
             velho == kv.end() ? "" : (velho->second + ")").c_str());
    kv[key] = value;
    if (g_data.empty()) return;
    const std::string path = g_data + "/vitart_options.ini";
    std::vector<std::string> linhas;
    bool achou = false;
    if (FILE *f = fopen(path.c_str(), "r")) {
        char line[1024];
        while (fgets(line, sizeof line, f)) {
            std::string l = line;
            while (!l.empty() && (unsigned char)l.back() < 32) l.pop_back();
            if (l.rfind(std::string(key) + "=", 0) == 0) l = std::string(key) + "=" + value, achou = true;
            linhas.push_back(l);
        }
        fclose(f);
    }
    if (!achou) linhas.push_back(std::string(key) + "=" + value);
    if (FILE *f = fopen(path.c_str(), "w")) {
        for (const std::string &l : linhas) fprintf(f, "%s\n", l.c_str());
        fclose(f);
    }
}

void fatal(const char *fmt, ...) {
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    logf("vitart: ERRO FATAL: %s", buf);
    if (Thread *t = current())
        logf("  thread %d (%s) pc~ r15=%08x lr=%08x sp=%08x", t->id, t->name.c_str(), t->ctx.r[15], t->ctx.r[14], t->ctx.r[13]);
    fflush(stderr);
    _exit(3);
}

Stats &stats() {
    static Stats s;
    return s;
}

// ================================================================== memória
uint8_t *g_guest = nullptr;
static uint8_t *&g_mem = g_guest;
struct Region {
    uint32_t start, size;
    std::string what;
};
static std::mutex g_regions_mutex;
static std::map<uint32_t, Region> g_regions; // por início


void map_region(uint32_t addr, uint32_t size, const char *what) {
    const std::lock_guard<std::mutex> lock(g_regions_mutex);
    g_regions[addr] = Region{ addr, size, what };
#ifndef _WIN32
    // sem tratador que confirme sob demanda: a faixa já nasce gravável (o kernel só entrega a página no
    // primeiro toque, então não gasta memória)
    const uint64_t lo = (uint64_t)addr & ~0xFFFull, hi = ((uint64_t)addr + (size ? size : 1) + 0xFFF) & ~0xFFFull;
    if (g_mem) mprotect(g_mem + lo, hi - lo, PROT_READ | PROT_WRITE);
#endif
}

bool region_of(uint32_t addr, uint32_t *start, uint32_t *size, std::string *what) {
    const std::lock_guard<std::mutex> lock(g_regions_mutex);
    auto it = g_regions.upper_bound(addr);
    if (it == g_regions.begin())
        return false;
    --it;
    if (addr - it->second.start >= it->second.size)
        return false;
    if (start) *start = it->second.start;
    if (size) *size = it->second.size;
    if (what) *what = it->second.what;
    return true;
}

// Função do guest que contém um endereço de código do host (para diagnóstico de falhas).
static std::string describe_host_pc(const void *pc);
static void dump_thread_regs();

void commit_range(uint32_t addr, uint32_t size) {
    if (!size) return;
    const uint64_t first = (uint64_t)addr & ~0xFFFFull, last = ((uint64_t)addr + size - 1) & ~0xFFFFull;
    for (uint64_t page = first; page <= last; page += 0x10000)
        if (region_of((uint32_t)page, nullptr, nullptr, nullptr) || region_of((uint32_t)(page + 0xFFFF), nullptr, nullptr, nullptr))
#ifdef _WIN32
            VirtualAlloc(g_mem + page, 0x10000, MEM_COMMIT, PAGE_READWRITE);
#else
            ; // map_region já deixou gravável
#endif
}

void dump_regions(const std::string &dir, uint32_t lo, uint32_t hi) {
    std::vector<Region> rs;
    {
        const std::lock_guard<std::mutex> lock(g_regions_mutex);
        for (auto &[st, r] : g_regions)
            if (st >= lo && st < hi)
                rs.push_back(r);
    }
    std::ofstream idx(dir + "/regions.txt");
    for (const Region &r : rs) {
        char name[64];
        std::snprintf(name, sizeof name, "/mem_%08x.bin", r.start);
        std::ofstream f(dir + name, std::ios::binary);
        // Só as páginas já confirmadas: as demais são zero e não precisam existir no arquivo.
#ifndef _WIN32
        f.write(reinterpret_cast<const char *>(g_mem + r.start), r.size);
#else
        for (uint32_t off = 0; off < r.size;) {
            MEMORY_BASIC_INFORMATION mbi{};
            VirtualQuery(g_mem + r.start + off, &mbi, sizeof mbi);
            const uint8_t *end = static_cast<const uint8_t *>(mbi.BaseAddress) + mbi.RegionSize;
            const uint32_t n = static_cast<uint32_t>(std::min<uint64_t>(end - (g_mem + r.start + off), r.size - off));
            if (mbi.State == MEM_COMMIT)
                f.write(reinterpret_cast<const char *>(g_mem + r.start + off), n);
            else {
                f.seekp(n, std::ios::cur);
                if (off + n == r.size) { f.seekp(-1, std::ios::cur); f.put(0); }
            }
            off += n;
        }
#endif
        idx << std::hex << r.start << " " << r.size << " " << r.what << '\n';
    }
}

// Busca de contador (diagnóstico): etapa 0 copia a memória confirmada; etapa 1 e 2 guardam só os endereços
// (alinhados em 4) cujo valor mudou pelo delta pedido desde a etapa anterior: u32 ±n, float ±1.0 e ±n.
// Para achar o relógio/contador de quadros da luta (n = passos entre as etapas).
uint32_t busca_contador(int etapa, int n) {
    static std::vector<std::pair<uint32_t, std::vector<uint8_t>>> copia;
    static std::vector<std::pair<uint32_t, uint32_t>> cand; // endereço, valor anterior
    auto confere = [n](uint32_t a, uint32_t b) {
        const int32_t d = (int32_t)(b - a);
        if (d == n || d == -n) return true;
        float fa, fb;
        std::memcpy(&fa, &a, 4), std::memcpy(&fb, &b, 4);
        const float df = fb - fa;
        return std::isfinite(fa) && std::isfinite(fb) && (std::fabs(std::fabs(df) - 1.0f) < 1e-3f || std::fabs(std::fabs(df) - (float)n) < 1e-3f);
    };
    if (etapa == 0) {
        std::vector<Region> rs;
        {
            const std::lock_guard<std::mutex> lock(g_regions_mutex);
            for (auto &[st, r] : g_regions) rs.push_back(r);
        }
        copia.clear();
        size_t total = 0;
        for (const Region &r : rs)
            for (uint32_t off = 0; off < r.size;) {
#ifdef _WIN32
                MEMORY_BASIC_INFORMATION mbi{};
                VirtualQuery(g_mem + r.start + off, &mbi, sizeof mbi);
                const uint8_t *end = static_cast<const uint8_t *>(mbi.BaseAddress) + mbi.RegionSize;
                const uint32_t m = static_cast<uint32_t>(std::min<uint64_t>(end - (g_mem + r.start + off), r.size - off));
                const bool ok = mbi.State == MEM_COMMIT && !(mbi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ));
#else
                const uint32_t m = r.size - off;
                const bool ok = true;
#endif
                if (ok && m >= 4) {
                    copia.push_back({r.start + off, std::vector<uint8_t>(g_mem + r.start + off, g_mem + r.start + off + (m & ~3u))});
                    total += m;
                }
                off += m;
            }
        logf("vitart: busca: etapa 0, %zu blocos, %.1f MB copiados", copia.size(), total / 1048576.0);
        return 0;
    }
    if (etapa == 1) {
        cand.clear();
        for (auto &[base, v] : copia)
            for (size_t i = 0; i + 4 <= v.size(); i += 4) {
                uint32_t a, b;
                std::memcpy(&a, v.data() + i, 4);
                std::memcpy(&b, g_mem + base + i, 4);
                if (a != b && confere(a, b)) cand.push_back({base + (uint32_t)i, b});
            }
        copia.clear();
        copia.shrink_to_fit();
        logf("vitart: busca: etapa 1, %zu candidatos", cand.size());
        return 0;
    }
    size_t k = 0;
    uint32_t inteiro = 0; // o primeiro contador inteiro (valor pequeno, +n), fora do segmento do eboot
    for (auto &[addr, ant] : cand) {
        if (!addr) continue;
        uint32_t b;
        std::memcpy(&b, g_mem + addr, 4);
        if (b != ant && confere(ant, b)) {
            float fa, fb;
            std::memcpy(&fa, &ant, 4), std::memcpy(&fb, &b, 4);
            if (k++ < 80) logf("vitart: busca: 0x%08x  %u -> %u  (float %g -> %g)", addr, ant, b, fa, fb);
            if (!inteiro && addr >= 0x83000000u && (int32_t)(b - ant) == n && b < 100000u) inteiro = addr;
            ant = b;
        } else {
            ant = 0xFFFFFFFFu, addr = 0; // fora
        }
    }
    logf("vitart: busca: etapa %d, %zu continuam; contador inteiro 0x%08x", etapa, k, inteiro);
    return inteiro;
}

// Watchpoint de escrita (diagnóstico): VITART_WATCH=endereço,tamanho. A página fica só-leitura;
// cada escrita na faixa registra a função do guest e o valor anterior; o passo único religa a proteção.
static uint32_t g_watch_addr = 0, g_watch_len = 0;
static thread_local bool t_watch_rearm = false;
static thread_local uint32_t t_watch_logged = 0; // endereço cuja escrita foi registrada (valor novo no passo único)
static unsigned g_watch_max = 3;
static std::mutex g_watch_mutex;
static std::map<std::string, unsigned> g_watch_hits;

#ifdef _WIN32
static void watch_protect(bool on) {
    DWORD old;
    VirtualProtect(g_mem + (g_watch_addr & ~0xFFFu), ((g_watch_addr & 0xFFFu) + g_watch_len + 0xFFFu) & ~0xFFFu,
        on ? PAGE_READONLY : PAGE_READWRITE, &old);
}

void watch_set(uint32_t addr, uint32_t len, unsigned max) { // armar a vigia com o jogo rodando (diagnóstico)
    const std::lock_guard<std::mutex> lock(g_watch_mutex);
    if (g_watch_len) watch_protect(false);
    g_watch_addr = addr, g_watch_len = len, g_watch_max = max;
    g_watch_hits.clear();
    watch_protect(true);
    logf("vitart: vigiando escritas em 0x%08x..+%u (armada em execução)", addr, len);
}
static LONG CALLBACK on_fault(EXCEPTION_POINTERS *ep) {
    EXCEPTION_RECORD *er = ep->ExceptionRecord;
    if (er->ExceptionCode == EXCEPTION_SINGLE_STEP && t_watch_rearm) {
        t_watch_rearm = false;
        if (t_watch_logged) {
            logf("vitart:   novo valor em 0x%08x: %08x", t_watch_logged, rd32(t_watch_logged & ~3u));
            t_watch_logged = 0;
        }
        watch_protect(true);
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (er->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || er->NumberParameters < 2)
        return EXCEPTION_CONTINUE_SEARCH;
    if (g_watch_len && er->ExceptionInformation[0] == 1) {
        const uint64_t ha = er->ExceptionInformation[1];
        const uint64_t lo = (uint64_t)(g_mem + (g_watch_addr & ~0xFFFu));
        const uint64_t hi = (uint64_t)(g_mem + g_watch_addr + g_watch_len + 0xFFF) & ~0xFFFull;
        if (ha >= lo && ha < hi) {
            const uint32_t ga = (uint32_t)(ha - (uint64_t)g_mem);
            if (ga >= g_watch_addr && ga < g_watch_addr + g_watch_len) {
                const std::string where = describe_host_pc(er->ExceptionAddress);
                const std::lock_guard<std::mutex> lock(g_watch_mutex);
                if (g_watch_hits[where]++ < g_watch_max) {
                    t_watch_logged = ga;
                    logf("vitart: escrita vigiada em 0x%08x (+%u) por %s; valor anterior %08x", ga, ga - g_watch_addr,
                        where.c_str(), rd32(ga & ~3u));
                    if (Thread *t = current()) {
                        logf("vitart:   thread '%s' guest r0=%08x r1=%08x r2=%08x r3=%08x sp=%08x lr=%08x", t->name.c_str(), t->ctx.r[0],
                            t->ctx.r[1], t->ctx.r[2], t->ctx.r[3], t->ctx.r[13], t->ctx.r[14]);
                        // prováveis endereços de retorno na pilha do guest (código Thumb do eboot): quem chamou
                        std::string ret;
                        for (uint32_t k = 0, sp = t->ctx.r[13]; k < 768 && ret.size() < 900; k++) {
                            const uint32_t w = rd32(sp + 4 * k);
                            if ((w & 1) && w >= 0x81000000u && w < 0x81c00000u) {
                                char b[16];
                                std::snprintf(b, sizeof b, " %08x", w);
                                ret += b;
                            }
                        }
                        logf("vitart:   pilha:%s", ret.c_str());
                    }
                }
            }
            watch_protect(false);
            t_watch_rearm = true;
            ep->ContextRecord->EFlags |= 0x100; // passo único
            return EXCEPTION_CONTINUE_EXECUTION;
        }
    }
    uint8_t *host = reinterpret_cast<uint8_t *>(er->ExceptionInformation[1]);
    if (!g_mem || host < g_mem || host >= g_mem + (1ull << 32))
        return EXCEPTION_CONTINUE_SEARCH;
    const uint32_t ga = static_cast<uint32_t>(host - g_mem);
    if (!region_of(ga, nullptr, nullptr, nullptr)) {
        logf("vitart: acesso a endereço do guest não mapeado 0x%08x (%s, rip host %p)", ga,
            er->ExceptionInformation[0] == 1 ? "escrita" : "leitura", er->ExceptionAddress);
        logf("    em %s", describe_host_pc(er->ExceptionAddress).c_str());
        {
            HMODULE hm = nullptr;
            char nome[MAX_PATH] = "?";
            if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                   reinterpret_cast<LPCSTR>(er->ExceptionAddress), &hm) && hm) {
                GetModuleFileNameA(hm, nome, sizeof nome);
                logf("    módulo do host %s + 0x%llx (llvm-symbolizer --obj=<exe> 0x%llx, base 0x140000000)", nome,
                     (unsigned long long)((uint8_t *)er->ExceptionAddress - (uint8_t *)hm),
                     (unsigned long long)(0x140000000ull + ((uint8_t *)er->ExceptionAddress - (uint8_t *)hm)));
            }
        }
        dump_thread_regs();
        return EXCEPTION_CONTINUE_SEARCH;
    }
    const uint64_t page = (uint64_t)ga & ~0xFFFFull;
    if (!VirtualAlloc(g_mem + page, 0x10000, MEM_COMMIT, PAGE_READWRITE))
        return EXCEPTION_CONTINUE_SEARCH;
    if (g_watch_len && g_watch_addr + g_watch_len > page && g_watch_addr < page + 0x10000)
        watch_protect(true); // a confirmação sob demanda devolveu a página vigiada como gravável
    return EXCEPTION_CONTINUE_EXECUTION;
}

// Liga o watchpoint em tempo de execução (diagnóstico de objetos no heap, cujo endereço muda a cada execução).
void watch_set(uint32_t addr, uint32_t len) {
    g_watch_addr = addr, g_watch_len = len;
    commit_range(addr, len);
    watch_protect(true);
    logf("vitart: vigiando escritas em 0x%08x..+%u", addr, len);
}

static void mem_init() {
    g_mem = static_cast<uint8_t *>(VirtualAlloc(nullptr, 1ull << 32, MEM_RESERVE, PAGE_NOACCESS));
    if (!g_mem)
        fatal("não foi possível reservar 4 GiB de espaço de endereços para o guest");
    AddVectoredExceptionHandler(1, on_fault);
}
#else
static void watch_protect(bool on) {
    mprotect(g_mem + (g_watch_addr & ~0xFFFu), ((g_watch_addr & 0xFFFu) + g_watch_len + 0xFFFu) & ~0xFFFu,
        on ? PROT_READ : PROT_READ | PROT_WRITE);
}

// Só diagnóstico: diz que endereço do guest foi tocado fora das regiões e deixa o processo cair (o Android grava
// o tombstone com a pilha do host). O vigia de escrita do Windows usa passo único, que aqui não tem.
static struct sigaction g_old_segv;
static void on_fault(int, siginfo_t *si, void *u) {
    auto *uc = static_cast<ucontext_t *>(u);
    uint8_t *host = static_cast<uint8_t *>(si->si_addr);
    if (g_mem && host >= g_mem && host < g_mem + (1ull << 32)) {
        Dl_info dli{}; dladdr((void *)uc->uc_mcontext.pc, &dli);
        logf("vitart: acesso a endereço do guest não mapeado 0x%08x host_off=%p sym=%s lib=%s", static_cast<uint32_t>(host - g_mem), (void *)(uc->uc_mcontext.pc - (uintptr_t)dli.dli_fbase), dli.dli_sname ? dli.dli_sname : "?", dli.dli_fname ? dli.dli_fname : "?");
        dump_thread_regs();
        if (g_mem) { uint32_t ob = (uint32_t)uc->uc_mcontext.regs[10]; logf("diag obj=%08x idx=%08x b0=%08x b1=%08x", ob, ob ? *(uint32_t*)(g_mem + ob + 0x1e5cu) : 0, ob ? *(uint32_t*)(g_mem + ob + 0x1e44u) : 0, ob ? *(uint32_t*)(g_mem + ob + 0x1e48u) : 0); }
    }
    sigaction(SIGSEGV, &g_old_segv, nullptr); // volta a instrução e cai de verdade
}

// plat.h (VirtualQuery): o trecho de páginas a partir de addr com o mesmo estado — fora de região, ou dentro de
// uma e tocado/não tocado pelo jogo
bool query_guest(uint64_t addr, uint64_t &start, uint64_t &end, bool &committed) {
    static const uint64_t P = (uint64_t)sysconf(_SC_PAGESIZE);
    const uint64_t pg = addr & ~(P - 1);
    if (!g_mem || pg >= (1ull << 32)) return false;
    uint64_t lim;
    bool mapped;
    {
        const std::lock_guard<std::mutex> lock(g_regions_mutex);
        auto it = g_regions.lower_bound((uint32_t)std::min<uint64_t>(pg + P, 0xFFFFFFFFull));
        auto next = it;
        mapped = false;
        if (it != g_regions.begin()) {
            --it;
            mapped = (uint64_t)it->second.start + it->second.size > pg;
        }
        if (mapped) lim = ((uint64_t)it->second.start + it->second.size + P - 1) & ~(P - 1);
        else lim = next == g_regions.end() ? (1ull << 32) : (uint64_t)next->second.start & ~(P - 1);
    }
    start = pg;
    committed = false;
    if (!mapped) {
        end = lim;
        return true;
    }
    lim = std::min<uint64_t>(lim, pg + (64ull << 20)); // mincore em janelas de 64 MiB
    std::vector<unsigned char> v((size_t)((lim - pg) / P));
    if (mincore(g_mem + pg, (size_t)(lim - pg), v.data()) != 0) {
        committed = true, end = lim; // sem resposta: trata tudo como lido
        return true;
    }
    committed = v[0] & 1;
    size_t i = 1;
    while (i < v.size() && (v[i] & 1) == (v[0] & 1)) i++;
    end = pg + i * P;
    return true;
}

static void mem_init() {
    void *p = mmap(nullptr, 1ull << 32, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    if (p == MAP_FAILED)
        fatal("não foi possível reservar 4 GiB de espaço de endereços para o guest");
    g_mem = static_cast<uint8_t *>(p);
    struct sigaction sa{};
    sa.sa_sigaction = on_fault;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigaction(SIGSEGV, &sa, &g_old_segv);
}

#endif

// Faixas dos alocadores. Todas com o bit 30 zerado, como a memória do usuário no Vita
// (0x8xxxxxxx): o God of War guarda uma flag no bit 30 de ponteiros e a apaga ao usá-los.
// Nenhum módulo do plano cai nelas (gow1 0x81000000, libc 0x82000000, libfios2 0x82100000).
struct Bump {
    uint32_t cur, end;
    std::mutex m;
};
static Bump g_pools[3] = { { 0xB0000000u, 0xC0000000u, {} }, { 0x83000000u, 0xA0000000u, {} }, { 0xA0000000u, 0xB0000000u, {} } };

static const uint32_t g_pool_start[3] = { 0xB0000000u, 0x83000000u, 0xA0000000u };

uint32_t galloc(Pool pool, uint32_t size, uint32_t align, const char *what) {
    Bump &b = g_pools[static_cast<int>(pool)];
    if (align < 16) align = 16;
    uint32_t a;
    {
        const std::lock_guard<std::mutex> lock(b.m);
        a = (b.cur + align - 1) & ~(align - 1);
        if ((uint64_t)a + size > b.end) {
            // Diagnóstico: quem ocupa a faixa esgotada.
            std::map<std::string, std::pair<unsigned, uint64_t>> by_what;
            {
                const std::lock_guard<std::mutex> rl(g_regions_mutex);
                for (auto &[st, r] : g_regions)
                    if (st >= g_pool_start[static_cast<int>(pool)] && st < b.end) {
                        auto &e = by_what[r.what];
                        e.first++;
                        e.second += r.size;
                    }
            }
            logf("vitart: faixa %d esgotada pedindo 0x%x bytes para %s; ocupação:", static_cast<int>(pool), size, what);
            for (auto &[w, e] : by_what)
                if (e.first > 16 || e.second > 0x100000)
                    logf("    %-32s %6u blocos, %llu KiB", w.c_str(), e.first, (unsigned long long)(e.second >> 10));
            return 0;
        }
        b.cur = a + (size >= 0x1000 ? ((size + 0xFFF) & ~0xFFFu) : ((size + 15) & ~15u));
    }
    map_region(a, size ? size : 1, what);
    return a;
}

// =================================================================== módulos
struct Module {
    std::string path;
#ifdef _WIN32
    HMODULE lib = nullptr;
#else
    void *lib = nullptr;
    uintptr_t base = 0; // onde o carregador pôs a biblioteca (dladdr)
#endif
    const arc_module_info *info = nullptr;
    const arc_func_entry *funcs = nullptr;
    unsigned nfuncs = 0;
    const arc_segment *segs = nullptr;
    unsigned nsegs = 0;
};
static std::vector<Module> g_modules;
static std::unordered_map<uint32_t, arc_func> g_funcs;

arc_func lookup_func(uint32_t key) {
    auto it = g_funcs.find(key);
    return it == g_funcs.end() ? nullptr : it->second;
}

const arc_module_info *main_module() { return g_modules.empty() ? nullptr : g_modules[0].info; }

// Ligação de cada stub de import.
struct Binding {
    enum Kind { exported, hle, missing } kind = missing;
    uint32_t target = 0;
    HleFn fn = nullptr;
    const arc_import_entry *imp = nullptr;
    std::atomic<bool> reported{ false };
};
static std::unordered_map<uint32_t, std::unique_ptr<Binding>> g_bindings;

static std::unordered_map<std::string, HleFn> &hle_table() {
    static std::unordered_map<std::string, HleFn> t;
    return t;
}
HleReg::HleReg(const char *name, HleFn fn) { hle_table()[name] = fn; }

static bool g_trace = false, g_strict = false;
static std::vector<std::string> g_trace_filter; // VITART_TRACE=a,b,c: só nomes que contêm a, b ou c

static bool trace_wanted(const char *name) {
    if (g_trace_filter.empty()) return true;
    if (!name) return false;
    for (const std::string &f : g_trace_filter)
        if (std::strstr(name, f.c_str())) return true;
    return false;
}

// ============================================================ serviços da DLL
static thread_local Thread *t_current;
Thread *current() { return t_current; }

void call_guest_raw(arc_ctx *ctx, uint32_t addr) {
    const arc_func fn = lookup_func(addr);
    if (!fn)
        fatal("chamada para código sem tradução em 0x%08x (lr=0x%08x)", addr, ctx->r[14]);
    fn(ctx);
}

uint32_t call_guest(arc_ctx *ctx, uint32_t addr, std::initializer_list<uint32_t> args) {
    // AAPCS: r0-r3 e o resto na pilha (alinhada em 8). Abaixo do sp do guest está livre.
    const uint32_t saved_sp = ctx->r[13];
    uint32_t sp = saved_sp;
    if (args.size() > 4) sp = (saved_sp - 4u * (uint32_t)(args.size() - 4)) & ~7u;
    int k = 0;
    for (uint32_t a : args) {
        if (k < 4) ctx->r[k] = a;
        else wr32(sp + 4u * (uint32_t)(k - 4), a);
        k++;
    }
    ctx->r[13] = sp;
    const uint32_t saved_lr = ctx->r[14];
    ctx->r[14] = 0xFFFFFFF1u; // retorno "para o host": só registrado em r[15]
    call_guest_raw(ctx, addr);
    ctx->r[14] = saved_lr;
    ctx->r[13] = saved_sp;
    return ctx->r[0];
}

// Observadores de chamadas de import (antes da chamada; não mudam o resultado): p. ex. game_options.cpp
// lê os FSCommand do menu do jogo na comparação de strings que o tratador dele faz.
// Registro na inicialização estática (antes de qualquer thread do jogo).
static std::vector<ImportWatch> &import_watch() {
    static std::vector<ImportWatch> v;
    return v;
}
void watch_import(ImportWatch w) { import_watch().push_back(w); }

using HookExport = void (*)(uint32_t, GuestHook);
static std::vector<std::pair<uint32_t, GuestHook>> &pending_hooks() {
    static std::vector<std::pair<uint32_t, GuestHook>> v;
    return v;
}
static std::vector<HookExport> g_hook_exports;
void guest_hook(uint32_t addr, GuestHook fn) {
    pending_hooks().push_back({addr, fn});
    for (HookExport e : g_hook_exports) e(addr, fn);
}

static std::atomic<int> g_contexto_controles{-1};
void set_contexto_controles(int c) { g_contexto_controles.store(c); }
int contexto_controles() { return g_contexto_controles.load(); }

static void host_import(arc_ctx *ctx, uint32_t nid, uint32_t stub) {
    for (ImportWatch w : import_watch()) w(ctx, stub);
    auto it = g_bindings.find(stub);
    if (it == g_bindings.end())
        fatal("chamada a stub de import desconhecido 0x%08x (NID 0x%08x)", stub, nid);
    Binding &b = *it->second;
    switch (b.kind) {
    case Binding::exported:
    case Binding::hle: {
        const bool tr = g_trace && trace_wanted(b.imp->name);
        uint32_t a[4] = { ctx->r[0], ctx->r[1], ctx->r[2], ctx->r[3] };
        const uint32_t lr = ctx->r[14];
        if (b.kind == Binding::exported) {
            stats().export_calls++;
            call_guest_raw(ctx, b.target);
        } else {
            stats().hle_calls++;
            if (Thread *t = t_current) {
                t->hle_lr = ctx->r[14];
                t->hle_a0 = ctx->r[0];
                t->in_hle = b.imp->name ? b.imp->name : "?";
                b.fn(ctx);
                t->in_hle = nullptr;
            } else {
                b.fn(ctx);
            }
        }
        if (tr)
            logf("[%s t%d] %s(%08x, %08x, %08x, %08x) = %08x lr=%08x", b.kind == Binding::hle ? "hle" : "exp",
                t_current ? t_current->id & 0xFFFF : 0, b.imp->name ? b.imp->name : "?", a[0], a[1], a[2], a[3], ctx->r[0], lr);
        return;
    }
    case Binding::missing:
        stats().missing_calls++;
        // VITART_AUSENTE_TODOS=1: registra toda chamada ausente (não só a primeira), para seguir um caminho do jogo
        if (static const bool todos = getenv("VITART_AUSENTE_TODOS") != nullptr; !b.reported.exchange(true) || todos)
            logf("vitart: HLE ausente: %s:%s (NID 0x%08x) args %08x %08x %08x %08x, lr=%08x -> devolve 0",
                b.imp->lib ? b.imp->lib : "?", b.imp->name ? b.imp->name : "?", nid, ctx->r[0], ctx->r[1], ctx->r[2], ctx->r[3], ctx->r[14]);
        if (g_strict)
            fatal("modo estrito: HLE ausente");
        {
            // VITART_MISSING_ERR=SceMp4,SceCamera: nessas bibliotecas o ausente devolve erro, não 0 (para ver se o
            // jogo segue sem elas)
            static const std::string err_libs = getenv("VITART_MISSING_ERR") ? getenv("VITART_MISSING_ERR") : "";
            const char *lib = b.imp->lib ? b.imp->lib : "";
            if (!err_libs.empty() && *lib && err_libs.find(lib) != std::string::npos) {
                ctx->r[0] = 0x80010001u;
                return;
            }
        }
        ctx->r[0] = 0;
        return;
    }
}

static void host_dispatch_miss(arc_ctx *ctx, uint32_t target, uint32_t from) {
    // Ponteiro de função para outro módulo (callback): procura em todos.
    if (const arc_func fn = lookup_func(target)) {
        stats().dispatch_cross++;
        fn(ctx);
        return;
    }
    // Ponteiro para um stub de import (o jogo passa p. ex. sceFiosIOFilterPsarcDearchiver como
    // callback): mesma ligação de uma chamada direta.
    auto it = g_bindings.find(target & ~1u);
    if (it != g_bindings.end()) {
        stats().dispatch_cross++;
        const uint32_t lr = ctx->r[14];
        host_import(ctx, it->second->imp->nid, target & ~1u);
        if (it->second->kind != Binding::exported)
            ctx->r[15] = lr; // HLE volta para o LR do chamador (um export recompilado já gravou r[15])
        return;
    }
    fatal("desvio indireto para código sem tradução 0x%08x (de 0x%08x)", target, from);
}

static void host_ret_mismatch(arc_ctx *ctx, uint32_t expected) {
    fatal("retorno para 0x%08x, esperado 0x%08x (longjmp/troca de contexto do guest ainda não suportados)", ctx->r[15], expected);
}

static void host_svc(arc_ctx *, uint32_t imm, uint32_t pc) { fatal("svc #%u fora de stub em 0x%08x", imm, pc); }
static void host_fatal(arc_ctx *, uint32_t pc, const char *why) { fatal("código gerado: %s (0x%08x)", why ? why : "?", pc); }
static void snap_write(const char *tag) {
    const char *dir = getenv("VITART_SNAP_DIR");
    const std::string d = std::string(dir ? dir : "snap") + "/" + tag;
    std::filesystem::create_directories(d);
    if (Thread *t = t_current) {
        std::ofstream f(d + "/ctx.bin", std::ios::binary);
        f.write(reinterpret_cast<const char *>(&t->ctx), sizeof(arc_ctx));
    }
    dump_regions(d, 0x80000000u, 0xC0000000u);
    logf("vitart: estado salvo em %s", d.c_str());
}

static void host_log(const char *msg) {
    if (std::strncmp(msg, "@SNAP-ENTRY", 11) == 0) return snap_write("entry");
    if (std::strncmp(msg, "@SNAP-EXIT", 10) == 0) return snap_write("exit");
    std::string s(msg);
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r'))
        s.pop_back();
    logf("arc: %s", s.c_str());
}

static const arc_host_api g_api = { ARC_HOST_ABI, host_import, host_dispatch_miss, host_ret_mismatch, host_svc, host_fatal, host_log };

static void load_module(const std::string &path) {
    Module m;
    m.path = path;
#ifdef _WIN32
    m.lib = LoadLibraryA(path.c_str());
    if (!m.lib)
        fatal("não foi possível carregar %s (erro %lu)", path.c_str(), GetLastError());
#else
    m.lib = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (!m.lib)
        fatal("não foi possível carregar %s (%s)", path.c_str(), dlerror());
#endif
    auto sym = [&](const char *n) {
#ifdef _WIN32
        void *p = reinterpret_cast<void *>(GetProcAddress(m.lib, n));
#else
        void *p = dlsym(m.lib, n);
#endif
        if (!p)
            fatal("%s não exporta %s", path.c_str(), n);
        return p;
    };
    auto bind = reinterpret_cast<int (*)(const arc_host_api *, uint8_t *)>(sym("arc_bind"));
    { // ganchos pedidos pelo jogo (guest_hook): módulos sem o export (antigos) só não recebem
#ifdef _WIN32
        void *h = reinterpret_cast<void *>(GetProcAddress(m.lib, "arc_hook"));
#else
        void *h = dlsym(m.lib, "arc_hook");
#endif
        if (h) {
            g_hook_exports.push_back(reinterpret_cast<HookExport>(h));
            for (auto &[a, f] : pending_hooks()) reinterpret_cast<HookExport>(h)(a, f);
        }
    }
    auto get_table = reinterpret_cast<const arc_func_entry *(*)(unsigned *)>(sym("arc_get_table"));
    auto get_segs = reinterpret_cast<const arc_segment *(*)(unsigned *)>(sym("arc_get_segments"));
    auto get_mod = reinterpret_cast<const arc_module_info *(*)()>(sym("arc_get_module"));
    if (bind(&g_api, g_mem) != 0)
        fatal("%s: ABI incompatível", path.c_str());
    m.funcs = get_table(&m.nfuncs);
    m.segs = get_segs(&m.nsegs);
    m.info = get_mod();
#ifndef _WIN32
    Dl_info di{};
    if (dladdr(reinterpret_cast<void *>(bind), &di)) m.base = reinterpret_cast<uintptr_t>(di.dli_fbase);
#endif
    for (unsigned i = 0; i < m.nsegs; i++) {
        const arc_segment &s = m.segs[i];
        uint32_t st;
        std::string what;
        if (region_of(s.vaddr, &st, nullptr, &what) || region_of(s.vaddr + s.memsz - 1, &st, nullptr, &what))
            fatal("%s: segmento 0x%08x sobrepõe %s", path.c_str(), s.vaddr, what.c_str());
        map_region(s.vaddr, s.memsz, (std::string(m.info->name) + ":seg" + std::to_string(i)).c_str());
        std::memcpy(g_mem + s.vaddr, s.data, s.filesz);
    }
    for (unsigned i = 0; i < m.nfuncs; i++)
        g_funcs.emplace(m.funcs[i].key, m.funcs[i].fn);
    logf("vitart: %s (%s) carregado em 0x%08x: %u funções, %u imports, %u exports", m.info->name, path.c_str(),
        m.info->load_base, m.nfuncs, m.info->import_count, m.info->export_count);
    g_modules.push_back(m);
}

static std::string describe_host_pc(const void *pc) {
    const uintptr_t a = reinterpret_cast<uintptr_t>(pc);
    for (const Module &m : g_modules) {
#ifdef _WIN32
        HMODULE h = nullptr;
        if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                reinterpret_cast<LPCSTR>(pc), &h) || h != m.lib)
            continue;
#else
        Dl_info di{};
        if (!dladdr(pc, &di) || reinterpret_cast<uintptr_t>(di.dli_fbase) != m.base)
            continue;
#endif
        // A função traduzida mais próxima abaixo do pc (as funções ficam contíguas no .text).
        uintptr_t best = 0;
        uint32_t key = 0;
        for (unsigned i = 0; i < m.nfuncs; i++) {
            const uintptr_t f = reinterpret_cast<uintptr_t>(m.funcs[i].fn);
            if (f <= a && f > best) { best = f; key = m.funcs[i].key; }
        }
        char buf[160];
        std::snprintf(buf, sizeof buf, "%s, função do guest 0x%08x + 0x%llx no host", m.info->name, key,
            (unsigned long long)(a - best));
        return buf;
    }
    return "código fora dos módulos do guest (runtime/HLE)";
}

static void dump_thread_regs() {
    Thread *t = t_current;
    if (!t)
        return;
    const arc_ctx &c = t->ctx;
    logf("    thread %d (%s): r0=%08x r1=%08x r2=%08x r3=%08x r4=%08x r5=%08x r6=%08x r7=%08x", t->id, t->name.c_str(),
        c.r[0], c.r[1], c.r[2], c.r[3], c.r[4], c.r[5], c.r[6], c.r[7]);
    logf("        r8=%08x r9=%08x r10=%08x r11=%08x r12=%08x sp=%08x lr=%08x pc=%08x", c.r[8], c.r[9], c.r[10], c.r[11],
        c.r[12], c.r[13], c.r[14], c.r[15]);
}

static void link_imports() {
    std::map<std::pair<uint32_t, uint32_t>, uint32_t> exports;
    for (const Module &m : g_modules)
        for (unsigned i = 0; i < m.info->export_count; i++) {
            const arc_export_entry &e = m.info->exports[i];
            if (e.kind == 0 && e.lib && std::strcmp(e.lib, "<main>") != 0)
                exports[{ e.lib_nid, e.nid }] = e.addr;
        }
    unsigned n_exp = 0, n_hle = 0, n_missing = 0;
    std::map<std::string, unsigned> missing_by_lib;
    for (const Module &m : g_modules)
        for (unsigned i = 0; i < m.info->import_count; i++) {
            const arc_import_entry &imp = m.info->imports[i];
            if (imp.kind != 0)
                continue; // variáveis já ligadas na tradução
            auto b = std::make_unique<Binding>();
            b->imp = &imp;
            auto e = exports.find({ imp.lib_nid, imp.nid });
            if (e != exports.end()) {
                b->kind = Binding::exported;
                b->target = e->second;
                n_exp++;
            } else if (imp.name && hle_table().count(imp.name)) {
                b->kind = Binding::hle;
                b->fn = hle_table()[imp.name];
                n_hle++;
            } else if (char k[16]; !imp.name && (std::snprintf(k, sizeof k, "nid_%08x", imp.nid), hle_table().count(k))) {
                // import sem nome na base de nomes (o SceMp4 do SFxT): o HLE se registra pelo NID (VT_HLE_NID)
                b->kind = Binding::hle;
                b->fn = hle_table()[k];
                n_hle++;
            } else {
                n_missing++;
                missing_by_lib[imp.lib ? imp.lib : "?"]++;
                // VITART_LISTA_AUSENTES=1: o nome de cada import sem HLE (para planejar o que implementar)
                if (static const bool lista = getenv("VITART_LISTA_AUSENTES") != nullptr; lista)
                    logf("vitart: import ausente: %s:%s (NID 0x%08x)", imp.lib ? imp.lib : "?", imp.name ? imp.name : "?",
                         imp.nid);
            }
            // VITART_STUBS=<trecho>: endereço do stub de cada import cujo nome contém o trecho (achar onde o jogo chama)
            if (static const char *st = getenv("VITART_STUBS"); st && imp.name && std::strstr(imp.name, st))
                logf("vitart: stub 0x%08x = %s:%s", imp.stub, imp.lib ? imp.lib : "?", imp.name);
            g_bindings[imp.stub] = std::move(b);
        }
    logf("vitart: imports de função: %u para outros módulos, %u HLE implementados, %u ausentes", n_exp, n_hle, n_missing);
    std::string aus;
    for (auto &[lib, n] : missing_by_lib) {
        if (log_detalhado()) logf("    ausentes em %-24s %u", lib.c_str(), n);
        aus += (aus.empty() ? "" : ", ") + lib + " " + std::to_string(n);
    }
    if (!log_detalhado() && !aus.empty()) logf("vitart:   ausentes por módulo: %s", aus.c_str());
}

static void load_hle_vars(const std::string &path) {
    std::ifstream f(path);
    std::string line;
    while (std::getline(f, line)) {
        std::istringstream in(line);
        std::string addr, lib, name;
        in >> addr >> lib >> name;
        if (addr.empty())
            continue;
        const uint32_t a = static_cast<uint32_t>(std::stoul(addr, nullptr, 16));
        map_region(a & ~0xFu, 16, ("var:" + name).c_str());
        if (name == "__stack_chk_guard")
            wr32(a, 0x5A17CA11u); // canário: qualquer valor fixo serve, o jogo só compara
        logf("vitart: variável do sistema %s:%s em 0x%08x", lib.c_str(), name.c_str(), a);
    }
}

// ==================================================================== threads
static std::mutex g_threads_mutex;
static std::unordered_map<int, std::unique_ptr<Thread>> g_threads;
static std::atomic<int> g_next_thread_id{ 0x40010001 };
constexpr uint32_t KERNEL_TLS_SIZE = 0x800;

Thread *find_thread(int id) {
    const std::lock_guard<std::mutex> lock(g_threads_mutex);
    auto it = g_threads.find(id);
    return it == g_threads.end() ? nullptr : it->second.get();
}

Thread *create_thread(const char *name, uint32_t entry, int priority, uint32_t stack_size) {
    auto t = std::make_unique<Thread>();
    t->id = g_next_thread_id++;
    t->name = name ? name : "";
    t->entry = entry;
    t->priority = priority;
    t->stack_size = stack_size ? stack_size : 0x40000;
    t->stack = galloc(Pool::kernel, t->stack_size, 0x1000, ("stack:" + t->name).c_str());
    const arc_module_info *mi = main_module();
    const uint32_t tls_msize = mi ? mi->tls_memsz : 0;
    t->tls = galloc(Pool::kernel, KERNEL_TLS_SIZE + tls_msize + 16, 0x10, ("tls:" + t->name).c_str());
    if (!t->stack || !t->tls)
        return nullptr;
    std::memset(g_mem + t->tls, 0, KERNEL_TLS_SIZE + tls_msize);
    wr32(t->tls + 0, 1);                          // TLS_PROCESS_ID
    wr32(t->tls + 4, (uint32_t)t->id);            // TLS_THREAD_ID
    wr32(t->tls + 8, t->stack);                   // TLS_SP_TOP
    wr32(t->tls + 12, t->stack + t->stack_size);  // TLS_SP_BOTTOM
    wr32(t->tls + 32, (uint32_t)priority);        // TLS_CURRENT_PRIORITY
    if (mi && mi->tls_addr && mi->tls_filesz)
        std::memcpy(g_mem + t->tls + KERNEL_TLS_SIZE, g_mem + mi->tls_addr, mi->tls_filesz);
    t->ctx.tpidruro = t->tls + KERNEL_TLS_SIZE;
    t->ctx.r[13] = (t->stack + t->stack_size) & ~7u;
    Thread *raw = t.get();
    const std::lock_guard<std::mutex> lock(g_threads_mutex);
    g_threads[raw->id] = std::move(t);
    return raw;
}

// ================================================================ vigia de travamento
// Se nenhum quadro é apresentado por 10 s (o jogo travou numa espera), registra onde cada thread do guest está:
// o HLE em que está parada (com o lr e o 1º argumento) ou "no código do jogo". Uma vez por travamento.
static void start_hang_watch() {
    static bool started = false;
    if (started || getenv("VITART_SEM_VIGIA")) return;
    started = true;
    std::thread([] {
        uint32_t last = present_count(), still = 0;
        bool reported = false;
        for (;;) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            const uint32_t now = present_count();
            if (now != last) { last = now, still = 0, reported = false; continue; }
            if (++still < 10 || reported || now == 0) continue;
            reported = true;
            logf("vitart: VIGIA: nenhum quadro há %u s (parado no %u); threads:", still, now);
            const std::lock_guard<std::mutex> lock(g_threads_mutex);
            for (auto &[id, t] : g_threads) {
                if (t->state.load() == 2) continue;
                const char *h = t->in_hle.load();
                if (h)
                    logf("    %08x %-24s em %s(%08x) lr=%08x", id, t->name.c_str(), h, t->hle_a0.load(), t->hle_lr.load());
                else
                    logf("    %08x %-24s no código do jogo (estado %d)", id, t->name.c_str(), t->state.load());
            }
        }
    }).detach();
}

// ================================================================ perfilador
// VITART_PROF=1: amostra a cada 1 ms o RIP de cada thread do guest que gastou CPU desde a amostra anterior
// (thread parada em espera não conta) e grava prof.txt a cada 10 s: "amostras módulo+rva thread".
// Os RVAs da DLL do jogo viram funções com tools/prof_resolve.py e o mapa do lld-link.
#ifdef _WIN32
static std::mutex g_prof_mutex;
struct ProfThread { HANDLE h; std::string name; ULONG64 cycles = 0; };
static std::vector<ProfThread> g_prof_threads;

static void prof_register(const Thread *t) {
    static const bool on = getenv("VITART_PROF") != nullptr;
    if (!on) return;
    HANDLE h = nullptr;
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &h,
                    THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, 0);
    const std::lock_guard<std::mutex> lock(g_prof_mutex);
    g_prof_threads.push_back({h, t->name});
}

// Relógio do Windows em 1 ms para todo o processo (o padrão é 15,6 ms: um sleep de 16,7 ms virava 31 ms e o
// ritmo de 60 FPS travava 4-5 vezes por segundo). Antes só o motor de áudio ligava; com o som desligado
// (VITART_MUTE) o ritmo ficava sem ele.
void high_res_timer() {
    static const bool on = (timeBeginPeriod(1), true);
    (void)on;
}

static void prof_start() {
    if (!getenv("VITART_PROF")) return;
    std::thread([] {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
        timeBeginPeriod(1);
        std::map<std::pair<std::string, uint64_t>, uint64_t> hist; // (thread, rip) -> amostras
        std::map<std::string, uint64_t> busy;
        uint64_t ticks = 0;
        auto last = std::chrono::steady_clock::now();
        for (;;) {
            Sleep(1);
            ticks++;
            {
                const std::lock_guard<std::mutex> lock(g_prof_mutex);
                for (ProfThread &pt : g_prof_threads) {
                    ULONG64 c = 0;
                    QueryThreadCycleTime(pt.h, &c);
                    const ULONG64 d = c - pt.cycles;
                    pt.cycles = c;
                    if (d < 200000) continue; // menos de ~5% de 1 ms: dormindo
                    if (SuspendThread(pt.h) == (DWORD)-1) continue;
                    CONTEXT cx{};
                    cx.ContextFlags = CONTEXT_CONTROL;
                    if (GetThreadContext(pt.h, &cx)) hist[{pt.name, cx.Rip}]++;
                    ResumeThread(pt.h);
                    busy[pt.name]++;
                }
            }
            if (std::chrono::steady_clock::now() - last < std::chrono::seconds(10)) continue;
            last = std::chrono::steady_clock::now();
            // Agrega por módulo+RVA e grava.
            std::map<std::string, uint64_t> agg;
            for (auto &kv : hist) {
                HMODULE m = nullptr;
                char mod[MAX_PATH] = "?";
                uint64_t rva = kv.first.second;
                if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                       (LPCSTR)kv.first.second, &m) && m) {
                    GetModuleFileNameA(m, mod, sizeof mod);
                    rva -= (uint64_t)m;
                }
                const char *b = std::strrchr(mod, '\\');
                char key[MAX_PATH + 96];
                std::snprintf(key, sizeof key, "%s+%llx %s", b ? b + 1 : mod, (unsigned long long)rva, kv.first.first.c_str());
                agg[key] += kv.second;
            }
            std::vector<std::pair<uint64_t, std::string>> v;
            for (auto &kv : agg) v.push_back({kv.second, kv.first});
            std::sort(v.rbegin(), v.rend());
            if (FILE *f = fopen("prof.txt", "w")) {
                fprintf(f, "# ticks %llu\n", (unsigned long long)ticks);
                for (auto &kv : busy) fprintf(f, "# thread %s %llu\n", kv.first.c_str(), (unsigned long long)kv.second);
                for (auto &e : v) fprintf(f, "%llu %s\n", (unsigned long long)e.first, e.second.c_str());
                fclose(f);
            }
        }
    }).detach();
}
#else
static void prof_register(const Thread *) {}
void high_res_timer() {} // o relógio do Linux já é fino
static void prof_start() {
    if (getenv("VITART_PROF")) logf("vitart: VITART_PROF só existe no Windows (no Android, simpleperf)");
}

#endif

static void thread_main(Thread *t, uint32_t arglen, uint32_t argp) {
    t_current = t;
    prof_register(t);
    t->state = 1;
    arc_ctx *ctx = &t->ctx;
    ctx->r[0] = arglen;
    ctx->r[1] = argp;
    ctx->r[14] = 0xFFFFFFF1u;
    t->can_exit = true;
    if (setjmp(t->exit_jb) == 0) {
        call_guest_raw(ctx, t->entry);
        t->exit_status = (int)ctx->r[0];
    }
    {
        const std::lock_guard<std::mutex> lock(t->m);
        t->state = 2;
    }
    t->cv.notify_all();
    if (g_trace)
        logf("vitart: thread %d (%s) terminou com %d", t->id, t->name.c_str(), t->exit_status);
}

int start_thread(Thread *t, uint32_t arglen, uint32_t argp) {
    if (t->state != 0)
        return (int)0x80028023; // SCE_KERNEL_ERROR_NOT_DORMANT
    uint32_t copy = 0;
    if (argp && arglen) {
        uint32_t sp = (t->ctx.r[13] - ((arglen + 7) & ~7u)) & ~7u;
        std::memcpy(g_mem + sp, g_mem + argp, arglen);
        t->ctx.r[13] = sp;
        copy = sp;
    }
    std::thread(thread_main, t, arglen, copy).detach();
    return 0;
}

Thread *spawn_host_thread(const char *name, std::function<void(Thread *)> body) {
    Thread *t = create_thread(name, 0, 0x10000100, 0x10000);
    if (!t)
        fatal("sem memória para a thread %s", name);
    std::thread([t, body = std::move(body)] {
        t_current = t;
        prof_register(t);
        t->state = 1;
        t->ctx.r[14] = 0xFFFFFFF1u;
        body(t);
        t->state = 2;
    }).detach();
    return t;
}

void exit_current_thread(int status) {
    Thread *t = current();
    if (!t || !t->can_exit)
        fatal("saída de thread fora de uma thread do guest");
    t->exit_status = status;
    std::longjmp(t->exit_jb, 1);
}

int wait_thread_end(Thread *t, uint32_t timeout_us, int *status) {
    std::unique_lock<std::mutex> lock(t->m);
    if (timeout_us) {
        if (!t->cv.wait_for(lock, std::chrono::microseconds(timeout_us), [&] { return t->state == 2; }))
            return (int)0x80028005; // SCE_KERNEL_ERROR_WAIT_TIMEOUT
    } else
        t->cv.wait(lock, [&] { return t->state == 2; });
    if (status)
        *status = t->exit_status;
    return 0;
}

// =================================================================== partida
static std::string g_app; // g_data fica lá em cima (ini_flag)
std::string app_path() { return g_app; }
std::string data_path() { return g_data; }

static uint32_t process_param_field(const arc_module_info *mi, unsigned word) {
    for (unsigned i = 0; i < mi->export_count; i++) {
        const arc_export_entry &e = mi->exports[i];
        if (e.nid == 0x70FBA1E7u && rd32(e.addr + 4) == 0x32505350u) // "PSP2"
            return rd32(e.addr + 4 * word);
    }
    return 0;
}

} // namespace vt

using namespace vt;

static void usage() {
    fprintf(stderr, "uso: vitart --app <dir app0> [--data <dir>] [--hle-vars link.hlevars.txt] [--log arquivo] "
                    "principal.dll [biblioteca.dll ...]\n"
                    "ambiente: VITART_TRACE=1 (registra cada chamada HLE), VITART_STRICT=1 (HLE ausente é fatal)\n");
    exit(2);
}

static std::vector<std::string> g_argv;  // linha de comando original
static std::string g_main_dll;            // DLL do módulo principal (a primeira da lista)
const std::string &vt::main_dll_path() { return g_main_dll; }

#ifdef _WIN32
[[noreturn]] void vt::exec_main_module(const std::string &dll) {
    std::string cmd;
    for (size_t i = 0; i < g_argv.size(); i++) {
        const std::string &a = (g_argv[i] == g_main_dll) ? dll : g_argv[i];
        if (i) cmd += ' ';
        cmd += '"' + a + '"';
    }
    logf("vitart: LoadExec -> %s", cmd.c_str());
    if (g_logfile) fflush(g_logfile);
    // Sem janela nova: o próximo processo cria a dele invisível no mesmo lugar, mostra depois do primeiro
    // quadro e avisa por evento; enquanto isso esta janela continua na tela (o som deste processo para).
    int x, y, w, h;
    HANDLE ev = nullptr;
    if (gvk::window_rect(x, y, w, h)) {
        char buf[64];
        std::snprintf(buf, sizeof buf, "%d,%d,%d,%d", x, y, w, h);
        SetEnvironmentVariableA("VITART_WINRECT", buf);
        std::snprintf(buf, sizeof buf, "vitart_handoff_%lu", GetCurrentProcessId());
        ev = CreateEventA(nullptr, TRUE, FALSE, buf);
        SetEnvironmentVariableA("VITART_HANDOFF", buf);
    }
    STARTUPINFOA si{sizeof si};
    PROCESS_INFORMATION pi{};
    if (!CreateProcessA(nullptr, cmd.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi))
        fatal("LoadExec: CreateProcess falhou (%lu)", GetLastError());
    audio_silence();
    if (ev) {
        HANDLE hs[2] = {ev, pi.hProcess};
        WaitForMultipleObjects(2, hs, FALSE, 60000); // janela nova na tela (ou o processo novo morreu)
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    ExitProcess(0);
}
#else
[[noreturn]] void vt::exec_main_module(const std::string &dll) {
    logf("vitart: LoadExec -> %s", dll.c_str());
    if (g_logfile) fflush(g_logfile);
    audio_silence();
#ifdef __ANDROID__
    // o Android não deixa um processo virar outro: a Activity sobe um processo novo com a outra biblioteca
    droid::relaunch(dll);
#else
    std::vector<char *> av;
    for (std::string &a : g_argv) av.push_back(a == g_main_dll ? const_cast<char *>(dll.c_str()) : a.data());
    av.push_back(nullptr);
    execv("/proc/self/exe", av.data());
    fatal("LoadExec: execv falhou");
#endif
}

#endif

// Aberto sem argumentos (clique duplo no exe do jogo instalado): tudo relativo à pasta do exe.
//   bin\  as DLLs do jogo e o link.hlevars.txt    game\PCSA00126  o app do Vita
//   data\ o vitart-data                           shaders\        o cache de shaders    logs\ o registro
#ifdef _WIN32
static std::vector<std::string> installed_args(const char *argv0) {
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    const std::filesystem::path dir = std::filesystem::path(exe).parent_path();
    std::error_code ec;
    if (!std::filesystem::exists(dir / L"bin" / L"eboot.dll", ec) || !std::filesystem::exists(dir / L"game", ec)) return {};
    SetCurrentDirectoryW(dir.c_str());
    std::filesystem::create_directories(dir / L"logs", ec);
    if (!getenv("VITART_VULKAN")) _putenv_s("VITART_VULKAN", "1"); // _putenv: o getenv do CRT enxerga
    if (!getenv("VITART_SPV_DIR")) _putenv_s("VITART_SPV_DIR", "shaders");
    return {argv0, "--app", "game/PCSA00126", "--data", "data", "--hle-vars", "bin/link.hlevars.txt",
            "--log", "logs/vitart.log", "bin/eboot.dll", "bin/libc.dll", "bin/libfios2.dll"};
}
#endif

#ifdef __ANDROID__
// no Android o processo é da Activity: android/jni.cpp chama isto numa thread própria
int vitart_main(int argc, char **argv) {
#else
int main(int argc, char **argv) {
#endif
#ifdef _WIN32
    std::vector<std::string> inst;
    std::vector<char *> inst_argv;
    if (argc == 1 && !(inst = installed_args(argv[0])).empty()) {
        for (auto &s : inst) inst_argv.push_back(s.data());
        argc = (int)inst_argv.size();
        argv = inst_argv.data();
    }
#endif
    g_argv.assign(argv, argv + argc);
    std::vector<std::string> dlls;
    std::string hle_vars, log_path;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if (a == "--app" && i + 1 < argc) g_app = argv[++i];
        else if (a == "--data" && i + 1 < argc) g_data = argv[++i];
        else if (a == "--hle-vars" && i + 1 < argc) hle_vars = argv[++i];
        else if (a == "--log" && i + 1 < argc) log_path = argv[++i];
        else if (a.rfind("--", 0) == 0) usage();
        else dlls.push_back(a);
    }
    if (dlls.empty() || g_app.empty())
        usage();
    g_main_dll = dlls[0];
    if (g_data.empty())
        g_data = g_app + "/../vitart-data";
    // O exe é de janela (sem console): a janela de cmd só abre com console=1 (o padrão) no ini e quando ninguém
    // passou saída (aberto pelo Explorer). Com saída redirecionada (testes, o iniciador) ela continua valendo.
#ifdef _WIN32
    if (ini_flag("console", true) && !GetStdHandle(STD_ERROR_HANDLE) && AllocConsole()) {
        freopen("CONOUT$", "w", stdout);
        freopen("CONOUT$", "w", stderr);
    }
#endif
    if (!log_path.empty() && ini_flag("log", true)) g_logfile = fopen(log_path.c_str(), "w");
    log_cabecalho();
    if (const char *tr = getenv("VITART_TRACE"); tr && *tr) { // vazio = desligado
        g_trace = true;
        std::string f = tr;
        if (f != "1")
            for (size_t p = 0; p <= f.size();) {
                const size_t q = (std::min)(f.find(',', p), f.size());
                if (q > p) g_trace_filter.push_back(f.substr(p, q - p));
                p = q + 1;
            }
    }
    g_strict = getenv("VITART_STRICT") != nullptr;
    prof_start();

    mem_init();
    for (const std::string &d : dlls)
        load_module(d);
    if (!hle_vars.empty())
        load_hle_vars(hle_vars);
    link_imports();
    if (getenv("VITART_CONFERIR")) { // só confere a montagem (DLLs, variáveis, caminhos) e sai, sem janela
        logf("vitart: conferido: %zu módulos, app %s, dados %s", g_modules.size(), g_app.c_str(), g_data.c_str());
        if (g_logfile) fflush(g_logfile);
        return std::filesystem::exists(g_app + "/exec") && std::filesystem::exists(g_data) ? 0 : 3;
    }
    if (const char *w = getenv("VITART_WATCH")) {
        g_watch_addr = (uint32_t)std::strtoul(w, nullptr, 0);
        const char *c = std::strchr(w, ',');
        g_watch_len = c ? (uint32_t)std::strtoul(c + 1, nullptr, 0) : 4;
        if (const char *m = getenv("VITART_WATCH_MAX"))
            g_watch_max = (unsigned)std::strtoul(m, nullptr, 0);
        commit_range(g_watch_addr, g_watch_len);
        watch_protect(true);
        logf("vitart: vigiando escritas em 0x%08x..+%u", g_watch_addr, g_watch_len);
    }

    const arc_module_info *mi = main_module();
    const uint32_t prio_p = process_param_field(mi, 5), stack_p = process_param_field(mi, 6);
    const int prio = prio_p ? (int)rd32(prio_p) : 0x10000100;
    const uint32_t stack = stack_p ? rd32(stack_p) : 0x40000;
    logf("vitart: thread principal: prioridade 0x%x, pilha 0x%x, entrada 0x%08x", prio, stack, mi->module_start);
    start_hang_watch();

    Thread *main_thread = create_thread("main", mi->module_start, prio, stack);
    if (!main_thread)
        fatal("não foi possível criar a thread principal");

    // module_start das bibliotecas antes do jogo, cada um numa thread própria (o carregador do Vita
    // faz assim; a libc termina o seu com sceKernelExitThread).
    for (size_t i = 1; i < g_modules.size(); i++) {
        const arc_module_info *li = g_modules[i].info;
        if (!li->module_start)
            continue;
        Thread *lt = create_thread((std::string("module_start:") + li->name).c_str(), li->module_start, prio, 0x10000);
        if (!lt)
            fatal("sem memória para a thread de module_start de %s", li->name);
        start_thread(lt, 0, 0);
        int r = 0;
        wait_thread_end(lt, 0, &r);
        logf("vitart: module_start de %s terminou com 0x%08x", li->name, (uint32_t)r);
    }

    const auto t0 = std::chrono::steady_clock::now();
    start_thread(main_thread, 0, 0);
    int status = 0;
    wait_thread_end(main_thread, 0, &status);
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    logf("vitart: thread principal terminou com %d após %.2f s; HLE %llu, entre módulos %llu, ausentes %llu, callbacks %llu", status, secs,
        (unsigned long long)stats().hle_calls.load(), (unsigned long long)stats().export_calls.load(),
        (unsigned long long)stats().missing_calls.load(), (unsigned long long)stats().dispatch_cross.load());
    return status;
}

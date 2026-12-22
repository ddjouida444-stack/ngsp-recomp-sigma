// Mods do SFxT de PC no port do Vita, sem preparo: a pasta do mod como veio do PC vai para
// <pasta do jogo>/mods/ (ao lado de data/) e é adaptada aqui, na abertura do jogo.
//
// - Um mod é uma pasta com arquivos dentro (as de cima de um pacote só agrupam; as de baixo de um mod com os mesmos nomes
//   são variantes e ficam de fora).
// - Cada arquivo vale pelo nome: o mesmo nome do CMN.eaf do jogo (CNL_01.obj.emb -> battle\chara\CNL\CNL_01.obj.emb).
// - Texturas de PC (DDS dentro do EMB) viram GXT do Vita, sempre um nível de mip abaixo e no máximo 1024 (o jogo carrega
//   o pacote da roupa inteiro na memória). O resto (modelo EMO, materiais EMM...) tem o mesmo formato no PC e no Vita.
// - Tudo vai para o pacote de patch que o próprio jogo procura (app0:patch/CMN/CMN_patch.eaf): o patch oficial com as
//   entradas dos mods por cima, em <dados>/app0/patch/CMN/ (o hle_io serve <dados>/app0 no lugar do jogo).
// - Roupa não substitui a original: vai para uma das vagas de DLC do lutador, _02 ("Trocada") ou _03 ("Alternativa"),
//   com os arquivos renomeados (CNL_01.* -> CNL_02.*). Por lutador cabem 2 mods ligados ao mesmo tempo.
// - mods/vitart_mods.txt (o launcher grava): "0 <mod>" desliga, "1" vaga automática (a primeira livre), "2" Trocada,
//   "3" Alternativa; mod novo começa na automática.
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#include "vitart.h"

extern "C" char *stbi_zlib_decode_malloc_guesssize_headerflag(const char *buffer, int len, int initial_size, int *outlen,
                                                              int parse_header);

namespace vt {
std::string app_path();
std::string data_path();

namespace {
namespace fs = std::filesystem;
constexpr uint32_t kVersao = 2; // muda quando a conversão muda (o pacote é refeito); 2: roupas nas vagas de DLC

// ------------------------------------------------------------------ deflate cru (Huffman fixo + LZ77)
struct Bits {
    std::vector<uint8_t> out;
    uint32_t acc = 0, n = 0;
    void put(uint32_t v, uint32_t nb) { // bits do menos significativo para o mais
        acc |= v << n, n += nb;
        while (n >= 8) out.push_back((uint8_t)acc), acc >>= 8, n -= 8;
    }
    void huff(uint32_t code, uint32_t nb) { // código de Huffman: do bit mais significativo para o menos
        uint32_t r = 0;
        for (uint32_t i = 0; i < nb; i++) r |= ((code >> i) & 1) << (nb - 1 - i);
        put(r, nb);
    }
    void fim() {
        if (n) out.push_back((uint8_t)acc);
        acc = n = 0;
    }
};
const uint16_t kLenBase[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
const uint8_t kLenExtra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
const uint16_t kDistBase[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
const uint8_t kDistExtra[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
void literal(Bits &b, uint32_t v) {
    if (v < 144) b.huff(0x30 + v, 8);
    else if (v < 256) b.huff(0x190 + v - 144, 9);
    else if (v < 280) b.huff(v - 256, 7);
    else b.huff(0xC0 + v - 280, 8);
}
std::vector<uint8_t> deflate(const std::vector<uint8_t> &in) {
    Bits b;
    b.put(1, 1), b.put(1, 2); // último bloco, Huffman fixo
    constexpr int kJanela = 32768, kHash = 1 << 15, kCadeia = 48;
    std::vector<int32_t> head(kHash, -1), prev(in.size(), -1);
    auto hash = [&](size_t i) { return ((in[i] << 10) ^ (in[i + 1] << 5) ^ in[i + 2]) & (kHash - 1); };
    size_t i = 0;
    const size_t n = in.size();
    while (i < n) {
        int melhor = 0, dist = 0;
        if (i + 2 < n) {
            const uint32_t h = hash(i);
            int32_t c = head[h];
            for (int k = 0; c >= 0 && k < kCadeia && (int)(i - c) <= kJanela; k++, c = prev[c]) {
                int l = 0;
                const int maxl = (int)std::min<size_t>(258, n - i);
                while (l < maxl && in[c + l] == in[i + l]) l++;
                if (l > melhor) melhor = l, dist = (int)(i - c);
                if (l == maxl) break;
            }
        }
        const size_t passo = melhor >= 3 ? (size_t)melhor : 1;
        if (melhor >= 3) {
            int li = 0;
            while (li < 28 && kLenBase[li + 1] <= melhor) li++;
            literal(b, 257 + li);
            b.put(melhor - kLenBase[li], kLenExtra[li]);
            int di = 0;
            while (di < 29 && kDistBase[di + 1] <= dist) di++;
            b.huff(di, 5);
            b.put(dist - kDistBase[di], kDistExtra[di]);
        } else {
            literal(b, in[i]);
        }
        for (size_t k = 0; k < passo; k++, i++)
            if (i + 2 < n) {
                const uint32_t h = hash(i);
                prev[i] = head[h], head[h] = (int32_t)i;
            }
    }
    literal(b, 256);
    b.fim();
    return b.out;
}
uint32_t crc32(const std::vector<uint8_t> &d) {
    static uint32_t t[256];
    static std::once_flag f;
    std::call_once(f, [] {
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[i] = c;
        }
    });
    uint32_t c = 0xFFFFFFFFu;
    for (uint8_t x : d) c = t[(c ^ x) & 0xFF] ^ (c >> 8);
    return ~c;
}
// "#EMZ", CRC32 do conteúdo, tamanho, 0x10 e deflate cru (como os arquivos do jogo)
std::vector<uint8_t> emz(const std::vector<uint8_t> &raw) {
    std::vector<uint8_t> z = deflate(raw), o(16);
    std::memcpy(o.data(), "#EMZ", 4);
    const uint32_t h[3] = {crc32(raw), (uint32_t)raw.size(), 0x10};
    std::memcpy(o.data() + 4, h, 12);
    o.insert(o.end(), z.begin(), z.end());
    return o;
}
bool desfaz_emz(const std::vector<uint8_t> &z, std::vector<uint8_t> &raw) {
    if (z.size() < 16 || std::memcmp(z.data(), "#EMZ", 4) != 0) return false;
    uint32_t n;
    std::memcpy(&n, z.data() + 8, 4);
    int got = 0;
    char *d = stbi_zlib_decode_malloc_guesssize_headerflag((const char *)z.data() + 16, (int)(z.size() - 16), (int)n, &got, 0);
    if (!d) return false;
    raw.assign(d, d + got);
    free(d);
    return got == (int)n;
}

// ------------------------------------------------------------------ EAF
struct Entrada {
    std::string nome;
    uint64_t off = 0, size = 0;
};
bool le_indice(std::ifstream &f, std::vector<Entrada> &out) {
    uint8_t h[0x80];
    f.seekg(0);
    if (!f.read(reinterpret_cast<char *>(h), 0x80) || std::memcmp(h, "#EAF", 4) != 0) return false;
    uint32_t n;
    std::memcpy(&n, h + 0x10, 4);
    if (n > 200000) return false;
    std::vector<uint8_t> tab((size_t)n * 0x120);
    if (!f.read(reinterpret_cast<char *>(tab.data()), (std::streamsize)tab.size())) return false;
    out.resize(n);
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t *e = tab.data() + (size_t)i * 0x120;
        out[i].nome.assign(reinterpret_cast<const char *>(e), strnlen(reinterpret_cast<const char *>(e), 0x100));
        std::memcpy(&out[i].off, e + 0x100, 8), std::memcpy(&out[i].size, e + 0x108, 8);
    }
    return true;
}
bool le_dado(std::ifstream &f, const Entrada &e, std::vector<uint8_t> &d) {
    d.resize((size_t)e.size);
    f.seekg((std::streamoff)e.off);
    return (bool)f.read(reinterpret_cast<char *>(d.data()), (std::streamsize)d.size());
}
// dados alinhados a 0x100, como os pacotes do jogo; ordem das entradas como veio
bool grava_eaf(const fs::path &p, const std::vector<std::pair<std::string, std::vector<uint8_t>>> &itens) {
    const size_t n = itens.size();
    std::vector<uint64_t> offs(n);
    uint64_t at = (0x80 + 0x120 * n + 0xFF) & ~0xFFull;
    for (size_t i = 0; i < n; i++) offs[i] = at, at = (at + itens[i].second.size() + 0xFF) & ~0xFFull;
    std::vector<uint8_t> h(0x80, 0);
    std::memcpy(h.data(), "#EAF", 4);
    const uint32_t ver = 0x10000, cnt = (uint32_t)n, um = 1;
    const uint64_t total = n ? offs[n - 1] + itens[n - 1].second.size() : 0x80;
    std::memcpy(&h[4], &ver, 4), std::memcpy(&h[8], &total, 8), std::memcpy(&h[0x10], &cnt, 4), std::memcpy(&h[0x14], &um, 4);
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    const fs::path tmp = p.string() + ".novo";
    {
        std::ofstream o(tmp, std::ios::binary | std::ios::trunc);
        if (!o) return false;
        o.write(reinterpret_cast<const char *>(h.data()), 0x80);
        for (size_t i = 0; i < n; i++) {
            uint8_t e[0x120] = {};
            std::memcpy(e, itens[i].first.data(), std::min<size_t>(itens[i].first.size(), 0xFF));
            const uint64_t sz = itens[i].second.size();
            std::memcpy(e + 0x100, &offs[i], 8), std::memcpy(e + 0x108, &sz, 8);
            o.write(reinterpret_cast<const char *>(e), 0x120);
        }
        uint64_t pos = 0x80 + 0x120 * n;
        static const char zeros[0x100] = {};
        for (size_t i = 0; i < n; i++) {
            o.write(zeros, (std::streamsize)(offs[i] - pos));
            o.write(reinterpret_cast<const char *>(itens[i].second.data()), (std::streamsize)itens[i].second.size());
            pos = offs[i] + itens[i].second.size();
        }
        if (!o) return false;
    }
    fs::rename(tmp, p, ec);
    return !ec;
}

// ------------------------------------------------------------------ DDS -> GXT
uint32_t pow2(uint32_t n) {
    uint32_t p = 1;
    while (p < n) p <<= 1;
    return p;
}
uint32_t part1by1(uint32_t x) {
    x &= 0xFFFF;
    x = (x | (x << 8)) & 0x00FF00FF, x = (x | (x << 4)) & 0x0F0F0F0F, x = (x | (x << 2)) & 0x33333333, x = (x | (x << 1)) & 0x55555555;
    return x;
}
// a mesma ordem Z do decodificador (gxm_tex.cpp): o lado maior em linhas de quadrados
uint32_t zorder(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    const uint32_t m = w < h ? w : h;
    uint32_t k = 0;
    while ((1u << (k + 1)) <= m) k++;
    return (((x >> k) | (y >> k)) << (2 * k)) | (part1by1(x & (m - 1)) << 1) | part1by1(y & (m - 1));
}
uint32_t rd32(const uint8_t *p) {
    uint32_t v;
    std::memcpy(&v, p, 4);
    return v;
}
void wr32(std::vector<uint8_t> &d, size_t at, uint32_t v) { std::memcpy(&d[at], &v, 4); }

// DDS (DXT1/3/5, com mipmaps) -> GXT de uma textura, BC em ordem Z como o Vita; pula 'corte' níveis e o que passar de 1024
bool dds_para_gxt(const uint8_t *s, size_t n, std::vector<uint8_t> &gxt, std::string &por_que) {
    if (n < 128 || std::memcmp(s, "DDS ", 4) != 0) return por_que = "não é DDS", false;
    const uint32_t h0 = rd32(s + 12), w0 = rd32(s + 16), mips = std::max(1u, rd32(s + 28)), fourcc = rd32(s + 84);
    size_t dat = 128;
    uint32_t fmt = 0, bs = 0;
    auto cc = [](const char *t) { return (uint32_t)t[0] | (uint32_t)t[1] << 8 | (uint32_t)t[2] << 16 | (uint32_t)t[3] << 24; };
    if (fourcc == cc("DXT1")) fmt = 0x85000000u, bs = 8;
    else if (fourcc == cc("DXT3")) fmt = 0x86000000u, bs = 16;
    else if (fourcc == cc("DXT5")) fmt = 0x87000000u, bs = 16;
    else if (fourcc == cc("DX10") && n >= 148) {
        const uint32_t dx = rd32(s + 128);
        dat = 148;
        if (dx == 71 || dx == 72) fmt = 0x85000000u, bs = 8;
        else if (dx == 74 || dx == 75) fmt = 0x86000000u, bs = 16;
        else if (dx == 77 || dx == 78) fmt = 0x87000000u, bs = 16;
    }
    if (!fmt) return por_que = "DDS sem compressão BC1/BC2/BC3", false;
    if (!w0 || !h0 || w0 > 8192 || h0 > 8192) return por_que = "tamanho inválido", false;
    // níveis do DDS (blocos em linhas) e onde cada um começa
    std::vector<size_t> ini(mips);
    std::vector<uint32_t> lw(mips), lh(mips);
    size_t at = dat;
    for (uint32_t l = 0; l < mips; l++) {
        lw[l] = std::max(1u, w0 >> l), lh[l] = std::max(1u, h0 >> l), ini[l] = at;
        at += (size_t)std::max(1u, (lw[l] + 3) / 4) * std::max(1u, (lh[l] + 3) / 4) * bs;
    }
    if (at > n) return por_que = "DDS cortado", false;
    // sempre um nível abaixo (quando há) e no máximo 1024
    uint32_t c = mips > 1 ? 1 : 0;
    while (c + 1 < mips && std::max(lw[c], lh[c]) > 1024) c++;
    const uint32_t niveis = mips - c;
    std::vector<uint8_t> dados;
    for (uint32_t l = c; l < mips; l++) {
        const uint32_t bw = std::max(1u, (lw[l] + 3) / 4), bh = std::max(1u, (lh[l] + 3) / 4), pw = pow2(bw), ph = pow2(bh);
        const size_t base = dados.size();
        dados.resize(base + (size_t)pw * ph * bs, 0);
        for (uint32_t by = 0; by < bh; by++)
            for (uint32_t bx = 0; bx < bw; bx++)
                std::memcpy(&dados[base + (size_t)zorder(bx, by, pw, ph) * bs], s + ini[l] + ((size_t)by * bw + bx) * bs, bs);
    }
    gxt.assign(0x40, 0);
    std::memcpy(gxt.data(), "GXT", 4);
    wr32(gxt, 4, 0x10000003), wr32(gxt, 8, 1), wr32(gxt, 12, 0x40), wr32(gxt, 16, (uint32_t)dados.size());
    wr32(gxt, 0x20, 0x40), wr32(gxt, 0x24, (uint32_t)dados.size()), wr32(gxt, 0x28, 0xFFFFFFFFu), wr32(gxt, 0x2C, 0);
    wr32(gxt, 0x30, 0), wr32(gxt, 0x34, fmt); // tipo 0 = em ordem Z
    const uint16_t wh[4] = {(uint16_t)lw[c], (uint16_t)lh[c], (uint16_t)niveis, 0};
    std::memcpy(&gxt[0x38], wh, 8);
    gxt.insert(gxt.end(), dados.begin(), dados.end());
    return true;
}

// EMB do PC (DDS) -> EMB do Vita (GXT): cabeçalho de 0x20, tabela (posição relativa, tamanho), dados alinhados a 0x40, sem nomes
bool emb_pc_para_vita(const std::vector<uint8_t> &d, std::vector<uint8_t> &o, std::string &log) {
    if (d.size() < 0x20 || std::memcmp(d.data(), "#EMB", 4) != 0) return false;
    const uint32_t n = rd32(&d[12]), tab = rd32(&d[0x18]);
    if (n > 4096 || tab + (size_t)n * 8 > d.size()) return false;
    std::vector<std::vector<uint8_t>> tex(n);
    size_t antes = 0, depois = 0;
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t rel = rd32(&d[tab + 8 * i]), sz = rd32(&d[tab + 8 * i + 4]);
        const size_t at = tab + 8 * (size_t)i + rel;
        if (at + sz > d.size()) return false;
        if (sz >= 4 && std::memcmp(&d[at], "GXT", 4) == 0) {
            tex[i].assign(d.begin() + at, d.begin() + at + sz); // já é do Vita
        } else {
            std::string por_que;
            if (!dds_para_gxt(&d[at], sz, tex[i], por_que)) {
                log = "textura " + std::to_string(i) + ": " + por_que;
                return false;
            }
        }
        antes += sz, depois += tex[i].size();
    }
    o.assign(0x20 + (size_t)n * 8, 0);
    std::memcpy(o.data(), d.data(), 0x20);
    wr32(o, 0x18, 0x20), wr32(o, 0x1C, 0);
    for (uint32_t i = 0; i < n; i++) {
        o.resize((o.size() + 0x3F) & ~(size_t)0x3F, 0);
        wr32(o, 0x20 + 8 * i, (uint32_t)(o.size() - (0x20 + 8 * i))), wr32(o, 0x20 + 8 * i + 4, (uint32_t)tex[i].size());
        o.insert(o.end(), tex[i].begin(), tex[i].end());
    }
    char b[96];
    std::snprintf(b, sizeof b, "%u texturas, %.1f MB -> %.1f MB", n, antes / 1048576.0, depois / 1048576.0);
    log = b;
    return true;
}

// ------------------------------------------------------------------ mods
std::string minusculo(std::string s) {
    for (char &c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}
struct Mod {
    std::string id;                          // caminho relativo a mods/, com '/'
    std::map<std::string, fs::path> arquivos; // nome em minúsculas -> o mais raso
};
// mod = pasta com arquivos dentro; as de baixo dela são variantes (o mesmo nome fica com o mais raso)
void acha_mods(const fs::path &raiz, const fs::path &p, std::vector<Mod> &out) {
    std::error_code ec;
    std::vector<fs::path> pastas;
    bool tem = false;
    for (auto &e : fs::directory_iterator(p, ec)) {
        if (e.is_directory(ec)) pastas.push_back(e.path());
        else if (e.is_regular_file(ec) && e.path().filename() != "vitart_mods.txt") tem = true;
    }
    if (!tem) {
        std::sort(pastas.begin(), pastas.end());
        for (auto &d : pastas) acha_mods(raiz, d, out);
        return;
    }
    Mod m;
    m.id = fs::relative(p, raiz, ec).generic_string();
    std::vector<std::pair<int, fs::path>> todos;
    for (auto it = fs::recursive_directory_iterator(p, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
        if (it->is_regular_file(ec)) todos.push_back({it.depth(), it->path()});
    std::sort(todos.begin(), todos.end());
    for (auto &[prof, f] : todos) m.arquivos.emplace(minusculo(f.filename().string()), f); // o mais raso primeiro
    out.push_back(std::move(m));
}
// estado de cada mod: 0 desligado, 1 vaga automática, 2 Trocada (_02), 3 Alternativa (_03)
std::map<std::string, int> le_ativos(const fs::path &arq) {
    std::map<std::string, int> a;
    std::ifstream f(arq);
    std::string l;
    while (std::getline(f, l)) {
        if (!l.empty() && l.back() == '\r') l.pop_back();
        if (l.size() > 2 && l[0] >= '0' && l[0] <= '3' && l[1] == ' ') a[l.substr(2)] = l[0] - '0';
    }
    return a;
}
// "CNL_01.obj.emb" / "CNL_01_02.obj.emm" -> lutador "cnl" e o resto ".obj.emb" / "_02.obj.emm"; falso se não é de roupa
bool nome_de_roupa(const std::string &n, std::string &lutador, std::string &resto) {
    if (n.size() < 7 || n[3] != '_' || !std::isdigit((unsigned char)n[4]) || !std::isdigit((unsigned char)n[5]) || (n[6] != '.' && n[6] != '_'))
        return false;
    for (int i = 0; i < 3; i++)
        if (!std::isalnum((unsigned char)n[i])) return false;
    lutador = n.substr(0, 3), resto = n.substr(6);
    return true;
}
std::vector<uint8_t> le_tudo(const fs::path &p) {
    std::ifstream f(p, std::ios::binary);
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

void prepara() {
    std::error_code ec;
    const fs::path dados = data_path(), raiz = dados.parent_path() / "mods";
    const fs::path saida = dados / "app0" / "patch" / "CMN" / "CMN_patch.eaf", marca = dados / "app0" / "patch" / "CMN" / "vitart_mods.txt";
    const fs::path oficial = fs::path(app_path()) / "patch" / "CMN" / "CMN_patch.eaf";
    std::vector<Mod> mods;
    if (fs::is_directory(raiz, ec)) acha_mods(raiz, raiz, mods);
    const std::map<std::string, int> ativos = le_ativos(raiz / "vitart_mods.txt");
    std::vector<const Mod *> ligados;
    std::map<const Mod *, int> estado;
    for (const Mod &m : mods) {
        auto it = ativos.find(m.id);
        const int e = it == ativos.end() ? 1 : it->second;
        if (e) ligados.push_back(&m), estado[&m] = e;
    }
    // os de vaga escolhida primeiro (a automática pega a que sobrar)
    std::stable_sort(ligados.begin(), ligados.end(), [&](const Mod *a, const Mod *b) { return (estado[a] > 1) > (estado[b] > 1); });
    // assinatura: versão do conversor, patch oficial, e cada arquivo dos mods ligados (nome, tamanho, data)
    std::string assin = "v" + std::to_string(kVersao) + " oficial " + std::to_string(fs::file_size(oficial, ec)) + "\n";
    for (const Mod *m : ligados)
        for (auto &[nome, p] : m->arquivos)
            assin += std::to_string(estado[m]) + "|" + m->id + "|" + nome + "|" + std::to_string(fs::file_size(p, ec)) + "|" +
                     std::to_string((long long)fs::last_write_time(p, ec).time_since_epoch().count()) + "\n";
    if (ligados.empty()) {
        // sem mod ligado: o pacote gerado sai (o jogo volta ao patch oficial)
        if (fs::exists(marca, ec)) fs::remove(saida, ec), fs::remove(marca, ec), logf("vitart: mods: nenhum ligado");
        return;
    }
    {
        std::ifstream f(marca);
        const std::string antes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        if (antes == assin && fs::exists(saida, ec)) {
            logf("vitart: mods: %zu ligados (pacote já pronto)", ligados.size());
            return;
        }
    }
    // índice do jogo: nome do arquivo (minúsculas) -> caminho no pacote e se é EMZ
    std::ifstream cmn(fs::path(app_path()) / "archive" / "CMN" / "CMN.eaf", std::ios::binary);
    std::vector<Entrada> ents;
    if (!cmn || !le_indice(cmn, ents)) {
        logf("vitart: mods: CMN.eaf não abriu");
        return;
    }
    std::map<std::string, std::vector<const Entrada *>> por_nome;
    for (const Entrada &e : ents) {
        const size_t b = e.nome.find_last_of('\\');
        por_nome[minusculo(e.nome.substr(b == std::string::npos ? 0 : b + 1))].push_back(&e);
    }
    // o patch oficial primeiro; as entradas dos mods trocam as de mesmo nome ou entram no fim
    std::vector<std::pair<std::string, std::vector<uint8_t>>> itens;
    std::map<std::string, size_t> pos;
    {
        std::ifstream f(oficial, std::ios::binary);
        std::vector<Entrada> of;
        if (f && le_indice(f, of))
            for (const Entrada &e : of) {
                std::vector<uint8_t> d;
                if (le_dado(f, e, d)) pos[minusculo(e.nome)] = itens.size(), itens.push_back({e.nome, std::move(d)});
            }
    }
    const size_t n_oficial = itens.size();
    size_t usados = 0;
    std::map<std::string, std::set<int>> ocupadas; // lutador -> vagas já tomadas por um mod
    for (const Mod *m : ligados) {
        size_t do_mod = 0;
        // plano: nome final no jogo -> arquivo do mod; as roupas vão para a vaga de DLC (a original fica)
        std::map<std::string, fs::path> plano;
        std::map<std::string, int> vaga_de; // lutador -> vaga deste mod
        for (auto &[nome, p] : m->arquivos) {
            std::string lut, resto;
            if (!nome_de_roupa(nome, lut, resto)) {
                plano.emplace(nome, p); // outro tipo de arquivo: o mesmo nome
                continue;
            }
            auto v = vaga_de.find(lut);
            if (v == vaga_de.end()) {
                int vaga = 0;
                const int pedida = estado[m] > 1 ? estado[m] : 0;
                for (int c : {2, 3}) {
                    if (pedida && c != pedida) continue;
                    if (ocupadas[lut].count(c)) continue;
                    if (!por_nome.count(lut + "_0" + std::to_string(c) + ".obj.emo")) continue; // lutador sem essa vaga
                    vaga = c;
                    break;
                }
                if (!vaga)
                    logf("vitart: mods: %s: %s sem vaga de roupa livre (Trocada e Alternativa já ocupadas ou inexistentes)", m->id.c_str(),
                         lut.c_str());
                else
                    ocupadas[lut].insert(vaga), logf("vitart: mods: %s: %s na vaga %s", m->id.c_str(), lut.c_str(), vaga == 2 ? "Trocada" : "Alternativa");
                v = vaga_de.emplace(lut, vaga).first;
            }
            if (v->second) plano.emplace(lut + "_0" + std::to_string(v->second) + resto, p);
        }
        // cores (6 materiais por roupa) que o mod não traz: a menor cor dele, para não misturar com a roupa de antes
        for (auto &[lut, vaga] : vaga_de) {
            if (!vaga) continue;
            const std::string base = lut + "_0" + std::to_string(vaga) + "_";
            fs::path primeira;
            for (int c = 1; c <= 6 && primeira.empty(); c++)
                if (auto q = plano.find(base + "0" + std::to_string(c) + ".obj.emm"); q != plano.end()) primeira = q->second;
            if (!primeira.empty())
                for (int c = 1; c <= 6; c++) plano.emplace(base + "0" + std::to_string(c) + ".obj.emm", primeira);
        }
        for (auto &[nome, p] : plano) {
            auto it = por_nome.find(nome);
            if (it == por_nome.end()) {
                logf("vitart: mods: %s: %s não existe no jogo (fica de fora)", m->id.c_str(), p.filename().string().c_str());
                continue;
            }
            if (it->second.size() > 1) {
                logf("vitart: mods: %s: %s aparece em %zu lugares do jogo (fica de fora)", m->id.c_str(), nome.c_str(), it->second.size());
                continue;
            }
            const Entrada &alvo = *it->second[0];
            std::vector<uint8_t> orig;
            if (!le_dado(cmn, alvo, orig)) continue;
            const bool era_emz = orig.size() >= 4 && std::memcmp(orig.data(), "#EMZ", 4) == 0;
            std::vector<uint8_t> d = le_tudo(p), raw;
            if (d.size() >= 4 && std::memcmp(d.data(), "#EMZ", 4) == 0) { // já está como o Vita guarda
                if (!desfaz_emz(d, raw)) {
                    logf("vitart: mods: %s: %s: EMZ com defeito", m->id.c_str(), nome.c_str());
                    continue;
                }
            } else {
                raw = std::move(d);
            }
            std::string nota;
            if (raw.size() >= 4 && std::memcmp(raw.data(), "#EMB", 4) == 0) {
                std::vector<uint8_t> v;
                if (!emb_pc_para_vita(raw, v, nota)) {
                    logf("vitart: mods: %s: %s: %s (fica de fora)", m->id.c_str(), nome.c_str(), nota.empty() ? "EMB inválido" : nota.c_str());
                    continue;
                }
                raw = std::move(v);
            }
            std::vector<uint8_t> final = era_emz ? emz(raw) : raw;
            const std::string chave = minusculo(alvo.nome);
            if (auto q = pos.find(chave); q != pos.end()) itens[q->second].second = std::move(final);
            else pos[chave] = itens.size(), itens.push_back({alvo.nome, std::move(final)});
            do_mod++;
            if (!nota.empty()) logf("vitart: mods: %s: %s (%s)", m->id.c_str(), alvo.nome.c_str(), nota.c_str());
        }
        logf("vitart: mods: %s: %zu arquivos adaptados", m->id.c_str(), do_mod);
        usados += do_mod != 0;
    }
    if (!grava_eaf(saida, itens)) {
        logf("vitart: mods: não consegui gravar %s", saida.string().c_str());
        return;
    }
    std::ofstream(marca, std::ios::trunc) << assin;
    logf("vitart: mods: pacote com %zu entradas (%zu do patch oficial) de %zu mods", itens.size(), n_oficial, usados);
}

void vigia_mods(arc_ctx *, uint32_t) {
    static std::once_flag f;
    std::call_once(f, prepara); // na primeira chamada do jogo, antes de ele abrir os pacotes
}
const bool g_vigia_mods = (watch_import(vigia_mods), true);
} // namespace

// para o teste do deflate (tools)
std::vector<uint8_t> mods_deflate(const std::vector<uint8_t> &in) { return deflate(in); }
} // namespace vt

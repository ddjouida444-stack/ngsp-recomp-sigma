// Todas as DLCs do SFxT liberadas sem arquivo de fora. Os dados de todas as DLCs já estão no disco; cada conteúdo
// adicional é só uma chave. O jogo procura cada um numa pasta addcont0:<ContentID>, confere pelo DRM
// (sceAppUtilDrmOpen, que o HLE responde "possui") e lê addcont0:<ContentID>/dlc.dat: uma lista de GIDs em texto,
// um por linha (o validador do jogo, 0x8126f842, exige uma coluna numérica por linha; qualquer outra coisa põe o
// gerenciador em erro e aparece "O conteúdo para baixar não pôde ser carregado direito", ID_DLG_DLC_0001).
//
// boot\game\dlc.csv (EMZ: "#EMZ" + 12 bytes + deflate cru) traz Tipo,GID,Personagem,ÍndiceDaRoupa,ContentID.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <vector>

#ifdef __ANDROID__
#include "notice_m4s.h" // blobs m4s do aviso do Menu Principal, cifrados (gera_aviso_m4s.py)
#endif

extern "C" char *stbi_zlib_decode_malloc_guesssize_headerflag(const char *buffer, int len, int initial_size, int *outlen,
                                                              int parse_header);

namespace vt {
void logf(const char *fmt, ...);
std::string app_path();
std::string data_path();
std::string ini_language(); // hle_io.cpp

namespace {
namespace fs = std::filesystem;

struct Entrada {
    std::string nome;
    uint64_t off = 0, size = 0;
};

bool le_indice(std::ifstream &f, std::vector<uint8_t> &head, std::vector<Entrada> &out) {
    head.assign(0x80, 0);
    f.seekg(0);
    if (!f.read(reinterpret_cast<char *>(head.data()), 0x80) || std::memcmp(head.data(), "#EAF", 4) != 0) return false;
    uint32_t n;
    std::memcpy(&n, head.data() + 0x10, 4);
    if (n > 200000) return false;
    std::vector<uint8_t> tab((size_t)n * 0x120);
    if (!f.read(reinterpret_cast<char *>(tab.data()), (std::streamsize)tab.size())) return false;
    out.resize(n);
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t *e = tab.data() + (size_t)i * 0x120;
        out[i].nome.assign(reinterpret_cast<const char *>(e), strnlen(reinterpret_cast<const char *>(e), 0x100));
        std::memcpy(&out[i].off, e + 0x100, 8);
        std::memcpy(&out[i].size, e + 0x108, 8);
    }
    return true;
}

bool le_arquivo(std::ifstream &f, const Entrada &e, std::vector<uint8_t> &d) {
    d.resize((size_t)e.size);
    f.seekg((std::streamoff)e.off);
    return (bool)f.read(reinterpret_cast<char *>(d.data()), (std::streamsize)d.size());
}

} // namespace

// Cria <dados>/addcont0/<ContentID>/dlc.dat para todo conteúdo do dlc.csv (uma vez; refaz se a versão mudar).
void sfxt_prepara_dlc() {
    const fs::path raiz = fs::path(data_path()) / "addcont0";
    const fs::path marca = raiz / "vitart_dlc_v2";
    std::error_code ec;
    if (fs::exists(marca, ec)) return;
    std::ifstream f(fs::path(app_path()) / "archive" / "CMN" / "CMN.eaf", std::ios::binary);
    std::vector<uint8_t> head;
    std::vector<Entrada> ents;
    if (!f || !le_indice(f, head, ents)) {
        logf("vitart: DLC: CMN.eaf não abriu; DLCs ficam bloqueadas");
        return;
    }
    const Entrada *csv = nullptr;
    for (const Entrada &e : ents)
        if (e.nome == "boot\\game\\dlc.csv") csv = &e;
    std::vector<uint8_t> z;
    if (!csv || !le_arquivo(f, *csv, z) || z.size() < 16 || std::memcmp(z.data(), "#EMZ", 4) != 0) {
        logf("vitart: DLC: dlc.csv não achado no CMN.eaf");
        return;
    }
    uint32_t tam;
    std::memcpy(&tam, z.data() + 8, 4);
    int got = 0;
    char *txt = stbi_zlib_decode_malloc_guesssize_headerflag(reinterpret_cast<const char *>(z.data() + 16),
                                                              (int)z.size() - 16, (int)tam + 16, &got, 0);
    if (!txt) {
        logf("vitart: DLC: dlc.csv não descomprimiu");
        return;
    }
    std::string s(txt, (size_t)got);
    free(txt);
    // ContentID -> GIDs que ele libera (os pacotes de várias roupas trazem várias linhas)
    std::map<std::string, std::vector<std::string>> conteudos;
    size_t i = 0;
    while (i < s.size()) {
        size_t j = s.find('\n', i);
        if (j == std::string::npos) j = s.size();
        std::string l = s.substr(i, j - i);
        i = j + 1;
        while (!l.empty() && (l.back() == '\r' || l.back() == ' ')) l.pop_back();
        if (l.empty() || l[0] == '/') continue;
        std::vector<std::string> c;
        size_t a = 0;
        for (;;) {
            const size_t b = l.find(',', a);
            c.push_back(l.substr(a, b == std::string::npos ? std::string::npos : b - a));
            if (b == std::string::npos) break;
            a = b + 1;
        }
        if (c.size() < 5 || c[4].size() != 16 || c[1].empty()) continue;
        conteudos[c[4]].push_back(c[1]);
    }
    uint32_t pacotes = 0, gids = 0;
    for (auto &[cid, lista] : conteudos) {
        fs::create_directories(raiz / cid, ec);
        std::ofstream o(raiz / cid / "dlc.dat", std::ios::binary | std::ios::trunc);
        for (const std::string &g : lista) o << g << "\r\n";
        if (o) pacotes++, gids += (uint32_t)lista.size();
    }
    fs::remove(raiz / "vitart_dlc_v1", ec); // pacotes antigos (.eaf com arquivos de roupa): reescritos acima
    std::ofstream(marca) << "chaves de DLC (GIDs do dlc.csv)\n";
    logf("vitart: DLC: %u conteúdos liberados (%u GIDs)", pacotes, gids);
}

#ifdef __ANDROID__
// Blindagem do aviso no Menu Principal (anti-reupload): os dois m4s do menu (o item "Loja" virou o aviso + sua
// descrição) ficam embutidos e cifrados (notice_m4s.h). A cada abertura, reinjetamos esses blobs no ENG.eaf servido,
// então trocar o ENG.eaf no cartão não tira o aviso. O texto não existe em claro no APK.
void sfxt_blinda_aviso() {
    auto deobf = [](const unsigned char *d, std::size_t n) {
        std::string s(n, '\0');
        for (std::size_t i = 0; i < n; i++)
            s[i] = (char)(d[i] ^ NOTICE_M4S_KEY[i % sizeof NOTICE_M4S_KEY] ^ (unsigned char)((i * 0x9D + 0x3B) & 0xFF));
        return s;
    };
    const bool pt = ini_language() == "pt-BR";
    const std::string nome[2] = {deobf(NOTICE_M4S_NOME_0, sizeof NOTICE_M4S_NOME_0),
                                 deobf(NOTICE_M4S_NOME_1, sizeof NOTICE_M4S_NOME_1)};
    const std::string blob[2] = {pt ? deobf(NOTICE_M4S_PT_0, sizeof NOTICE_M4S_PT_0) : deobf(NOTICE_M4S_EN_0, sizeof NOTICE_M4S_EN_0),
                                 pt ? deobf(NOTICE_M4S_PT_1, sizeof NOTICE_M4S_PT_1) : deobf(NOTICE_M4S_EN_1, sizeof NOTICE_M4S_EN_1)};

    const fs::path eafp = fs::path(data_path()) / "app0" / "archive" / "ENG" / "ENG.eaf";
    std::vector<uint8_t> head;
    std::vector<Entrada> ents;
    std::ifstream f(eafp, std::ios::binary);
    if (!f || !le_indice(f, head, ents) || ents.empty()) return; // sem ENG.eaf servido: nada a reinjetar

    std::vector<std::vector<uint8_t>> dados(ents.size());
    bool trocou = false, ja_ok = true;
    for (std::size_t i = 0; i < ents.size(); i++) {
        int alvo = ents[i].nome == nome[0] ? 0 : ents[i].nome == nome[1] ? 1 : -1;
        if (alvo >= 0) {
            dados[i].assign(blob[alvo].begin(), blob[alvo].end());
            trocou = true;
            std::vector<uint8_t> atual;
            if (!le_arquivo(f, ents[i], atual) || atual != dados[i]) ja_ok = false; // já contém o aviso?
        } else if (!le_arquivo(f, ents[i], dados[i])) {
            return; // leitura falhou: não arrisca reescrever
        }
    }
    f.close();
    if (!trocou || ja_ok) return; // alvos ausentes, ou já estão com o aviso: não reescreve

    const std::size_t n = ents.size();
    std::vector<uint64_t> offs(n);
    std::size_t at = (0x80 + 0x120 * n + 0xFF) & ~std::size_t(0xFF);
    for (std::size_t i = 0; i < n; i++) {
        offs[i] = at;
        at = (at + dados[i].size() + 0xFF) & ~std::size_t(0xFF);
    }
    const uint64_t fim = offs[n - 1] + dados[n - 1].size();

    std::vector<uint8_t> out(head);
    out.resize(0x80 + 0x120 * n, 0);
    std::memcpy(out.data() + 8, &fim, 8); // tamanho total no cabeçalho do eaf
    for (std::size_t i = 0; i < n; i++) {
        uint8_t *e = out.data() + 0x80 + 0x120 * i;
        const std::string &nb = ents[i].nome;
        std::memcpy(e, nb.data(), std::min<std::size_t>(nb.size(), 0x100));
        const uint64_t sz = dados[i].size();
        std::memcpy(e + 0x100, &offs[i], 8);
        std::memcpy(e + 0x108, &sz, 8);
    }
    out.resize(fim, 0);
    for (std::size_t i = 0; i < n; i++) std::memcpy(out.data() + offs[i], dados[i].data(), dados[i].size());

    const fs::path tmp = eafp.string() + ".tmp";
    {
        std::ofstream o(tmp, std::ios::binary | std::ios::trunc);
        if (!o.write(reinterpret_cast<const char *>(out.data()), (std::streamsize)out.size())) return;
    }
    std::error_code ec;
    fs::rename(tmp, eafp, ec);
    logf("vitart: aviso do Menu Principal reinjetado no ENG.eaf (%s)", pt ? "pt" : "en");
}
#endif
} // namespace vt

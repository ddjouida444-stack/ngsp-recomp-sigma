// SceMp4 (demux de MP4 da Sony): o SFxT toca os vídeos com ele + sceAvcdec (H.264) + sceAudiodec (AAC), e
// desenha o quadro ele mesmo. Não há documentação nem implementação no Vita3K; os campos saem dos invólucros do
// jogo (0x8192a000..0x8192a3a6, vtable 0x81cffe68) e de observar o jogo. Aqui o demux é o libavformat.
//
// Unidades: PTS em 90 kHz, tempo em microssegundos (PTSToTime/TimeToPTS não recebem o identificador, então é fixo).
// H.264 sai em Annex-B (códigos de início, SPS/PPS antes de quadro-chave), que é o que o nosso sceAvcdec lê.
// VITART_MP4_LOG=1 registra cada chamada.
#include "vitart.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
}

#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace vt {
namespace {
constexpr uint32_t SCE_OK = 0;
constexpr uint32_t ERR_MP4 = 0x80F10001u;      // genérico (o jogo só olha o sinal)
constexpr uint32_t ERR_MP4_EOS = 0x80F10010u;  // fim do arquivo

bool mp4_log() {
    static const bool on = getenv("VITART_MP4_LOG") != nullptr;
    return on;
}
#define MLOG(...) do { if (mp4_log()) logf(__VA_ARGS__); } while (0)

struct Unit {
    std::vector<uint8_t> data;
    int stream = 0;
    int64_t pts = 0, dts = 0, dur = 0;
    bool key = false;
};

struct Mp4 {
    AVFormatContext *fc = nullptr;
    std::vector<bool> enabled;
    std::vector<std::vector<uint8_t>> annexb_hdr; // SPS/PPS em Annex-B por stream de vídeo
    std::vector<int> nal_len;                     // tamanho do prefixo AVCC (1..4) por stream
    Unit cur;
    bool have_cur = false;
    std::string path;
};
std::mutex g_m;
std::map<uint32_t, std::unique_ptr<Mp4>> g_files;
uint32_t g_next = 0x4D500001u; // "MP"
// tamanho real de cada unidade copiada, pelo endereço de destino: o sceAudiodecDecode do jogo não diz quantos bytes
// o quadro AAC tem (cada unidade fica num espaço de 0x100) e o FFmpeg precisa saber
std::mutex g_sizes_m;
std::map<uint32_t, uint32_t> g_sizes;

int64_t to90k(int64_t v, AVRational tb) {
    return v == AV_NOPTS_VALUE ? 0 : av_rescale_q(v, tb, AVRational{1, 90000});
}

// extradata avcC -> SPS/PPS com códigos de início
void parse_avcc(Mp4 &m, unsigned i) {
    const AVCodecParameters *p = m.fc->streams[i]->codecpar;
    std::vector<uint8_t> out;
    int len = 4;
    const uint8_t *e = p->extradata;
    int n = p->extradata_size;
    if (e && n > 7 && e[0] == 1) {
        len = (e[4] & 3) + 1;
        int at = 5;
        for (int pass = 0; pass < 2 && at < n; pass++) {
            int cnt = pass == 0 ? (e[at++] & 0x1F) : e[at++];
            for (int k = 0; k < cnt && at + 2 <= n; k++) {
                const int sz = (e[at] << 8) | e[at + 1];
                at += 2;
                if (at + sz > n) break;
                out.insert(out.end(), {0, 0, 0, 1});
                out.insert(out.end(), e + at, e + at + sz);
                at += sz;
            }
        }
    }
    m.annexb_hdr[i] = std::move(out);
    m.nal_len[i] = len;
}

bool read_unit(Mp4 &m, Unit &u) {
    AVPacket *pk = av_packet_alloc();
    bool ok = false;
    while (av_read_frame(m.fc, pk) >= 0) {
        const unsigned si = (unsigned)pk->stream_index;
        if (si >= m.enabled.size() || !m.enabled[si]) { av_packet_unref(pk); continue; }
        AVStream *st = m.fc->streams[si];
        u.stream = (int)si;
        u.pts = to90k(pk->pts, st->time_base);
        u.dts = to90k(pk->dts == AV_NOPTS_VALUE ? pk->pts : pk->dts, st->time_base);
        u.dur = to90k(pk->duration, st->time_base);
        u.key = (pk->flags & AV_PKT_FLAG_KEY) != 0;
        u.data.clear();
        if (st->codecpar->codec_id == AV_CODEC_ID_H264 && m.nal_len[si]) {
            if (u.key) u.data = m.annexb_hdr[si];
            const int L = m.nal_len[si];
            for (int at = 0; at + L <= pk->size;) {
                uint32_t sz = 0;
                for (int k = 0; k < L; k++) sz = (sz << 8) | pk->data[at + k];
                at += L;
                if (sz > (uint32_t)(pk->size - at)) break;
                u.data.insert(u.data.end(), {0, 0, 0, 1});
                u.data.insert(u.data.end(), pk->data + at, pk->data + at + sz);
                at += (int)sz;
            }
        } else {
            u.data.assign(pk->data, pk->data + pk->size);
        }
        ok = true;
        av_packet_unref(pk);
        break;
    }
    av_packet_free(&pk);
    return ok;
}

Mp4 *get(uint32_t h) {
    auto it = g_files.find(h);
    return it == g_files.end() ? nullptr : it->second.get();
}

void dump(const char *what, uint32_t a, uint32_t n) {
    if (!mp4_log() || !a) return;
    std::string s;
    char b[16];
    for (uint32_t i = 0; i < n; i += 4) {
        std::snprintf(b, sizeof b, "%s%08x", i % 32 ? " " : (i ? "\n      " : ""), rd32(a + i));
        s += b;
    }
    logf("   %s @%08x: %s", what, a, s.c_str());
}
} // namespace

// (caminho, memória?, ?, ?, [pilha] ?, ?, modo 0..4)
VT_HLE_NID(sceMp4OpenFile, 05474af0) {
    const std::string vp = gstr(arg(ctx, 0));
    MLOG("mp4: OpenFile(%s, %08x, %08x, %08x, %08x, %08x, %08x)", vp.c_str(), arg(ctx, 1), arg(ctx, 2), arg(ctx, 3),
         arg(ctx, 4), arg(ctx, 5), arg(ctx, 6));
    auto m = std::make_unique<Mp4>();
    m->path = vita_host_path(vp);
    if (avformat_open_input(&m->fc, m->path.c_str(), nullptr, nullptr) < 0) {
        logf("vitart: mp4: não abriu %s", m->path.c_str());
        return ret(ctx, 0);
    }
    avformat_find_stream_info(m->fc, nullptr);
    const unsigned n = m->fc->nb_streams;
    m->enabled.assign(n, false);
    m->annexb_hdr.resize(n);
    m->nal_len.assign(n, 0);
    for (unsigned i = 0; i < n; i++)
        if (m->fc->streams[i]->codecpar->codec_id == AV_CODEC_ID_H264) parse_avcc(*m, i);
    const std::lock_guard<std::mutex> lock(g_m);
    const uint32_t h = g_next++;
    g_files[h] = std::move(m);
    logf("vitart: mp4: %s aberto (%u streams) -> %08x", vp.c_str(), n, h);
    ret(ctx, h);
}

// (h, &número de streams, &duração em PTS)
VT_HLE_NID(sceMp4StartFileStreaming, 30e49e4d) {
    const std::lock_guard<std::mutex> lock(g_m);
    Mp4 *m = get(arg(ctx, 0));
    if (!m) return ret(ctx, ERR_MP4);
    if (arg(ctx, 1)) wr32(arg(ctx, 1), m->fc->nb_streams);
    const int64_t d = m->fc->duration == AV_NOPTS_VALUE ? 0 : av_rescale(m->fc->duration, 90000, AV_TIME_BASE);
    if (arg(ctx, 2)) wr64(arg(ctx, 2), (uint64_t)d);
    MLOG("mp4: StartFileStreaming(%08x, %08x, %08x) -> %u streams, duração %lld", arg(ctx, 0), arg(ctx, 1), arg(ctx, 2),
         m->fc->nb_streams, (long long)d);
    ret(ctx, SCE_OK);
}

// (h, índice, info de 0x158 bytes). Vídeo: +0 tipo 0, +4 codec 1 (AVC), +8 largura, +0xc altura, +0x10/+0x14 (u16)
// escala de tempo / duração do quadro, +0x18/+0x1c perfil/nível, +0x30 (64) quadros. Áudio: +0 tipo 1, +4 codec 2
// (AAC), +0x38 taxa, +0x4c canais. +0x50 idioma (4 bytes).
VT_HLE_NID(sceMp4GetStreamInfo, 8be0e3d3) {
    const std::lock_guard<std::mutex> lock(g_m);
    Mp4 *m = get(arg(ctx, 0));
    const uint32_t idx = arg(ctx, 1), info = arg(ctx, 2);
    if (!m || !info || idx >= m->fc->nb_streams) return ret(ctx, ERR_MP4);
    std::memset(ptr<uint8_t>(info), 0, 0x158);
    AVStream *st = m->fc->streams[idx];
    const AVCodecParameters *p = st->codecpar;
    if (p->codec_type == AVMEDIA_TYPE_VIDEO) {
        wr32(info + 0x0, 0);
        wr32(info + 0x4, p->codec_id == AV_CODEC_ID_H264 ? 1 : 0);
        wr32(info + 0x8, (uint32_t)p->width);
        wr32(info + 0xc, (uint32_t)p->height);
        const AVRational fr = st->avg_frame_rate.num ? st->avg_frame_rate : st->r_frame_rate;
        wr32(info + 0x10, (uint32_t)(fr.num ? fr.num : 30));
        wr32(info + 0x14, (uint32_t)(fr.den ? fr.den : 1));
        wr32(info + 0x18, (uint32_t)(p->profile > 0 ? p->profile : 77));
        wr32(info + 0x1c, (uint32_t)(p->level > 0 ? p->level : 31));
        wr32(info + 0x20, 4);
        wr64(info + 0x30, (uint64_t)(st->nb_frames > 0 ? st->nb_frames : 0));
    } else if (p->codec_type == AVMEDIA_TYPE_AUDIO) {
        wr32(info + 0x0, 1);
        wr32(info + 0x4, p->codec_id == AV_CODEC_ID_AAC ? 2 : 0);
        wr32(info + 0x38, (uint32_t)p->sample_rate);
        wr32(info + 0x4c, (uint32_t)p->ch_layout.nb_channels);
        wr32(info + 0x3c, 16);
        wr32(info + 0x40, (uint32_t)p->bit_rate);
    } else {
        wr32(info + 0x0, 2);
    }
    std::memcpy(ptr<char>(info + 0x50), "eng", 4);
    MLOG("mp4: GetStreamInfo(%08x, %u, %08x) tipo %d", arg(ctx, 0), idx, info, (int)p->codec_type);
    ret(ctx, SCE_OK);
}

// (h, índice, liga)
VT_HLE_NID(sceMp4EnableStream, 609e57ad) {
    const std::lock_guard<std::mutex> lock(g_m);
    Mp4 *m = get(arg(ctx, 0));
    if (!m || arg(ctx, 1) >= m->enabled.size()) return ret(ctx, ERR_MP4);
    m->enabled[arg(ctx, 1)] = arg(ctx, 2) != 0;
    MLOG("mp4: EnableStream(%08x, %u, %u)", arg(ctx, 0), arg(ctx, 1), arg(ctx, 2));
    ret(ctx, SCE_OK);
}

VT_HLE_NID(sceMp4Reset, 40351e1a) {
    const std::lock_guard<std::mutex> lock(g_m);
    Mp4 *m = get(arg(ctx, 0));
    if (!m) return ret(ctx, ERR_MP4);
    av_seek_frame(m->fc, -1, 0, AVSEEK_FLAG_BACKWARD);
    m->have_cur = false;
    MLOG("mp4: Reset(%08x)", arg(ctx, 0));
    ret(ctx, SCE_OK);
}

// (h, unidade). Campos lidos pelo invólucro: +0x08 tamanho, +0x10 PTS, +0x18 DTS (64), +0x28 duração, +0x2c
// stream, +0x30 quadro-chave. +0x00 e +0x04 ficam com o endereço/identificador do dado (ReleaseBuffer).
static void next_unit(arc_ctx *ctx, const char *nome) {
    const std::lock_guard<std::mutex> lock(g_m);
    Mp4 *m = get(arg(ctx, 0));
    const uint32_t au = arg(ctx, 1);
    if (!m || !au) return ret(ctx, ERR_MP4);
    if (!read_unit(*m, m->cur)) {
        MLOG("mp4: %s(%08x): fim", nome, arg(ctx, 0));
        m->have_cur = false;
        return ret(ctx, ERR_MP4_EOS);
    }
    m->have_cur = true;
    const Unit &u = m->cur;
    wr32(au + 0x00, 0);
    wr32(au + 0x04, 0);
    wr32(au + 0x08, (uint32_t)u.data.size());
    wr64(au + 0x10, (uint64_t)u.pts);
    wr64(au + 0x18, (uint64_t)u.dts);
    wr32(au + 0x28, (uint32_t)u.dur);
    wr32(au + 0x2c, (uint32_t)u.stream);
    wr32(au + 0x30, u.key ? 1u : 0u);
    static int nlog = 0;
    if (nlog++ < 12)
        MLOG("mp4: %s(%08x, %08x, %08x) -> stream %d, %zu bytes, pts %lld, chave %d", nome, arg(ctx, 0), au, arg(ctx, 2),
             u.stream, u.data.size(), (long long)u.pts, (int)u.key);
    ret(ctx, SCE_OK);
}
VT_HLE_NID(sceMp4GetNextUnit, 20a01112) { next_unit(ctx, "GetNextUnit"); }
VT_HLE_NID(sceMp4GetNextUnit2Ref, 32a15788) { next_unit(ctx, "GetNextUnit2Ref"); }
VT_HLE_NID(sceMp4GetNextUnit3Ref, 40c64dc0) { next_unit(ctx, "GetNextUnit3Ref"); }

// (h, ?, ?): copia o dado da última unidade. Os argumentos ainda são hipótese: tenta (destino, tamanho) e registra.
VT_HLE_NID(sceMp4GetNextUnitData, d092a066) {
    const std::lock_guard<std::mutex> lock(g_m);
    Mp4 *m = get(arg(ctx, 0));
    static int nlog = 0;
    if (nlog++ < 12) {
        MLOG("mp4: GetNextUnitData(%08x, %08x, %08x, %08x)", arg(ctx, 0), arg(ctx, 1), arg(ctx, 2), arg(ctx, 3));
        dump("a1", arg(ctx, 1), 0x40);
    }
    if (!m || !m->have_cur) return ret(ctx, ERR_MP4);
    const uint32_t dst = arg(ctx, 1), cap = arg(ctx, 2);
    const uint32_t n = (uint32_t)std::min<size_t>(m->cur.data.size(), cap ? cap : m->cur.data.size());
    if (dst && n) {
        commit_range(dst, n);
        std::memcpy(ptr<uint8_t>(dst), m->cur.data.data(), n);
        const std::lock_guard<std::mutex> l2(g_sizes_m);
        if (g_sizes.size() > 4096) g_sizes.clear();
        g_sizes[dst] = n;
    }
    ret(ctx, n);
}

VT_HLE_NID(sceMp4ReleaseBuffer, 7b4832fe) {
    MLOG("mp4: ReleaseBuffer(%08x, %08x)", arg(ctx, 0), arg(ctx, 1));
    ret(ctx, SCE_OK);
}

// (h, PTS de 64 bits nos pares r2:r3?) — registra e procura
VT_HLE_NID(sceMp4JumpPTS, 96676ba0) {
    const std::lock_guard<std::mutex> lock(g_m);
    Mp4 *m = get(arg(ctx, 0));
    const uint64_t pts = (uint64_t)arg(ctx, 2) | ((uint64_t)arg(ctx, 3) << 32);
    MLOG("mp4: JumpPTS(%08x, %08x, %08x, %08x)", arg(ctx, 0), arg(ctx, 1), arg(ctx, 2), arg(ctx, 3));
    if (!m) return ret(ctx, ERR_MP4);
    av_seek_frame(m->fc, -1, av_rescale((int64_t)pts, AV_TIME_BASE, 90000), AVSEEK_FLAG_BACKWARD);
    m->have_cur = false;
    ret(ctx, SCE_OK);
}

// PTS (90 kHz, 64 bits em r0:r1) -> microssegundos, e o contrário
VT_HLE_NID(sceMp4PTSToTime, a7c09746) {
    const uint64_t v = (uint64_t)arg(ctx, 0) | ((uint64_t)arg(ctx, 1) << 32);
    ret64(ctx, v * 100 / 9);
}
VT_HLE_NID(sceMp4TimeToPTS, 6b69f900) {
    const uint64_t v = (uint64_t)arg(ctx, 0) | ((uint64_t)arg(ctx, 1) << 32);
    ret64(ctx, v * 9 / 100);
}

VT_HLE_NID(sceMp4CloseFile, 920623c8) {
    const std::lock_guard<std::mutex> lock(g_m);
    auto it = g_files.find(arg(ctx, 0));
    if (it == g_files.end()) return ret(ctx, ERR_MP4);
    avformat_close_input(&it->second->fc);
    g_files.erase(it);
    MLOG("mp4: CloseFile(%08x)", arg(ctx, 0));
    ret(ctx, SCE_OK);
}

uint32_t mp4_unit_size(uint32_t addr) {
    const std::lock_guard<std::mutex> lock(g_sizes_m);
    auto it = g_sizes.find(addr);
    return it == g_sizes.end() ? 0 : it->second;
}

// os cinco sem nome: só recebem o identificador (invólucros 0x8192a374..0x8192a39c)
#define MP4_DESCONHECIDA(nid) \
    VT_HLE_NID(sceMp4_##nid, nid) { MLOG("mp4: 0x" #nid "(%08x, %08x, %08x)", arg(ctx, 0), arg(ctx, 1), arg(ctx, 2)); ret(ctx, SCE_OK); }
MP4_DESCONHECIDA(94e1305d)
MP4_DESCONHECIDA(efe299c9)
MP4_DESCONHECIDA(a870587f)
MP4_DESCONHECIDA(d2871f1c)
MP4_DESCONHECIDA(cb91cebc)

} // namespace vt

// Decodificadores do Vita que o tocador de vídeo do SFxT usa: sceVideodec/sceAvcdec (H.264), sceAudiodec (AAC) e o
// sceCodecEngine (memória "não mapeada" que eles pedem). Tudo pelo FFmpeg; as estruturas são as do vita-headers
// (psp2/videodec.h, psp2/audiodec.h). A entrada de H.264 chega em Annex-B (o nosso SceMp4 converte).
// VITART_AVDEC_LOG=1 registra as primeiras chamadas.
#include "vitart.h"
#include <libatrac9.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
}

#include <algorithm>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>

namespace vt {
uint32_t mp4_unit_size(uint32_t addr); // hle_mp4.cpp
namespace {
constexpr uint32_t SCE_OK = 0;
constexpr uint32_t ERR_AVCDEC_INVALID = 0x80620101u;  // SCE_AVCDEC_ERROR_INVALID_PARAM
constexpr uint32_t ERR_AUDIODEC_INVALID = 0x807F0002u;

bool av_log_on() {
    static const bool on = getenv("VITART_AVDEC_LOG") != nullptr;
    return on;
}
#define ALOG(...) do { if (av_log_on()) logf(__VA_ARGS__); } while (0)

// --------------------------------------------------------------------- H.264
struct Avc {
    AVCodecContext *c = nullptr;
    AVFrame *fr = nullptr;
    AVPacket *pk = nullptr;
};
std::map<uint32_t, std::pair<void *, Atrac9CodecInfo>> g_at9_map;
std::mutex g_avc_m;
std::map<uint32_t, std::unique_ptr<Avc>> g_avc;
uint32_t g_avc_next = 0x41560001u;

// quadro do FFmpeg -> SceAvcdecPicture do jogo. Picture: +0 size, +4 frame (pixelType, framePitch, frameWidth,
// frameHeight, horizontalSize, verticalSize, crop L/R/T/B, opt[16], pPicture[2]), +0x44 info (... pts em +0x5c).
void write_picture(uint32_t pic, const AVFrame *f) {
    const uint32_t fr = pic + 4;
    const uint32_t type = rd32(fr + 0x00);
    uint32_t pitch = rd32(fr + 0x04), fw = rd32(fr + 0x08), fh = rd32(fr + 0x0c);
    if (!fw) fw = (uint32_t)f->width;
    if (!fh) fh = (uint32_t)f->height;
    if (!pitch) pitch = fw;
    const uint32_t dst = rd32(fr + 0x38);
    static int wp_log = 0;
    if (wp_log < 5) {
        wp_log++;
        const uint8_t yc = f->data[0] ? f->data[0][(f->height / 2) * f->linesize[0] + f->width / 2] : 0;
        const uint8_t uc = f->data[1] ? f->data[1][(f->height / 4) * f->linesize[1] + f->width / 4] : 0;
        const uint8_t vc = f->data[2] ? f->data[2][(f->height / 4) * f->linesize[2] + f->width / 4] : 0;
        logf("vitart: avdec: write_picture #%d dst=%08x type=0x%x pitch=%u %ux%u fmt=%d YUV=(%u,%u,%u)",
             wp_log, dst, type, pitch, fw, fh, f->format, yc, uc, vc);
    }
    const uint32_t w = std::min<uint32_t>((uint32_t)f->width, pitch), h = std::min<uint32_t>((uint32_t)f->height, fh);
    if (dst && (type == 0x10 || type == 0x20)) {
        const uint32_t ysz = pitch * fh;
        commit_range(dst, ysz + ysz / 2);
        uint8_t *d = ptr<uint8_t>(dst);
        for (uint32_t y = 0; y < h; y++) std::memcpy(d + y * pitch, f->data[0] + y * f->linesize[0], w);
        uint8_t *c = d + ysz;
        if (type == 0x10) { // três planos
            uint8_t *v = c + (pitch / 2) * (fh / 2);
            for (uint32_t y = 0; y < h / 2; y++) {
                std::memcpy(c + y * (pitch / 2), f->data[1] + y * f->linesize[1], w / 2);
                std::memcpy(v + y * (pitch / 2), f->data[2] + y * f->linesize[2], w / 2);
            }
        } else { // croma intercalado, V antes de U (NV21): o SFxT declara a textura do quadro como YVU (swizzle 1/3)
            for (uint32_t y = 0; y < h / 2; y++) {
                const uint8_t *u = f->data[1] + y * f->linesize[1], *v = f->data[2] + y * f->linesize[2];
                uint8_t *o = c + y * pitch;
                for (uint32_t x = 0; x < w / 2; x++) { o[2 * x] = v[x]; o[2 * x + 1] = u[x]; }
            }
        }
    } else if (dst && type == 0x00) { // RGBA8888 (BT.601, faixa limitada)
        commit_range(dst, pitch * fh * 4);
        uint8_t *d = ptr<uint8_t>(dst);
        for (uint32_t y = 0; y < h; y++)
            for (uint32_t x = 0; x < w; x++) {
                const int Y = f->data[0][y * f->linesize[0] + x] - 16;
                const int U = f->data[1][(y / 2) * f->linesize[1] + x / 2] - 128;
                const int V = f->data[2][(y / 2) * f->linesize[2] + x / 2] - 128;
                auto cl = [](int v) { return (uint8_t)std::clamp(v >> 8, 0, 255); };
                uint8_t *o = d + 4 * (y * pitch + x);
                o[0] = cl(298 * Y + 409 * V + 128);
                o[1] = cl(298 * Y - 100 * U - 208 * V + 128);
                o[2] = cl(298 * Y + 516 * U + 128);
                o[3] = 0xFF;
            }
    }
    wr32(fr + 0x10, (uint32_t)f->width);
    wr32(fr + 0x14, (uint32_t)f->height);
    const uint64_t pts = f->pts == AV_NOPTS_VALUE ? 0 : (uint64_t)f->pts;
    wr32(pic + 0x44 + 0x18, (uint32_t)(pts >> 32));
    wr32(pic + 0x44 + 0x1c, (uint32_t)pts);
}

// tira um quadro pronto, se houver, para o primeiro picture livre do array (+0 numOfOutput, +4 numOfElm, +8 pPicture)
bool take_frame(Avc &a, uint32_t array) {
    if (avcodec_receive_frame(a.c, a.fr) < 0) return false;
    static int nq = 0;
    if (++nq % 300 == 1) logf("vitart: avdec: %d quadros de vídeo decodificados (%dx%d)", nq, a.fr->width, a.fr->height);
    const uint32_t n = rd32(array), cap = rd32(array + 4), pics = rd32(array + 8);
    if (n < std::max<uint32_t>(cap, 1u) && pics) {
        write_picture(rd32(pics + 4 * n), a.fr);
        wr32(array, n + 1);
    }
    av_frame_unref(a.fr);
    return true;
}
} // namespace

// (tipo, SceVideodecQueryInitInfo*, memInfo*): a memória é do host; devolve um tamanho plausível
VT_HLE(sceVideodecQueryMemSize) {
    ALOG("avdec: VideodecQueryMemSize(%x, %08x, %08x)", arg(ctx, 0), arg(ctx, 1), arg(ctx, 2));
    if (arg(ctx, 2)) wr32(arg(ctx, 2), 0x80000u);
    ret(ctx, SCE_OK);
}
VT_HLE(sceVideodecInitLibraryWithUnmapMem) { ret(ctx, SCE_OK); }
VT_HLE(sceVideodecInitLibrary) { ret(ctx, SCE_OK); }
VT_HLE(sceVideodecTermLibrary) { ret(ctx, SCE_OK); }

// (tipo, query {largura, altura, refs}, info {frameMemSize})
VT_HLE(sceAvcdecQueryDecoderMemSize) {
    const uint32_t q = arg(ctx, 1), out = arg(ctx, 2);
    if (!q || !out) return ret(ctx, ERR_AVCDEC_INVALID);
    const uint32_t w = rd32(q), h = rd32(q + 4), refs = std::max<uint32_t>(rd32(q + 8), 1u);
    wr32(out, w * h * 3 / 2 * refs);
    ALOG("avdec: AvcdecQueryDecoderMemSize %ux%u refs %u", w, h, refs);
    ret(ctx, SCE_OK);
}

// (tipo, ctrl {handle, frameBuf}, query)
VT_HLE(sceAvcdecCreateDecoder) {
    const uint32_t ctrl = arg(ctx, 1);
    if (!ctrl) return ret(ctx, ERR_AVCDEC_INVALID);
    auto a = std::make_unique<Avc>();
    const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_H264);
    a->c = avcodec_alloc_context3(codec);
    a->c->thread_count = 2;
    if (!codec || avcodec_open2(a->c, codec, nullptr) < 0) {
        logf("vitart: avdec: H.264 do FFmpeg não abriu");
        return ret(ctx, ERR_AVCDEC_INVALID);
    }
    a->fr = av_frame_alloc();
    a->pk = av_packet_alloc();
    const std::lock_guard<std::mutex> lock(g_avc_m);
    const uint32_t h = g_avc_next++;
    g_avc[h] = std::move(a);
    wr32(ctrl, h);
    logf("vitart: avdec: decodificador H.264 %08x", h);
    ret(ctx, SCE_OK);
}

// (ctrl, au {pts, dts, es {pBuf, size}}, arrayPicture)
VT_HLE(sceAvcdecDecode) {
    const uint32_t ctrl = arg(ctx, 0), au = arg(ctx, 1), array = arg(ctx, 2);
    const std::lock_guard<std::mutex> lock(g_avc_m);
    auto it = ctrl ? g_avc.find(rd32(ctrl)) : g_avc.end();
    if (it == g_avc.end() || !au || !array) return ret(ctx, ERR_AVCDEC_INVALID);
    Avc &a = *it->second;
    wr32(array, 0);
    const uint32_t buf = rd32(au + 0x10), size = rd32(au + 0x14);
    static int nlog = 0;
    if (nlog++ < 6)
        ALOG("avdec: AvcdecDecode(%08x) es %08x+%u pts %08x%08x array elm %u pic %08x tipo %x pitch %u %ux%u", rd32(ctrl),
             buf, size, rd32(au), rd32(au + 4), rd32(array + 4), rd32(array + 8) ? rd32(rd32(array + 8)) : 0,
             rd32(array + 8) ? rd32(rd32(rd32(array + 8)) + 4) : 0, rd32(array + 8) ? rd32(rd32(rd32(array + 8)) + 8) : 0,
             rd32(array + 8) ? rd32(rd32(rd32(array + 8)) + 12) : 0, rd32(array + 8) ? rd32(rd32(rd32(array + 8)) + 16) : 0);
    if (buf && size) {
        a.pk->data = ptr<uint8_t>(buf);
        a.pk->size = (int)size;
        a.pk->pts = (int64_t)(((uint64_t)rd32(au) << 32) | rd32(au + 4));
        a.pk->dts = (int64_t)(((uint64_t)rd32(au + 8) << 32) | rd32(au + 12));
        avcodec_send_packet(a.c, a.pk);
        a.pk->data = nullptr;
        a.pk->size = 0;
    }
    take_frame(a, array);
    ret(ctx, SCE_OK);
}

// (ctrl, arrayPicture): esvazia o que o decodificador ainda segura, um quadro por chamada
VT_HLE(sceAvcdecDecodeStop) {
    const uint32_t ctrl = arg(ctx, 0), array = arg(ctx, 1);
    const std::lock_guard<std::mutex> lock(g_avc_m);
    auto it = ctrl ? g_avc.find(rd32(ctrl)) : g_avc.end();
    if (it == g_avc.end() || !array) return ret(ctx, ERR_AVCDEC_INVALID);
    wr32(array, 0);
    avcodec_send_packet(it->second->c, nullptr); // modo de esvaziar (repetir é inofensivo)
    take_frame(*it->second, array);
    ret(ctx, SCE_OK);
}
VT_HLE(sceAvcdecDecodeFlush) {
    const uint32_t ctrl = arg(ctx, 0);
    const std::lock_guard<std::mutex> lock(g_avc_m);
    auto it = ctrl ? g_avc.find(rd32(ctrl)) : g_avc.end();
    if (it == g_avc.end()) return ret(ctx, ERR_AVCDEC_INVALID);
    avcodec_flush_buffers(it->second->c);
    ret(ctx, SCE_OK);
}
VT_HLE(sceAvcdecDeleteDecoder) {
    const uint32_t ctrl = arg(ctx, 0);
    const std::lock_guard<std::mutex> lock(g_avc_m);
    auto it = ctrl ? g_avc.find(rd32(ctrl)) : g_avc.end();
    if (it == g_avc.end()) return ret(ctx, ERR_AVCDEC_INVALID);
    avcodec_free_context(&it->second->c);
    av_frame_free(&it->second->fr);
    av_packet_free(&it->second->pk);
    g_avc.erase(it);
    ret(ctx, SCE_OK);
}

// --------------------------------------------------------------- sceCodecEngine
// Blocos que o jogo entrega para a memória dos decodificadores. Os nossos decodificadores usam memória do host, mas
// devolvemos endereços de dentro do bloco (avanço simples) para o jogo não estranhar.
namespace {
struct CeBlock {
    uint32_t base, size, used = 0;
};
std::mutex g_ce_m;
std::map<uint32_t, CeBlock> g_ce;
uint32_t g_ce_next = 0x43450001u;
} // namespace
VT_HLE(sceCodecEngineOpenUnmapMemBlock) {
    const std::lock_guard<std::mutex> lock(g_ce_m);
    const uint32_t uid = g_ce_next++;
    g_ce[uid] = CeBlock{arg(ctx, 0), arg(ctx, 1)};
    ret(ctx, uid);
}
VT_HLE(sceCodecEngineCloseUnmapMemBlock) {
    const std::lock_guard<std::mutex> lock(g_ce_m);
    ret(ctx, g_ce.erase(arg(ctx, 0)) ? SCE_OK : 0x80600001u);
}
VT_HLE(sceCodecEngineAllocMemoryFromUnmapMemBlock) {
    // (uid, tamanho, alinhamento)
    const std::lock_guard<std::mutex> lock(g_ce_m);
    auto it = g_ce.find(arg(ctx, 0));
    if (it == g_ce.end()) return ret(ctx, 0x80600001u);
    CeBlock &b = it->second;
    const uint32_t al = std::max<uint32_t>(arg(ctx, 2), 256u);
    uint32_t p = (b.base + b.used + al - 1) & ~(al - 1);
    if (p + arg(ctx, 1) > b.base + b.size) p = b.base; // sem espaço: reaproveita (ninguém lê de verdade)
    else b.used = p + arg(ctx, 1) - b.base;
    ret(ctx, p);
}
VT_HLE(sceCodecEngineFreeMemoryFromUnmapMemBlock) { ret(ctx, SCE_OK); }

// --------------------------------------------------------------------- AAC
// Ctrl (0x28): +0 size, +4 handle, +8 pEs, +0xc inputEsSize, +0x10 maxEsSize, +0x14 pPcm, +0x18 outputPcmSize,
// +0x1c maxPcmSize, +0x20 wordLength, +0x24 pInfo. InfoAac: +0 size, +4 isAdts, +8 ch, +0xc samplingRate, +0x10 isSbr.
namespace {
struct Aac {
    AVCodecContext *c = nullptr;
    AVFrame *fr = nullptr;
    AVPacket *pk = nullptr;
    SwrContext *swr = nullptr;
    uint32_t ch = 2, rate = 48000;
};
std::mutex g_aac_m;
std::map<uint32_t, std::unique_ptr<Aac>> g_aac;
uint32_t g_aac_next = 0x41440001u;

int rate_index(uint32_t r) {
    static const uint32_t t[] = {96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350};
    for (int i = 0; i < 13; i++)
        if (t[i] == r) return i;
    return 3;
}
} // namespace

VT_HLE(sceAudiodecGetContextSize) { ret(ctx, 0x4000); }
VT_HLE(sceAudiodecInitLibrary) { ret(ctx, SCE_OK); }
VT_HLE(sceAudiodecTermLibrary) { ret(ctx, SCE_OK); }

// (ctrl, tipo, contexto, tamanho)
VT_HLE(sceAudiodecCreateDecoderExternal) {
    const uint32_t ctrl = arg(ctx, 0), type = arg(ctx, 1);
    if (!ctrl || (type != 0x1005u && type != 0x1003u)) {
        logf("vitart: avdec: Audiodec tipo %x ainda não suportado", type);
        return ret(ctx, ERR_AUDIODEC_INVALID);
    }
    if (type == 0x1003u) {
        const uint32_t info = rd32(ctrl + 0x24);
        if (!info) return ret(ctx, ERR_AUDIODEC_INVALID);
        uint8_t cfg[4];
        std::memcpy(cfg, ptr<uint8_t>(info + 4), 4);
        void *at9 = Atrac9GetHandle();
        Atrac9CodecInfo ci{};
        if (!at9 || Atrac9InitDecoder(at9, cfg) != 0 || Atrac9GetCodecInfo(at9, &ci) != 0) {
            if (at9) Atrac9ReleaseHandle(at9);
            logf("vitart: avdec: AT9 config invalida %02x%02x%02x%02x", cfg[0], cfg[1], cfg[2], cfg[3]);
            return ret(ctx, ERR_AUDIODEC_INVALID);
        }
        auto a = std::make_unique<Aac>();
        a->ch = (uint32_t)std::max(ci.channels, 1);
        a->rate = (uint32_t)(ci.samplingRate ? ci.samplingRate : 48000);
        // store AT9 handle in a dedicated static map keyed by handle
        const std::lock_guard<std::mutex> lock(g_aac_m);
        const uint32_t h = g_aac_next++;
        const uint64_t denom = (uint64_t)ci.frameSamples * (uint64_t)ci.framesInSuperframe;
        const uint32_t bit_rate = denom ? (uint32_t)(((uint64_t)ci.superframeSize * 8ULL * (uint64_t)ci.samplingRate) / denom) : 0u;
        wr32(info + 0x08, (uint32_t)ci.channels);
        wr32(info + 0x0c, bit_rate);
        wr32(info + 0x10, (uint32_t)ci.samplingRate);
        wr32(info + 0x14, (uint32_t)ci.superframeSize);
        wr32(info + 0x18, (uint32_t)ci.framesInSuperframe);
        wr32(ctrl + 4, h);
        wr32(ctrl + 0x10, (uint32_t)ci.superframeSize);
        wr32(ctrl + 0x1c, (uint32_t)(ci.frameSamples * ci.framesInSuperframe * ci.channels * 2));
        g_at9_map[h] = {at9, ci};
        logf("vitart: avdec: AT9 %d Hz %d canais sf=%d n=%d fs=%d -> %08x info=%08x [%08x %08x %08x %08x %08x %08x %08x %08x]",
             ci.samplingRate, ci.channels, ci.superframeSize, ci.framesInSuperframe, ci.frameSamples, h, info,
             rd32(info+0x00), rd32(info+0x04), rd32(info+0x08), rd32(info+0x0c),
             rd32(info+0x10), rd32(info+0x14), rd32(info+0x18), rd32(info+0x1c));
        return ret(ctx, SCE_OK);
    }
    const uint32_t info = rd32(ctrl + 0x24);
    auto a = std::make_unique<Aac>();
    if (info) {
        a->ch = std::max<uint32_t>(rd32(info + 8), 1u);
        a->rate = rd32(info + 0xc) ? rd32(info + 0xc) : 48000;
    }
    const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_AAC);
    a->c = avcodec_alloc_context3(codec);
    av_channel_layout_default(&a->c->ch_layout, (int)a->ch);
    a->c->sample_rate = (int)a->rate;
    if (!(info && rd32(info + 4))) { // sem ADTS: o FFmpeg precisa da AudioSpecificConfig (AAC-LC)
        a->c->extradata = (uint8_t *)av_mallocz(2 + AV_INPUT_BUFFER_PADDING_SIZE);
        const int ri = rate_index(a->rate);
        a->c->extradata[0] = (uint8_t)((2 << 3) | (ri >> 1));
        a->c->extradata[1] = (uint8_t)(((ri & 1) << 7) | (a->ch << 3));
        a->c->extradata_size = 2;
    }
    if (!codec || avcodec_open2(a->c, codec, nullptr) < 0) {
        logf("vitart: avdec: AAC do FFmpeg não abriu");
        return ret(ctx, ERR_AUDIODEC_INVALID);
    }
    a->fr = av_frame_alloc();
    a->pk = av_packet_alloc();
    const std::lock_guard<std::mutex> lock(g_aac_m);
    const uint32_t h = g_aac_next++;
    g_aac[h] = std::move(a);
    wr32(ctrl + 4, h);
    wr32(ctrl + 0x10, 1536 * 2);                 // maxEsSize
    wr32(ctrl + 0x1c, 1024 * 2 * 2 * 2);         // maxPcmSize (1024 amostras, até 2 canais, 16 bits; folga p/ SBR)
    logf("vitart: avdec: AAC %u Hz %u canais (%s) -> %08x", g_aac[h]->rate, g_aac[h]->ch,
         info && rd32(info + 4) ? "ADTS" : "cru", h);
    ret(ctx, SCE_OK);
}
VT_HLE(sceAudiodecCreateDecoder) {
    ctx->r[2] = 0;
    ctx->r[3] = 0;
    hle_sceAudiodecCreateDecoderExternal(ctx);
}

// (ctrl): decodifica um quadro de pEs; inputEsSize = bytes usados, outputPcmSize = bytes de PCM 16 bits intercalado
struct At9Pend { uint8_t buf[8192]; uint32_t len = 0, off = 0; };
static std::unordered_map<uint32_t, At9Pend> g_at9_pend;
static std::unordered_map<uint32_t, uint32_t> g_at9_base;
static int g_at9_ac = 0;
void avdec_clear_at9_pend(uint32_t dh) { const std::lock_guard<std::mutex> lock(g_aac_m); g_at9_pend.erase(dh); g_at9_ac = 5; }

VT_HLE(sceAudiodecDecode) {
    const uint32_t ctrl = arg(ctx, 0);
    const std::lock_guard<std::mutex> lock(g_aac_m);
    const uint32_t dh = ctrl ? rd32(ctrl + 4) : 0;
    auto it9 = g_at9_map.find(dh);
    if (it9 != g_at9_map.end()) {
        const uint32_t es = rd32(ctrl + 8), es_cap = rd32(ctrl + 0x10), pcm = rd32(ctrl + 0x14), pcm_cap = rd32(ctrl + 0x1c);
        wr32(ctrl + 0x18, 0);
        if (!es || !pcm) return ret(ctx, ERR_AUDIODEC_INVALID);
        auto &at9 = it9->second.first;
        const auto &ci = it9->second.second;
        const uint32_t sf_sz = (uint32_t)ci.superframeSize;
        const uint32_t frame_pcm = (uint32_t)(ci.frameSamples * ci.channels * 2);
        const uint32_t total_pcm = frame_pcm * (uint32_t)ci.framesInSuperframe;
        static int at9_log = 0, at9_mono_log = 0;
        if (at9_log < 5 || (ci.channels == 1 && at9_mono_log++ < 10)) {
            at9_log++;
            logf("vitart: avdec: AT9 dec #%d h=%08x lr=%08x es=%08x[%08x] in=%u es_cap=%u sf=%u pcm=%08x pcm_cap=%u tot=%u fs=%d n=%d",
                 at9_log, dh, ctx->r[14], es, rd32(es), rd32(ctrl + 0xc), es_cap, sf_sz, pcm, pcm_cap, total_pcm, ci.frameSamples, ci.framesInSuperframe);
        }
        if (pcm_cap && total_pcm > pcm_cap) {
            logf("vitart: avdec: AT9 reject pcm_cap %u < %u", pcm_cap, total_pcm);
            return ret(ctx, ERR_AUDIODEC_INVALID);
        }
        if (es_cap && sf_sz > es_cap) {
            logf("vitart: avdec: AT9 reject es_cap %u < %u", es_cap, sf_sz);
            return ret(ctx, ERR_AUDIODEC_INVALID);
        }
        static int at9_ok_log = 0;
        uint32_t chunk = (total_pcm > 2048u) ? 2048u : total_pcm;
        uint32_t &base = g_at9_base[dh];
        if (!base || pcm < base || pcm >= base + 2048u) base = pcm;
        const uint32_t room = 2048u - (pcm - base);
        if (chunk > room) chunk = room;
        if (g_at9_ac > 0) { g_at9_ac--; logf("vitart: avdec: AT9 AC h=%08x pcm=%08x cap=%u es=%08x in=%u chunk=%u tot=%u", dh, pcm, pcm_cap, es, rd32(ctrl+0xc), chunk, total_pcm); }
        auto &pend = g_at9_pend[dh];
        if (pend.off < pend.len) {
            const uint32_t ncopy = ((pend.len - pend.off) > chunk) ? chunk : (pend.len - pend.off);
            commit_range(pcm, ncopy);
            memcpy(ptr<uint8_t>(pcm), pend.buf + pend.off, ncopy);
            pend.off += ncopy;
            if (pend.off >= pend.len) { pend.off = 0; pend.len = 0; }
            wr32(ctrl + 0xc, 0);
            wr32(ctrl + 0x18, ncopy);
            if (at9_ok_log < 10) { at9_ok_log++; logf("vitart: avdec: AT9 ok (pend) h=%08x used=0 out=%u", dh, ncopy); }
            return ret(ctx, SCE_OK);
        }
        commit_range(pcm, chunk);
        const uint8_t *in_p = ptr<uint8_t>(es);
        int16_t tmp[4096];
        int16_t *out_p = (total_pcm <= sizeof(tmp)) ? tmp : reinterpret_cast<int16_t *>(ptr<uint8_t>(pcm));
        uint32_t used_total = 0;
        int rc = 0;
        for (int i = 0; i < ci.framesInSuperframe; i++) {
            int used = 0;
            rc = Atrac9Decode(at9, in_p + used_total, out_p + i * ci.frameSamples * ci.channels, &used);
            if (rc != 0) {
                logf("vitart: avdec: AT9 Atrac9Decode rc=%d at frame %d/%d used=%u", rc, i, ci.framesInSuperframe, used_total);
                if (!used_total) return ret(ctx, ERR_AUDIODEC_INVALID);
                break;
            }
            used_total += (uint32_t)used;
        }
        if (out_p == tmp) {
            memcpy(ptr<uint8_t>(pcm), tmp, chunk);
            if (total_pcm > chunk && total_pcm <= sizeof(pend.buf)) {
                memcpy(pend.buf, reinterpret_cast<const uint8_t *>(tmp) + chunk, total_pcm - chunk);
                pend.off = 0;
                pend.len = total_pcm - chunk;
            }
        }
        wr32(ctrl + 0xc, sf_sz);
        wr32(ctrl + 0x18, chunk);
        if (at9_ok_log < 10 || (ci.channels == 1 && at9_mono_log <= 12)) { at9_ok_log++; logf("vitart: avdec: AT9 ok h=%08x ch=%d used=%u out=%u tot=%u", dh, ci.channels, used_total, chunk, total_pcm); }
        return ret(ctx, SCE_OK);
    }
    auto it = ctrl ? g_aac.find(dh) : g_aac.end();
    if (it == g_aac.end()) { static int ml = 0; if (ml++ < 5) logf("vitart: avdec: Decode miss ctrl=%08x dh=%08x", ctrl, dh); return ret(ctx, ERR_AUDIODEC_INVALID); }
    Aac &a = *it->second;
    const uint32_t es = rd32(ctrl + 8), es_cap = rd32(ctrl + 0x10), pcm = rd32(ctrl + 0x14), pcm_cap = rd32(ctrl + 0x1c);
    wr32(ctrl + 0x18, 0);
    if (!es || !pcm) return ret(ctx, ERR_AUDIODEC_INVALID);
    // um quadro AAC: sem tamanho explícito no ctrl, o jogo põe o tamanho do quadro em maxEsSize? Usamos o que houver
    uint32_t in = mp4_unit_size(es);
    if (!in) in = rd32(ctrl + 0xc) ? rd32(ctrl + 0xc) : es_cap;
    a.pk->data = ptr<uint8_t>(es);
    a.pk->size = (int)in;
    const int sr = avcodec_send_packet(a.c, a.pk);
    a.pk->data = nullptr;
    a.pk->size = 0;
    static int nlog = 0;
    if (nlog++ < 6) ALOG("avdec: AudiodecDecode es %08x+%u (max %u) pcm %08x (max %u) -> send %d", es, in, es_cap, pcm, pcm_cap, sr);
    uint32_t out = 0;
    while (avcodec_receive_frame(a.c, a.fr) >= 0) {
        if (!a.swr) {
            swr_alloc_set_opts2(&a.swr, &a.fr->ch_layout, AV_SAMPLE_FMT_S16, a.fr->sample_rate, &a.fr->ch_layout,
                                (AVSampleFormat)a.fr->format, a.fr->sample_rate, 0, nullptr);
            swr_init(a.swr);
        }
        const int nch = a.fr->ch_layout.nb_channels;
        const uint32_t need = (uint32_t)(a.fr->nb_samples * nch * 2);
        if (pcm_cap && out + need > pcm_cap) break;
        commit_range(pcm + out, need);
        uint8_t *dst = ptr<uint8_t>(pcm + out);
        const int got = swr_convert(a.swr, &dst, a.fr->nb_samples, (const uint8_t **)a.fr->extended_data, a.fr->nb_samples);
        out += (uint32_t)(std::max(got, 0) * nch * 2);
        av_frame_unref(a.fr);
    }
    wr32(ctrl + 0xc, in);
    wr32(ctrl + 0x18, out);
    static uint64_t total = 0;
    total += out;
    if (nlog < 8 || (total / 4 / 48000) % 30 == 0 && out && (total - out) / 4 / 48000 != total / 4 / 48000)
        ALOG("avdec: AAC %u bytes -> %u bytes de PCM (total %.1f s)", in, out, total / 4.0 / 48000);
    ret(ctx, sr < 0 && !out ? ERR_AUDIODEC_INVALID : SCE_OK);
}
VT_HLE(sceAudiodecDeleteDecoderExternal) {
    const uint32_t ctrl = arg(ctx, 0);
    const std::lock_guard<std::mutex> lock(g_aac_m);
    const uint32_t dh = ctrl ? rd32(ctrl + 4) : 0;
    if (g_at9_map.count(dh)) logf("vitart: avdec: AT9 delete h=%08x lr=%08x", dh, ctx->r[14]);
    auto it9 = g_at9_map.find(dh);
    if (it9 != g_at9_map.end()) {
        if (it9->second.first) Atrac9ReleaseHandle(it9->second.first);
        g_at9_map.erase(it9);
        g_at9_pend.erase(dh);
        return ret(ctx, SCE_OK);
    }
    auto it = ctrl ? g_aac.find(dh) : g_aac.end();
    if (it == g_aac.end()) return ret(ctx, ERR_AUDIODEC_INVALID);
    avcodec_free_context(&it->second->c);
    av_frame_free(&it->second->fr);
    av_packet_free(&it->second->pk);
    swr_free(&it->second->swr);
    g_aac.erase(it);
    ret(ctx, SCE_OK);
}
VT_HLE(sceAudiodecDeleteDecoder) { hle_sceAudiodecDeleteDecoderExternal(ctx); }

} // namespace vt

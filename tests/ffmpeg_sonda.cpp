// confere se o FFmpeg do PC (DLLs do Vita3K) abre os MP4 do SFxT e decodifica H.264 e AAC
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
}
#include <cstdio>

int main(int argc, char **argv) {
    if (argc < 2) return 2;
    AVFormatContext *fc = nullptr;
    int r = avformat_open_input(&fc, argv[1], nullptr, nullptr);
    if (r < 0) { std::printf("open falhou %d\n", r); return 1; }
    avformat_find_stream_info(fc, nullptr);
    std::printf("duração %lld us, %u streams\n", (long long)fc->duration, fc->nb_streams);
    AVCodecContext *dec[8] = {};
    for (unsigned i = 0; i < fc->nb_streams && i < 8; i++) {
        AVCodecParameters *p = fc->streams[i]->codecpar;
        const AVCodec *c = avcodec_find_decoder(p->codec_id);
        std::printf(" #%u tipo %d codec %s %dx%d %d Hz %d ch extradata %d tb %d/%d quadros %lld decoder %s\n", i,
                    p->codec_type, avcodec_get_name(p->codec_id), p->width, p->height, p->sample_rate,
                    p->ch_layout.nb_channels, p->extradata_size, fc->streams[i]->time_base.num,
                    fc->streams[i]->time_base.den, (long long)fc->streams[i]->nb_frames, c ? c->name : "NENHUM");
        if (c) {
            dec[i] = avcodec_alloc_context3(c);
            avcodec_parameters_to_context(dec[i], p);
            avcodec_open2(dec[i], c, nullptr);
        }
    }
    AVPacket *pk = av_packet_alloc();
    AVFrame *fr = av_frame_alloc();
    int nv = 0, na = 0, np = 0;
    while (av_read_frame(fc, pk) >= 0 && np < 400) {
        np++;
        if (np <= 3)
            std::printf(" pacote stream %d tam %d pts %lld dts %lld chave %d primeiros %02x %02x %02x %02x %02x\n",
                        pk->stream_index, pk->size, (long long)pk->pts, (long long)pk->dts, pk->flags & 1, pk->data[0],
                        pk->data[1], pk->data[2], pk->data[3], pk->data[4]);
        AVCodecContext *d = pk->stream_index < 8 ? dec[pk->stream_index] : nullptr;
        if (d && avcodec_send_packet(d, pk) >= 0)
            while (avcodec_receive_frame(d, fr) >= 0) {
                if (d->codec_type == AVMEDIA_TYPE_VIDEO) {
                    if (!nv) std::printf(" 1º quadro %dx%d formato %d\n", fr->width, fr->height, fr->format);
                    nv++;
                } else {
                    if (!na) std::printf(" 1º áudio %d amostras formato %d\n", fr->nb_samples, fr->format);
                    na++;
                }
            }
        av_packet_unref(pk);
    }
    std::printf("%d pacotes: %d quadros de vídeo, %d de áudio\n", np, nv, na);
    return 0;
}

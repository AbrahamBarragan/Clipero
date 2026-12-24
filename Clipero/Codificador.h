#pragma once
#include <cerrno>
#include <cstring>
#include <functional>
#include <stdexcept>
#include <string>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/error.h>
#include <libavutil/opt.h>
}

class Codificador {
public:
    using AlRecibirPaquete = std::function<void(const AVPacket&)>;

    Codificador(int ancho, int alto, int fps, AlRecibirPaquete alRecibir)
        : alRecibir_(std::move(alRecibir)) {

        const AVCodec* codec = avcodec_find_encoder_by_name("h264_nvenc");
        if (!codec) throw std::runtime_error("No existe h264_nvenc");

        ctx_ = avcodec_alloc_context3(codec);
        ctx_->width = ancho;
        ctx_->height = alto;
        ctx_->pix_fmt = AV_PIX_FMT_NV12;
        ctx_->colorspace = AVCOL_SPC_BT709;
        ctx_->color_primaries = AVCOL_PRI_BT709;
        ctx_->color_trc = AVCOL_TRC_BT709;
        ctx_->color_range = AVCOL_RANGE_MPEG;
        ctx_->time_base = AVRational{ 1, fps };
        ctx_->framerate = AVRational{ fps, 1 };
        ctx_->bit_rate = 50'000'000;
        ctx_->gop_size = fps;
        ctx_->max_b_frames = 0;
        ctx_->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
        av_opt_set(ctx_->priv_data, "preset", "p5", 0);
        av_opt_set(ctx_->priv_data, "tune", "hq", 0);
        Revisar(avcodec_open2(ctx_, codec, nullptr), "abrir el encoder NVENC");

        paquete_ = av_packet_alloc();
        frameFF_ = av_frame_alloc();
        frameFF_->format = ctx_->pix_fmt;
        frameFF_->width = ancho;
        frameFF_->height = alto;
        frameFF_->colorspace = AVCOL_SPC_BT709;
        frameFF_->color_range = AVCOL_RANGE_MPEG;
        Revisar(av_frame_get_buffer(frameFF_, 0), "reservar el frame");
    }

    ~Codificador() {
        av_packet_free(&paquete_);
        av_frame_free(&frameFF_);
        avcodec_free_context(&ctx_);
    }

    Codificador(const Codificador&) = delete;
    Codificador& operator=(const Codificador&) = delete;

    void AgregarNV12(const uint8_t* y, int pasoY, const uint8_t* uv, int pasoUV, long long pts) {
        Revisar(av_frame_make_writable(frameFF_), "preparar el frame");
        for (int fila = 0; fila < ctx_->height; ++fila) {
            std::memcpy(frameFF_->data[0] + fila * frameFF_->linesize[0],
                y + fila * pasoY, ctx_->width);
        }
        for (int fila = 0; fila < ctx_->height / 2; ++fila) {
            std::memcpy(frameFF_->data[1] + fila * frameFF_->linesize[1],
                uv + fila * pasoUV, ctx_->width);
        }
        frameFF_->pts = pts;
        Enviar(frameFF_);
    }

    void Terminar() {
        if (terminado_) return;
        terminado_ = true;
        Enviar(nullptr);
    }

    const AVCodecContext* Contexto() const { return ctx_; }

private:
    static void Revisar(int codigo, const char* donde) {
        if (codigo < 0) {
            char texto[256];
            av_strerror(codigo, texto, sizeof(texto));
            throw std::runtime_error(std::string(donde) + ": " + texto);
        }
    }

    void Enviar(AVFrame* f) {
        Revisar(avcodec_send_frame(ctx_, f), "enviar frame al encoder");
        while (true) {
            int r = avcodec_receive_packet(ctx_, paquete_);
            if (r == AVERROR(EAGAIN) || r == AVERROR_EOF) break;
            Revisar(r, "recibir paquete");
            alRecibir_(*paquete_);
            av_packet_unref(paquete_);
        }
    }

    AlRecibirPaquete alRecibir_;
    AVCodecContext* ctx_ = nullptr;
    AVPacket* paquete_ = nullptr;
    AVFrame* frameFF_ = nullptr;
    bool terminado_ = false;
};
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <libavutil/error.h>
}

class CodificadorAudio {
public:
	using AlRecibirPaquete = std::function<void(const AVPacket&)>;

	CodificadorAudio(int sampleRate, int bitRate, AlRecibirPaquete alRecibir)
		: sampleRate_(sampleRate), alRecibir_(std::move(alRecibir)) {

		const AVCodec* codec = avcodec_find_encoder(AV_CODEC_ID_AAC);
		if (!codec) throw std::runtime_error("No se pudo crear el contexto de audio");

		ctx_ = avcodec_alloc_context3(codec);
		if (!ctx_) throw std::runtime_error("No se pudo crear el contexto de audio");
		ctx_->sample_rate = sampleRate_;
		ctx_->sample_fmt = AV_SAMPLE_FMT_FLTP;
		ctx_->bit_rate = bitRate;
		ctx_->time_base = AVRational{ 1, sampleRate_ };
		ctx_->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
		av_channel_layout_default(&ctx_->ch_layout, 2); // Estereo

		Revisar(avcodec_open2(ctx_, codec, nullptr), "abrir el encoder AAC");

		tamBloque_ = ctx_->frame_size > 0 ? ctx_->frame_size : 1024;
		bufL_.reserve(tamBloque_);
		bufR_.reserve(tamBloque_);

		paquete_ = av_packet_alloc();
		frameFF_ = av_frame_alloc();
		frameFF_->format = ctx_->sample_fmt;
		frameFF_->sample_rate = ctx_->sample_rate;
		frameFF_->nb_samples = tamBloque_;
		av_channel_layout_copy(&frameFF_->ch_layout, &ctx_->ch_layout);
		Revisar(av_frame_get_buffer(frameFF_, 0), "reservar el frame de audio");
	}

	~CodificadorAudio() {
		av_packet_free(&paquete_);
		av_frame_free(&frameFF_);
		avcodec_free_context(&ctx_);
	}

	CodificadorAudio(const CodificadorAudio&) = delete;
	CodificadorAudio& operator=(const CodificadorAudio&) = delete;

	void AgregarPCMIntercalado(const float* muestras, size_t frames, long long ptsInicioMuestras) {
		if (terminado_ || frames == 0) return;

		if (!tienePts_) {
			ptsSiguiente_ = ptsInicioMuestras;
			tienePts_ = true;
		}

		for (size_t i = 0; i < frames; ++i) {
			bufL_.push_back(muestras[i * 2]);
			bufR_.push_back(muestras[i * 2 + 1]);
			if (static_cast<int>(bufL_.size()) == tamBloque_) {
				EnviarBloqueCompleto();
			}
		}
	}

	void AgregarSilencio(size_t frames, long long ptsInicioMuestras) {
		if (terminado_ || frames == 0) return;

		if (!tienePts_) {
			ptsSiguiente_ = ptsInicioMuestras;
			tienePts_ = true;
		}

		size_t restantes = frames;
        while (restantes > 0) {
            size_t espacio = static_cast<size_t>(tamBloque_) - bufL_.size();
            size_t meter = (std::min)(restantes, espacio);
            bufL_.insert(bufL_.end(), meter, 0.0f);
            bufR_.insert(bufR_.end(), meter, 0.0f);
            restantes -= meter;
            if (static_cast<int>(bufL_.size()) == tamBloque_) {
                EnviarBloqueCompleto();
            }
        }
	}

	void Terminar() {
		if (terminado_) return;
		terminado_ = true;

		if (!bufL_.empty()) {
			size_t faltan = static_cast<size_t>(tamBloque_) - bufL_.size();
			bufL_.insert(bufL_.end(), faltan, 0.0f);
			bufR_.insert(bufR_.end(), faltan, 0.0f);
			EnviarBloqueCompleto();
		}
		Enviar(nullptr);
	}

	const AVCodecContext* Contexto() const { return ctx_; }
	long long PtsSiguiente() const { return ptsSiguiente_; }
	bool TienePts() const { return tienePts_; }

private:
	static void Revisar(int codigo, const char* donde) {
		if (codigo < 0) {
			char texto[256];
			av_strerror(codigo, texto, sizeof(texto));
			throw std::runtime_error(std::string(donde) + ": " + texto);
		}
	}

	void EnviarBloqueCompleto() {
		Revisar(av_frame_make_writable(frameFF_), "preparar el frame de audio");
		size_t bytes = static_cast<size_t>(tamBloque_) * sizeof(float);
		std::memcpy(frameFF_->data[0], bufL_.data(), bytes);
		std::memcpy(frameFF_->data[1], bufR_.data(), bytes);
		frameFF_->nb_samples = tamBloque_;
		frameFF_->pts = ptsSiguiente_;
		ptsSiguiente_ += tamBloque_;
		bufL_.clear();
		bufR_.clear();
		Enviar(frameFF_);
	}

	void Enviar(AVFrame* f) {
		Revisar(avcodec_send_frame(ctx_, f), "enviar audio al encoder");
		while (true) {
			int r = avcodec_receive_packet(ctx_, paquete_);
			if (r == AVERROR(EAGAIN) || r == AVERROR_EOF) break;
			Revisar(r, "recibir paquete de audio");
			alRecibir_(*paquete_);
			av_packet_unref(paquete_);
		}
	}

	int sampleRate_ = 48000;
	int tamBloque_ = 1024;
	AlRecibirPaquete alRecibir_;
	AVCodecContext* ctx_ = nullptr;
	AVPacket* paquete_ = nullptr;
	AVFrame* frameFF_ = nullptr;
	std::vector<float> bufL_;
	std::vector<float> bufR_;
	long long ptsSiguiente_ = 0;
	bool tienePts_ = false;
	bool terminado_ = false;
};
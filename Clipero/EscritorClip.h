#pragma once
#include <stdexcept>
#include <string>
#include <vector>
#include "BufferPaquetes.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/error.h>
#include <libavutil/mathematics.h>
}

inline void RevisarFF(int codigo, const char* donde) {
	if (codigo < 0) {
		char texto[256];
		av_strerror(codigo, texto, sizeof(texto));
		throw std::runtime_error(std::string(donde) + ": " + texto);
	}
}

struct PistaAudio {
	const AVCodecContext* ctx = nullptr;
	std::vector<PaquetePtr> paquetes;
};

inline double GuardarClip(const char* ruta, const AVCodecContext* ctxVideo,
	std::vector<PaquetePtr>& paquetesVideo, 
	std::vector<PistaAudio>& pistasAudio) {
	if (paquetesVideo.empty()) throw std::runtime_error("No hay paquetes de video que guardar");

	const long long baseVideo = paquetesVideo.front()->pts;
	const double segundos = (paquetesVideo.back()->pts - baseVideo + 1) * av_q2d(ctxVideo->time_base);

	AVFormatContext* formato = nullptr;
	RevisarFF(avformat_alloc_output_context2(&formato, nullptr, nullptr, ruta),
		"crear el contenedor");

	// 1. Pista de video
	AVStream* flujoVideo = avformat_new_stream(formato, nullptr);
	RevisarFF(avcodec_parameters_from_context(flujoVideo->codecpar, ctxVideo), "copiar parametros de video");
	flujoVideo->time_base = ctxVideo->time_base;

	// 2. Pistas de audio (una por cada entrada: juego, discord, microfono, etc.)
	std::vector<AVStream*> flujosAudio;
	for (const auto& pista : pistasAudio) {
		AVStream* flujo = avformat_new_stream(formato, nullptr);
		RevisarFF(avcodec_parameters_from_context(flujo->codecpar, pista.ctx), "copiar parametros de audio");
		flujo->time_base = pista.ctx->time_base;
		flujosAudio.push_back(flujo);
	}

	RevisarFF(avio_open(&formato->pb, ruta, AVIO_FLAG_WRITE), "abrir el archivo");
	RevisarFF(avformat_write_header(formato, nullptr), "escribir el encabezado");

	// 3. Escribir video
	for (auto& p : paquetesVideo) {
		p->pts -= baseVideo;
		if (p->dts != AV_NOPTS_VALUE) p->dts -= baseVideo;
		av_packet_rescale_ts(p.get(), ctxVideo->time_base, flujoVideo->time_base);
		p->stream_index = flujoVideo->index;
		RevisarFF(av_interleaved_write_frame(formato, p.get()), "escribir paquete de video");
	}

	// 4. Escribir cada pista de audio alineada con baseVideo
	for (size_t i = 0; i < pistasAudio.size(); ++i) {
		auto& pista = pistasAudio[i];
		AVStream* flujo = flujosAudio[i];
		const long long baseAudio = av_rescale_q(baseVideo, ctxVideo->time_base, pista.ctx->time_base);

		for (auto& p : pista.paquetes) {
			if (p->pts < baseAudio) continue;
			p->pts -= baseAudio;
			if (p->dts != AV_NOPTS_VALUE) p->dts -= baseAudio;
			av_packet_rescale_ts(p.get(), pista.ctx->time_base, flujo->time_base);
			p->stream_index = flujo->index;
			RevisarFF(av_interleaved_write_frame(formato, p.get()), "escribir paquete de audio");
		}
	}

	av_write_trailer(formato);
	avio_closep(&formato->pb);
	avformat_free_context(formato);
	return segundos;
}

// Sibrecarga compatible con solo video
inline double GuardarClip(const char* ruta, const AVCodecContext* ctx,
	std::vector<PaquetePtr>& paquetes) {
	std::vector<PistaAudio> sinAudio;
	return GuardarClip(ruta, ctx, paquetes, sinAudio);
}
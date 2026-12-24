#pragma once
#include <stdexcept>
#include <string>
#include <vector>
#include "BufferPaquetes.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/error.h>
}

inline void RevisarFF(int codigo, const char* donde) {
	if (codigo < 0) {
		char texto[256];
		av_strerror(codigo, texto, sizeof(texto));
		throw std::runtime_error(std::string(donde) + ": " + texto);
	}
}

inline double GuardarClip(const char* ruta, const AVCodecContext* ctx,
	std::vector<PaquetePtr>& paquetes) {
	if (paquetes.empty()) throw std::runtime_error("No hay paquetes que guardar");

	const long long base = paquetes.front()->pts;
	const double segundos = (paquetes.back()->pts - base + 1) * av_q2d(ctx->time_base);

	AVFormatContext* formato = nullptr;
	RevisarFF(avformat_alloc_output_context2(&formato, nullptr, nullptr, ruta),
		"crear el contenedor");

	AVStream* flujo = avformat_new_stream(formato, nullptr);
	RevisarFF(avcodec_parameters_from_context(flujo->codecpar, ctx), "copiar parametros");
	flujo->time_base = ctx->time_base;

	RevisarFF(avio_open(&formato->pb, ruta, AVIO_FLAG_WRITE), "abrir el archivo");
	RevisarFF(avformat_write_header(formato, nullptr), "escribir el encabezado");

	for (auto& p : paquetes) {
		p->pts -= base;
		if (p->dts != AV_NOPTS_VALUE) p->dts -= base;
		av_packet_rescale_ts(p.get(), ctx->time_base, flujo->time_base);
		p->stream_index = flujo->index;
		RevisarFF(av_interleaved_write_frame(formato, p.get()), "escribir paquete");
	}

	av_write_trailer(formato);
	avio_closep(&formato->pb);
	avformat_free_context(formato);
	return segundos;
}
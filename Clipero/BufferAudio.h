#pragma once
#include <deque>
#include <mutex>
#include <vector>
#include "BufferPaquetes.h"

class BufferAudio {
public:
	BufferAudio(double segundos, AVRational baseTiempo)
		: baseTiempo_(baseTiempo),
		capacidad_(static_cast<long long>(segundos / av_q2d(baseTiempo))) {}

	void Agregar(const AVPacket& original) {
		std::lock_guard<std::mutex> candado(cerrojo_);

		PaquetePtr copia(av_packet_clone(&original));
		ultimoPts_ = copia->pts;
		paquetes_.push_back(std::move(copia));

		while (!paquetes_.empty() && ultimoPts_ - paquetes_.front()->pts >= capacidad_) {
			paquetes_.pop_front();
		}
	}

	// Copia todos los paquetes a partir de ptsInicio (en la base de tiempo del audio)
	std::vector<PaquetePtr> CopiarDesde(long long ptsInicio) const {
		std::lock_guard<std::mutex> candado(cerrojo_);
		std::vector<PaquetePtr> copia;
		for (const auto& p : paquetes_) {
			if (p->pts >= ptsInicio) {
				copia.emplace_back(av_packet_clone(p.get()));
			}
		}
		return copia;
	}

private:
	mutable std::mutex cerrojo_;
	AVRational baseTiempo_;
	long long capacidad_;
	long long ultimoPts_ = 0;
	std::deque<PaquetePtr> paquetes_;
};

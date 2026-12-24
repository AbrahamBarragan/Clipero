#pragma once
#include <deque>
#include <memory>
#include <mutex>
#include <vector>

extern "C" {
#include <libavcodec/avcodec.h>
}

struct BorrarPaquete {
    void operator()(AVPacket* p) const { av_packet_free(&p); }
};
using PaquetePtr = std::unique_ptr<AVPacket, BorrarPaquete>;

struct Grupo {
    std::vector<PaquetePtr> paquetes;
    long long primerPts = 0;
    long long bytes = 0;
};

class BufferPaquetes {
public:
    BufferPaquetes(double segundos, AVRational baseTiempo)
        : baseTiempo_(baseTiempo),
        capacidad_(static_cast<long long>(segundos / av_q2d(baseTiempo))) {}

    void Agregar(const AVPacket& original) {
        std::lock_guard<std::mutex> candado(cerrojo_);

        if (original.flags & AV_PKT_FLAG_KEY) {
            grupos_.emplace_back();
            grupos_.back().primerPts = original.pts;
        }
        if (grupos_.empty()) return;

        PaquetePtr copia(av_packet_clone(&original));
        grupos_.back().bytes += copia->size;
        ultimoPts_ = copia->pts;
        grupos_.back().paquetes.push_back(std::move(copia));

        while (grupos_.size() > 1 && ultimoPts_ - grupos_[1].primerPts >= capacidad_) {
            grupos_.pop_front();
        }
    }

    double Segundos() const {
        std::lock_guard<std::mutex> candado(cerrojo_);
        if (grupos_.empty()) return 0;
        return (ultimoPts_ - grupos_.front().primerPts + 1) * av_q2d(baseTiempo_);
    }

    size_t CantidadGrupos() const {
        std::lock_guard<std::mutex> candado(cerrojo_);
        return grupos_.size();
    }

    double Megabytes() const {
        std::lock_guard<std::mutex> candado(cerrojo_);
        long long total = 0;
        for (const auto& g : grupos_) total += g.bytes;
        return total / 1'000'000.0;
    }

    std::vector<PaquetePtr> CopiarTodo() const {
        std::lock_guard<std::mutex> candado(cerrojo_);
        std::vector<PaquetePtr> copia;
        for (const auto& g : grupos_) {
            for (const auto& p : g.paquetes) {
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
    std::deque<Grupo> grupos_;
};
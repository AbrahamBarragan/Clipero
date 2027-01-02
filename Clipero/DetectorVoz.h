#pragma once
#include <windows.h>
#include <whisper.h>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <deque>
#include <functional>
#include <iostream>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

class DetectorVoz {
public:
    using AlDetectar = std::function<void()>;

    DetectorVoz(const std::string& rutaModelo, AlDetectar alDetectar, float umbralVoz = 0.015f)
        : alDetectar_(std::move(alDetectar)), umbralVoz_(umbralVoz) {

        whisper_context_params cparams = whisper_context_default_params();
        cparams.use_gpu = false; // Deja la GPU 100% libre para el juego
        ctx_ = whisper_init_from_file_with_params(rutaModelo.c_str(), cparams);
        if (!ctx_) {
            throw std::runtime_error("No se pudo cargar el modelo Whisper: " + rutaModelo);
        }

        hilo_ = std::thread([this]() { Trabajar(); });
    }

    ~DetectorVoz() { Detener(); }

    DetectorVoz(const DetectorVoz&) = delete;
    DetectorVoz& operator=(const DetectorVoz&) = delete;

    void Detener() {
        {
            std::lock_guard<std::mutex> lk(colaM_);
            if (terminar_) return;
            terminar_ = true;
        }
        colaCv_.notify_all();
        if (hilo_.joinable()) hilo_.join();
        if (ctx_) {
            whisper_free(ctx_);
            ctx_ = nullptr;
        }
    }

    // Recibe audio float32 estereo intercalado a 48 kHz desde CapturadorAudio ("Microfono")
    void AgregarPCM48kEstereo(const float* muestras, size_t frames) {
        if (frames == 0) return;

        // Downsample 48 kHz estereo -> 16 kHz mono (promediando cada 3 frames)
        std::vector<float> bloque16k;
        bloque16k.reserve(frames / 3 + 1);
        float sumaEnergia = 0.0f;

        for (size_t i = 0; i < frames; ++i) {
            float mono = 0.5f * (muestras[i * 2] + muestras[i * 2 + 1]);
            acum_ += mono;
            if (++cuenta_ == 3) {
                float s = acum_ / 3.0f;
                bloque16k.push_back(s);
                sumaEnergia += s * s;
                acum_ = 0.0f;
                cuenta_ = 0;
            }
        }
        if (bloque16k.empty()) return;

        float rms = std::sqrt(sumaEnergia / static_cast<float>(bloque16k.size()));
        bool hayVoz = rms > umbralVoz_;

        if (!hablando_) {
            // Guardar un pequeño pre-roll (~0.3 s) para no cortar el inicio de la palabra
            for (float s : bloque16k) {
                preRoll_.push_back(s);
                if (preRoll_.size() > MAX_PREROLL) preRoll_.pop_front();
            }
            if (hayVoz) {
                hablando_ = true;
                muestrasSilencio_ = 0;
                fraseActual_.assign(preRoll_.begin(), preRoll_.end());
                preRoll_.clear();
            }
        }
        else {
            fraseActual_.insert(fraseActual_.end(), bloque16k.begin(), bloque16k.end());
            if (hayVoz) {
                muestrasSilencio_ = 0;
            }
            else {
                muestrasSilencio_ += bloque16k.size();
            }

            if (muestrasSilencio_ >= MAX_SILENCIO || fraseActual_.size() >= MAX_FRASE) {
                if (fraseActual_.size() >= MIN_FRASE) {
                    std::lock_guard<std::mutex> lk(colaM_);
                    if (cola_.size() < 2) {
                        cola_.push_back(std::move(fraseActual_));
                    }
                    colaCv_.notify_one();
                }
                fraseActual_.clear();
                hablando_ = false;
                muestrasSilencio_ = 0;
            }
        }
    }

private:
    static constexpr size_t SR = 16000;
    static constexpr size_t MAX_PREROLL = SR * 3 / 10;   // 0.3 s
    static constexpr size_t MIN_FRASE = SR * 4 / 10;   // 0.4 s
    static constexpr size_t MAX_SILENCIO = SR * 6 / 10;  // 0.6 s
    static constexpr size_t MAX_FRASE = SR * 4;        // 4.0 s

    static std::string Normalizar(const std::string& texto) {
        std::string r;
        r.reserve(texto.size());
        for (size_t i = 0; i < texto.size(); ++i) {
            unsigned char c = static_cast<unsigned char>(texto[i]);
            if (c == 0xC3 && i + 1 < texto.size()) {
                unsigned char n = static_cast<unsigned char>(texto[i + 1]);
                ++i;
                if (n == 0xA1 || n == 0x81) r.push_back('a');
                else if (n == 0xA9 || n == 0x89) r.push_back('e');
                else if (n == 0xAD || n == 0x8D) r.push_back('i');
                else if (n == 0xB3 || n == 0x93) r.push_back('o');
                else if (n == 0xBA || n == 0x9A) r.push_back('u');
                else if (n == 0xB1 || n == 0x91) r.push_back('n');
                continue;
            }
            if (c < 128) r.push_back(static_cast<char>(std::tolower(c)));
            else r.push_back(' ');
        }
        return r;
    }

    static bool EsFraseClave(const std::string& normalizado) {
        return normalizado.find("clipea") != std::string::npos
            || normalizado.find("clipalo") != std::string::npos
            || normalizado.find("clipe lo") != std::string::npos
            || normalizado.find("guarda el clip") != std::string::npos
            || normalizado.find("guardar clip") != std::string::npos;
    }

    void Trabajar() {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        auto ultimoDisparo = std::chrono::steady_clock::now() - std::chrono::seconds(10);

        while (true) {
            std::vector<float> audio;
            {
                std::unique_lock<std::mutex> lk(colaM_);
                colaCv_.wait(lk, [&]() { return !cola_.empty() || terminar_; });
                if (terminar_) return;
                audio = std::move(cola_.front());
                cola_.pop_front();
            }

            whisper_full_params params = whisper_full_default_params(WHISPER_SAMPLING_GREEDY);
            params.language = "es";
            params.n_threads = 4;
            params.single_segment = true;
            params.no_context = true;
            params.print_progress = false;
            params.print_realtime = false;
            params.print_timestamps = false;
            params.print_special = false;
            params.initial_prompt = "clipealo, clipea eso, guarda el clip";

            if (whisper_full(ctx_, params, audio.data(), static_cast<int>(audio.size())) != 0) {
                continue;
            }

            std::string texto;
            int n = whisper_full_n_segments(ctx_);
            for (int i = 0; i < n; ++i) {
                const char* seg = whisper_full_get_segment_text(ctx_, i);
                if (seg) texto += seg;
            }

            std::string norm = Normalizar(texto);
            if (!norm.empty()) {
                std::cout << "[Voz] \"" << texto << "\"\n";
            }

            auto ahora = std::chrono::steady_clock::now();
            if (EsFraseClave(norm) && ahora - ultimoDisparo >= std::chrono::seconds(5)) {
                ultimoDisparo = ahora;
                std::cout << "[Voz] Frase clave detectada! Guardando clip...\n";
                if (alDetectar_) alDetectar_();
            }
        }
    }

    AlDetectar alDetectar_;
    float umbralVoz_;
    whisper_context* ctx_ = nullptr;

    float acum_ = 0.0f;
    int cuenta_ = 0;
    std::deque<float> preRoll_;
    std::vector<float> fraseActual_;
    bool hablando_ = false;
    size_t muestrasSilencio_ = 0;

    std::mutex colaM_;
    std::condition_variable colaCv_;
    std::deque<std::vector<float>> cola_;
    bool terminar_ = false;
    std::thread hilo_;
};

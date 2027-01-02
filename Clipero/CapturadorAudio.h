#pragma once
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <audioclientactivationparams.h>
#include <tlhelp32.h>
#include <wrl/client.h>
#include <wrl/implements.h>
#include <atomic>
#include <chrono>
#include <functional>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>
#include "BufferAudio.h"
#include "CodificadorAudio.h"
#include "EscritorClip.h"

extern "C" {
#include <libavutil/mathematics.h>
}

#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "mmdevapi.lib")

enum class ModoAudio { Microfono, Sistema, Proceso };

class ManejadorActivacionAudio : public Microsoft::WRL::RuntimeClass<
    Microsoft::WRL::RuntimeClassFlags<Microsoft::WRL::ClassicCom>,
    Microsoft::WRL::FtmBase,
    IActivateAudioInterfaceCompletionHandler> {
public:
    HANDLE listo = nullptr;
    HRESULT resultado = E_FAIL;
    Microsoft::WRL::ComPtr<IAudioClient> cliente;

    ManejadorActivacionAudio() : listo(CreateEventW(nullptr, TRUE, FALSE, nullptr)) {}
    ~ManejadorActivacionAudio() override {
        if (listo) CloseHandle(listo);
    }

    STDMETHOD(ActivateCompleted)(IActivateAudioInterfaceAsyncOperation* op) override {
        HRESULT hrAct = E_FAIL;
        Microsoft::WRL::ComPtr<IUnknown> unk;
        HRESULT hr = op->GetActivateResult(&hrAct, unk.GetAddressOf());
        if (SUCCEEDED(hr) && SUCCEEDED(hrAct)) {
            resultado = unk.As(&cliente);
        }
        else {
            resultado = FAILED(hr) ? hr : hrAct;
        }
        SetEvent(listo);
        return S_OK;
    }
};

class CapturadorAudio {
public:
    CapturadorAudio(std::string nombre, ModoAudio modo, DWORD pid,
        double segundosBuffer, const std::atomic<long long>& t0Qpc,
        int sampleRate = 48000, int bitRate = 192'000,
        std::function<void(const float*, size_t)> alRecibirPCM = nullptr)
        : nombre_(std::move(nombre)), modo_(modo), pid_(pid),
        t0Qpc_(t0Qpc), sampleRate_(sampleRate),
        buffer_(segundosBuffer + 5.0, AVRational{ 1, sampleRate }),
        codificador_(sampleRate, bitRate, [this](const AVPacket& p) { buffer_.Agregar(p); }),
        alRecibirPCM_(std::move(alRecibirPCM)) {
        hilo_ = std::thread([this]() { Ejecutar(); });
    }

    ~CapturadorAudio() { Detener(); }

    CapturadorAudio(const CapturadorAudio&) = delete;
    CapturadorAudio& operator=(const CapturadorAudio&) = delete;

    void Detener() {
        detener_ = true;
        if (hilo_.joinable()) hilo_.join();
        codificador_.Terminar();
    }

    PistaAudio CopiarPistaDesde(long long ptsInicioVideo, AVRational baseVideo) const {
        long long ptsInicioAudio = av_rescale_q(ptsInicioVideo, baseVideo, AVRational{ 1, sampleRate_ });
        PistaAudio pista;
        pista.ctx = codificador_.Contexto();
        pista.paquetes = buffer_.CopiarDesde(ptsInicioAudio);
        return pista;
    }

    const std::string& Nombre() const { return nombre_; }

    static DWORD BuscarPidRaiz(const std::wstring& nombreExe) {
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap == INVALID_HANDLE_VALUE) return 0;

        std::vector<PROCESSENTRY32W> coincidencias;
        std::unordered_set<DWORD> pids;

        PROCESSENTRY32W entry{};
        entry.dwSize = sizeof(entry);
        if (Process32FirstW(snap, &entry)) {
            do {
                if (_wcsicmp(entry.szExeFile, nombreExe.c_str()) == 0) {
                    coincidencias.push_back(entry);
                    pids.insert(entry.th32ProcessID);
                }
            } while (Process32NextW(snap, &entry));
        }
        CloseHandle(snap);

        for (const auto& p : coincidencias) {
            if (pids.find(p.th32ParentProcessID) == pids.end()) {
                return p.th32ProcessID;
            }
        }
        return coincidencias.empty() ? 0 : coincidencias.front().th32ProcessID;
    }

private:
    void Ejecutar() {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
        HRESULT hrCom = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        bool comPropio = SUCCEEDED(hrCom);

        try {
            {
                using Microsoft::WRL::ComPtr;
                using Microsoft::WRL::Make;

                ComPtr<IAudioClient> cliente;
                WAVEFORMATEX* fmt = nullptr;
                WAVEFORMATEX fmtPropio{};
                bool liberarFmt = false;

                if (modo_ == ModoAudio::Proceso) {
                    AUDIOCLIENT_ACTIVATION_PARAMS params{};
                    params.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
                    params.ProcessLoopbackParams.TargetProcessId = pid_;
                    params.ProcessLoopbackParams.ProcessLoopbackMode = PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE;

                    PROPVARIANT prop{};
                    prop.vt = VT_BLOB;
                    prop.blob.cbSize = sizeof(params);
                    prop.blob.pBlobData = reinterpret_cast<BYTE*>(&params);

                    auto manejador = Make<ManejadorActivacionAudio>();
                    ComPtr<IActivateAudioInterfaceAsyncOperation> op;
                    HRESULT hr = ActivateAudioInterfaceAsync(
                        VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK,
                        __uuidof(IAudioClient), &prop, manejador.Get(), op.GetAddressOf());
                    if (FAILED(hr)) throw std::runtime_error("ActivateAudioInterfaceAsync fallo");
                    WaitForSingleObject(manejador->listo, INFINITE);
                    if (FAILED(manejador->resultado)) throw std::runtime_error("activar cliente por proceso fallo");
                    cliente = manejador->cliente;

                    fmtPropio.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
                    fmtPropio.nChannels = 2;
                    fmtPropio.nSamplesPerSec = sampleRate_;
                    fmtPropio.wBitsPerSample = 32;
                    fmtPropio.nBlockAlign = fmtPropio.nChannels * 4;
                    fmtPropio.nAvgBytesPerSec = fmtPropio.nSamplesPerSec * fmtPropio.nBlockAlign;
                    fmt = &fmtPropio;
                }
                else {
                    ComPtr<IMMDeviceEnumerator> enumerador;
                    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                        IID_PPV_ARGS(enumerador.GetAddressOf())))) {
                        throw std::runtime_error("crear enumerador fallo");
                    }
                    EDataFlow flujo = (modo_ == ModoAudio::Microfono) ? eCapture : eRender;
                    ComPtr<IMMDevice> dispositivo;
                    if (FAILED(enumerador->GetDefaultAudioEndpoint(flujo, eConsole, dispositivo.GetAddressOf()))) {
                        throw std::runtime_error("obtener dispositivo de audio fallo");
                    }
                    if (FAILED(dispositivo->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                        reinterpret_cast<void**>(cliente.GetAddressOf())))) {
                        throw std::runtime_error("activar dispositivo de audio fallo");
                    }
                    if (FAILED(cliente->GetMixFormat(&fmt))) {
                        throw std::runtime_error("GetMixFormat fallo");
                    }
                    liberarFmt = true;
                }

                DWORD banderasInit = (modo_ == ModoAudio::Microfono) ? 0 : AUDCLNT_STREAMFLAGS_LOOPBACK;
                HRESULT hrInit = cliente->Initialize(AUDCLNT_SHAREMODE_SHARED, banderasInit, 10'000'000, 0, fmt, nullptr);
                if (FAILED(hrInit)) {
                    if (liberarFmt) CoTaskMemFree(fmt);
                    throw std::runtime_error("Initialize audio fallo");
                }

                ComPtr<IAudioCaptureClient> captura;
                if (FAILED(cliente->GetService(__uuidof(IAudioCaptureClient),
                    reinterpret_cast<void**>(captura.GetAddressOf())))) {
                    if (liberarFmt) CoTaskMemFree(fmt);
                    throw std::runtime_error("GetService IAudioCaptureClient fallo");
                }

                const int canales = fmt->nChannels;
                if (fmt->wBitsPerSample != 32 || (canales != 1 && canales != 2)) {
                    if (liberarFmt) CoTaskMemFree(fmt);
                    throw std::runtime_error("Formato no soportado (se esperaba float32 mono/estereo)");
                }
                if (liberarFmt) CoTaskMemFree(fmt);

                // Esperar a que el primer frame de video fije t0_ (mismo reloj QPC)
                while (!detener_ && t0Qpc_.load() < 0) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(5));
                }
                if (detener_) return;

                cliente->Start();
                std::vector<float> bufEstereo;
                const long long umbralHueco = sampleRate_ / 20; // > 50 ms

                while (!detener_) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));

                    UINT32 tamPaquete = 0;
                    if (FAILED(captura->GetNextPacketSize(&tamPaquete))) break;
                    while (tamPaquete != 0 && !detener_) {
                        BYTE* datos = nullptr;
                        UINT32 frames = 0;
                        DWORD banderas = 0;
                        UINT64 qpc = 0;
                        if (FAILED(captura->GetBuffer(&datos, &frames, &banderas, nullptr, &qpc))) break;

                        long long t0 = t0Qpc_.load();
                        long long pts = av_rescale(static_cast<long long>(qpc) - t0, sampleRate_, 10'000'000LL);
                        if (pts >= 0 && frames > 0) {
                            if (codificador_.TienePts()) {
                                long long hueco = pts - codificador_.PtsSiguiente();
                                if (hueco > umbralHueco) {
                                    codificador_.AgregarSilencio(static_cast<size_t>(hueco), codificador_.PtsSiguiente());
                                }
                            }
                            if (banderas & AUDCLNT_BUFFERFLAGS_SILENT) {
                                codificador_.AgregarSilencio(frames, pts);
                            }
                            else if (canales == 1) {
                                const float* mono = reinterpret_cast<const float*>(datos);
                                bufEstereo.resize(static_cast<size_t>(frames) * 2);
                                for (UINT32 i = 0; i < frames; ++i) {
                                    bufEstereo[i * 2] = mono[i];
                                    bufEstereo[i * 2 + 1] = mono[i];
                                }
                                codificador_.AgregarPCMIntercalado(bufEstereo.data(), frames, pts);
                                if (alRecibirPCM_) alRecibirPCM_(bufEstereo.data(), frames);
                            }
                            else {
                                const float* estereo = reinterpret_cast<const float*>(datos);
                                codificador_.AgregarPCMIntercalado(estereo, frames, pts);
                                if (alRecibirPCM_) alRecibirPCM_(estereo, frames);
                            }
                        }

                        captura->ReleaseBuffer(frames);
                        if (FAILED(captura->GetNextPacketSize(&tamPaquete))) {
                            tamPaquete = 0;
                            break;
                        }
                    }
                }
                cliente->Stop();
            } // Aqui mueren todos los ComPtr antes de CoUninitialize()
        }
        catch (std::exception const& e) {
            std::cout << "Error en audio (" << nombre_ << "): " << e.what() << "\n";
        }

        if (comPropio) CoUninitialize();
    }

    std::string nombre_;
    ModoAudio modo_;
    DWORD pid_ = 0;
    const std::atomic<long long>& t0Qpc_;
    int sampleRate_;
    BufferAudio buffer_;
    CodificadorAudio codificador_;
    std::atomic<bool> detener_{ false };
    std::thread hilo_;
    std::function<void(const float*, size_t)> alRecibirPCM_;
};
#include <Windows.h>
#include <windows.graphics.capture.interop.h>
#include <iostream>
#include "BufferCircular.h"
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <d3d11.h>
#include <dxgi.h>
#include <condition_variable>
#include <deque>
#include <locale>
#include <timeapi.h>
#pragma comment(lib, "winmm.lib")
#pragma comment(lib, "d3d11.lib")
#include <windows.graphics.directx.direct3d11.interop.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <fstream>
#include <cstring>
#include <filesystem>
#include <atomic>
#include <chrono>
#include <thread>
#include "Codificador.h"
#include "ConvertidorGpu.h"
#include "BufferPaquetes.h"
#include "EscritorClip.h"
#include "CapturadorAudio.h"
#include "DetectorVoz.h"
#include <ctime>
#include <string>
#include <algorithm>
#include <mutex>
#include <d3d11_4.h>
#include <set>
#include <cwctype>
#include <shellapi.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/avutil.h>
}

using namespace winrt::Windows::Graphics::Capture;

GraphicsCaptureItem CrearItemDelMonitor() {
	HMONITOR monitor = MonitorFromWindow(GetDesktopWindow(), MONITOR_DEFAULTTOPRIMARY);

	auto interop = winrt::get_activation_factory<GraphicsCaptureItem, IGraphicsCaptureItemInterop>();

	GraphicsCaptureItem item{ nullptr };
	winrt::check_hresult(interop->CreateForMonitor(
		monitor,
		winrt::guid_of<ABI::Windows::Graphics::Capture::IGraphicsCaptureItem>(),
		winrt::put_abi(item)));

	return item;
}

winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice CrearDispositivoWinRT(
	const winrt::com_ptr<ID3D11Device>& device) {
	auto dxgiDevice = device.as<IDXGIDevice>();
	winrt::com_ptr<::IInspectable> inspectable;
	winrt::check_hresult(CreateDirect3D11DeviceFromDXGIDevice(dxgiDevice.get(), inspectable.put()));
	return inspectable.as<winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice>();
}

struct __declspec(uuid("A9B3D012-3DF2-4EE3-B8D1-8695F457D3C1")) IAccesoDxgi : ::IUnknown {
	virtual HRESULT __stdcall GetInterface(GUID const& id, void** objeto) = 0;
};

winrt::com_ptr<ID3D11Texture2D> ObtenerTextura(const Direct3D11CaptureFrame& frameGpu) {
	auto acceso = frameGpu.Surface().as<IAccesoDxgi>();
	winrt::com_ptr<ID3D11Texture2D> textura;
	winrt::check_hresult(acceso->GetInterface(winrt::guid_of<ID3D11Texture2D>(), textura.put_void()));
	return textura;
}

std::unique_ptr<Frame> CopiarFrameACpu(
	const winrt::com_ptr<ID3D11Device>& device,
	const winrt::com_ptr<ID3D11DeviceContext>& context,
	const Direct3D11CaptureFrame& frameGpu) {

	auto acceso = frameGpu.Surface().as<IAccesoDxgi>();
	winrt::com_ptr<ID3D11Texture2D> texturaGpu;
	winrt::check_hresult(acceso->GetInterface(winrt::guid_of<ID3D11Texture2D>(), texturaGpu.put_void()));

	D3D11_TEXTURE2D_DESC desc;
	texturaGpu->GetDesc(&desc);
	desc.Usage = D3D11_USAGE_STAGING;
	desc.BindFlags = 0;
	desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	desc.MiscFlags = 0;

	winrt::com_ptr<ID3D11Texture2D> texturaCpu;
	winrt::check_hresult(device->CreateTexture2D(&desc, nullptr, texturaCpu.put()));

	context->CopyResource(texturaCpu.get(), texturaGpu.get());

	D3D11_MAPPED_SUBRESOURCE mapeado;
	winrt::check_hresult(context->Map(texturaCpu.get(), 0, D3D11_MAP_READ, 0, &mapeado));

	auto resultado = std::make_unique<Frame>(static_cast<int>(desc.Width), static_cast<int>(desc.Height));
	auto* origen = static_cast<const uint8_t*>(mapeado.pData);
	for (UINT fila = 0; fila < desc.Height; ++fila) {
		std::memcpy(
			resultado->pixeles.data() + fila * desc.Width * 4,
			origen + fila * mapeado.RowPitch,
			desc.Width * 4);
	}

	context->Unmap(texturaCpu.get(), 0);
	return resultado;
}

void GuardarBMP(const Frame& f, const char* ruta) {
	BITMAPFILEHEADER cabeceraArchivo = {};
	BITMAPINFOHEADER cabeceraImagen = {};

	cabeceraImagen.biSize = sizeof(BITMAPINFOHEADER);
	cabeceraImagen.biWidth = f.ancho;
	cabeceraImagen.biHeight = -f.alto;
	cabeceraImagen.biPlanes = 1;
	cabeceraImagen.biBitCount = 32;
	cabeceraImagen.biCompression = BI_RGB;
	cabeceraImagen.biSizeImage = static_cast<DWORD>(f.pixeles.size());

	cabeceraArchivo.bfType = 0x4D42;
	cabeceraArchivo.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
	cabeceraArchivo.bfSize = cabeceraArchivo.bfOffBits + cabeceraImagen.biSizeImage;

	std::ofstream archivo(ruta, std::ios::binary);
	archivo.write(reinterpret_cast<const char*>(&cabeceraArchivo), sizeof(cabeceraArchivo));
	archivo.write(reinterpret_cast<const char*>(&cabeceraImagen), sizeof(cabeceraImagen));
	archivo.write(reinterpret_cast<const char*>(f.pixeles.data()), f.pixeles.size());
}

void DesactivarAhorroDeEnergia() {
    PROCESS_POWER_THROTTLING_STATE estado = {};
    estado.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    estado.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED | 0x4;
    estado.StateMask = 0;
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &estado, sizeof(estado));
    SetPriorityClass(GetCurrentProcess(), ABOVE_NORMAL_PRIORITY_CLASS);
}

std::filesystem::path CarpetaDelPrograma() {
    wchar_t ruta[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, ruta, MAX_PATH);
    return std::filesystem::path(ruta).parent_path();
}

std::filesystem::path RutaNuevoClip() {
    auto carpeta = CarpetaDelPrograma() / "Clips";
    std::filesystem::create_directories(carpeta);
    std::time_t t = std::time(nullptr);
    std::tm local = {};
    localtime_s(&local, &t);
    char texto[64];
    std::strftime(texto, sizeof(texto), "clip_%Y%m%d_%H%M%S.mp4", &local);
    return carpeta / texto;
}

std::string Hora() {
    std::time_t t = std::time(nullptr);
    std::tm local = {};
    localtime_s(&local, &t);
    char texto[32];
    std::strftime(texto, sizeof(texto), "[%H:%M:%S] ", &local);
    return texto;
}

std::string AUtf8(const wchar_t* texto) {
    int n = WideCharToMultiByte(CP_UTF8, 0, texto, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return "";
    std::string s(n - 1, '\0');
    WideCharToMultiByte(CP_UTF8, 0, texto, -1, s.data(), n, nullptr, nullptr);
    return s;
}

void SubirPrioridadDeGpu(const winrt::com_ptr<ID3D11Device>& device) {
    auto dxgiDevice = device.as<IDXGIDevice>();
    HRESULT hr = dxgiDevice->SetGPUThreadPriority(7);
    std::cout << Hora() << "Prioridad de hilo GPU: " << (SUCCEEDED(hr) ? "7 (ok)" : "no se pudo") << "\n";

    using Funcion = LONG(WINAPI*)(HANDLE, int);
    HMODULE gdi = LoadLibraryW(L"gdi32.dll");
    auto establecer = gdi ? reinterpret_cast<Funcion>(
        GetProcAddress(gdi, "D3DKMTSetProcessSchedulingPriorityClass")) : nullptr;
    if (establecer) {
        LONG r = establecer(GetCurrentProcess(), 4);   // 4 = prioridad ALTA en el planificador de GPU
        std::cout << Hora() << "Prioridad de proceso GPU: "
            << (r == 0 ? "alta (ok)" : "sin permiso (prueba como administrador)") << "\n";
    }
}

struct RedirigirCout {
    std::ofstream archivo;
    std::streambuf* original;

    explicit RedirigirCout(const std::filesystem::path& ruta)
        : archivo(ruta, std::ios::app), original(std::cout.rdbuf(archivo.rdbuf())) {
        std::cout << std::unitbuf;
    }
    ~RedirigirCout() { std::cout.rdbuf(original); }
};

struct PrecisionDeReloj {
    PrecisionDeReloj() { timeBeginPeriod(1); }
    ~PrecisionDeReloj() { timeEndPeriod(1); }
};

GraphicsCaptureItem CrearItemDeVentana(HWND ventana) {
    auto interop = winrt::get_activation_factory<GraphicsCaptureItem, IGraphicsCaptureItemInterop>();

    GraphicsCaptureItem item{ nullptr };
    winrt::check_hresult(interop->CreateForWindow(
        ventana,
        winrt::guid_of<ABI::Windows::Graphics::Capture::IGraphicsCaptureItem>(),
        winrt::put_abi(item)));

    return item;
}

constexpr int FPS = 60;
constexpr double SEGUNDOS_BUFFER = 60.0;
constexpr int SEGUNDOS_LATIDO = 30;

std::wstring AWide(const std::string& texto) {
    int n = MultiByteToWideChar(CP_UTF8, 0, texto.c_str(), -1, nullptr, 0);
    if (n <= 1) return L"";
    std::wstring s(n - 1, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, texto.c_str(), -1, s.data(), n);
    return s;
}

std::wstring AMinusculas(std::wstring s) {
    std::transform(s.begin(), s.end(), s.begin(),
        [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
    return s;
}

std::string Recortar(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return "";
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

std::wstring NombreDelPrograma(HWND ventana) {
    DWORD pid = 0;
    GetWindowThreadProcessId(ventana, &pid);
    HANDLE proceso = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!proceso) return L"";
    wchar_t ruta[MAX_PATH] = {};
    DWORD n = MAX_PATH;
    std::wstring nombre;
    if (QueryFullProcessImageNameW(proceso, 0, ruta, &n)) {
        nombre = std::filesystem::path(ruta).filename().wstring();
    }
    CloseHandle(proceso);
    return nombre;
}

std::set<std::wstring> LeerJuegos(const std::filesystem::path& ruta) {
    std::set<std::wstring> lista;
    if (!std::filesystem::exists(ruta)) {
        std::ofstream nuevo(ruta);
        nuevo << "# Programas (.exe) que Clipero debe grabar, uno por linea. \n"
            << "# Con F7 puedes agregar el programa que tengas al frente. \n";
        return lista;
    }
    std::ifstream archivo(ruta);
    std::string linea;
    while (std::getline(archivo, linea)) {
        linea = Recortar(linea);
        if (linea.empty() || linea[0] == '#') continue;
        lista.insert(AMinusculas(AWide(linea)));
    }
    return lista;
}

void AgregarJuego(const std::filesystem::path& ruta, const std::wstring& programa) {
    std::ofstream archivo(ruta, std::ios::app);
    archivo << AUtf8(programa.c_str()) << "\n";
}

void RevisarVram(const winrt::com_ptr<ID3D11Device>& device, UINT64 reservar) {
    winrt::com_ptr<IDXGIAdapter> adaptador;
    winrt::check_hresult(device.as<IDXGIDevice>()->GetAdapter(adaptador.put()));
    auto adaptador3 = adaptador.as<IDXGIAdapter3>();

    DXGI_QUERY_VIDEO_MEMORY_INFO info = {};
    winrt::check_hresult(adaptador3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info));
    std::cout << Hora() << "VRAM: presupuesto " << info.Budget / 1048576 << " MB | en uso por Clipero "
        << info.CurrentUsage / 1048576 << " MB | disponible para reservar "
        << info.AvailableForReservation / 1048576 << " MB\n";

    if (reservar > 0) {
        UINT64 pedir = std::min<UINT64>(reservar, info.AvailableForReservation);
        HRESULT hr = adaptador3->SetVideoMemoryReservation(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, pedir);
        std::cout << Hora() << "Reserva de VRAM: " << pedir / 1048576 << " MB "
            << (SUCCEEDED(hr) ? "(ok)" : "(fallo)") << "\n";
    }
}

class Sesion {
public:
    Sesion(const winrt::com_ptr<ID3D11Device>& device,
        const winrt::com_ptr<ID3D11DeviceContext>& context,
        HWND ventana,
        DetectorVoz* detectorVoz = nullptr)
        : ventana_(ventana), periodo_(10'000'000 / FPS) {

        item_ = CrearItemDeVentana(ventana);
        auto tam = item_.Size();
        std::cout << Hora() << "Tamano capturado: " << tam.Width << "x" << tam.Height << "\n";

        framePool_ = Direct3D11CaptureFramePool::CreateFreeThreaded(
            CrearDispositivoWinRT(device),
            winrt::Windows::Graphics::DirectX::DirectXPixelFormat::B8G8R8A8UIntNormalized,
            4,
            tam);
        capturaSesion_ = framePool_.CreateCaptureSession(item_);
        capturaSesion_.MinUpdateInterval(std::chrono::milliseconds(1));
        winrt::com_ptr<IDXGIAdapter> adaptador;
        winrt::check_hresult(device.as<IDXGIDevice>()->GetAdapter(adaptador.put()));
        adaptador3_ = adaptador.as<IDXGIAdapter3>();

        buffer_ = std::make_unique<BufferPaquetes>(SEGUNDOS_BUFFER, AVRational{ 1, FPS });
        codificador_ = std::make_unique<Codificador>(tam.Width, tam.Height, FPS,
            [this](const AVPacket& p) { buffer_->Agregar(p); });
        convertidor_ = std::make_unique<ConvertidorGpu>(device, context, tam.Width, tam.Height);
        std::cout << Hora() << "Encoder y convertidor listos\n";

        cerradoToken_ = item_.Closed(
            [this](GraphicsCaptureItem const&, winrt::Windows::Foundation::IInspectable const&) {
                cerrada_ = true;
            });
        frameToken_ = framePool_.FrameArrived(
            [this](Direct3D11CaptureFramePool const& pool, winrt::Windows::Foundation::IInspectable const&) {
                AlLlegarFrame(pool);
            });

        grabando_ = true;
        capturaSesion_.StartCapture();
        trabajador_ = std::thread([this]() { Trabajar(); });

        // Pista 1: Juego
        DWORD pidJuego = 0;
        GetWindowThreadProcessId(ventana_, &pidJuego);
        if (pidJuego != 0) {
            pistasAudio_.push_back(std::make_unique<CapturadorAudio>("Juego", ModoAudio::Proceso, pidJuego, SEGUNDOS_BUFFER, t0_));
        }
        // Pista 2: Discord (Si esta abierto)
        if (DWORD pidDiscord = CapturadorAudio::BuscarPidRaiz(L"Discord.exe")) {
            pistasAudio_.push_back(std::make_unique<CapturadorAudio>("Discord", ModoAudio::Proceso, pidDiscord, SEGUNDOS_BUFFER, t0_));
        }
        // Pista 3: Microfono (tambien alimenta al detector de voz)
        pistasAudio_.push_back(std::make_unique<CapturadorAudio>(
            "Microfono", ModoAudio::Microfono, 0, SEGUNDOS_BUFFER, t0_, 48000, 192'000,
            [detectorVoz](const float* m, size_t n) {
                if (detectorVoz) detectorVoz->AgregarPCM48kEstereo(m, n);
            }));
    }

    ~Sesion() { Detener(); }

    Sesion(const Sesion&) = delete;
    Sesion& operator=(const Sesion&) = delete;

    // true si el juego se cerro o algo fallo
    bool Terminada() const { return cerrada_ || error_ || !IsWindow(ventana_); }

    // Guarda el buffer en un MP4. Devuelve los segundos, o -1 si estaba vacio.
    double Guardar(const std::string & ruta) {
        auto paquetes = buffer_->CopiarTodo();
        if (paquetes.empty()) return -1;
        
        const long long baseVideo = paquetes.front()->pts;
        const AVRational baseTiempoVideo{ 1, FPS };
        std::vector<PistaAudio> audios;
        for (const auto& a : pistasAudio_) {
            auto pista = a->CopiarPistaDesde(baseVideo, baseTiempoVideo);
            if (!pista.paquetes.empty()) {
                audios.push_back(std::move(pista));
            }
        }
        return GuardarClip(ruta.c_str(), codificador_->Contexto(), paquetes, audios);
    }

private:
    void AlLlegarFrame(Direct3D11CaptureFramePool const& pool) {
        auto f = pool.TryGetNextFrame();
        if (!f) return;
        ++llegaron_;

        if (grabando_) {
            std::lock_guard<std::mutex> candado(cerrojo_);
            if (grabando_) {
                try {
                    long long t = f.SystemRelativeTime().count();
                    long long esperado = -1;
                    t0_.compare_exchange_strong(esperado, t);
                    long long pts = (t - t0_.load() + periodo_ / 2) / periodo_;
                    if (pts > ultimoPts_) {
                        int espacio = convertidor_->ReservarEspacio();
                        if (espacio < 0) {
                            ++sinMesa_;
                        }
                        else {
                            convertidor_->Enviar(espacio, ObtenerTextura(f).get());
                            ultimoPts_ = pts;
                            {
                                std::lock_guard<std::mutex> lk(colaM_);
                                cola_.emplace_back(espacio, pts);
                            }
                            colaCv_.notify_one();
                            ++enviados_;
                        }
                    }
                }
                catch (winrt::hresult_error const& e) {
                    std::cout << Hora() << "Error de Windows: 0x" << std::hex
                        << static_cast<unsigned>(e.code()) << std::dec << " "
                        << winrt::to_string(e.message()) << "\n";
                    error_ = true;
                    grabando_ = false;
                }
                catch (std::exception const& e) {
                    std::cout << Hora() << "Error al grabar: " << e.what() << "\n";
                    error_ = true;
                    grabando_ = false;
                }
            }
        }
        f.Close();
    }

    void Trabajar() {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
        using reloj = std::chrono::steady_clock;
        auto us = [](auto d) { return std::chrono::duration_cast<std::chrono::microseconds>(d).count(); };
        auto ultimoLatido = reloj::now();
        int codificadosLatido = 0, llegaronLatido = 0;
        long long usGpu = 0, usLeer = 0, usCod = 0;

        while (true) {
            std::pair<int, long long> trabajo;
            {
                std::unique_lock<std::mutex> lk(colaM_);
                colaCv_.wait(lk, [&] { return !cola_.empty() || terminar_; });
                if (cola_.empty()) return;
                trabajo = cola_.front();
                cola_.pop_front();
            }
            bool mapeado = false;
            try {
                auto a = reloj::now();
                int intentos = 0;
                while (!convertidor_->Listo(trabajo.first) && ++intentos < 2000) Sleep(1);
                auto b = reloj::now();
                auto planos = convertidor_->Leer(trabajo.first);
                mapeado = true;
                auto c = reloj::now();
                codificador_->AgregarNV12(planos.y, planos.pasoY, planos.uv, planos.pasoUV, trabajo.second);
                convertidor_->Soltar(trabajo.first);
                auto d = reloj::now();

                usGpu += us(b - a);
                usLeer += us(c - b);
                usCod += us(d - c);
                ++codificados_;
            }
            catch (winrt::hresult_error const& e) {
                std::cout << Hora() << "Error de Windows en el trabajador: 0x" << std::hex
                    << static_cast<unsigned>(e.code()) << std::dec << "\n";
                if (mapeado) convertidor_->Soltar(trabajo.first); else convertidor_->Liberar(trabajo.first);
                error_ = true;
            }
            catch (std::exception const& e) {
                std::cout << Hora() << "Error en el trabajador: " << e.what() << "\n";
                if (mapeado) convertidor_->Soltar(trabajo.first); else convertidor_->Liberar(trabajo.first);
                error_ = true;
            }

            if (reloj::now() - ultimoLatido >= std::chrono::seconds(SEGUNDOS_LATIDO)) {
                int n = codificados_ - codificadosLatido;
                int llegaron = llegaron_.load() - llegaronLatido;
                size_t enCola;
                {
                    std::lock_guard<std::mutex> lk(colaM_);
                    enCola = cola_.size();
                }
                DXGI_QUERY_VIDEO_MEMORY_INFO vram = {};
                if (adaptador3_) {
                    adaptador3_->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &vram);
                }
                if (n > 0) {
                    std::cout << Hora() << SEGUNDOS_LATIDO << " s: llegaron " << llegaron
                        << " | grabados " << n
                        << " | esperar GPU " << usGpu / 1000.0 / n
                        << " ms | codificar " << usCod / 1000.0 / n
                        << " ms | en cola " << enCola
                        << " | VRAM " << vram.CurrentUsage / 1048576 << "/" << vram.Budget / 1048576 << " MB\n";
                }
                ultimoLatido = reloj::now();
                codificadosLatido = codificados_;
                llegaronLatido = llegaron_.load();
                usGpu = usLeer = usCod = 0;
            }
        }
    }

    void Detener() {
        if (detenida_) return;
        detenida_ = true;
        grabando_ = false;
        try {
            framePool_.FrameArrived(frameToken_);
            item_.Closed(cerradoToken_);
        }
        catch (...) {}
        std::this_thread::sleep_for(std::chrono::milliseconds(100)); // deja terminar avisos en curso
        { std::lock_guard<std::mutex> espera(cerrojo_); }
        {
            std::lock_guard<std::mutex> lk(colaM_);
            terminar_ = true;
        }
        colaCv_.notify_all();
        if (trabajador_.joinable()) trabajador_.join();
        for (auto& a : pistasAudio_) a->Detener();
        try { codificador_->Terminar(); }
        catch (...) {}
        try {
            capturaSesion_.Close();
            framePool_.Close();
        }
        catch (...) {}

        std::cout << Hora() << "Sesion terminada | enviados " << enviados_.load()
            << " | codificados " << codificados_
            << " | sin mesa libre " << sinMesa_.load() << "\n";
    }

    HWND ventana_;
    long long periodo_;
    GraphicsCaptureItem item_{ nullptr };
    Direct3D11CaptureFramePool framePool_{ nullptr };
    GraphicsCaptureSession capturaSesion_{ nullptr };
    std::unique_ptr<BufferPaquetes> buffer_;
    std::unique_ptr<Codificador> codificador_;
    std::unique_ptr<ConvertidorGpu> convertidor_;
    winrt::event_token cerradoToken_{};
    winrt::event_token frameToken_{};

    std::mutex cerrojo_;
    std::atomic<bool> grabando_{ false }, cerrada_{ false }, error_{ false }, detenida_{ false };
    std::atomic<long long> t0_{ -1 };
    std::vector<std::unique_ptr<CapturadorAudio>> pistasAudio_;
    long long ultimoPts_ = -1;
    std::atomic<int> enviados_{ 0 }, sinMesa_{ 0 };

    std::mutex colaM_;
    std::condition_variable colaCv_;
    std::deque<std::pair<int, long long>> cola_;
    bool terminar_ = false;
    int codificados_ = 0;
    std::thread trabajador_;
    winrt::com_ptr<IDXGIAdapter3> adaptador3_;
    std::atomic<int> llegaron_{ 0 };
};

constexpr int ID_GUARDAR = 1, ID_SALIR = 2, ID_MARCAR = 3;
constexpr UINT MSG_BANDEJA = WM_APP + 1;
constexpr UINT CMD_ABRIR_CLIPS = 101, CMD_ABRIR_LISTA = 102, CMD_ARRANQUE = 103;
const wchar_t* RUTA_ARRANQUE = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";

bool ArranqueActivado() {
    HKEY clave;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, RUTA_ARRANQUE, 0, KEY_READ, &clave) != ERROR_SUCCESS) return false;
    bool existe = RegQueryValueExW(clave, L"Clipero", nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
    RegCloseKey(clave);
    return existe;
}

void CambiarArranque(bool activar) {
    HKEY clave;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, RUTA_ARRANQUE, 0, KEY_SET_VALUE, &clave) != ERROR_SUCCESS) return;
    if (activar) {
        wchar_t ruta[MAX_PATH] = {};
        GetModuleFileNameW(nullptr, ruta, MAX_PATH);
        std::wstring valor = L"\"" + std::wstring(ruta) + L"\"";
        RegSetValueExW(clave, L"Clipero", 0, REG_SZ,
            reinterpret_cast<const BYTE*>(valor.c_str()),
            static_cast<DWORD>((valor.size() + 1) * sizeof(wchar_t)));
    }
    else {
        RegDeleteValueW(clave, L"Clipero");
    }
    RegCloseKey(clave);
}

// Ventana invisible + icono junto al reloj
class IconoBandeja {
public:
    IconoBandeja() {
        HINSTANCE instancia = GetModuleHandleW(nullptr);
        WNDCLASSW clase = {};
        clase.lpfnWndProc = &IconoBandeja::Procesar;
        clase.hInstance = instancia;
        clase.lpszClassName = L"ClipeoBandeja";
        RegisterClassW(&clase);
        ventana_ = CreateWindowExW(0, clase.lpszClassName, L"Clipero", WS_OVERLAPPED,
            0, 0, 0, 0, nullptr, nullptr, instancia, this);
        if (!ventana_) throw std::runtime_error("No se pudo crear la ventana de la bandeja");

        datos_.cbSize = sizeof(datos_);
        datos_.hWnd = ventana_;
        datos_.uID = 1;
        datos_.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
        datos_.uCallbackMessage = MSG_BANDEJA;
        datos_.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
        wcscpy_s(datos_.szTip, L"Clipero");
        Shell_NotifyIconW(NIM_ADD, &datos_);
    }

    ~IconoBandeja() {
        Shell_NotifyIconW(NIM_DELETE, &datos_);
        if (ventana_) DestroyWindow(ventana_);
    }

    IconoBandeja(const IconoBandeja&) = delete;
    IconoBandeja& operator=(const IconoBandeja&) = delete;

    void Texto(const std::wstring& texto) {
        datos_.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
        wcsncpy_s(datos_.szTip, texto.c_str(), _TRUNCATE);
        Shell_NotifyIconW(NIM_MODIFY, &datos_);
    }

    void Notificar(const std::wstring& titulo, const std::wstring& texto) {
        datos_.uFlags = NIF_INFO;
        wcsncpy_s(datos_.szInfoTitle, titulo.c_str(), _TRUNCATE);
        wcsncpy_s(datos_.szInfo, texto.c_str(), _TRUNCATE);
        datos_.dwInfoFlags = NIIF_INFO | NIIF_NOSOUND;
        Shell_NotifyIconW(NIM_MODIFY, &datos_);
    }

private:
    static LRESULT CALLBACK Procesar(HWND h, UINT m, WPARAM w, LPARAM l) {
        if (m == WM_NCCREATE) {
            auto* c = reinterpret_cast<CREATESTRUCTW*>(l);
            SetWindowLongPtrW(h, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(c->lpCreateParams));
        }
        auto* yo = reinterpret_cast<IconoBandeja*>(GetWindowLongPtrW(h, GWLP_USERDATA));
        if (yo) return yo->Mensaje(h, m, w, l);
        return DefWindowProcW(h, m, w, l);
    }

    LRESULT Mensaje(HWND h, UINT m, WPARAM w, LPARAM l) {
        static const UINT explorerReiniciado = RegisterWindowMessageW(L"TaskbarCreated");
        if (m == MSG_BANDEJA) {
            if (LOWORD(l) == WM_RBUTTONUP || LOWORD(l) == WM_CONTEXTMENU) MostrarMenu();
            return 0;
        }
        if (m == explorerReiniciado) {
            Shell_NotifyIconW(NIM_ADD, &datos_);
            return 0;
        }
        return DefWindowProcW(h, m, w, l);
    }

    void MostrarMenu() {
        HMENU menu = CreatePopupMenu();
        AppendMenuW(menu, MF_STRING, ID_GUARDAR, L"Guardar clip (F8)");
        AppendMenuW(menu, MF_STRING, CMD_ABRIR_CLIPS, L"Abrir carpeta de clips");
        AppendMenuW(menu, MF_STRING, CMD_ABRIR_LISTA, L"Abrir lista de juegos");
        AppendMenuW(menu, MF_STRING | (ArranqueActivado() ? MF_CHECKED : 0), CMD_ARRANQUE, L"Iniciar con Windows");
        AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(menu, MF_STRING, ID_SALIR, L"Salir (F9)");

        POINT p;
        GetCursorPos(&p);
        SetForegroundWindow(ventana_);
        UINT cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, p.x, p.y, 0, ventana_, nullptr);
        PostMessageW(ventana_, WM_NULL, 0, 0);
        DestroyMenu(menu);

        switch (cmd) {
        case ID_GUARDAR:
        case ID_SALIR:
            PostThreadMessageW(GetCurrentThreadId(), WM_HOTKEY, cmd, 0);
            break;
        case CMD_ABRIR_CLIPS: {
            auto carpeta = CarpetaDelPrograma() / "Clips";
            std::filesystem::create_directories(carpeta);
            ShellExecuteW(nullptr, L"open", carpeta.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            break;
        }
        case CMD_ABRIR_LISTA:
            ShellExecuteW(nullptr, L"open", (CarpetaDelPrograma() / "juegos.txt").c_str(),
                nullptr, nullptr, SW_SHOWNORMAL);
            break;
        case CMD_ARRANQUE:
            CambiarArranque(!ArranqueActivado());
            break;
        }
    }

    HWND ventana_ = nullptr;
    NOTIFYICONDATAW datos_ = {};
};

void Ejecutar() {
    using reloj = std::chrono::steady_clock;
    PrecisionDeReloj precision;
    DesactivarAhorroDeEnergia();
    winrt::init_apartment();

    // --- Conexion con la GPU ---
    winrt::com_ptr<ID3D11Device> device;
    winrt::com_ptr<ID3D11DeviceContext> context;
    winrt::check_hresult(D3D11CreateDevice(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT,
        nullptr, 0, D3D11_SDK_VERSION,
        device.put(), nullptr, context.put()));
    device.as<ID3D11Multithread>()->SetMultithreadProtected(TRUE);
    SubirPrioridadDeGpu(device);

    // --- Lista de juegos ---
    const auto rutaLista = CarpetaDelPrograma() / "juegos.txt";
    auto juegos = LeerJuegos(rutaLista);
    std::cout << Hora() << "Juegos en la lista: " << juegos.size() << "\n";

    // --- Teclas globales (antes de arrancar nada, por si fallan) ---
    const int TECLA_GUARDAR = ID_GUARDAR, TECLA_SALIR = ID_SALIR, TECLA_MARCAR = ID_MARCAR;
    if (!RegisterHotKey(nullptr, TECLA_GUARDAR, MOD_NOREPEAT, VK_F8) ||
        !RegisterHotKey(nullptr, TECLA_SALIR, MOD_NOREPEAT, VK_F9) ||
        !RegisterHotKey(nullptr, TECLA_MARCAR, MOD_NOREPEAT, VK_F7)) {
        std::cout << Hora() << "No se pudieron registrar F7/F8/F9 (otra app las usa?)\n";
        Beep(300, 400);
        return;
    }

    // --- Icono junto al reloj ---
    IconoBandeja bandeja;
    bandeja.Texto(L"Clipero: esperando un juego");

    // Un "tic" cada segundo para vigilar que programa esta al frente
    UINT_PTR temporizador = SetTimer(nullptr, 0, 1000, nullptr);

    std::unique_ptr<Sesion> sesion;
    std::wstring ultimoPrograma;
    auto noAntesDe = reloj::now();

    std::cout << Hora() << "Esperando un juego. F8 = guardar | F9 = salir | F7 = marcar el programa al frente como juego\n";
    Beep(1000, 100);
    Beep(1300, 100);

    const DWORD hiloPrincipal = GetCurrentThreadId();
    std::unique_ptr<DetectorVoz> detectorVoz;
    try {
        auto rutaModelo = (CarpetaDelPrograma() / ".." / ".." / "whisper.cpp" / "models" / "ggml-base.bin").string();
        detectorVoz = std::make_unique<DetectorVoz>(rutaModelo, [hiloPrincipal]() {
            PostThreadMessageW(hiloPrincipal, WM_HOTKEY, ID_GUARDAR, 0);
            });
        std::cout << Hora() << "Detector de voz listo (di 'clipealo')\n";
    }
    catch (std::exception const& e) {
        std::cout << Hora() << "Detector de voz desactivado: " << e.what() << "\n";
    }

    // --- Esperar teclas ---
    MSG msg;
    while (GetMessage(&msg, nullptr, 0, 0) > 0) {

        // ---- Vigilancia, una vez por segundo ----
        if (msg.message == WM_TIMER && msg.wParam == temporizador) {
            if (sesion) {
                if (sesion->Terminada()) {
                    std::cout << Hora() << "El juego se cerro o la captura fallo. Dejo de grabar.\n";
                    sesion.reset();
                    bandeja.Texto(L"Clipero: esperando un juego");
                    Beep(600, 150);
                    noAntesDe = reloj::now() + std::chrono::seconds(3);
                }
                continue;
            }
            if (reloj::now() < noAntesDe) continue;

            HWND ventana = GetForegroundWindow();
            if (!ventana || ventana == GetShellWindow() || ventana == GetDesktopWindow()) continue;
            std::wstring programa = NombreDelPrograma(ventana);
            if (programa.empty()) continue;
            std::wstring clave = AMinusculas(programa);

            if (clave != ultimoPrograma) {
                std::cout << Hora() << "Programa al frente: " << AUtf8(programa.c_str()) << "\n";
                ultimoPrograma = clave;
            }

            if (juegos.count(clave)) {
                try {
                    std::cout << Hora() << "Juego detectado: " << AUtf8(programa.c_str())
                        << ". Empiezo a grabar.\n";
                    sesion = std::make_unique<Sesion>(device, context, ventana, detectorVoz.get());
                    std::cout << Hora() << "Grabando. F8 = guardar los ultimos " << SEGUNDOS_BUFFER << " s\n";
                    bandeja.Texto(L"Clipero: grabando " + programa);
                    Beep(1000, 100);
                    Beep(1300, 100);
                }
                catch (winrt::hresult_error const& e) {
                    std::cout << Hora() << "No pude empezar a grabar: 0x" << std::hex
                        << static_cast<unsigned>(e.code()) << std::dec << " "
                        << winrt::to_string(e.message()) << "\n";
                    sesion.reset();
                    Beep(300, 400);
                    noAntesDe = reloj::now() + std::chrono::seconds(10);
                }
                catch (std::exception const& e) {
                    std::cout << Hora() << "No pude empezar a grabar : " << e.what() << "\n";
                    sesion.reset();
                    Beep(300, 400);
                    noAntesDe = reloj::now() + std::chrono::seconds(10);
                }
            }
            continue;
        }

        // --- Mensajes de la ventana invisible (el icono) ---
        if (msg.message != WM_HOTKEY) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            continue;
        }

        // ---- Teclas (y el menu del icono, que manda lo mismo) ----
        int tecla = static_cast<int>(msg.wParam);

        if (tecla == TECLA_SALIR) {
            Beep(600, 200);
            break;
        }

        if (tecla == TECLA_MARCAR) {
            HWND ventana = GetForegroundWindow();
            std::wstring programa = ventana ? NombreDelPrograma(ventana) : L"";
            if (programa.empty()) {
                std::cout << Hora() << "No puede leer el nombre del programa al frente\n";
                Beep(300, 400);
                continue;
            }
            std::wstring clave = AMinusculas(programa);
            if (!juegos.count(clave)) {
                juegos.insert(clave);
                AgregarJuego(rutaLista, programa);
                std::cout << Hora() << "Agregado a la lista de juegos: " << AUtf8(programa.c_str()) << "\n";
            }
            Beep(900, 150);
            continue;
        }

        if (tecla == TECLA_GUARDAR) {
            Beep(800, 120);
            if (!sesion) {
                std::cout << Hora() << "No hay un juego grabando\n";
                Beep(300, 400);
                continue;
            }
            try {
                std::string ruta = RutaNuevoClip().string();
                double segundos = sesion->Guardar(ruta);
                if (segundos < 0) {
                    std::cout << Hora() << "El buffer esta vacio\n";
                    continue;
                }
                std::cout << Hora() << "Clip guardado (" << segundos << " s): " << ruta << "\n";
                bandeja.Notificar(L"Clipero", L"Clip guardado");
                Beep(1300, 200);
            }
            catch (std::exception const& e) {
                std::cout << Hora() << "Error al guardar: " << e.what() << "\n";
                Beep(300, 400);
            }
        }
    }

    // --- Cierre ---
    KillTimer(nullptr, temporizador);
    UnregisterHotKey(nullptr, TECLA_GUARDAR);
    UnregisterHotKey(nullptr, TECLA_SALIR);
    UnregisterHotKey(nullptr, TECLA_MARCAR);
    sesion.reset();
}

int main() {
    HANDLE unica = CreateMutexW(nullptr, TRUE, L"Local\\Clipero_UnaSolaInstancia");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        Beep(400, 300);
        return 0;
    }

    // Lo que antes salia en la consola ahora va al archivo clipero.log
    RedirigirCout registro(CarpetaDelPrograma() / "clipero.log");
    std::cout << "\n" << Hora() << "=== Clipero iniciado ===\n";

    try {
        Ejecutar();
    }
    catch (winrt::hresult_error const& e) {
        std::cout << Hora() << "Error de Windows 0x" << std::hex << static_cast<unsigned>(e.code())
            << std::dec << " " << winrt::to_string(e.message()) << "\n";
        Beep(300, 400);
    }
    catch (std::exception const& e) {
        std::cout << Hora() << "Error: " << e.what() << "\n";
        Beep(300, 400);
    }
    catch (...) {
        std::cout << Hora() << "Error desconocido\n";
        Beep(300, 400);
    }

    std::cout << Hora() << "=== Clipero Cerrado ===\n";
    CloseHandle(unica);
    return 0;
}
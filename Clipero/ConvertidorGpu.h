#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <map>
#include <d3d11_4.h>
#include <dxgi1_4.h>
#include <winrt/base.h>

struct PlanosNV12 {
	const uint8_t* y;
	int pasoY;
	const uint8_t* uv;
	int pasoUV;
};

class ConvertidorGpu {
public:
	static constexpr int NUM_ESPACIOS = 6;

	ConvertidorGpu(const winrt::com_ptr<ID3D11Device>& device,
				   const winrt::com_ptr<ID3D11DeviceContext>& context,
				   int ancho, int alto)
		: context_(context), alto_(alto) {

		videoDevice_ = device.as<ID3D11VideoDevice>();
		ID3D11VideoContext* crudo = nullptr;
		winrt::check_hresult(context->QueryInterface(IID_PPV_ARGS(&crudo)));
		videoContext_.attach(crudo);

		D3D11_VIDEO_PROCESSOR_CONTENT_DESC contenido = {};
		contenido.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
		contenido.InputWidth = ancho;
		contenido.InputHeight = alto;
		contenido.OutputWidth = ancho;
		contenido.OutputHeight = alto;
		contenido.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
		winrt::check_hresult(videoDevice_->CreateVideoProcessorEnumerator(&contenido, enumerador_.put()));
		winrt::check_hresult(videoDevice_->CreateVideoProcessor(enumerador_.get(), 0, procesador_.put()));

		videoContext_->VideoProcessorSetStreamAutoProcessingMode(procesador_.get(), 0, FALSE);

		D3D11_VIDEO_PROCESSOR_COLOR_SPACE colorEntrada = {};
		colorEntrada.RGB_Range = 0;
		colorEntrada.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255;
		videoContext_->VideoProcessorSetStreamColorSpace(procesador_.get(), 0, &colorEntrada);

		D3D11_VIDEO_PROCESSOR_COLOR_SPACE colorSalida = {};
		colorSalida.YCbCr_Matrix = 1;
		colorSalida.Nominal_Range = D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
		videoContext_->VideoProcessorSetOutputColorSpace(procesador_.get(), &colorSalida);

		for (int i = 0; i < NUM_ESPACIOS; i++) {
			Espacio& e = espacios_[i];

			D3D11_TEXTURE2D_DESC desc = {};
			desc.Width = ancho;
			desc.Height = alto;
			desc.MipLevels = 1;
			desc.ArraySize = 1;
			desc.Format = DXGI_FORMAT_NV12;
			desc.SampleDesc.Count = 1;
			desc.Usage = D3D11_USAGE_DEFAULT;
			desc.BindFlags = D3D11_BIND_RENDER_TARGET;
			winrt::check_hresult(device->CreateTexture2D(&desc, nullptr, e.gpu.put()));

			D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC vistaSalida = {};
			vistaSalida.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
			vistaSalida.Texture2D.MipSlice = 0;
			winrt::check_hresult(videoDevice_->CreateVideoProcessorOutputView(
				e.gpu.get(), enumerador_.get(), &vistaSalida, e.vistaSalida.put()));

			desc.Usage = D3D11_USAGE_STAGING;
			desc.BindFlags = 0;
			desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
			winrt::check_hresult(device->CreateTexture2D(&desc, nullptr, e.cpu.put()));

			D3D11_QUERY_DESC consulta = {};
			consulta.Query = D3D11_QUERY_EVENT;
			winrt::check_hresult(device->CreateQuery(&consulta, e.consulta.put()));
		}
	}

	int ReservarEspacio() {
		for (int i = 0; i < NUM_ESPACIOS; ++i) {
			int k = (siguiente_ + i) % NUM_ESPACIOS;
			if (!espacios_[k].ocupado) {
				espacios_[k].ocupado = true;
				siguiente_ = (k + 1) % NUM_ESPACIOS;
				return k;
			}
		}
		return -1;
	}

	void Enviar(int i, ID3D11Texture2D* bgra) {
		Espacio& e = espacios_[i];

		auto& vista = vistasEntrada_[bgra];
		if (!vista) {
			D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC d = {};
			d.FourCC = 0;
			d.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
			d.Texture2D.MipSlice = 0;
			d.Texture2D.ArraySlice = 0;
			winrt::check_hresult(videoDevice_->CreateVideoProcessorInputView(
				bgra, enumerador_.get(), &d, vista.put()));
		}

		D3D11_VIDEO_PROCESSOR_STREAM flujo = {};
		flujo.Enable = TRUE;
		flujo.pInputSurface = vista.get();
		winrt::check_hresult(videoContext_->VideoProcessorBlt(
			procesador_.get(), e.vistaSalida.get(), 0, 1, &flujo));

		context_->CopyResource(e.cpu.get(), e.gpu.get());
		context_->End(e.consulta.get());
		context_->Flush();
	}

	bool Listo(int i) {
		BOOL terminado = FALSE;
		HRESULT hr = context_->GetData(espacios_[i].consulta.get(), &terminado, sizeof(terminado), 0);
		return hr == S_OK && terminado;
	}

	PlanosNV12 Leer(int i) {
		D3D11_MAPPED_SUBRESOURCE m = {};
		winrt::check_hresult(context_->Map(espacios_[i].cpu.get(), 0, D3D11_MAP_READ, 0, &m));
		auto* y = static_cast<const uint8_t*>(m.pData);
		int paso = static_cast<int>(m.RowPitch);
		return PlanosNV12{ y, paso, y + static_cast<size_t>(paso) * alto_, paso };
	}

	void Soltar(int i) {
		context_->Unmap(espacios_[i].cpu.get(), 0);
		espacios_[i].ocupado = false;
	}

	void Liberar(int i) {
		espacios_[i].ocupado = false;
	}

private:
	struct Espacio {
		winrt::com_ptr<ID3D11Texture2D> gpu;
		winrt::com_ptr<ID3D11Texture2D> cpu;
		winrt::com_ptr<ID3D11VideoProcessorOutputView> vistaSalida;
		winrt::com_ptr<ID3D11Query> consulta;
		std::atomic<bool> ocupado{ false };
	};

	winrt::com_ptr<ID3D11DeviceContext> context_;
	int alto_;
	int siguiente_ = 0;
	winrt::com_ptr<ID3D11VideoDevice> videoDevice_;
	winrt::com_ptr<ID3D11VideoContext> videoContext_;
	winrt::com_ptr<ID3D11VideoProcessorEnumerator> enumerador_;
	winrt::com_ptr<ID3D11VideoProcessor> procesador_;
	std::array<Espacio, NUM_ESPACIOS> espacios_;
	std::map<ID3D11Texture2D*, winrt::com_ptr<ID3D11VideoProcessorInputView>> vistasEntrada_;
};

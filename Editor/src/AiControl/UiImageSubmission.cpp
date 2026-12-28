#include "wldpch.h"
#include "AiControl/UiImageSubmission.h"

#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>

#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "ole32.lib")

namespace World
{
	namespace
	{
		using namespace Microsoft::WRL;

		struct ComScope
		{
			HRESULT Result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
			~ComScope() { if (SUCCEEDED(Result)) CoUninitialize(); }
		};
	}

	bool UiImageSubmission::Validate(UiArtImage& image)
	{
		image.Error = "Expected a complete PNG or JPEG (up to 16 MiB and 4096 x 4096 pixels).";
		const auto& bytes = image.Bytes;
		if (bytes.size() < 16 || bytes.size() > MaxImageBytes)
			return false;
		static constexpr uint8_t pngEnd[] = { 0, 0, 0, 0, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82 };
		const bool png = bytes[0] == 0x89 && std::equal(std::begin(pngEnd), std::end(pngEnd), bytes.end() - sizeof(pngEnd));
		const bool jpeg = bytes[0] == 0xff && bytes[1] == 0xd8 &&
			bytes[bytes.size() - 2] == 0xff && bytes.back() == 0xd9;
		if (!png && !jpeg)
			return false;

		ComScope com;
		if (FAILED(com.Result) && com.Result != RPC_E_CHANGED_MODE)
			return false;
		ComPtr<IWICImagingFactory> factory;
		ComPtr<IWICStream> stream;
		ComPtr<IWICBitmapDecoder> decoder;
		ComPtr<IWICBitmapFrameDecode> frame;
		ComPtr<IWICFormatConverter> converter;
		GUID type {};
		UINT width = 0, height = 0, frames = 0;
		if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) ||
			FAILED(factory->CreateStream(&stream)) ||
			FAILED(stream->InitializeFromMemory(image.Bytes.data(), DWORD(bytes.size()))) ||
			FAILED(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &decoder)) ||
			FAILED(decoder->GetContainerFormat(&type)) ||
			!IsEqualGUID(type, png ? GUID_ContainerFormatPng : GUID_ContainerFormatJpeg) ||
			FAILED(decoder->GetFrameCount(&frames)) || frames != 1 || FAILED(decoder->GetFrame(0, &frame)) ||
			FAILED(frame->GetSize(&width, &height)) || !width || !height || width > 4096 || height > 4096 ||
			FAILED(factory->CreateFormatConverter(&converter)) ||
			FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone,
				nullptr, 0.0, WICBitmapPaletteTypeCustom)))
			return false;
		std::vector<uint8_t> pixels(width * height * 4);
		if (FAILED(converter->CopyPixels(nullptr, width * 4, UINT(pixels.size()), pixels.data())))
			return false;
		image.Width = width;
		image.Height = height;
		image.Extension = png ? ".png" : ".jpg";
		image.Error.clear();
		return true;
	}
}

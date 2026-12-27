#include "wldpch.h"
#include "AiControl/UiArtProvider.h"

#include "World/WUI/WuiJson.h"

#include <windows.h>
#include <winhttp.h>
#include <wincrypt.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdlib>
#include <memory>

#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "crypt32.lib")

namespace World
{
	namespace
	{
		using namespace Microsoft::WRL;
		using Json = Wui::JsonValue;
		using Internet = std::unique_ptr<void, decltype(&WinHttpCloseHandle)>;

		struct Endpoint
		{
			std::wstring Host, Path;
			INTERNET_PORT Port = 0;
			bool Secure = false;
		};

		bool ReadEndpoint(Endpoint& endpoint)
		{
			const wchar_t* url = _wgetenv(L"WLD_UI_ART_URL");
			if (!url || !*url || wcslen(url) > 2048 || wcspbrk(url, L"\r\n#\\"))
				return false;
			URL_COMPONENTS parts {};
			parts.dwStructSize = sizeof(parts);
			parts.dwHostNameLength = parts.dwUrlPathLength = parts.dwExtraInfoLength = DWORD(-1);
			parts.dwUserNameLength = parts.dwPasswordLength = DWORD(-1);
			if (!WinHttpCrackUrl(url, 0, 0, &parts) || !parts.dwHostNameLength ||
				parts.dwUserNameLength || parts.dwPasswordLength)
				return false;
			endpoint.Host.assign(parts.lpszHostName, parts.dwHostNameLength);
			endpoint.Path = parts.dwUrlPathLength ? std::wstring(parts.lpszUrlPath, parts.dwUrlPathLength) : L"/";
			if (parts.dwExtraInfoLength)
				endpoint.Path.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
			endpoint.Port = parts.nPort;
			endpoint.Secure = parts.nScheme == INTERNET_SCHEME_HTTPS;
			return endpoint.Secure || (parts.nScheme == INTERNET_SCHEME_HTTP &&
				(endpoint.Host == L"127.0.0.1" || endpoint.Host == L"::1" || endpoint.Host == L"[::1]" ||
					_wcsicmp(endpoint.Host.c_str(), L"localhost") == 0));
		}

		bool DecodeResponse(std::vector<uint8_t>& response)
		{
			if (response.empty())
				return false;
			if (response[0] == 0x89 || response[0] == 0xff)
				return response.size() <= UiArtProvider::MaxImageBytes;
			const auto root = Json::Parse(std::string(response.begin(), response.end()), nullptr);
			const auto* data = root ? root->Find("data") : nullptr;
			const auto* image = data && !data->Array.empty() ? data->Array.front().Find("b64_json") : nullptr;
			if (!image || image->type != Json::Type::String || image->String.empty())
				return false;
			const auto& text = image->String;
			DWORD size = 0;
			if (!CryptStringToBinaryA(text.data(), DWORD(text.size()), CRYPT_STRING_BASE64 | CRYPT_STRING_STRICT,
				nullptr, &size, nullptr, nullptr) || !size || size > UiArtProvider::MaxImageBytes)
				return false;
			response.resize(size);
			if (!CryptStringToBinaryA(text.data(), DWORD(text.size()), CRYPT_STRING_BASE64 | CRYPT_STRING_STRICT,
				response.data(), &size, nullptr, nullptr))
				return false;
			response.resize(size);
			return true;
		}

		struct ComScope
		{
			HRESULT Result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
			~ComScope() { if (SUCCEEDED(Result)) CoUninitialize(); }
		};
	}

	bool UiArtProvider::Configured()
	{
		Endpoint endpoint;
		return ReadEndpoint(endpoint);
	}

	bool UiArtProvider::Validate(UiArtImage& image)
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

	UiArtImage UiArtProvider::Fetch(const std::string& prompt, const std::string& scope,
		const std::atomic<bool>& cancelled, bool probe)
	{
		UiArtImage result;
		const auto fail = [](const std::string& message) {
			UiArtImage failed;
			failed.Error = message;
			return failed;
		};
		Endpoint endpoint;
		if (!ReadEndpoint(endpoint))
			return fail("Configure WLD_UI_ART_URL with an HTTPS or loopback endpoint, or submit external art.");
		auto session = Internet(WinHttpOpen(L"WorldEngine UI Art/1",
			endpoint.Secure ? WINHTTP_ACCESS_TYPE_DEFAULT_PROXY : WINHTTP_ACCESS_TYPE_NO_PROXY,
			WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0), &WinHttpCloseHandle);
		if (!session || !WinHttpSetTimeouts(session.get(), 5000, 8000, 10000, probe ? 10000 : 90000))
			return fail("Cannot initialize the UI art HTTP client.");
		auto connection = Internet(WinHttpConnect(session.get(), endpoint.Host.c_str(), endpoint.Port, 0), &WinHttpCloseHandle);
		if (!connection || cancelled.load())
			return fail("Art service connection failed or was cancelled.");
		auto request = Internet(WinHttpOpenRequest(connection.get(), probe ? L"HEAD" : L"POST",
			endpoint.Path.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
			endpoint.Secure ? WINHTTP_FLAG_SECURE : 0), &WinHttpCloseHandle);
		DWORD redirects = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
		if (!request || !WinHttpSetOption(request.get(), WINHTTP_OPTION_REDIRECT_POLICY, &redirects, sizeof(redirects)))
			return fail("Cannot open a non-redirecting art request.");

		std::wstring headers = L"Content-Type: application/json\r\nAccept: image/png, image/jpeg, application/json\r\n";
		if (const auto* token = _wgetenv(L"WLD_UI_ART_TOKEN"); token && *token)
		{
			if (wcspbrk(token, L"\r\n") || wcslen(token) > 4096)
				return fail("Invalid local art credential.");
			headers += L"Authorization: Bearer " + std::wstring(token) + L"\r\n";
		}
		std::string body;
		if (!probe)
		{
			Json payload;
			payload.type = Json::Type::Object;
			if (const char* model = std::getenv("WLD_UI_ART_MODEL"); model && *model)
				payload.Object.emplace_back("model", Json::MakeString(model));
			const std::string brief = scope == "page" ?
				"Game interface background art only. Leave space for editable foreground controls. No text or buttons. " :
				"Game UI artwork for a selected control. No lettering or text. ";
			payload.Object.emplace_back("prompt", Json::MakeString(brief + prompt));
			payload.Object.emplace_back("n", Json::MakeNumber(1));
			body = payload.Dump();
		}
		if (cancelled.load() || !WinHttpSendRequest(request.get(), headers.c_str(), DWORD(-1),
			body.empty() ? WINHTTP_NO_REQUEST_DATA : body.data(), DWORD(body.size()), DWORD(body.size()), 0) ||
			!WinHttpReceiveResponse(request.get(), nullptr))
			return fail("Art request failed, was cancelled or timed out.");
		DWORD code = 0, size = sizeof(code);
		if (!WinHttpQueryHeaders(request.get(), WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
			WINHTTP_HEADER_NAME_BY_INDEX, &code, &size, WINHTTP_NO_HEADER_INDEX))
			return fail("Missing HTTP status from art service.");
		if (probe && code == 405)
			return result; // A POST-only endpoint was reached.
		if (code < 200 || code >= 300)
			return fail("Art service returned HTTP " + std::to_string(code) + ".");
		if (probe)
			return result;
		uint8_t chunk[32768];
		for (;;)
		{
			DWORD bytes = 0;
			if (cancelled.load() || !WinHttpReadData(request.get(), chunk, sizeof(chunk), &bytes))
				return fail("Image download failed or was cancelled.");
			if (!bytes) break;
			if (result.Bytes.size() + bytes > 24 * 1024 * 1024)
				return fail("Art response exceeds 24 MiB.");
			result.Bytes.insert(result.Bytes.end(), chunk, chunk + bytes);
		}
		if (!DecodeResponse(result.Bytes))
			return fail("Expected PNG, JPEG or data[0].b64_json in the service response.");
		if (!Validate(result))
			return fail(result.Error);
		return result;
	}
}

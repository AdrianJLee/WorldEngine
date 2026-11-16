#include "WasapiBackend.h"

#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <mmreg.h>
#include <ks.h>
#include <ksmedia.h>
#include <avrt.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include "World/Core/Log.h"

namespace World::Audio
{
	WasapiBackend::~WasapiBackend()
	{
		Shutdown();
	}

	bool WasapiBackend::Initialize(uint32_t, uint32_t)
	{
		if (m_Initialized.load(std::memory_order_acquire)) return true;

		{
			std::unique_lock<std::mutex> lock(m_Mutex);
			m_InitDone = false;
			m_InitResult = false;
			m_StartRequested = false;
			m_ShutdownRequested = false;
			m_AudioThread = std::thread(&WasapiBackend::AudioThreadLoop, this);
			m_Condition.wait(lock, [this] { return m_InitDone; });
		}

		if (!m_InitResult)
		{
			if (m_AudioThread.joinable())
			{
				m_AudioThread.join();
			}
			return false;
		}

		m_Initialized.store(true, std::memory_order_release);
		return true;
	}

	bool WasapiBackend::Start()
	{
		if (!m_Initialized.load(std::memory_order_acquire)) return false;
		{
			std::lock_guard<std::mutex> lock(m_Mutex);
			if (m_ShutdownRequested) return false;
			m_StartRequested = true;
		}
		m_Condition.notify_all();
		return true;
	}

	void WasapiBackend::Stop()
	{
		{
			std::lock_guard<std::mutex> lock(m_Mutex);
			m_ShutdownRequested = true;
			m_Running.store(false, std::memory_order_release);
		}
		m_Condition.notify_all();

		if (m_AudioThread.joinable())
		{
			m_AudioThread.join();
		}
		m_Initialized.store(false, std::memory_order_release);
	}

	void WasapiBackend::Shutdown()
	{
		Stop();
	}

	void WasapiBackend::AudioThreadLoop()
	{
		HRESULT comResult = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
		const bool comInitialized = SUCCEEDED(comResult);
		bool setupOk = false;
		if (comInitialized)
		{
			setupOk = SetupDevice();
		}

		{
			std::unique_lock<std::mutex> lock(m_Mutex);
			m_InitResult = setupOk;
			m_InitDone = true;
			m_Condition.notify_all();
			if (!setupOk || m_ShutdownRequested)
			{
				ReleaseDevice();
				if (comInitialized) CoUninitialize();
				return;
			}
			m_Condition.wait(lock, [this] { return m_StartRequested || m_ShutdownRequested; });
			if (m_ShutdownRequested)
			{
				ReleaseDevice();
				if (comInitialized) CoUninitialize();
				return;
			}
			m_Running.store(true, std::memory_order_release);
		}

		DWORD taskIndex = 0;
		HANDLE taskHandle = AvSetMmThreadCharacteristicsW(L"Pro Audio", &taskIndex);
		auto* client = static_cast<IAudioClient*>(m_Client);
		auto* render = static_cast<IAudioRenderClient*>(m_Render);
		auto event = static_cast<HANDLE>(m_Event);

		uint8_t* silence = nullptr;
		if (SUCCEEDED(render->GetBuffer(m_BufferFrames, &silence)) && silence != nullptr)
		{
			std::memset(silence, 0, static_cast<size_t>(m_BufferFrames) * m_Channels * m_BytesPerSample);
			render->ReleaseBuffer(m_BufferFrames, 0);
		}

		if (FAILED(client->Start()))
		{
			WLD_CORE_ERROR("[audio] WASAPI render client failed to start");
		}
		else
		{
			while (m_Running.load(std::memory_order_acquire))
			{
				WaitForSingleObject(event, 200);

				UINT32 padding = 0;
				if (FAILED(client->GetCurrentPadding(&padding))) break;

				const UINT32 available = m_BufferFrames >= padding ? m_BufferFrames - padding : 0;
				if (available == 0) continue;

				BYTE* data = nullptr;
				if (FAILED(render->GetBuffer(available, &data)) || data == nullptr) break;

				std::fill(m_Left.begin(), m_Left.end(), 0.0f);
				std::fill(m_Right.begin(), m_Right.end(), 0.0f);
				if (m_Callback)
				{
					m_Callback(m_Left.data(), m_Right.data(), available);
				}
				WriteFrames(data, available);
				render->ReleaseBuffer(available, 0);
			}
			client->Stop();
		}

		if (taskHandle)
		{
			AvRevertMmThreadCharacteristics(taskHandle);
		}
		ReleaseDevice();
		if (comInitialized)
		{
			CoUninitialize();
		}
	}

	bool WasapiBackend::SetupDevice()
	{
		IMMDeviceEnumerator* enumerator = nullptr;
		HRESULT result = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
			IID_PPV_ARGS(&enumerator));
		if (FAILED(result) || enumerator == nullptr) return false;

		IMMDevice* device = nullptr;
		result = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device);
		if (FAILED(result) || device == nullptr)
		{
			enumerator->Release();
			return false;
		}

		IAudioClient* client = nullptr;
		result = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
			reinterpret_cast<void**>(&client));
		if (FAILED(result) || client == nullptr)
		{
			device->Release();
			enumerator->Release();
			return false;
		}

		WAVEFORMATEX* mixFormat = nullptr;
		result = client->GetMixFormat(&mixFormat);
		if (FAILED(result) || mixFormat == nullptr)
		{
			client->Release();
			device->Release();
			enumerator->Release();
			return false;
		}

		m_SampleRate = mixFormat->nSamplesPerSec;
		m_Channels = mixFormat->nChannels;
		m_BytesPerSample = mixFormat->wBitsPerSample / 8;
		m_IsFloat = mixFormat->wFormatTag == WAVE_FORMAT_IEEE_FLOAT;
		if (mixFormat->wFormatTag == WAVE_FORMAT_EXTENSIBLE)
		{
			auto* extended = reinterpret_cast<WAVEFORMATEXTENSIBLE*>(mixFormat);
			m_IsFloat = IsEqualGUID(extended->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT);
		}

		REFERENCE_TIME defaultPeriod = 0;
		REFERENCE_TIME minimumPeriod = 0;
		result = client->GetDevicePeriod(&defaultPeriod, &minimumPeriod);
		const REFERENCE_TIME duration = SUCCEEDED(result)
			? std::max<REFERENCE_TIME>(minimumPeriod, 100000)
			: 100000;

		result = client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
			duration, 0, mixFormat, nullptr);
		if (FAILED(result))
		{
			CoTaskMemFree(mixFormat);
			client->Release();
			device->Release();
			enumerator->Release();
			return false;
		}

		UINT32 bufferFrames = 0;
		result = client->GetBufferSize(&bufferFrames);
		if (FAILED(result) || bufferFrames == 0)
		{
			CoTaskMemFree(mixFormat);
			client->Release();
			device->Release();
			enumerator->Release();
			return false;
		}

		IAudioRenderClient* render = nullptr;
		result = client->GetService(IID_PPV_ARGS(&render));
		if (FAILED(result) || render == nullptr)
		{
			CoTaskMemFree(mixFormat);
			client->Release();
			device->Release();
			enumerator->Release();
			return false;
		}

		HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
		if (!event)
		{
			render->Release();
			CoTaskMemFree(mixFormat);
			client->Release();
			device->Release();
			enumerator->Release();
			return false;
		}

		result = client->SetEventHandle(event);
		if (FAILED(result))
		{
			CloseHandle(event);
			render->Release();
			CoTaskMemFree(mixFormat);
			client->Release();
			device->Release();
			enumerator->Release();
			return false;
		}

		m_Enumerator = enumerator;
		m_Device = device;
		m_Client = client;
		m_Render = render;
		m_MixFormat = mixFormat;
		m_Event = event;
		m_BufferFrames = bufferFrames;
		m_Left.assign(m_BufferFrames, 0.0f);
		m_Right.assign(m_BufferFrames, 0.0f);
		return true;
	}

	void WasapiBackend::ReleaseDevice()
	{
		if (m_Render)
		{
			static_cast<IAudioRenderClient*>(m_Render)->Release();
			m_Render = nullptr;
		}
		if (m_Client)
		{
			static_cast<IAudioClient*>(m_Client)->Release();
			m_Client = nullptr;
		}
		if (m_MixFormat)
		{
			CoTaskMemFree(m_MixFormat);
			m_MixFormat = nullptr;
		}
		if (m_Event)
		{
			CloseHandle(static_cast<HANDLE>(m_Event));
			m_Event = nullptr;
		}
		if (m_Device)
		{
			static_cast<IMMDevice*>(m_Device)->Release();
			m_Device = nullptr;
		}
		if (m_Enumerator)
		{
			static_cast<IMMDeviceEnumerator*>(m_Enumerator)->Release();
			m_Enumerator = nullptr;
		}
	}

	void WasapiBackend::WriteFrames(uint8_t* destination, uint32_t frameCount) noexcept
	{
		const uint32_t channels = m_Channels;
		for (uint32_t frame = 0; frame < frameCount; ++frame)
		{
			const float left = std::clamp(m_Left[frame], -1.0f, 1.0f);
			const float right = std::clamp(m_Right[frame], -1.0f, 1.0f);
			for (uint32_t channel = 0; channel < channels; ++channel)
			{
				const float sample = channels == 1
					? (left + right) * 0.5f
					: (channel == 0 ? left : (channel == 1 ? right : 0.0f));
				uint8_t* target = destination +
					(static_cast<size_t>(frame) * channels + channel) * m_BytesPerSample;
				if (m_IsFloat)
				{
					std::memcpy(target, &sample, sizeof(float));
				}
				else if (m_BytesPerSample == 2)
				{
					const float dither = (NextDither() - NextDither()) / 32768.0f;
					const int16_t value = static_cast<int16_t>(std::lround(
						std::clamp(sample + dither, -1.0f, 1.0f) * 32767.0f));
					std::memcpy(target, &value, sizeof(value));
				}
				else if (m_BytesPerSample == 3)
				{
					const int32_t value = static_cast<int32_t>(std::lround(sample * 8388607.0f));
					target[0] = static_cast<uint8_t>(value & 0xFF);
					target[1] = static_cast<uint8_t>((value >> 8) & 0xFF);
					target[2] = static_cast<uint8_t>((value >> 16) & 0xFF);
				}
				else
				{
					const int32_t value = static_cast<int32_t>(std::lround(sample * 2147483647.0f));
					std::memcpy(target, &value, sizeof(value));
				}
			}
		}
	}

	float WasapiBackend::NextDither() noexcept
	{
		m_DitherState ^= m_DitherState << 13;
		m_DitherState ^= m_DitherState >> 17;
		m_DitherState ^= m_DitherState << 5;
		return static_cast<float>(m_DitherState & 0xFFFFFFu) / 16777216.0f;
	}
}

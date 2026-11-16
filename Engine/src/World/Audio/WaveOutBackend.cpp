#include "WaveOutBackend.h"

#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mmsystem.h>
#include <mmreg.h>
#include <ks.h>
#include <ksmedia.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

namespace World::Audio
{
	namespace
	{
		constexpr uint32_t kMinimumBufferFrames = 512;

		WAVEFORMATEXTENSIBLE MakeFloatFormat(uint32_t sampleRate)
		{
			WAVEFORMATEXTENSIBLE format{};
			format.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
			format.Format.nChannels = 2;
			format.Format.nSamplesPerSec = sampleRate;
			format.Format.wBitsPerSample = 32;
			format.Format.nBlockAlign = 8;
			format.Format.nAvgBytesPerSec = sampleRate * 8;
			format.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
			format.Samples.wValidBitsPerSample = 32;
			format.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
			format.SubFormat = KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
			return format;
		}

		WAVEFORMATEXTENSIBLE MakePcm24Format(uint32_t sampleRate)
		{
			WAVEFORMATEXTENSIBLE format{};
			format.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
			format.Format.nChannels = 2;
			format.Format.nSamplesPerSec = sampleRate;
			format.Format.wBitsPerSample = 24;
			format.Format.nBlockAlign = 6;
			format.Format.nAvgBytesPerSec = sampleRate * 6;
			format.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
			format.Samples.wValidBitsPerSample = 24;
			format.dwChannelMask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
			format.SubFormat = KSDATAFORMAT_SUBTYPE_PCM;
			return format;
		}

		WAVEFORMATEX MakePcm16Format(uint32_t sampleRate)
		{
			WAVEFORMATEX format{};
			format.wFormatTag = WAVE_FORMAT_PCM;
			format.nChannels = 2;
			format.nSamplesPerSec = sampleRate;
			format.wBitsPerSample = 16;
			format.nBlockAlign = 4;
			format.nAvgBytesPerSec = sampleRate * 4;
			format.cbSize = 0;
			return format;
		}

		void WritePcm24(uint8_t* destination, float sample)
		{
			int32_t value = static_cast<int32_t>(std::lround(std::clamp(sample, -1.0f, 1.0f) * 8388607.0f));
			value = std::clamp(value, -8388608, 8388607);
			destination[0] = static_cast<uint8_t>(value & 0xFF);
			destination[1] = static_cast<uint8_t>((value >> 8) & 0xFF);
			destination[2] = static_cast<uint8_t>((value >> 16) & 0xFF);
		}

	}

	WaveOutBackend::WaveOutBackend() = default;

	WaveOutBackend::~WaveOutBackend()
	{
		Shutdown();
	}

	bool WaveOutBackend::Initialize(uint32_t sampleRate, uint32_t bufferFrames)
	{
		if (m_Initialized) return true;

		const uint32_t frames = std::max(bufferFrames, kMinimumBufferFrames);
		uint32_t candidates[3] = { sampleRate, kDefaultSampleRate, 44100u };
		for (uint32_t rate : candidates)
		{
			if (rate == 0) continue;
			if (OpenDevice(rate, frames))
			{
				m_Initialized = true;
				return true;
			}
		}
		return false;
	}

	bool WaveOutBackend::OpenDevice(uint32_t sampleRate, uint32_t bufferFrames)
	{
		CloseDevice();

		HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
		if (!event) return false;

		HWAVEOUT handle = nullptr;
		uint32_t bitsPerSample = 0;
		bool isFloat = false;

		const WAVEFORMATEXTENSIBLE floatFormat = MakeFloatFormat(sampleRate);
		MMRESULT result = waveOutOpen(&handle, WAVE_MAPPER, &floatFormat.Format,
			reinterpret_cast<DWORD_PTR>(event), 0, CALLBACK_EVENT);
		if (result == MMSYSERR_NOERROR)
		{
			bitsPerSample = 32;
			isFloat = true;
		}
		else
		{
			const WAVEFORMATEXTENSIBLE pcm24 = MakePcm24Format(sampleRate);
			result = waveOutOpen(&handle, WAVE_MAPPER, &pcm24.Format,
				reinterpret_cast<DWORD_PTR>(event), 0, CALLBACK_EVENT);
			if (result == MMSYSERR_NOERROR)
			{
				bitsPerSample = 24;
			}
			else
			{
				const WAVEFORMATEX pcm16 = MakePcm16Format(sampleRate);
				result = waveOutOpen(&handle, WAVE_MAPPER, &pcm16,
					reinterpret_cast<DWORD_PTR>(event), 0, CALLBACK_EVENT);
				if (result != MMSYSERR_NOERROR)
				{
					CloseHandle(event);
					return false;
				}
				bitsPerSample = 16;
			}
		}

		m_WaveOutHandle = handle;
		m_WaveEvent = event;
		m_SampleRate = sampleRate;
		m_BufferFrames = bufferFrames;
		m_BitsPerSample = bitsPerSample;
		m_IsFloat = isFloat;
		m_BlockLeft.assign(bufferFrames, 0.0f);
		m_BlockRight.assign(bufferFrames, 0.0f);

		const uint32_t bytesPerFrame = 2u * (bitsPerSample / 8u);
		for (int i = 0; i < kNumWaveBuffers; ++i)
		{
			m_WavePcmBuffers[i].assign(static_cast<size_t>(bufferFrames) * bytesPerFrame, 0);

			auto* header = new WAVEHDR();
			std::memset(header, 0, sizeof(WAVEHDR));
			header->lpData = reinterpret_cast<LPSTR>(m_WavePcmBuffers[i].data());
			header->dwBufferLength = static_cast<DWORD>(m_WavePcmBuffers[i].size());
			if (waveOutPrepareHeader(handle, header, sizeof(WAVEHDR)) != MMSYSERR_NOERROR)
			{
				delete header;
				CloseDevice();
				return false;
			}
			m_WaveHeaders[i] = header;
		}

		return true;
	}

	void WaveOutBackend::CloseDevice()
	{
		if (m_WaveOutHandle)
		{
			auto handle = static_cast<HWAVEOUT>(m_WaveOutHandle);
			waveOutReset(handle);
			for (int i = 0; i < kNumWaveBuffers; ++i)
			{
				if (m_WaveHeaders[i])
				{
					auto* header = static_cast<WAVEHDR*>(m_WaveHeaders[i]);
					waveOutUnprepareHeader(handle, header, sizeof(WAVEHDR));
					delete header;
					m_WaveHeaders[i] = nullptr;
				}
				m_WavePcmBuffers[i].clear();
			}
			waveOutClose(handle);
			m_WaveOutHandle = nullptr;
		}

		if (m_WaveEvent)
		{
			CloseHandle(static_cast<HANDLE>(m_WaveEvent));
			m_WaveEvent = nullptr;
		}

		m_BlockLeft.clear();
		m_BlockRight.clear();
	}

	void WaveOutBackend::Shutdown()
	{
		Stop();
		CloseDevice();
		m_Initialized = false;
	}

	bool WaveOutBackend::Start()
	{
		if (!m_Initialized || m_Running) return false;

		if (timeBeginPeriod(1) == TIMERR_NOERROR)
		{
			m_PeriodActive = true;
		}

		int queued = 0;
		for (int i = 0; i < kNumWaveBuffers; ++i)
		{
			RenderIntoBuffer(i);
			auto* header = static_cast<WAVEHDR*>(m_WaveHeaders[i]);
			if (header && waveOutWrite(static_cast<HWAVEOUT>(m_WaveOutHandle), header, sizeof(WAVEHDR)) == MMSYSERR_NOERROR)
			{
				++queued;
			}
		}

		if (queued == 0)
		{
			if (m_PeriodActive)
			{
				timeEndPeriod(1);
				m_PeriodActive = false;
			}
			return false;
		}

		m_Running.store(true, std::memory_order_release);
		m_AudioThread = std::thread(&WaveOutBackend::AudioThreadLoop, this);
		return true;
	}

	void WaveOutBackend::Stop()
	{
		if (m_Running.exchange(false, std::memory_order_acq_rel))
		{
			if (m_AudioThread.joinable())
			{
				m_AudioThread.join();
			}
		}

		if (m_PeriodActive)
		{
			timeEndPeriod(1);
			m_PeriodActive = false;
		}

		if (m_WaveOutHandle)
		{
			waveOutReset(static_cast<HWAVEOUT>(m_WaveOutHandle));
		}
	}

	void WaveOutBackend::AudioThreadLoop()
	{
		SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
		auto handle = static_cast<HWAVEOUT>(m_WaveOutHandle);
		auto event = static_cast<HANDLE>(m_WaveEvent);

		while (m_Running.load(std::memory_order_acquire))
		{
			bool wroteAny = false;
			for (int i = 0; i < kNumWaveBuffers; ++i)
			{
				auto* header = static_cast<WAVEHDR*>(m_WaveHeaders[i]);
				if (!header || (header->dwFlags & WHDR_DONE) == 0)
				{
					continue;
				}

				RenderIntoBuffer(i);
				if (waveOutWrite(handle, header, sizeof(WAVEHDR)) == MMSYSERR_NOERROR)
				{
					wroteAny = true;
				}
				else
				{
					std::this_thread::sleep_for(std::chrono::milliseconds(2));
				}
			}

			if (!wroteAny)
			{
				WaitForSingleObject(event, 20);
			}
		}
	}

	void WaveOutBackend::RenderIntoBuffer(int bufferIndex)
	{
		std::fill(m_BlockLeft.begin(), m_BlockLeft.end(), 0.0f);
		std::fill(m_BlockRight.begin(), m_BlockRight.end(), 0.0f);
		if (m_Callback)
		{
			m_Callback(m_BlockLeft.data(), m_BlockRight.data(), m_BufferFrames);
		}

		uint8_t* destination = m_WavePcmBuffers[bufferIndex].data();
		if (m_IsFloat)
		{
			for (uint32_t i = 0; i < m_BufferFrames; ++i)
			{
				const float left = std::clamp(m_BlockLeft[i], -1.0f, 1.0f);
				const float right = std::clamp(m_BlockRight[i], -1.0f, 1.0f);
				std::memcpy(destination + static_cast<size_t>(i) * 8, &left, sizeof(left));
				std::memcpy(destination + static_cast<size_t>(i) * 8 + 4, &right, sizeof(right));
			}
			return;
		}

		for (uint32_t i = 0; i < m_BufferFrames; ++i)
		{
			if (m_BitsPerSample == 24)
			{
				WritePcm24(destination + static_cast<size_t>(i) * 6, m_BlockLeft[i]);
				WritePcm24(destination + static_cast<size_t>(i) * 6 + 3, m_BlockRight[i]);
			}
			else
			{
				const float ditherL = (NextDither() - NextDither()) / 32768.0f;
				const float ditherR = (NextDither() - NextDither()) / 32768.0f;
				const int16_t left = static_cast<int16_t>(std::lround(
					std::clamp(m_BlockLeft[i] + ditherL, -1.0f, 1.0f) * 32767.0f));
				const int16_t right = static_cast<int16_t>(std::lround(
					std::clamp(m_BlockRight[i] + ditherR, -1.0f, 1.0f) * 32767.0f));
				std::memcpy(destination + static_cast<size_t>(i) * 4, &left, sizeof(left));
				std::memcpy(destination + static_cast<size_t>(i) * 4 + 2, &right, sizeof(right));
			}
		}
	}

	float WaveOutBackend::NextDither() noexcept
	{
		m_DitherState ^= m_DitherState << 13;
		m_DitherState ^= m_DitherState >> 17;
		m_DitherState ^= m_DitherState << 5;
		return static_cast<float>(m_DitherState & 0xFFFFFFu) / 16777216.0f;
	}
}

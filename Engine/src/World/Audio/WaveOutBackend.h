#pragma once

#include "IAudioBackend.h"
#include <atomic>
#include <thread>
#include <vector>

namespace World::Audio
{
	class WLD_API WaveOutBackend final : public IAudioBackend
	{
	public:
		WaveOutBackend();
		~WaveOutBackend() override;

		bool Initialize(uint32_t sampleRate, uint32_t bufferFrames) override;
		void Shutdown() override;
		bool IsInitialized() const noexcept override { return m_Initialized; }

		void SetRenderCallback(AudioRenderCallback callback) override { m_Callback = std::move(callback); }
		bool Start() override;
		void Stop() override;

		uint32_t GetSampleRate() const noexcept override { return m_SampleRate; }
		uint32_t GetBufferFrames() const noexcept override { return m_BufferFrames; }
		const char* GetName() const noexcept override { return "WinMM"; }

	private:
		bool OpenDevice(uint32_t sampleRate, uint32_t bufferFrames);
		void CloseDevice();
		void AudioThreadLoop();
		void RenderIntoBuffer(int bufferIndex);
		float NextDither() noexcept;

		static constexpr int kNumWaveBuffers = 3;

		bool m_Initialized { false };
		bool m_PeriodActive { false };
		std::atomic<bool> m_Running { false };
		uint32_t m_SampleRate { kDefaultSampleRate };
		uint32_t m_BufferFrames { kDefaultMixBlockFrames };
		uint32_t m_BitsPerSample { 16 };
		bool m_IsFloat { false };
		uint32_t m_DitherState { 0x9E3779B9u };
		AudioRenderCallback m_Callback;
		std::thread m_AudioThread;

		void* m_WaveOutHandle { nullptr };
		void* m_WaveEvent { nullptr };
		void* m_WaveHeaders[kNumWaveBuffers] {};
		std::vector<uint8_t> m_WavePcmBuffers[kNumWaveBuffers];
		std::vector<float> m_BlockLeft;
		std::vector<float> m_BlockRight;
	};
}

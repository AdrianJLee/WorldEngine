#pragma once

#include "IAudioBackend.h"
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <thread>
#include <vector>

namespace World::Audio
{
	class WLD_API WasapiBackend final : public IAudioBackend
	{
	public:
		WasapiBackend() = default;
		~WasapiBackend() override;

		bool Initialize(uint32_t sampleRate, uint32_t bufferFrames) override;
		void Shutdown() override;
		bool IsInitialized() const noexcept override { return m_Initialized.load(std::memory_order_acquire); }

		void SetRenderCallback(AudioRenderCallback callback) override { m_Callback = std::move(callback); }
		bool Start() override;
		void Stop() override;

		uint32_t GetSampleRate() const noexcept override { return m_SampleRate; }
		uint32_t GetBufferFrames() const noexcept override { return m_BufferFrames; }
		const char* GetName() const noexcept override { return "WASAPI"; }

	private:
		void AudioThreadLoop();
		bool SetupDevice();
		void ReleaseDevice();
		void WriteFrames(uint8_t* destination, uint32_t frameCount) noexcept;
		float NextDither() noexcept;

		bool m_IsFloat { true };
		uint32_t m_BytesPerSample { 4 };
		uint32_t m_Channels { 2 };
		uint32_t m_SampleRate { kDefaultSampleRate };
		uint32_t m_BufferFrames { kDefaultMixBlockFrames };
		uint32_t m_DitherState { 0x9E3779B9u };

		std::atomic<bool> m_Initialized { false };
		std::atomic<bool> m_Running { false };
		bool m_InitDone { false };
		bool m_InitResult { false };
		bool m_StartRequested { false };
		bool m_ShutdownRequested { false };

		std::mutex m_Mutex;
		std::condition_variable m_Condition;
		std::thread m_AudioThread;
		AudioRenderCallback m_Callback;

		std::vector<float> m_Left;
		std::vector<float> m_Right;

		void* m_Enumerator { nullptr };
		void* m_Device { nullptr };
		void* m_Client { nullptr };
		void* m_Render { nullptr };
		void* m_MixFormat { nullptr };
		void* m_Event { nullptr };
	};
}

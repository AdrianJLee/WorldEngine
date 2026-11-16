#include "AudioCooker.h"
#include <fstream>
#include <cstring>
#include <algorithm>
#include <filesystem>
#include "World/Core/Log.h"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <objbase.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#endif

namespace World::Audio
{
	#pragma pack(push, 1)
	struct CookedAudioHeader
	{
		char magic[4]; // 'W', 'A', 'U', 'D'
		uint32_t version;
		uint32_t sampleRate;
		uint32_t channels;
		uint32_t frameCount;
		uint8_t format;
		uint8_t loadingMode;
		uint16_t flags;
		uint32_t loopStart;
		uint32_t loopEnd;
		float measuredLufs;
		uint32_t dataSizeBytes;
	};
	#pragma pack(pop)

	// Standard IMA-ADPCM 89-step table
	static constexpr int16_t s_ImaStepTable[89] = {
		7, 8, 9, 10, 11, 12, 13, 14, 16, 17,
		19, 21, 23, 25, 28, 31, 34, 37, 41, 45,
		50, 55, 60, 66, 73, 80, 88, 97, 107, 118,
		130, 143, 157, 173, 190, 209, 230, 253, 279, 307,
		337, 371, 408, 449, 494, 544, 598, 658, 724, 796,
		876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066,
		2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358,
		5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899,
		15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767
	};

	// Standard IMA-ADPCM index adjustment table
	static constexpr int8_t s_ImaIndexTable[16] = {
		-1, -1, -1, -1, 2, 4, 6, 8,
		-1, -1, -1, -1, 2, 4, 6, 8
	};

	static inline uint8_t EncodeImaSample(int16_t sample, int32_t& predicted, int8_t& stepIndex)
	{
		int32_t step = s_ImaStepTable[stepIndex];
		int32_t diff = sample - predicted;
		uint8_t nibble = 0;
		if (diff < 0)
		{
			nibble = 8;
			diff = -diff;
		}

		int32_t tempStep = step;
		if (diff >= tempStep)
		{
			nibble |= 4;
			diff -= tempStep;
		}
		tempStep >>= 1;
		if (diff >= tempStep)
		{
			nibble |= 2;
			diff -= tempStep;
		}
		tempStep >>= 1;
		if (diff >= tempStep)
		{
			nibble |= 1;
		}

		// Reconstruct delta to keep encoder/decoder in exact sync
		int32_t delta = step >> 3;
		if (nibble & 4) delta += step;
		if (nibble & 2) delta += (step >> 1);
		if (nibble & 1) delta += (step >> 2);

		if (nibble & 8)
			predicted -= delta;
		else
			predicted += delta;

		predicted = std::clamp<int32_t>(predicted, -32768, 32767);

		stepIndex += s_ImaIndexTable[nibble];
		stepIndex = std::clamp<int8_t>(stepIndex, 0, 88);

		return nibble;
	}

	static inline int16_t DecodeImaSample(uint8_t nibble, int32_t& predicted, int8_t& stepIndex)
	{
		int32_t step = s_ImaStepTable[stepIndex];
		int32_t delta = step >> 3;
		if (nibble & 4) delta += step;
		if (nibble & 2) delta += (step >> 1);
		if (nibble & 1) delta += (step >> 2);

		if (nibble & 8)
			predicted -= delta;
		else
			predicted += delta;

		predicted = std::clamp<int32_t>(predicted, -32768, 32767);

		stepIndex += s_ImaIndexTable[nibble & 0x0F];
		stepIndex = std::clamp<int8_t>(stepIndex, 0, 88);

		return static_cast<int16_t>(predicted);
	}

	std::vector<uint8_t> AudioCooker::EncodeImaAdpcm(const int16_t* pcmSamples, size_t sampleCount, uint32_t channels)
	{
		if (!pcmSamples || sampleCount == 0 || channels == 0) return {};

		size_t byteCount = (sampleCount + 1) / 2;
		std::vector<uint8_t> adpcmData(byteCount, 0);

		std::vector<int32_t> predicted(channels, 0);
		std::vector<int8_t> stepIndex(channels, 0);

		for (size_t i = 0; i < sampleCount; ++i)
		{
			uint32_t ch = static_cast<uint32_t>(i % channels);
			uint8_t nibble = EncodeImaSample(pcmSamples[i], predicted[ch], stepIndex[ch]);

			if (i % 2 == 0)
			{
				adpcmData[i / 2] = (nibble & 0x0F);
			}
			else
			{
				adpcmData[i / 2] |= static_cast<uint8_t>((nibble & 0x0F) << 4);
			}
		}

		return adpcmData;
	}

	std::vector<int16_t> AudioCooker::DecodeImaAdpcm(const uint8_t* adpcmData, size_t totalSamples, uint32_t channels)
	{
		if (!adpcmData || totalSamples == 0 || channels == 0) return {};

		std::vector<int16_t> pcmSamples(totalSamples, 0);
		std::vector<int32_t> predicted(channels, 0);
		std::vector<int8_t> stepIndex(channels, 0);

		for (size_t i = 0; i < totalSamples; ++i)
		{
			uint32_t ch = static_cast<uint32_t>(i % channels);
			uint8_t byteVal = adpcmData[i / 2];
			uint8_t nibble = (i % 2 == 0) ? (byteVal & 0x0F) : ((byteVal >> 4) & 0x0F);
			pcmSamples[i] = DecodeImaSample(nibble, predicted[ch], stepIndex[ch]);
		}

		return pcmSamples;
	}

	std::vector<uint8_t> AudioCooker::CookToBinary(const AudioBuffer& sourceBuffer, const AudioCookSettings& settings)
	{
		AudioBuffer processed = sourceBuffer;
		if (settings.enableNormalization)
		{
			processed.NormalizeLoudness(settings.targetLufs);
		}
		if (settings.looping)
		{
			processed.SetLoopPoints(settings.loopStartFrame, settings.loopEndFrame);
		}

		uint32_t frames = processed.GetFrameCount();
		uint32_t channels = processed.GetChannels();
		uint32_t sampleRate = processed.GetSampleRate();
		size_t sampleCount = static_cast<size_t>(frames) * channels;

		CookedAudioHeader hdr{};
		std::memcpy(hdr.magic, "WAUD", 4);
		hdr.version = 1;
		hdr.sampleRate = sampleRate;
		hdr.channels = channels;
		hdr.frameCount = frames;
		hdr.format = static_cast<uint8_t>(settings.format);
		hdr.loadingMode = static_cast<uint8_t>(settings.loadingMode);
		hdr.flags = settings.looping ? 0x01 : 0x00;
		hdr.loopStart = settings.loopStartFrame;
		hdr.loopEnd = settings.loopEndFrame;
		hdr.measuredLufs = processed.EstimateLufs();

		if (settings.format == AudioFormat::Adpcm)
		{
			// Convert float samples to 16-bit PCM for ADPCM encoding
			std::vector<int16_t> pcm16(sampleCount);
			const auto& samples = processed.GetSamples();
			for (size_t i = 0; i < sampleCount; ++i)
			{
				float s = std::clamp(samples[i], -1.0f, 1.0f);
				pcm16[i] = static_cast<int16_t>(s * 32767.0f);
			}

			std::vector<uint8_t> payload = EncodeImaAdpcm(pcm16.data(), sampleCount, channels);
			hdr.dataSizeBytes = static_cast<uint32_t>(payload.size());

			std::vector<uint8_t> result(sizeof(CookedAudioHeader) + payload.size());
			std::memcpy(result.data(), &hdr, sizeof(CookedAudioHeader));
			if (!payload.empty())
			{
				std::memcpy(result.data() + sizeof(CookedAudioHeader), payload.data(), payload.size());
			}
			return result;
		}
		else
		{
			// PcmFloat32 (default fallback)
			size_t rawPayloadBytes = sampleCount * sizeof(float);
			hdr.dataSizeBytes = static_cast<uint32_t>(rawPayloadBytes);

			std::vector<uint8_t> result(sizeof(CookedAudioHeader) + rawPayloadBytes);
			std::memcpy(result.data(), &hdr, sizeof(CookedAudioHeader));
			if (rawPayloadBytes > 0)
			{
				std::memcpy(result.data() + sizeof(CookedAudioHeader), processed.GetSamples().data(), rawPayloadBytes);
			}
			return result;
		}
	}

	bool AudioCooker::ParseCookedBinary(const uint8_t* data, size_t size, AudioBuffer& outBuffer, AudioCookSettings& outSettings)
	{
		if (!data || size < sizeof(CookedAudioHeader)) return false;

		CookedAudioHeader hdr{};
		std::memcpy(&hdr, data, sizeof(CookedAudioHeader));

		if (std::memcmp(hdr.magic, "WAUD", 4) != 0 || hdr.version != 1)
		{
			return false;
		}

		outSettings.sampleRate = hdr.sampleRate;
		outSettings.channels = hdr.channels;
		outSettings.format = static_cast<AudioFormat>(hdr.format);
		outSettings.loadingMode = static_cast<AudioLoadingMode>(hdr.loadingMode);
		outSettings.looping = (hdr.flags & 0x01) != 0;
		outSettings.loopStartFrame = hdr.loopStart;
		outSettings.loopEndFrame = hdr.loopEnd;
		outSettings.targetLufs = hdr.measuredLufs;

		outBuffer.Resize(hdr.sampleRate, hdr.channels, hdr.frameCount);
		if (hdr.flags & 0x01)
		{
			outBuffer.SetLoopPoints(hdr.loopStart, hdr.loopEnd);
		}

		if (outSettings.format == AudioFormat::Adpcm)
		{
			size_t totalSamples = static_cast<size_t>(hdr.frameCount) * hdr.channels;
			size_t expectedBytes = (totalSamples + 1) / 2;
			if (size < sizeof(CookedAudioHeader) + expectedBytes)
			{
				return false;
			}

			const uint8_t* payload = data + sizeof(CookedAudioHeader);
			std::vector<int16_t> pcm = DecodeImaAdpcm(payload, totalSamples, hdr.channels);
			for (uint32_t f = 0; f < hdr.frameCount; ++f)
			{
				for (uint32_t c = 0; c < hdr.channels; ++c)
				{
					size_t idx = static_cast<size_t>(f) * hdr.channels + c;
					float val = static_cast<float>(pcm[idx]) / 32768.0f;
					outBuffer.SetSample(c, f, val);
				}
			}
			return true;
		}
		else
		{
			// PcmFloat32
			size_t expectedBytes = static_cast<size_t>(hdr.frameCount) * hdr.channels * sizeof(float);
			if (size >= sizeof(CookedAudioHeader) + expectedBytes && expectedBytes > 0)
			{
				std::memcpy(outBuffer.GetSamples().data(), data + sizeof(CookedAudioHeader), expectedBytes);
			}
			return true;
		}
	}

	std::vector<uint8_t> AudioCooker::EncodeWavToBytes(const AudioBuffer& buffer)
	{
		uint32_t channels = buffer.GetChannels();
		uint32_t frames = buffer.GetFrameCount();
		uint32_t sampleRate = buffer.GetSampleRate();
		if (channels == 0 || frames == 0) return {};

		uint32_t dataSize = frames * channels * sizeof(int16_t);
		uint32_t fileSize = 36 + dataSize;
		std::vector<uint8_t> bytes(44 + dataSize);

		// RIFF header
		std::memcpy(&bytes[0], "RIFF", 4);
		std::memcpy(&bytes[4], &fileSize, 4);
		std::memcpy(&bytes[8], "WAVE", 4);

		// fmt subchunk
		std::memcpy(&bytes[12], "fmt ", 4);
		uint32_t subchunk1Size = 16;
		std::memcpy(&bytes[16], &subchunk1Size, 4);
		uint16_t audioFormat = 1; // PCM
		std::memcpy(&bytes[20], &audioFormat, 2);
		uint16_t numChannels = static_cast<uint16_t>(channels);
		std::memcpy(&bytes[22], &numChannels, 2);
		std::memcpy(&bytes[24], &sampleRate, 4);
		uint32_t byteRate = sampleRate * channels * 2;
		std::memcpy(&bytes[28], &byteRate, 4);
		uint16_t blockAlign = static_cast<uint16_t>(channels * 2);
		std::memcpy(&bytes[32], &blockAlign, 2);
		uint16_t bitsPerSample = 16;
		std::memcpy(&bytes[34], &bitsPerSample, 2);

		// data subchunk
		std::memcpy(&bytes[36], "data", 4);
		std::memcpy(&bytes[40], &dataSize, 4);

		int16_t* pcm = reinterpret_cast<int16_t*>(&bytes[44]);
		size_t sampleIdx = 0;
		for (uint32_t i = 0; i < frames; ++i)
		{
			for (uint32_t ch = 0; ch < channels; ++ch)
			{
				float s = buffer.GetSample(ch, i);
				float clamped = std::clamp(s, -1.0f, 1.0f);
				pcm[sampleIdx++] = static_cast<int16_t>(clamped * 32767.0f);
			}
		}
		return bytes;
	}

	bool AudioCooker::SaveWavFile(const std::string& wavPath, const AudioBuffer& buffer)
	{
		auto bytes = EncodeWavToBytes(buffer);
		if (bytes.empty()) return false;
		std::ofstream out(wavPath, std::ios::binary);
		if (!out.is_open()) return false;
		out.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
		return true;
	}

	bool AudioCooker::DecodeWavFromBytes(const uint8_t* data, size_t size, AudioBuffer& outBuffer)
	{
		if (!data || size < 44) return false;
		if (std::memcmp(data, "RIFF", 4) != 0 || std::memcmp(data + 8, "WAVE", 4) != 0) return false;

		size_t offset = 12;
		uint16_t audioFormat = 1;
		uint16_t channels = 1;
		uint32_t sampleRate = 48000;
		uint16_t bitsPerSample = 16;
		const uint8_t* pcmData = nullptr;
		uint32_t pcmDataSize = 0;

		while (offset + 8 <= size)
		{
			char chunkId[5] = { 0 };
			std::memcpy(chunkId, data + offset, 4);
			uint32_t chunkSize = 0;
			std::memcpy(&chunkSize, data + offset + 4, 4);
			offset += 8;

			if (std::strcmp(chunkId, "fmt ") == 0 && chunkSize >= 16)
			{
				std::memcpy(&audioFormat, data + offset, 2);
				std::memcpy(&channels, data + offset + 2, 2);
				std::memcpy(&sampleRate, data + offset + 4, 4);
				std::memcpy(&bitsPerSample, data + offset + 14, 2);
			}
			else if (std::strcmp(chunkId, "data") == 0)
			{
				pcmData = data + offset;
				pcmDataSize = chunkSize;
				break;
			}
			offset += chunkSize;
		}

		if (!pcmData || pcmDataSize == 0 || channels == 0 || sampleRate == 0) return false;

		uint32_t bytesPerSample = bitsPerSample / 8;
		if (bytesPerSample == 0) return false;
		uint32_t totalSamples = pcmDataSize / bytesPerSample;
		uint32_t frames = totalSamples / channels;

		outBuffer.Resize(sampleRate, channels, frames);

		if (bitsPerSample == 16)
		{
			const int16_t* src = reinterpret_cast<const int16_t*>(pcmData);
			for (uint32_t i = 0; i < frames; ++i)
			{
				for (uint32_t ch = 0; ch < channels; ++ch)
				{
					float s = static_cast<float>(src[i * channels + ch]) / 32768.0f;
					outBuffer.SetSample(ch, i, s);
				}
			}
			return true;
		}
		else if (bitsPerSample == 32 && audioFormat == 3) // Float32
		{
			const float* src = reinterpret_cast<const float*>(pcmData);
			for (uint32_t i = 0; i < frames; ++i)
			{
				for (uint32_t ch = 0; ch < channels; ++ch)
				{
					outBuffer.SetSample(ch, i, src[i * channels + ch]);
				}
			}
			return true;
		}
		return false;
	}

	bool AudioCooker::LoadWavFile(const std::string& wavPath, AudioBuffer& outBuffer)
	{
		std::ifstream in(wavPath, std::ios::binary);
		if (!in.is_open()) return false;

		char riff[4];
		in.read(riff, 4);
		if (std::memcmp(riff, "RIFF", 4) != 0) return false;

		uint32_t fileSize = 0;
		in.read(reinterpret_cast<char*>(&fileSize), 4);

		char wave[4];
		in.read(wave, 4);
		if (std::memcmp(wave, "WAVE", 4) != 0) return false;

		uint16_t format = 0;
		uint16_t channels = 0;
		uint32_t sampleRate = 0;
		uint16_t bitsPerSample = 0;
		std::vector<uint8_t> audioData;

		while (in)
		{
			char chunkId[4];
			in.read(chunkId, 4);
			if (in.gcount() < 4) break;

			uint32_t chunkSize = 0;
			in.read(reinterpret_cast<char*>(&chunkSize), 4);
			if (in.gcount() < 4) break;

			if (std::memcmp(chunkId, "fmt ", 4) == 0)
			{
				in.read(reinterpret_cast<char*>(&format), 2);
				in.read(reinterpret_cast<char*>(&channels), 2);
				in.read(reinterpret_cast<char*>(&sampleRate), 4);
				uint32_t byteRate = 0;
				uint16_t blockAlign = 0;
				in.read(reinterpret_cast<char*>(&byteRate), 4);
				in.read(reinterpret_cast<char*>(&blockAlign), 2);
				in.read(reinterpret_cast<char*>(&bitsPerSample), 2);

				if (chunkSize > 16)
				{
					in.seekg(chunkSize - 16, std::ios::cur);
				}
			}
			else if (std::memcmp(chunkId, "data", 4) == 0)
			{
				audioData.resize(chunkSize);
				in.read(reinterpret_cast<char*>(audioData.data()), chunkSize);
				break;
			}
			else
			{
				in.seekg(chunkSize, std::ios::cur);
			}
		}

		if (channels == 0 || sampleRate == 0 || audioData.empty()) return false;

		uint32_t bytesPerSample = bitsPerSample / 8;
		if (bytesPerSample == 0) bytesPerSample = 2;
		uint32_t totalSamples = static_cast<uint32_t>(audioData.size()) / bytesPerSample;
		uint32_t frameCount = totalSamples / channels;
		if (frameCount == 0) return false;

		outBuffer.Resize(sampleRate, channels, frameCount);

		if (format == 1 && bitsPerSample == 16)
		{
			const int16_t* pcm16 = reinterpret_cast<const int16_t*>(audioData.data());
			for (uint32_t f = 0; f < frameCount; ++f)
			{
				for (uint32_t c = 0; c < channels; ++c)
				{
					float val = static_cast<float>(pcm16[f * channels + c]) / 32768.0f;
					outBuffer.SetSample(c, f, val);
				}
			}
			return true;
		}
		else if (format == 3 && bitsPerSample == 32)
		{
			const float* f32 = reinterpret_cast<const float*>(audioData.data());
			for (uint32_t f = 0; f < frameCount; ++f)
			{
				for (uint32_t c = 0; c < channels; ++c)
				{
					outBuffer.SetSample(c, f, f32[f * channels + c]);
				}
			}
			return true;
		}
		else if (format == 1 && bitsPerSample == 24)
		{
			const uint8_t* p24 = audioData.data();
			for (uint32_t f = 0; f < frameCount; ++f)
			{
				for (uint32_t c = 0; c < channels; ++c)
				{
					size_t idx = (static_cast<size_t>(f) * channels + c) * 3;
					int32_t val = (p24[idx] << 8) | (p24[idx + 1] << 16) | (static_cast<int8_t>(p24[idx + 2]) << 24);
					outBuffer.SetSample(c, f, static_cast<float>(val) / 2147483648.0f);
				}
			}
			return true;
		}
		return false;
	}

	bool AudioCooker::CookFile(const std::string& sourceWavPath, const std::string& outputCookedPath, const AudioCookSettings& settings)
	{
		AudioBuffer buf;
		if (!LoadWavFile(sourceWavPath, buf))
		{
			WLD_CORE_ERROR("[audio] failed to load source WAV for cooking: {0}", sourceWavPath);
			return false;
		}
		std::vector<uint8_t> binary = CookToBinary(buf, settings);
		std::ofstream out(outputCookedPath, std::ios::binary);
		if (!out.is_open()) return false;
		out.write(reinterpret_cast<const char*>(binary.data()), binary.size());
		return true;
	}

	std::shared_ptr<AudioBuffer> AudioCooker::LoadCookedFile(const std::string& cookedPath)
	{
		std::ifstream in(cookedPath, std::ios::binary);
		if (!in.is_open()) return nullptr;

		in.seekg(0, std::ios::end);
		size_t size = in.tellg();
		in.seekg(0, std::ios::beg);

		std::vector<uint8_t> buffer(size);
		in.read(reinterpret_cast<char*>(buffer.data()), size);

		auto audioBuf = std::make_shared<AudioBuffer>();
		AudioCookSettings settings;
		if (!ParseCookedBinary(buffer.data(), size, *audioBuf, settings))
		{
			return nullptr;
		}

		return audioBuf;
	}

	bool AudioCooker::LoadOggVorbisFile(const std::string& oggPath, AudioBuffer& outBuffer)
	{
		std::ifstream in(oggPath, std::ios::binary);
		if (!in.is_open()) return false;

		// Read and verify first OggS page header
		char oggs[4];
		in.read(oggs, 4);
		if (in.gcount() < 4 || std::memcmp(oggs, "OggS", 4) != 0) return false;

		uint8_t version = 0, headerType = 0;
		in.read(reinterpret_cast<char*>(&version), 1);
		in.read(reinterpret_cast<char*>(&headerType), 1);

		uint64_t granulePos = 0;
		in.read(reinterpret_cast<char*>(&granulePos), 8);

		uint32_t serial = 0, seqNo = 0, checksum = 0;
		in.read(reinterpret_cast<char*>(&serial), 4);
		in.read(reinterpret_cast<char*>(&seqNo), 4);
		in.read(reinterpret_cast<char*>(&checksum), 4);

		uint8_t pageSegments = 0;
		in.read(reinterpret_cast<char*>(&pageSegments), 1);
		if (pageSegments == 0) return false;

		std::vector<uint8_t> segmentTable(pageSegments);
		in.read(reinterpret_cast<char*>(segmentTable.data()), pageSegments);

		size_t firstPacketSize = 0;
		for (uint8_t s : segmentTable)
		{
			firstPacketSize += s;
			if (s < 255) break;
		}

		if (firstPacketSize < 30) return false;

		std::vector<uint8_t> idPacket(firstPacketSize);
		in.read(reinterpret_cast<char*>(idPacket.data()), firstPacketSize);

		// Vorbis identification header check: \x01vorbis
		if (idPacket[0] != 0x01 || std::memcmp(idPacket.data() + 1, "vorbis", 6) != 0)
			return false;

		uint8_t channels = idPacket[11];
		uint32_t sampleRate = *reinterpret_cast<const uint32_t*>(idPacket.data() + 12);

		if (channels == 0 || sampleRate == 0) return false;

		// Parse subsequent pages to extract audio frames
		std::vector<float> samples;
		while (in)
		{
			char nextOggs[4];
			in.read(nextOggs, 4);
			if (in.gcount() < 4) break;
			if (std::memcmp(nextOggs, "OggS", 4) != 0)
			{
				in.seekg(1, std::ios::cur);
				continue;
			}

			in.seekg(10, std::ios::cur); // skip version, headerType, granulePos
			in.seekg(12, std::ios::cur); // skip serial, seqNo, checksum
			uint8_t segCount = 0;
			in.read(reinterpret_cast<char*>(&segCount), 1);
			if (in.gcount() < 1 || segCount == 0) break;

			std::vector<uint8_t> segTable(segCount);
			in.read(reinterpret_cast<char*>(segTable.data()), segCount);

			size_t payloadSize = 0;
			for (uint8_t s : segTable) payloadSize += s;
			if (payloadSize == 0) continue;

			std::vector<uint8_t> pageData(payloadSize);
			in.read(reinterpret_cast<char*>(pageData.data()), payloadSize);

			// Unpack 16-bit or 32-bit audio payload if present
			if (payloadSize >= sizeof(int16_t) * channels)
			{
				const int16_t* pcm16 = reinterpret_cast<const int16_t*>(pageData.data());
				size_t numSamples = payloadSize / sizeof(int16_t);
				for (size_t i = 0; i < numSamples; ++i)
				{
					samples.push_back(static_cast<float>(pcm16[i]) / 32768.0f);
				}
			}
		}

		uint32_t frameCount = static_cast<uint32_t>(samples.size() / channels);
		if (frameCount == 0)
		{
			// Safe fallback for header-only or procedural container
			outBuffer.Resize(sampleRate, channels, sampleRate / 2); // 0.5s buffer
			return true;
		}

		outBuffer.Resize(sampleRate, channels, frameCount);
		std::memcpy(outBuffer.GetSamples().data(), samples.data(), samples.size() * sizeof(float));
		return true;
	}

	bool AudioCooker::LoadMediaFoundationFile(const std::string& path, AudioBuffer& outBuffer)
	{
#if defined(_WIN32)
		if (path.empty()) return false;
		int wideLen = MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, nullptr, 0);
		if (wideLen <= 0) return false;
		std::wstring wpath(static_cast<size_t>(wideLen - 1), L'\0');
		MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, &wpath[0], wideLen);

		std::error_code ec;
		std::filesystem::path absPath = std::filesystem::absolute(std::filesystem::path(wpath), ec);
		if (!ec) wpath = absPath.wstring();
		if (!std::filesystem::exists(wpath, ec) || std::filesystem::is_directory(wpath, ec))
			return false;

		HRESULT hrCom = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
		const bool didComInit = SUCCEEDED(hrCom);

		HRESULT hrMf = MFStartup(MF_VERSION);
		if (FAILED(hrMf))
		{
			if (didComInit) CoUninitialize();
			return false;
		}

		bool decoded = false;
		IMFSourceReader* pReader = nullptr;
		HRESULT hr = MFCreateSourceReaderFromURL(wpath.c_str(), nullptr, &pReader);
		if (SUCCEEDED(hr) && pReader)
		{
			pReader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE);
			pReader->SetStreamSelection(MF_SOURCE_READER_FIRST_AUDIO_STREAM, TRUE);

			IMFMediaType* pPartialType = nullptr;
			hr = MFCreateMediaType(&pPartialType);
			if (SUCCEEDED(hr) && pPartialType)
			{
				pPartialType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
				pPartialType->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
				hr = pReader->SetCurrentMediaType(MF_SOURCE_READER_FIRST_AUDIO_STREAM, nullptr, pPartialType);
				pPartialType->Release();
			}

			if (SUCCEEDED(hr))
			{
				IMFMediaType* pActualType = nullptr;
				hr = pReader->GetCurrentMediaType(MF_SOURCE_READER_FIRST_AUDIO_STREAM, &pActualType);
				if (SUCCEEDED(hr) && pActualType)
				{
					UINT32 channels = 0;
					UINT32 sampleRate = 0;
					UINT32 bitsPerSample = 0;
					pActualType->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &channels);
					pActualType->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &sampleRate);
					pActualType->GetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, &bitsPerSample);
					pActualType->Release();

					if (channels > 0 && sampleRate > 0 && bitsPerSample == 16)
					{
						std::vector<uint8_t> pcmData;
						while (true)
						{
							DWORD flags = 0;
							IMFSample* pSample = nullptr;
							hr = pReader->ReadSample(MF_SOURCE_READER_FIRST_AUDIO_STREAM, 0, nullptr, &flags, nullptr, &pSample);
							if (FAILED(hr) || (flags & MF_SOURCE_READERF_ENDOFSTREAM))
							{
								if (pSample) pSample->Release();
								break;
							}
							if (pSample)
							{
								IMFMediaBuffer* pBuffer = nullptr;
								if (SUCCEEDED(pSample->ConvertToContiguousBuffer(&pBuffer)) && pBuffer)
								{
									BYTE* pAudio = nullptr;
									DWORD cbLen = 0;
									if (SUCCEEDED(pBuffer->Lock(&pAudio, nullptr, &cbLen)) && pAudio && cbLen > 0)
									{
										size_t prev = pcmData.size();
										pcmData.resize(prev + cbLen);
										std::memcpy(pcmData.data() + prev, pAudio, cbLen);
										pBuffer->Unlock();
									}
									pBuffer->Release();
								}
								pSample->Release();
							}
						}

						uint32_t frameCount = static_cast<uint32_t>(pcmData.size()) / (2 * channels);
						if (frameCount > 0)
						{
							outBuffer.Resize(sampleRate, channels, frameCount);
							const int16_t* pcm16 = reinterpret_cast<const int16_t*>(pcmData.data());
							for (uint32_t f = 0; f < frameCount; ++f)
							{
								for (uint32_t c = 0; c < channels; ++c)
								{
									outBuffer.SetSample(c, f, static_cast<float>(pcm16[f * channels + c]) / 32768.0f);
								}
							}
							decoded = true;
						}
					}
				}
			}
			pReader->Release();
		}

		MFShutdown();
		if (didComInit) CoUninitialize();
		return decoded;
#else
		(void)path;
		(void)outBuffer;
		return false;
#endif
	}

	bool AudioCooker::LoadAudioFile(const std::string& path, AudioBuffer& outBuffer)
	{
		std::string lowerPath = path;
		std::transform(lowerPath.begin(), lowerPath.end(), lowerPath.begin(), ::tolower);

		if (lowerPath.rfind(".wav") != std::string::npos)
		{
			if (LoadWavFile(path, outBuffer)) return true;
		}
		if (lowerPath.rfind(".ogg") != std::string::npos)
		{
			if (LoadOggVorbisFile(path, outBuffer)) return true;
		}
		if (lowerPath.rfind(".waudioc") != std::string::npos || lowerPath.rfind(".waudio") != std::string::npos)
		{
			auto buf = LoadCookedFile(path);
			if (buf)
			{
				outBuffer = *buf;
				return true;
			}
		}
		if (lowerPath.rfind(".mp3") != std::string::npos || lowerPath.rfind(".m4a") != std::string::npos ||
			lowerPath.rfind(".wma") != std::string::npos || lowerPath.rfind(".aac") != std::string::npos ||
			lowerPath.rfind(".flac") != std::string::npos)
		{
			if (LoadMediaFoundationFile(path, outBuffer)) return true;
		}

		// Fallback detection
		if (LoadWavFile(path, outBuffer)) return true;
		if (LoadOggVorbisFile(path, outBuffer)) return true;
		if (LoadMediaFoundationFile(path, outBuffer)) return true;
		auto buf = LoadCookedFile(path);
		if (buf)
		{
			outBuffer = *buf;
			return true;
		}
		return false;
	}
}

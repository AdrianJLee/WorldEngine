#include "wldpch.h"
#include "World/Asset/WAnimationClipIO.h"
#include "World/Core/Application.h"
#include "World/Utils/Paths.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <utility>

namespace World::Asset
{
	namespace
	{
		inline void WriteU32(std::vector<uint8_t>& buf, uint32_t val)
		{
			const uint8_t* p = reinterpret_cast<const uint8_t*>(&val);
			buf.insert(buf.end(), p, p + 4);
		}

		inline void WriteU64(std::vector<uint8_t>& buf, uint64_t val)
		{
			const uint8_t* p = reinterpret_cast<const uint8_t*>(&val);
			buf.insert(buf.end(), p, p + 8);
		}

		inline void WriteF32(std::vector<uint8_t>& buf, float val)
		{
			const uint8_t* p = reinterpret_cast<const uint8_t*>(&val);
			buf.insert(buf.end(), p, p + 4);
		}

		inline void WriteVec3(std::vector<uint8_t>& buf, const glm::vec3& v)
		{
			WriteF32(buf, v.x);
			WriteF32(buf, v.y);
			WriteF32(buf, v.z);
		}

		inline void WriteQuat(std::vector<uint8_t>& buf, const glm::quat& q)
		{
			WriteF32(buf, q.x);
			WriteF32(buf, q.y);
			WriteF32(buf, q.z);
			WriteF32(buf, q.w);
		}

		inline void WriteStr(std::vector<uint8_t>& buf, const std::string& str)
		{
			WriteU32(buf, static_cast<uint32_t>(str.size()));
			buf.insert(buf.end(), str.begin(), str.end());
		}

		inline bool ReadU32(const uint8_t* bytes, size_t size, size_t& offset, uint32_t& out)
		{
			if (offset + 4 > size) return false;
			std::memcpy(&out, bytes + offset, 4);
			offset += 4;
			return true;
		}

		inline bool ReadU64(const uint8_t* bytes, size_t size, size_t& offset, uint64_t& out)
		{
			if (offset + 8 > size) return false;
			std::memcpy(&out, bytes + offset, 8);
			offset += 8;
			return true;
		}

		inline bool ReadF32(const uint8_t* bytes, size_t size, size_t& offset, float& out)
		{
			if (offset + 4 > size) return false;
			std::memcpy(&out, bytes + offset, 4);
			offset += 4;
			return true;
		}

		inline bool ReadVec3(const uint8_t* bytes, size_t size, size_t& offset, glm::vec3& out)
		{
			return ReadF32(bytes, size, offset, out.x) &&
			       ReadF32(bytes, size, offset, out.y) &&
			       ReadF32(bytes, size, offset, out.z);
		}

		inline bool ReadQuat(const uint8_t* bytes, size_t size, size_t& offset, glm::quat& out)
		{
			return ReadF32(bytes, size, offset, out.x) &&
			       ReadF32(bytes, size, offset, out.y) &&
			       ReadF32(bytes, size, offset, out.z) &&
			       ReadF32(bytes, size, offset, out.w);
		}

		inline bool ReadStr(const uint8_t* bytes, size_t size, size_t& offset, std::string& out)
		{
			uint32_t len = 0;
			if (!ReadU32(bytes, size, offset, len)) return false;
			if (offset + len > size) return false;
			out.assign(reinterpret_cast<const char*>(bytes + offset), len);
			offset += len;
			return true;
		}

		inline void WriteU16(std::vector<uint8_t>& buf, uint16_t val)
		{
			const uint8_t* p = reinterpret_cast<const uint8_t*>(&val);
			buf.insert(buf.end(), p, p + 2);
		}

		inline void WriteBytes(std::vector<uint8_t>& buf, const void* data, size_t count)
		{
			const auto* p = static_cast<const uint8_t*>(data);
			buf.insert(buf.end(), p, p + count);
		}

		inline bool ReadU16(const uint8_t* bytes, size_t size, size_t& offset, uint16_t& out)
		{
			if (offset + 2 > size) return false;
			std::memcpy(&out, bytes + offset, 2);
			offset += 2;
			return true;
		}

		inline bool ReadBytes(const uint8_t* bytes, size_t size, size_t& offset, void* out, size_t count)
		{
			if (offset + count > size) return false;
			std::memcpy(out, bytes + offset, count);
			offset += count;
			return true;
		}

		constexpr float kPosErrorThreshold = 0.00015f;
		constexpr float kScaleErrorThreshold = 0.00015f;
		constexpr float kRotAngleErrorThreshold = 0.0004f;
		constexpr float kInvSqrt2 = 0.70710678118654752440f;
		constexpr float kQuat15Scale = 32766.0f;

		inline glm::quat SafeNormalizeQuat(const glm::quat& q)
		{
			const float lenSq = q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w;
			if (!std::isfinite(lenSq) || lenSq <= 1e-12f)
				return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
			return q * (1.0f / std::sqrt(lenSq));
		}

		inline float QuatAngularDistance(const glm::quat& a, const glm::quat& b)
		{
			const float dotAbs = std::min(1.0f, std::fabs(glm::dot(a, b)));
			return 2.0f * std::acos(dotAbs);
		}

		std::vector<AnimationKeyVec3> DecimateVec3Keys(const std::vector<AnimationKeyVec3>& src, float tolerance)
		{
			if (src.size() <= 1u)
				return src;

			std::vector<AnimationKeyVec3> keys = src;
			if (!std::is_sorted(keys.begin(), keys.end(),
				[](const AnimationKeyVec3& a, const AnimationKeyVec3& b) { return a.Time < b.Time; }))
			{
				std::stable_sort(keys.begin(), keys.end(),
					[](const AnimationKeyVec3& a, const AnimationKeyVec3& b) { return a.Time < b.Time; });
			}

			bool allConstant = true;
			for (size_t i = 1; i < keys.size(); ++i)
			{
				if (glm::length(keys[i].Value - keys[0].Value) > tolerance)
				{
					allConstant = false;
					break;
				}
			}
			if (allConstant)
				return { keys.front() };

			std::vector<uint8_t> keep(keys.size(), 0u);
			keep.front() = 1u;
			keep.back() = 1u;

			std::vector<std::pair<size_t, size_t>> stack;
			stack.reserve(64);
			stack.emplace_back(0u, keys.size() - 1u);

			while (!stack.empty())
			{
				const auto [startIdx, endIdx] = stack.back();
				stack.pop_back();
				if (endIdx <= startIdx + 1u)
					continue;

				const float span = keys[endIdx].Time - keys[startIdx].Time;
				size_t bestIdx = startIdx;
				float bestErr = -1.0f;

				for (size_t i = startIdx + 1u; i < endIdx; ++i)
				{
					float err = 0.0f;
					if (span <= 1e-6f)
					{
						err = std::max(
							glm::length(keys[i].Value - keys[startIdx].Value),
							glm::length(keys[i].Value - keys[endIdx].Value));
					}
					else
					{
						const float alpha = std::clamp((keys[i].Time - keys[startIdx].Time) / span, 0.0f, 1.0f);
						const glm::vec3 interp = glm::mix(keys[startIdx].Value, keys[endIdx].Value, alpha);
						err = glm::length(keys[i].Value - interp);
					}
					if (err > bestErr)
					{
						bestErr = err;
						bestIdx = i;
					}
				}

				if (bestErr > tolerance)
				{
					keep[bestIdx] = 1u;
					stack.emplace_back(startIdx, bestIdx);
					stack.emplace_back(bestIdx, endIdx);
				}
			}

			std::vector<AnimationKeyVec3> out;
			out.reserve(keys.size());
			for (size_t i = 0; i < keys.size(); ++i)
			{
				if (keep[i] != 0u)
					out.push_back(keys[i]);
			}
			return out;
		}

		std::vector<AnimationKeyQuat> DecimateQuatKeys(const std::vector<AnimationKeyQuat>& src, float angleToleranceRad)
		{
			if (src.empty())
				return {};

			std::vector<AnimationKeyQuat> keys = src;
			for (auto& k : keys)
				k.Value = SafeNormalizeQuat(k.Value);

			if (keys.size() == 1u)
				return keys;

			if (!std::is_sorted(keys.begin(), keys.end(),
				[](const AnimationKeyQuat& a, const AnimationKeyQuat& b) { return a.Time < b.Time; }))
			{
				std::stable_sort(keys.begin(), keys.end(),
					[](const AnimationKeyQuat& a, const AnimationKeyQuat& b) { return a.Time < b.Time; });
			}

			bool allConstant = true;
			for (size_t i = 1; i < keys.size(); ++i)
			{
				if (QuatAngularDistance(keys[0].Value, keys[i].Value) > angleToleranceRad)
				{
					allConstant = false;
					break;
				}
			}
			if (allConstant)
				return { keys.front() };

			std::vector<uint8_t> keep(keys.size(), 0u);
			keep.front() = 1u;
			keep.back() = 1u;

			std::vector<std::pair<size_t, size_t>> stack;
			stack.reserve(64);
			stack.emplace_back(0u, keys.size() - 1u);

			while (!stack.empty())
			{
				const auto [startIdx, endIdx] = stack.back();
				stack.pop_back();
				if (endIdx <= startIdx + 1u)
					continue;

				const float span = keys[endIdx].Time - keys[startIdx].Time;
				size_t bestIdx = startIdx;
				float bestErr = -1.0f;

				for (size_t i = startIdx + 1u; i < endIdx; ++i)
				{
					float err = 0.0f;
					if (span <= 1e-6f)
					{
						err = std::max(
							QuatAngularDistance(keys[i].Value, keys[startIdx].Value),
							QuatAngularDistance(keys[i].Value, keys[endIdx].Value));
					}
					else
					{
						const float alpha = std::clamp((keys[i].Time - keys[startIdx].Time) / span, 0.0f, 1.0f);
						const glm::quat interp = SafeNormalizeQuat(glm::slerp(keys[startIdx].Value, keys[endIdx].Value, alpha));
						err = QuatAngularDistance(keys[i].Value, interp);
					}
					if (err > bestErr)
					{
						bestErr = err;
						bestIdx = i;
					}
				}

				if (bestErr > angleToleranceRad)
				{
					keep[bestIdx] = 1u;
					stack.emplace_back(startIdx, bestIdx);
					stack.emplace_back(bestIdx, endIdx);
				}
			}

			std::vector<AnimationKeyQuat> out;
			out.reserve(keys.size());
			for (size_t i = 0; i < keys.size(); ++i)
			{
				if (keep[i] != 0u)
					out.push_back(keys[i]);
			}
			return out;
		}

		void PackSmallestThreeQuat(const glm::quat& qIn, uint8_t outBytes[6])
		{
			const glm::quat q = SafeNormalizeQuat(qIn);
			float comps[4] = { q.x, q.y, q.z, q.w };
			uint32_t maxIdx = 0u;
			float maxAbs = std::fabs(comps[0]);
			for (uint32_t i = 1u; i < 4u; ++i)
			{
				const float a = std::fabs(comps[i]);
				if (a > maxAbs)
				{
					maxAbs = a;
					maxIdx = i;
				}
			}
			if (comps[maxIdx] < 0.0f)
			{
				for (float& c : comps)
					c = -c;
			}

			float rem[3] = { 0.0f, 0.0f, 0.0f };
			int rIdx = 0;
			for (uint32_t i = 0u; i < 4u; ++i)
			{
				if (i != maxIdx)
					rem[rIdx++] = comps[i];
			}

			uint64_t qVal[3] = { 0ull, 0ull, 0ull };
			for (int k = 0; k < 3; ++k)
			{
				const float norm = std::clamp((rem[k] + kInvSqrt2) / (2.0f * kInvSqrt2), 0.0f, 1.0f);
				const long long qInt = std::llround(norm * kQuat15Scale);
				qVal[k] = static_cast<uint64_t>(std::clamp<long long>(qInt, 0ll, 32766ll));
			}

			const uint64_t packed = (static_cast<uint64_t>(maxIdx) & 0x3ull)
				| ((qVal[0] & 0x7FFFull) << 2)
				| ((qVal[1] & 0x7FFFull) << 17)
				| ((qVal[2] & 0x7FFFull) << 32);

			for (int b = 0; b < 6; ++b)
				outBytes[b] = static_cast<uint8_t>((packed >> (b * 8)) & 0xFFull);
		}

		glm::quat UnpackSmallestThreeQuat(const uint8_t inBytes[6])
		{
			uint64_t packed = 0ull;
			for (int b = 0; b < 6; ++b)
				packed |= (static_cast<uint64_t>(inBytes[b]) << (b * 8));

			const uint32_t maxIdx = static_cast<uint32_t>(packed & 0x3ull);
			const uint32_t qVal[3] = {
				static_cast<uint32_t>((packed >> 2) & 0x7FFFull),
				static_cast<uint32_t>((packed >> 17) & 0x7FFFull),
				static_cast<uint32_t>((packed >> 32) & 0x7FFFull),
			};

			float rem[3] = { 0.0f, 0.0f, 0.0f };
			for (int k = 0; k < 3; ++k)
			{
				const float norm = std::clamp(static_cast<float>(qVal[k]) / kQuat15Scale, 0.0f, 1.0f);
				rem[k] = (norm * 2.0f - 1.0f) * kInvSqrt2;
			}

			const float sumSq = rem[0] * rem[0] + rem[1] * rem[1] + rem[2] * rem[2];
			const float largest = std::sqrt(std::max(0.0f, 1.0f - sumSq));

			float comps[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
			int rIdx = 0;
			for (uint32_t i = 0u; i < 4u; ++i)
				comps[i] = (i == maxIdx) ? largest : rem[rIdx++];

			return SafeNormalizeQuat(glm::quat(comps[3], comps[0], comps[1], comps[2]));
		}

		void WriteVec3TrackV2(std::vector<uint8_t>& buf, const std::vector<AnimationKeyVec3>& keys, float tolerance)
		{
			const std::vector<AnimationKeyVec3> dec = DecimateVec3Keys(keys, tolerance);
			const uint32_t count = static_cast<uint32_t>(dec.size());
			WriteU32(buf, count);
			if (count == 0u)
				return;
			if (count == 1u)
			{
				WriteF32(buf, dec[0].Time);
				WriteVec3(buf, dec[0].Value);
				return;
			}

			const float timeMin = dec.front().Time;
			const float timeRange = std::max(0.0f, dec.back().Time - timeMin);
			glm::vec3 minVal = dec[0].Value;
			glm::vec3 maxVal = dec[0].Value;
			for (size_t i = 1; i < dec.size(); ++i)
			{
				minVal = glm::min(minVal, dec[i].Value);
				maxVal = glm::max(maxVal, dec[i].Value);
			}
			const glm::vec3 rangeVal = glm::max(maxVal - minVal, glm::vec3(0.0f));

			WriteF32(buf, timeMin);
			WriteF32(buf, timeRange);
			WriteVec3(buf, minVal);
			WriteVec3(buf, rangeVal);

			for (const AnimationKeyVec3& k : dec)
			{
				const float nt = (timeRange > 1e-6f) ? std::clamp((k.Time - timeMin) / timeRange, 0.0f, 1.0f) : 0.0f;
				const uint16_t qTime = static_cast<uint16_t>(std::clamp<long long>(std::llround(nt * 65535.0f), 0ll, 65535ll));
				WriteU16(buf, qTime);
				for (int c = 0; c < 3; ++c)
				{
					const float nv = (rangeVal[c] > 1e-8f) ? std::clamp((k.Value[c] - minVal[c]) / rangeVal[c], 0.0f, 1.0f) : 0.0f;
					const uint16_t qv = static_cast<uint16_t>(std::clamp<long long>(std::llround(nv * 65535.0f), 0ll, 65535ll));
					WriteU16(buf, qv);
				}
			}
		}

		bool ReadVec3TrackV2(const uint8_t* bytes, size_t size, size_t& offset, std::vector<AnimationKeyVec3>& outKeys)
		{
			uint32_t count = 0u;
			if (!ReadU32(bytes, size, offset, count))
				return false;
			if (count == 0u)
			{
				outKeys.clear();
				return true;
			}
			if (count == 1u)
			{
				if (offset + 16u > size)
					return false;
				outKeys.resize(1u);
				if (!ReadF32(bytes, size, offset, outKeys[0].Time) || !ReadVec3(bytes, size, offset, outKeys[0].Value))
					return false;
				return std::isfinite(outKeys[0].Time) && std::isfinite(outKeys[0].Value.x)
					&& std::isfinite(outKeys[0].Value.y) && std::isfinite(outKeys[0].Value.z);
			}
			if (static_cast<uint64_t>(count) * 8ull + 32ull > size - offset)
				return false;

			float timeMin = 0.0f;
			float timeRange = 0.0f;
			glm::vec3 minVal { 0.0f };
			glm::vec3 rangeVal { 0.0f };
			if (!ReadF32(bytes, size, offset, timeMin) || !ReadF32(bytes, size, offset, timeRange)
				|| !ReadVec3(bytes, size, offset, minVal) || !ReadVec3(bytes, size, offset, rangeVal))
				return false;
			if (!std::isfinite(timeMin) || !std::isfinite(timeRange) || timeRange < 0.0f
				|| !std::isfinite(minVal.x) || !std::isfinite(minVal.y) || !std::isfinite(minVal.z)
				|| !std::isfinite(rangeVal.x) || !std::isfinite(rangeVal.y) || !std::isfinite(rangeVal.z)
				|| rangeVal.x < 0.0f || rangeVal.y < 0.0f || rangeVal.z < 0.0f)
				return false;

			outKeys.resize(count);
			for (uint32_t i = 0u; i < count; ++i)
			{
				uint16_t qt = 0u, qx = 0u, qy = 0u, qz = 0u;
				if (!ReadU16(bytes, size, offset, qt) || !ReadU16(bytes, size, offset, qx)
					|| !ReadU16(bytes, size, offset, qy) || !ReadU16(bytes, size, offset, qz))
					return false;
				outKeys[i].Time = timeMin + (static_cast<float>(qt) / 65535.0f) * timeRange;
				outKeys[i].Value.x = minVal.x + (static_cast<float>(qx) / 65535.0f) * rangeVal.x;
				outKeys[i].Value.y = minVal.y + (static_cast<float>(qy) / 65535.0f) * rangeVal.y;
				outKeys[i].Value.z = minVal.z + (static_cast<float>(qz) / 65535.0f) * rangeVal.z;
			}
			return true;
		}

		void WriteQuatTrackV2(std::vector<uint8_t>& buf, const std::vector<AnimationKeyQuat>& keys, float angleToleranceRad)
		{
			const std::vector<AnimationKeyQuat> dec = DecimateQuatKeys(keys, angleToleranceRad);
			const uint32_t count = static_cast<uint32_t>(dec.size());
			WriteU32(buf, count);
			if (count == 0u)
				return;
			if (count == 1u)
			{
				WriteF32(buf, dec[0].Time);
				uint8_t packed[6] = {};
				PackSmallestThreeQuat(dec[0].Value, packed);
				WriteBytes(buf, packed, sizeof(packed));
				return;
			}

			const float timeMin = dec.front().Time;
			const float timeRange = std::max(0.0f, dec.back().Time - timeMin);
			WriteF32(buf, timeMin);
			WriteF32(buf, timeRange);

			for (const AnimationKeyQuat& k : dec)
			{
				const float nt = (timeRange > 1e-6f) ? std::clamp((k.Time - timeMin) / timeRange, 0.0f, 1.0f) : 0.0f;
				const uint16_t qTime = static_cast<uint16_t>(std::clamp<long long>(std::llround(nt * 65535.0f), 0ll, 65535ll));
				WriteU16(buf, qTime);
				uint8_t packed[6] = {};
				PackSmallestThreeQuat(k.Value, packed);
				WriteBytes(buf, packed, sizeof(packed));
			}
		}

		bool ReadQuatTrackV2(const uint8_t* bytes, size_t size, size_t& offset, std::vector<AnimationKeyQuat>& outKeys)
		{
			uint32_t count = 0u;
			if (!ReadU32(bytes, size, offset, count))
				return false;
			if (count == 0u)
			{
				outKeys.clear();
				return true;
			}
			if (count == 1u)
			{
				if (offset + 10u > size)
					return false;
				outKeys.resize(1u);
				uint8_t packed[6] = {};
				if (!ReadF32(bytes, size, offset, outKeys[0].Time) || !ReadBytes(bytes, size, offset, packed, sizeof(packed)))
					return false;
				if (!std::isfinite(outKeys[0].Time))
					return false;
				outKeys[0].Value = UnpackSmallestThreeQuat(packed);
				return true;
			}
			if (static_cast<uint64_t>(count) * 8ull + 8ull > size - offset)
				return false;

			float timeMin = 0.0f;
			float timeRange = 0.0f;
			if (!ReadF32(bytes, size, offset, timeMin) || !ReadF32(bytes, size, offset, timeRange))
				return false;
			if (!std::isfinite(timeMin) || !std::isfinite(timeRange) || timeRange < 0.0f)
				return false;

			outKeys.resize(count);
			for (uint32_t i = 0u; i < count; ++i)
			{
				uint16_t qt = 0u;
				uint8_t packed[6] = {};
				if (!ReadU16(bytes, size, offset, qt) || !ReadBytes(bytes, size, offset, packed, sizeof(packed)))
					return false;
				outKeys[i].Time = timeMin + (static_cast<float>(qt) / 65535.0f) * timeRange;
				outKeys[i].Value = UnpackSmallestThreeQuat(packed);
			}
			return true;
		}

		bool ResolveAssetBytes(const std::string& path, std::vector<uint8_t>& bytes, std::string* error)
		{
			if (path.empty())
			{
				if (error) *error = "path is empty";
				return false;
			}

			std::filesystem::path direct(path);
			if (std::filesystem::exists(direct) && !std::filesystem::is_directory(direct))
			{
				std::ifstream file(direct, std::ios::binary);
				if (file)
				{
					bytes.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
					if (!bytes.empty())
					{
						if (error) error->clear();
						return true;
					}
				}
			}

			if (Application::HasInstance())
			{
				std::error_code vfsError;
				if (Application::Get().GetContext().Vfs().Read(path, bytes, vfsError) && !bytes.empty())
				{
					if (error) error->clear();
					return true;
				}
			}

			std::string norm = path;
			for (char& ch : norm)
			{
				if (ch == '\\')
					ch = '/';
			}
			std::string engineSubpath;
			if (norm.rfind("engine/content/", 0) == 0 || norm.rfind("Engine/content/", 0) == 0)
				engineSubpath = norm.substr(15);
			else if (norm.rfind("engine/", 0) == 0 || norm.rfind("Engine/", 0) == 0)
				engineSubpath = norm.substr(7);

			const std::filesystem::path candidates[] = {
				engineSubpath.empty() ? (World::Paths::AssetRoot() / path)
					: (World::Paths::EngineContentRoot() / engineSubpath),
			};

			for (const std::filesystem::path& candidate : candidates)
			{
				std::ifstream file(candidate, std::ios::binary);
				if (!file)
					continue;
				bytes.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
				if (bytes.empty())
					continue;
				if (error) error->clear();
				return true;
			}

			if (error) *error = "cannot open '" + path + "'";
			return false;
		}
	}

	glm::vec3 AnimationChannel::SamplePosition(float time, const glm::vec3& fallback) const
	{
		if (PositionKeys.empty())
			return fallback;
		if (PositionKeys.size() == 1 || time <= PositionKeys.front().Time)
			return PositionKeys.front().Value;
		if (time >= PositionKeys.back().Time)
			return PositionKeys.back().Value;

		auto it = std::upper_bound(PositionKeys.begin(), PositionKeys.end(), time,
			[](float val, const AnimationKeyVec3& k) { return val < k.Time; });
		if (it == PositionKeys.end())
			return PositionKeys.back().Value;
		if (it == PositionKeys.begin())
			return PositionKeys.front().Value;

		const auto prev = it - 1;
		const float range = it->Time - prev->Time;
		const float alpha = (range > 1e-6f) ? std::clamp((time - prev->Time) / range, 0.0f, 1.0f) : 0.0f;
		return glm::mix(prev->Value, it->Value, alpha);
	}

	glm::quat AnimationChannel::SampleRotation(float time, const glm::quat& fallback) const
	{
		if (RotationKeys.empty())
			return fallback;
		if (RotationKeys.size() == 1 || time <= RotationKeys.front().Time)
			return glm::normalize(RotationKeys.front().Value);
		if (time >= RotationKeys.back().Time)
			return glm::normalize(RotationKeys.back().Value);

		auto it = std::upper_bound(RotationKeys.begin(), RotationKeys.end(), time,
			[](float val, const AnimationKeyQuat& k) { return val < k.Time; });
		if (it == RotationKeys.end())
			return glm::normalize(RotationKeys.back().Value);
		if (it == RotationKeys.begin())
			return glm::normalize(RotationKeys.front().Value);

		const auto prev = it - 1;
		const float range = it->Time - prev->Time;
		const float alpha = (range > 1e-6f) ? std::clamp((time - prev->Time) / range, 0.0f, 1.0f) : 0.0f;
		return glm::normalize(glm::slerp(glm::normalize(prev->Value), glm::normalize(it->Value), alpha));
	}

	glm::vec3 AnimationChannel::SampleScale(float time, const glm::vec3& fallback) const
	{
		if (ScaleKeys.empty())
			return fallback;
		if (ScaleKeys.size() == 1 || time <= ScaleKeys.front().Time)
			return ScaleKeys.front().Value;
		if (time >= ScaleKeys.back().Time)
			return ScaleKeys.back().Value;

		auto it = std::upper_bound(ScaleKeys.begin(), ScaleKeys.end(), time,
			[](float val, const AnimationKeyVec3& k) { return val < k.Time; });
		if (it == ScaleKeys.end())
			return ScaleKeys.back().Value;
		if (it == ScaleKeys.begin())
			return ScaleKeys.front().Value;

		const auto prev = it - 1;
		const float range = it->Time - prev->Time;
		const float alpha = (range > 1e-6f) ? std::clamp((time - prev->Time) / range, 0.0f, 1.0f) : 0.0f;
		return glm::mix(prev->Value, it->Value, alpha);
	}

	const AnimationChannel* WAnimationClipData::FindChannel(NameId boneName) const
	{
		if (!boneName.IsValid())
			return nullptr;
		for (const auto& ch : Channels)
		{
			if (ch.BoneName == boneName)
				return &ch;
		}
		return nullptr;
	}

	const AnimationChannel* WAnimationClipData::FindChannel(const std::string& boneName) const
	{
		for (const auto& ch : Channels)
		{
			if (ch.BoneNameStr == boneName)
				return &ch;
		}
		const NameId nid = StringPool::Get().InternName(boneName);
		return FindChannel(nid);
	}

	namespace WAnimationClipIO
	{
		std::vector<uint8_t> Serialize(const WAnimationClipData& data, bool compress)
		{
			std::vector<uint8_t> bytes;
			bytes.reserve(128 + data.Channels.size() * (compress ? 64 : 256) + data.Events.size() * 32);

			const uint32_t version = compress ? kFormatVersion : kMinSupportedVersion;
			WriteU32(bytes, kMagic);
			WriteU32(bytes, version);
			WriteU64(bytes, data.Identity.Value);
			WriteF32(bytes, data.Duration);
			WriteF32(bytes, data.SampleRate);

			uint32_t flags = 0;
			if (data.Loop) flags |= 0x1;
			if (data.HasRootMotion) flags |= 0x2;
			WriteU32(bytes, flags);

			const std::string skelPath = data.SkeletonPath.empty()
				? StringPool::Get().PathOf(data.Skeleton.Path) : data.SkeletonPath;
			WriteStr(bytes, skelPath);
			WriteStr(bytes, data.Name);

			WriteU32(bytes, static_cast<uint32_t>(data.Channels.size()));
			WriteU32(bytes, static_cast<uint32_t>(data.Events.size()));
			WriteU32(bytes, static_cast<uint32_t>(data.RootTranslation.size()));
			WriteU32(bytes, static_cast<uint32_t>(data.RootRotation.size()));

			for (const auto& k : data.RootTranslation)
			{
				WriteF32(bytes, k.Time);
				WriteVec3(bytes, k.Value);
			}

			for (const auto& k : data.RootRotation)
			{
				WriteF32(bytes, k.Time);
				WriteQuat(bytes, k.Value);
			}

			for (const auto& ch : data.Channels)
			{
				const std::string boneName = ch.BoneNameStr.empty()
					? StringPool::Get().NameOf(ch.BoneName) : ch.BoneNameStr;
				WriteStr(bytes, boneName);

				if (compress)
				{
					WriteVec3TrackV2(bytes, ch.PositionKeys, kPosErrorThreshold);
					WriteQuatTrackV2(bytes, ch.RotationKeys, kRotAngleErrorThreshold);
					WriteVec3TrackV2(bytes, ch.ScaleKeys, kScaleErrorThreshold);
				}
				else
				{
					WriteU32(bytes, static_cast<uint32_t>(ch.PositionKeys.size()));
					for (const auto& k : ch.PositionKeys)
					{
						WriteF32(bytes, k.Time);
						WriteVec3(bytes, k.Value);
					}

					WriteU32(bytes, static_cast<uint32_t>(ch.RotationKeys.size()));
					for (const auto& k : ch.RotationKeys)
					{
						WriteF32(bytes, k.Time);
						WriteQuat(bytes, k.Value);
					}

					WriteU32(bytes, static_cast<uint32_t>(ch.ScaleKeys.size()));
					for (const auto& k : ch.ScaleKeys)
					{
						WriteF32(bytes, k.Time);
						WriteVec3(bytes, k.Value);
					}
				}
			}

			for (const auto& ev : data.Events)
			{
				WriteF32(bytes, ev.Time);
				const std::string evName = ev.NameStr.empty()
					? StringPool::Get().NameOf(ev.Name) : ev.NameStr;
				WriteStr(bytes, evName);
				WriteStr(bytes, ev.Payload);
			}

			if (!data.NotifyStates.empty() || !data.SyncMarkers.empty())
			{
				constexpr uint32_t kNotifyMagic = 0x5946544Eu; // 'NTFY'
				WriteU32(bytes, kNotifyMagic);
				WriteU32(bytes, static_cast<uint32_t>(data.NotifyStates.size()));
				for (const auto& ns : data.NotifyStates)
				{
					WriteF32(bytes, ns.StartTime);
					WriteF32(bytes, ns.EndTime);
					const std::string nsName = ns.NameStr.empty()
						? StringPool::Get().NameOf(ns.Name) : ns.NameStr;
					WriteStr(bytes, nsName);
					WriteStr(bytes, ns.Payload);
				}
				WriteU32(bytes, static_cast<uint32_t>(data.SyncMarkers.size()));
				for (const auto& mk : data.SyncMarkers)
				{
					WriteF32(bytes, mk.Time);
					const std::string mkName = mk.NameStr.empty()
						? StringPool::Get().NameOf(mk.Name) : mk.NameStr;
					WriteStr(bytes, mkName);
				}
			}

			return bytes;
		}

		using ChannelRanges = std::vector<std::pair<size_t, size_t>>;

		static bool ParseClip(const uint8_t* bytes, size_t size, WAnimationClipData& out,
			std::string* error, ChannelRanges* ranges)
		{
			if (!bytes || size < 32)
			{
				if (error) *error = "buffer too small for WAnimationClip";
				return false;
			}

			size_t offset = 0;
			uint32_t magic = 0;
			if (!ReadU32(bytes, size, offset, magic) || magic != kMagic)
			{
				if (error) *error = "invalid WAnimationClip magic";
				return false;
			}

			uint32_t version = 0;
			if (!ReadU32(bytes, size, offset, version) || version < kMinSupportedVersion || version > kFormatVersion)
			{
				if (error) *error = "unsupported WAnimationClip version";
				return false;
			}

			out = WAnimationClipData{};

			uint64_t idVal = 0;
			if (!ReadU64(bytes, size, offset, idVal)) return false;
			out.Identity = AssetId { idVal };

			if (!ReadF32(bytes, size, offset, out.Duration)) return false;
			if (!ReadF32(bytes, size, offset, out.SampleRate)) return false;

			uint32_t flags = 0;
			if (!ReadU32(bytes, size, offset, flags)) return false;
			out.Loop = (flags & 0x1) != 0;
			out.HasRootMotion = (flags & 0x2) != 0;

			if (!ReadStr(bytes, size, offset, out.SkeletonPath)) return false;
			out.Skeleton = AssetRef::FromPath(out.SkeletonPath);
			if (!ReadStr(bytes, size, offset, out.Name)) return false;

			uint32_t channelCount = 0;
			uint32_t eventCount = 0;
			uint32_t rootPosCount = 0;
			uint32_t rootRotCount = 0;
			if (!ReadU32(bytes, size, offset, channelCount)) return false;
			if (!ReadU32(bytes, size, offset, eventCount)) return false;
			if (!ReadU32(bytes, size, offset, rootPosCount)) return false;
			if (!ReadU32(bytes, size, offset, rootRotCount)) return false;

			if (static_cast<uint64_t>(rootPosCount) * 16ull > size - offset) return false;
			out.RootTranslation.resize(rootPosCount);
			for (uint32_t i = 0; i < rootPosCount; ++i)
			{
				if (!ReadF32(bytes, size, offset, out.RootTranslation[i].Time)) return false;
				if (!ReadVec3(bytes, size, offset, out.RootTranslation[i].Value)) return false;
			}

			if (static_cast<uint64_t>(rootRotCount) * 20ull > size - offset) return false;
			out.RootRotation.resize(rootRotCount);
			for (uint32_t i = 0; i < rootRotCount; ++i)
			{
				if (!ReadF32(bytes, size, offset, out.RootRotation[i].Time)) return false;
				if (!ReadQuat(bytes, size, offset, out.RootRotation[i].Value)) return false;
			}

			if (static_cast<uint64_t>(channelCount) * 16ull > size - offset) return false;
			out.Channels.resize(channelCount);
			for (uint32_t i = 0; i < channelCount; ++i)
			{
				const auto channelStart = offset;
				AnimationChannel& ch = out.Channels[i];
				if (!ReadStr(bytes, size, offset, ch.BoneNameStr)) return false;
				ch.BoneName = StringPool::Get().InternName(ch.BoneNameStr);

				if (version == 2u)
				{
					if (!ReadVec3TrackV2(bytes, size, offset, ch.PositionKeys)) return false;
					if (!ReadQuatTrackV2(bytes, size, offset, ch.RotationKeys)) return false;
					if (!ReadVec3TrackV2(bytes, size, offset, ch.ScaleKeys)) return false;
				}
				else
				{
					uint32_t posCount = 0;
					if (!ReadU32(bytes, size, offset, posCount)) return false;
					if (static_cast<uint64_t>(posCount) * 16ull > size - offset) return false;
					ch.PositionKeys.resize(posCount);
					for (uint32_t k = 0; k < posCount; ++k)
					{
						if (!ReadF32(bytes, size, offset, ch.PositionKeys[k].Time)) return false;
						if (!ReadVec3(bytes, size, offset, ch.PositionKeys[k].Value)) return false;
					}

					uint32_t rotCount = 0;
					if (!ReadU32(bytes, size, offset, rotCount)) return false;
					if (static_cast<uint64_t>(rotCount) * 20ull > size - offset) return false;
					ch.RotationKeys.resize(rotCount);
					for (uint32_t k = 0; k < rotCount; ++k)
					{
						if (!ReadF32(bytes, size, offset, ch.RotationKeys[k].Time)) return false;
						if (!ReadQuat(bytes, size, offset, ch.RotationKeys[k].Value)) return false;
					}

					uint32_t scaleCount = 0;
					if (!ReadU32(bytes, size, offset, scaleCount)) return false;
					if (static_cast<uint64_t>(scaleCount) * 16ull > size - offset) return false;
					ch.ScaleKeys.resize(scaleCount);
					for (uint32_t k = 0; k < scaleCount; ++k)
					{
						if (!ReadF32(bytes, size, offset, ch.ScaleKeys[k].Time)) return false;
						if (!ReadVec3(bytes, size, offset, ch.ScaleKeys[k].Value)) return false;
					}
				}
				if (ranges) ranges->emplace_back(channelStart, offset);
			}

			if (static_cast<uint64_t>(eventCount) * 12ull > size - offset) return false;
			out.Events.resize(eventCount);
			for (uint32_t i = 0; i < eventCount; ++i)
			{
				AnimationEvent& ev = out.Events[i];
				if (!ReadF32(bytes, size, offset, ev.Time)) return false;
				if (!ReadStr(bytes, size, offset, ev.NameStr)) return false;
				ev.Name = StringPool::Get().InternName(ev.NameStr);
				if (!ReadStr(bytes, size, offset, ev.Payload)) return false;
			}

			out.NotifyStates.clear();
			out.SyncMarkers.clear();
			if (offset + 4u <= size)
			{
				uint32_t extMagic = 0u;
				if (ReadU32(bytes, size, offset, extMagic) && extMagic == 0x5946544Eu)
				{
					uint32_t nsCount = 0u;
					if (!ReadU32(bytes, size, offset, nsCount)) return false;
					if (static_cast<uint64_t>(nsCount) * 16ull > size - offset) return false;
					out.NotifyStates.resize(nsCount);
					for (uint32_t i = 0; i < nsCount; ++i)
					{
						AnimationNotifyState& ns = out.NotifyStates[i];
						if (!ReadF32(bytes, size, offset, ns.StartTime)) return false;
						if (!ReadF32(bytes, size, offset, ns.EndTime)) return false;
						if (!ReadStr(bytes, size, offset, ns.NameStr)) return false;
						ns.Name = StringPool::Get().InternName(ns.NameStr);
						if (!ReadStr(bytes, size, offset, ns.Payload)) return false;
					}
					uint32_t mkCount = 0u;
					if (!ReadU32(bytes, size, offset, mkCount)) return false;
					if (static_cast<uint64_t>(mkCount) * 8ull > size - offset) return false;
					out.SyncMarkers.resize(mkCount);
					for (uint32_t i = 0; i < mkCount; ++i)
					{
						AnimationSyncMarker& mk = out.SyncMarkers[i];
						if (!ReadF32(bytes, size, offset, mk.Time)) return false;
						if (!ReadStr(bytes, size, offset, mk.NameStr)) return false;
						mk.Name = StringPool::Get().InternName(mk.NameStr);
					}
				}
			}

			if (error) error->clear();
			return true;
		}

		bool Parse(const uint8_t* bytes, size_t size, WAnimationClipData& out, std::string* error)
		{
			return ParseClip(bytes, size, out, error, nullptr);
		}

		std::vector<uint8_t> SerializeEdits(const WAnimationClipData& data,
			const uint8_t* source, size_t sourceSize, std::string* error)
		{
			ChannelRanges before, after;
			WAnimationClipData original, encoded;
			if (!ParseClip(source, sourceSize, original, error, &before)) return {};
			size_t offset = sizeof(uint32_t);
			uint32_t version = 0;
			if (!ReadU32(source, sourceSize, offset, version)) return {};
			if (version == kMinSupportedVersion) return Serialize(data, false);

			auto candidate = Serialize(data, true);
			if (!ParseClip(candidate.data(), candidate.size(), encoded, error, &after)) return {};
			const auto equalKeys = [](const auto& a, const auto& b){
				return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(),
					[](const auto& x, const auto& y){ return x.Time == y.Time && x.Value == y.Value; });
			};
			std::vector<uint8_t> result;
			result.reserve(candidate.size());
			size_t cursor = 0;
			for (size_t i = 0; i < std::min(before.size(), after.size()); ++i)
			{
				const auto& a = original.Channels[i];
				const auto& b = data.Channels[i];
				if (a.BoneNameStr != b.BoneNameStr || !equalKeys(a.PositionKeys, b.PositionKeys)
					|| !equalKeys(a.RotationKeys, b.RotationKeys) || !equalKeys(a.ScaleKeys, b.ScaleKeys))
					continue;
				result.insert(result.end(), candidate.begin() + cursor, candidate.begin() + after[i].first);
				result.insert(result.end(), source + before[i].first, source + before[i].second);
				cursor = after[i].second;
			}
			result.insert(result.end(), candidate.begin() + cursor, candidate.end());
			return result;
		}

		bool WriteFile(const std::string& path, const WAnimationClipData& data, std::string* error)
		{
			std::vector<uint8_t> bytes = Serialize(data);
			std::ofstream file(path, std::ios::binary | std::ios::trunc);
			if (!file)
			{
				if (error) *error = "cannot open file for writing: " + path;
				return false;
			}
			file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
			if (!file)
			{
				if (error) *error = "failed writing to file: " + path;
				return false;
			}
			if (error) error->clear();
			return true;
		}

		bool ReadFile(const std::string& path, WAnimationClipData& out, std::string* error)
		{
			std::vector<uint8_t> bytes;
			if (!ResolveAssetBytes(path, bytes, error))
				return false;
			return Parse(bytes.data(), bytes.size(), out, error);
		}

		bool SampleAnimationClip(const WAnimationClipData& clip,
			float time,
			bool loop,
			const WSkeletonData& skeleton,
			std::vector<JointTransform>& outPose,
			glm::vec3* outRootPos,
			glm::quat* outRootRot)
		{
			float t = time;
			if (loop && clip.Duration > 1e-5f)
			{
				t = std::fmod(time, clip.Duration);
				if (t < 0.0f)
					t += clip.Duration;
			}
			else
			{
				t = std::clamp(time, 0.0f, std::max(0.0f, clip.Duration));
			}

			const size_t boneCount = skeleton.Bones.size();
			outPose.resize(boneCount);

			for (size_t i = 0; i < boneCount; ++i)
			{
				const SkeletonBone& bone = skeleton.Bones[i];
				outPose[i] = bone.BindPoseLocal;

				const AnimationChannel* ch = clip.FindChannel(bone.Name);
				if (!ch && !bone.NameStr.empty())
					ch = clip.FindChannel(bone.NameStr);

				if (ch)
				{
					outPose[i].Translation = ch->SamplePosition(t, bone.BindPoseLocal.Translation);
					outPose[i].Rotation = ch->SampleRotation(t, bone.BindPoseLocal.Rotation);
					outPose[i].Scale = ch->SampleScale(t, bone.BindPoseLocal.Scale);
				}
			}

			if (outRootPos)
			{
				if (!clip.RootTranslation.empty())
				{
					AnimationChannel tempCh;
					tempCh.PositionKeys = clip.RootTranslation;
					*outRootPos = tempCh.SamplePosition(t, glm::vec3(0.0f));
				}
				else if (!outPose.empty())
				{
					*outRootPos = outPose[0].Translation;
				}
				else
				{
					*outRootPos = glm::vec3(0.0f);
				}
			}

			if (outRootRot)
			{
				if (!clip.RootRotation.empty())
				{
					AnimationChannel tempCh;
					tempCh.RotationKeys = clip.RootRotation;
					*outRootRot = tempCh.SampleRotation(t, glm::quat(1.0f, 0.0f, 0.0f, 0.0f));
				}
				else if (!outPose.empty())
				{
					*outRootRot = outPose[0].Rotation;
				}
				else
				{
					*outRootRot = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
				}
			}

			return true;
		}
	
		void CollectTriggeredEvents(const WAnimationClipData& clip,
			float prevTime, float currTime, bool loop,
			std::vector<const AnimationEvent*>& outEvents)
		{
			outEvents.clear();
			if (clip.Events.empty() || clip.Duration <= 0.0f)
				return;
			const bool wrapped = loop && (currTime < prevTime);
			for (const AnimationEvent& ev : clip.Events)
			{
				const float t = std::clamp(ev.Time, 0.0f, clip.Duration);
				bool hit = false;
				if (!wrapped)
				{
					hit = (t > prevTime && t <= currTime) || (prevTime == 0.0f && t == 0.0f && currTime > 0.0f);
				}
				else
				{
					hit = (t > prevTime && t <= clip.Duration) || (t >= 0.0f && t <= currTime);
				}
				if (hit)
					outEvents.push_back(&ev);
			}
		}

		void CollectActiveNotifyStates(const WAnimationClipData& clip,
			float prevTime, float currTime, bool loop,
			std::vector<TriggeredNotifyState>& outStates)
		{
			outStates.clear();
			if (clip.NotifyStates.empty() || clip.Duration <= 0.0f)
				return;
			const bool wrapped = loop && (currTime < prevTime);
			for (const AnimationNotifyState& ns : clip.NotifyStates)
			{
				const float startT = std::clamp(ns.StartTime, 0.0f, clip.Duration);
				const float endT = std::clamp(std::max(ns.EndTime, startT), 0.0f, clip.Duration);
				const float span = std::max(endT - startT, 1e-5f);

				const bool wasInside = (prevTime >= startT && prevTime < endT);
				const bool isInside = (currTime >= startT && currTime < endT);

				if (!wrapped)
				{
					if (!wasInside && isInside)
					{
						outStates.push_back({ &ns, NotifyStatePhase::Begin, std::clamp((currTime - startT) / span, 0.0f, 1.0f) });
					}
					else if (wasInside && isInside)
					{
						outStates.push_back({ &ns, NotifyStatePhase::Tick, std::clamp((currTime - startT) / span, 0.0f, 1.0f) });
					}
					else if (wasInside && !isInside)
					{
						outStates.push_back({ &ns, NotifyStatePhase::End, 1.0f });
					}
					else if (prevTime < startT && currTime >= endT)
					{
						// Fast step jumped completely over window: emit Begin then End so listeners never miss state
						outStates.push_back({ &ns, NotifyStatePhase::Begin, 0.0f });
						outStates.push_back({ &ns, NotifyStatePhase::End, 1.0f });
					}
				}
				else
				{
					if (wasInside)
						outStates.push_back({ &ns, NotifyStatePhase::End, 1.0f });
					if (isInside)
						outStates.push_back({ &ns, NotifyStatePhase::Begin, std::clamp((currTime - startT) / span, 0.0f, 1.0f) });
				}
			}
		}
	}
}

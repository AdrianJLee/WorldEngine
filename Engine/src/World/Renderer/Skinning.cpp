#include "World/Renderer/Skinning.h"

#include <glm/gtc/quaternion.hpp>

#include <algorithm>

namespace World
{
	namespace
	{
		glm::vec4 DefaultChannelValue(WModelIO::WModelAnimationPath path)
		{
			switch (path)
			{
			case WModelIO::WModelAnimationPath::Rotation:
				return { 0.0f, 0.0f, 0.0f, 1.0f };
			case WModelIO::WModelAnimationPath::Scale:
				return { 1.0f, 1.0f, 1.0f, 0.0f };
			case WModelIO::WModelAnimationPath::Translation:
			default:
				return { 0.0f, 0.0f, 0.0f, 0.0f };
			}
		}

		glm::vec4 SampleChannel(const Asset::WModelAnimationChannel& channel, float time)
		{
			if (channel.Keys.empty())
				return DefaultChannelValue(channel.Path);
			if (time <= channel.Keys.front().Time)
				return channel.Keys.front().Value;
			if (time >= channel.Keys.back().Time)
				return channel.Keys.back().Value;

			const auto next = std::upper_bound(channel.Keys.begin(), channel.Keys.end(), time,
				[](float value, const Asset::WModelAnimationKey& key) { return value < key.Time; });
			const Asset::WModelAnimationKey& upper = *next;
			const Asset::WModelAnimationKey& lower = *(next - 1);
			const float span = upper.Time - lower.Time;
			const float alpha = span > 0.0f ? (time - lower.Time) / span : 0.0f;

			if (channel.Path == WModelIO::WModelAnimationPath::Rotation)
			{
				const glm::quat from = glm::normalize(
					glm::quat(lower.Value.w, lower.Value.x, lower.Value.y, lower.Value.z));
				const glm::quat to = glm::normalize(
					glm::quat(upper.Value.w, upper.Value.x, upper.Value.y, upper.Value.z));
				const glm::quat value = glm::normalize(glm::slerp(from, to, alpha));
				return { value.x, value.y, value.z, value.w };
			}
			return glm::mix(lower.Value, upper.Value, alpha);
		}
	}

	std::vector<AnimationSample> SampleAnimation(const Asset::WModelAnimation& animation, float time)
	{
		std::vector<AnimationSample> samples;
		if (animation.Channels.empty())
			return samples;

		const float duration = animation.Duration > 0.0f ? animation.Duration : 0.0f;
		const float clamped = std::min(std::max(time, 0.0f), duration);

		samples.reserve(animation.Channels.size());
		for (const Asset::WModelAnimationChannel& channel : animation.Channels)
		{
			AnimationSample sample;
			sample.Node = channel.TargetNode;
			sample.Path = channel.Path;
			sample.Value = SampleChannel(channel, clamped);
			samples.push_back(sample);
		}
		return samples;
	}

	std::vector<glm::mat4> BuildJointMatrices(const Asset::WModelSkin& skin,
		const std::vector<glm::mat4>& jointWorld, const glm::mat4& meshWorld)
	{
		const size_t jointCount = skin.JointNodes.size();
		if (skin.InverseBindMatrices.size() < jointCount)
			return {};
		for (size_t joint = 0; joint < jointCount; ++joint)
		{
			if (static_cast<size_t>(skin.JointNodes[joint]) >= jointWorld.size())
				return {};
		}

		const glm::mat4 inverseMesh = glm::inverse(meshWorld);
		std::vector<glm::mat4> palette(jointCount, glm::mat4(1.0f));
		for (size_t joint = 0; joint < jointCount; ++joint)
			palette[joint] = inverseMesh * jointWorld[static_cast<size_t>(skin.JointNodes[joint])]
				* skin.InverseBindMatrices[joint];
		return palette;
	}

	std::vector<float> SampleMorphWeights(
		const Asset::WModelAnimation& animation, float time, uint32_t targetCount,
		const std::vector<float>* fallbackDefaults)
	{
		std::vector<float> out(targetCount, 0.0f);
		if (fallbackDefaults)
		{
			const size_t copyCount = std::min<size_t>(targetCount, fallbackDefaults->size());
			for (size_t i = 0; i < copyCount; ++i)
				out[i] = (*fallbackDefaults)[i];
		}
		if (targetCount == 0u || animation.MorphChannels.empty())
			return out;

		const float duration = animation.Duration > 0.0f ? animation.Duration : 0.0f;
		const float clamped = std::min(std::max(time, 0.0f), duration);

		for (const Asset::WModelMorphAnimationChannel& ch : animation.MorphChannels)
		{
			if (ch.Times.empty() || ch.TargetCount == 0u)
				continue;
			const uint32_t count = std::min(targetCount, ch.TargetCount);
			const size_t keyCount = ch.Times.size();
			size_t leftIdx = 0u;
			size_t rightIdx = 0u;
			float alpha = 0.0f;
			if (clamped <= ch.Times.front())
			{
				leftIdx = rightIdx = 0u;
			}
			else if (clamped >= ch.Times.back())
			{
				leftIdx = rightIdx = keyCount - 1u;
			}
			else
			{
				const auto next = std::upper_bound(ch.Times.begin(), ch.Times.end(), clamped);
				rightIdx = std::min(static_cast<size_t>(next - ch.Times.begin()), keyCount - 1u);
				leftIdx = rightIdx > 0u ? rightIdx - 1u : 0u;
				const float span = ch.Times[rightIdx] - ch.Times[leftIdx];
				alpha = span > 1e-6f ? std::clamp((clamped - ch.Times[leftIdx]) / span, 0.0f, 1.0f) : 0.0f;
			}
			const size_t baseL = leftIdx * ch.TargetCount;
			const size_t baseR = rightIdx * ch.TargetCount;
			for (uint32_t t = 0; t < count; ++t)
			{
				const float wL = (baseL + t < ch.Weights.size()) ? ch.Weights[baseL + t] : 0.0f;
				const float wR = (baseR + t < ch.Weights.size()) ? ch.Weights[baseR + t] : wL;
				out[t] = wL + (wR - wL) * alpha;
			}
		}
		return out;
	}

	void MatrixToDualQuaternion(const glm::mat4& matrix,
		glm::vec4& outRealXYZW, glm::vec4& outDualXYZW, glm::vec3& outScale)
	{
		glm::vec3 col0(matrix[0][0], matrix[0][1], matrix[0][2]);
		glm::vec3 col1(matrix[1][0], matrix[1][1], matrix[1][2]);
		glm::vec3 col2(matrix[2][0], matrix[2][1], matrix[2][2]);

		float sx = glm::length(col0);
		float sy = glm::length(col1);
		float sz = glm::length(col2);
		sx = (std::isfinite(sx) && sx > 1e-6f) ? sx : 1.0f;
		sy = (std::isfinite(sy) && sy > 1e-6f) ? sy : 1.0f;
		sz = (std::isfinite(sz) && sz > 1e-6f) ? sz : 1.0f;

		glm::mat3 rot(col0 / sx, col1 / sy, col2 / sz);
		if (glm::determinant(rot) < 0.0f)
		{
			sx = -sx;
			rot[0] = -rot[0];
		}
		outScale = glm::vec3(sx, sy, sz);

		glm::quat q = glm::quat_cast(rot);
		const float qLen = glm::length(q);
		q = (std::isfinite(qLen) && qLen > 1e-6f) ? (q / qLen) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
		if (q.w < 0.0f)
			q = -q;

		const glm::vec3 t(matrix[3][0], matrix[3][1], matrix[3][2]);
		// Dual part: q_d = 0.5 * (0, tx, ty, tz) * q_r
		const float dx =  0.5f * ( t.x * q.w + t.y * q.z - t.z * q.y);
		const float dy =  0.5f * (-t.x * q.z + t.y * q.w + t.z * q.x);
		const float dz =  0.5f * ( t.x * q.y - t.y * q.x + t.z * q.w);
		const float dw = -0.5f * ( t.x * q.x + t.y * q.y + t.z * q.z);

		outRealXYZW = glm::vec4(q.x, q.y, q.z, q.w);
		outDualXYZW = glm::vec4(dx, dy, dz, dw);
	}

	GpuSkinBone BuildGpuSkinBone(const glm::mat4& currentMatrix, const glm::mat4& prevMatrix)
	{
		GpuSkinBone bone;
		bone.CurrentMatrix = currentMatrix;
		bone.PrevMatrix = prevMatrix;
		glm::vec3 scale(1.0f);
		MatrixToDualQuaternion(currentMatrix, bone.DqReal, bone.DqDual, scale);
		bone.ScaleAndValid = glm::vec4(scale.x, scale.y, scale.z, 1.0f);
		return bone;
	}

	glm::vec3 SkinPointDualQuaternion(
		const glm::vec3& position,
		const GpuSkinBone* bones, uint32_t boneCount,
		const uint32_t* jointIndices, const float* weights, uint32_t influenceCount)
	{
		if (!bones || boneCount == 0u || !jointIndices || !weights || influenceCount == 0u)
			return position;

		glm::vec4 refReal(0.0f, 0.0f, 0.0f, 1.0f);
		bool hasRef = false;
		glm::vec4 blendedReal(0.0f);
		glm::vec4 blendedDual(0.0f);
		glm::vec3 blendedScale(0.0f);
		float totalW = 0.0f;

		for (uint32_t i = 0; i < influenceCount; ++i)
		{
			const float w = weights[i];
			if (w <= 0.0f)
				continue;
			const uint32_t idx = std::min(jointIndices[i], boneCount - 1u);
			const GpuSkinBone& b = bones[idx];
			float sign = 1.0f;
			if (!hasRef)
			{
				refReal = b.DqReal;
				hasRef = true;
			}
			else if (glm::dot(refReal, b.DqReal) < 0.0f)
			{
				sign = -1.0f;
			}
			blendedReal += b.DqReal * (w * sign);
			blendedDual += b.DqDual * (w * sign);
			blendedScale += glm::vec3(b.ScaleAndValid) * w;
			totalW += w;
		}
		if (totalW <= 1e-6f)
			return position;

		const float normLen = glm::length(blendedReal);
		if (normLen <= 1e-6f)
			return position;
		const glm::vec4 qr = blendedReal / normLen;
		const glm::vec4 qd = blendedDual / normLen;

		const glm::vec3 scaledPos = position * (blendedScale / totalW);
		const glm::vec3 rVec(qr.x, qr.y, qr.z);
		const glm::vec3 dVec(qd.x, qd.y, qd.z);
		const glm::vec3 rotated = scaledPos + 2.0f * glm::cross(rVec, glm::cross(rVec, scaledPos) + qr.w * scaledPos);
		const glm::vec3 translation = 2.0f * (qr.w * dVec - qd.w * rVec + glm::cross(rVec, dVec));
		return rotated + translation;
	}
}

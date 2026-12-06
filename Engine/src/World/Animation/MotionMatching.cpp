#include "wldpch.h"
#include "World/Animation/MotionMatching.h"

#include "World/Animation/SkeletonRetargeter.h"
#include "World/Animation/IkSystem.h"
#include "World/Core/StringPool.h"
#include "World/Renderer/AnimationSystem.h"
#include "World/Renderer/Mesh.h"
#include "World/Scene/Components.h"
#include "World/Scene/Scene.h"
#include "World/Utils/Paths.h"
#include <yaml-cpp/yaml.h>
#include <filesystem>
#include <fstream>
#include <unordered_map>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <limits>

namespace World
{
	namespace
	{
		int32_t FindFootBone(const Asset::WSkeletonData& skel, const char* canonical)
		{
			for (size_t i = 0; i < skel.Bones.size(); ++i)
				if (SkeletonRetargeter::CanonicalizeHumanoidBoneName(skel.Bones[i].NameStr) == canonical)
					return static_cast<int32_t>(i);
			return -1;
		}

		std::vector<glm::vec3> ComputeSkeletonWorldPositions(
			const Asset::WSkeletonData& skel,
			const std::vector<JointTransform>& localPose)
		{
			const size_t n = std::min(skel.Bones.size(), localPose.size());
			std::vector<glm::mat4> world(n, glm::mat4(1.0f));
			std::vector<glm::vec3> pos(n, glm::vec3(0.0f));
			for (size_t i = 0; i < n; ++i)
			{
				const glm::mat4 loc = localPose[i].ToMatrix();
				const int32_t p = skel.Bones[i].ParentIndex;
				world[i] = (p >= 0 && static_cast<size_t>(p) < i) ? (world[static_cast<size_t>(p)] * loc) : loc;
				pos[i] = glm::vec3(world[i][3]);
			}
			return pos;
		}

		MotionFeatureVector PackQueryFeatures(const MotionMatchingQuery& q)
		{
			MotionFeatureVector fv;
			for (int k = 0; k < 3; ++k)
			{
				fv.Data[k * 2 + 0] = q.FutureLocalPosXZ[k].x;
				fv.Data[k * 2 + 1] = q.FutureLocalPosXZ[k].y;
				fv.Data[6 + k * 2 + 0] = q.FutureLocalFacingXZ[k].x;
				fv.Data[6 + k * 2 + 1] = q.FutureLocalFacingXZ[k].y;
			}
			fv.Data[12] = q.LeftFootPos.x;  fv.Data[13] = q.LeftFootPos.y;  fv.Data[14] = q.LeftFootPos.z;
			fv.Data[15] = q.RightFootPos.x; fv.Data[16] = q.RightFootPos.y; fv.Data[17] = q.RightFootPos.z;
			fv.Data[18] = q.LeftFootVel.x;  fv.Data[19] = q.LeftFootVel.y;  fv.Data[20] = q.LeftFootVel.z;
			fv.Data[21] = q.RightFootVel.x; fv.Data[22] = q.RightFootVel.y; fv.Data[23] = q.RightFootVel.z;
			fv.Data[24] = q.RootVelXZ.x;    fv.Data[25] = q.RootVelXZ.y;    fv.Data[26] = q.RootYawVel;
			return fv;
		}

		std::array<float, MotionFeatureVector::kDim> ComputeDimWeights(const MotionMatchingWeights& weights)
		{
			std::array<float, MotionFeatureVector::kDim> dimW {};
			const float trajPos = std::max(0.0f, weights.TrajectoryPosWeight);
			const float trajFace = std::max(0.0f, weights.TrajectoryFacingWeight);
			const float footPos = std::max(0.0f, weights.FootPosWeight);
			const float footVel = std::max(0.0f, weights.FootVelWeight);
			const float rootVel = std::max(0.0f, weights.RootVelWeight);
			for (size_t d = 0; d < 6; ++d) dimW[d] = trajPos;
			for (size_t d = 6; d < 12; ++d) dimW[d] = trajFace;
			for (size_t d = 12; d < 18; ++d) dimW[d] = footPos;
			for (size_t d = 18; d < 24; ++d) dimW[d] = footVel;
			for (size_t d = 24; d < 27; ++d) dimW[d] = rootVel;
			return dimW;
		}

		float EvaluateCandidateCost(const MotionCandidateEntry& candidate,
			const MotionFeatureVector& queryNorm,
			const std::array<float, MotionFeatureVector::kDim>& dimW,
			const MotionMatchingQuery& query,
			float clampedBias)
		{
			float cost = 0.0f;
			for (size_t d = 0; d < MotionFeatureVector::kDim; ++d)
			{
				const float diff = queryNorm.Data[d] - candidate.NormFeatures.Data[d];
				cost += diff * diff * dimW[d];
			}
			if (candidate.ClipIndex == query.CurrentClipIndex && std::fabs(candidate.Time - query.CurrentTime) < 0.15f)
				cost *= clampedBias;
			return cost;
		}

		MotionMatchingResult BuildMatchResult(const MotionCandidateEntry& candidate, float cost,
			const MotionMatchingQuery& query)
		{
			MotionMatchingResult result;
			result.ClipIndex = candidate.ClipIndex;
			result.Time = candidate.Time;
			result.Cost = cost;
			result.SwitchedClip = (candidate.ClipIndex != query.CurrentClipIndex)
				|| (std::fabs(candidate.Time - query.CurrentTime) > 0.25f);
			return result;
		}
	}

	void MotionMatchingDatabase::Clear()
	{
		m_Clips.clear();
		m_Candidates.clear();
		m_KdIndices.clear();
		m_KdNodes.clear();
		m_Mean.fill(0.0f);
		m_InvStd.fill(1.0f);
		m_Built = false;
	}

	void MotionMatchingDatabase::AddClip(const Asset::WAnimationClipData& clip)
	{
		m_Clips.push_back(clip);
		m_Built = false;
	}

	const Asset::WAnimationClipData* MotionMatchingDatabase::GetClip(int32_t index) const
	{
		if (index < 0 || static_cast<size_t>(index) >= m_Clips.size())
			return nullptr;
		return &m_Clips[static_cast<size_t>(index)];
	}

	MotionFeatureVector MotionMatchingDatabase::NormalizeFeature(const MotionFeatureVector& raw) const
	{
		MotionFeatureVector out;
		for (size_t d = 0; d < MotionFeatureVector::kDim; ++d)
			out.Data[d] = (raw.Data[d] - m_Mean[d]) * m_InvStd[d];
		return out;
	}

	int32_t MotionMatchingDatabase::BuildKdTreeNode(uint32_t start, uint32_t count)
	{
		constexpr uint32_t kLeafBucketSize = 4u;
		if (count == 0u)
			return -1;

		const int32_t nodeIdx = static_cast<int32_t>(m_KdNodes.size());
		m_KdNodes.emplace_back();

		const auto& firstFeat = m_Candidates[m_KdIndices[start]].NormFeatures.Data;
		std::array<float, MotionFeatureVector::kDim> bMin = firstFeat;
		std::array<float, MotionFeatureVector::kDim> bMax = firstFeat;
		for (uint32_t idx = 1; idx < count; ++idx)
		{
			const auto& feat = m_Candidates[m_KdIndices[start + idx]].NormFeatures.Data;
			for (size_t dimIdx = 0; dimIdx < MotionFeatureVector::kDim; ++dimIdx)
			{
				bMin[dimIdx] = std::min(bMin[dimIdx], feat[dimIdx]);
				bMax[dimIdx] = std::max(bMax[dimIdx], feat[dimIdx]);
			}
		}

		m_KdNodes[static_cast<size_t>(nodeIdx)].BoundsMin = bMin;
		m_KdNodes[static_cast<size_t>(nodeIdx)].BoundsMax = bMax;
		m_KdNodes[static_cast<size_t>(nodeIdx)].Start = start;
		m_KdNodes[static_cast<size_t>(nodeIdx)].Count = count;

		if (count <= kLeafBucketSize)
		{
			uint64_t clipMask = 0ull;
			bool hasHighClip = false;
			float minTime = m_Candidates[m_KdIndices[start]].Time;
			float maxTime = minTime;
			for (uint32_t idx = 0; idx < count; ++idx)
			{
				const auto& cand = m_Candidates[m_KdIndices[start + idx]];
				minTime = std::min(minTime, cand.Time);
				maxTime = std::max(maxTime, cand.Time);
				if (cand.ClipIndex >= 0)
				{
					if (cand.ClipIndex < 64)
						clipMask |= (1ull << static_cast<uint32_t>(cand.ClipIndex));
					else
						hasHighClip = true;
				}
			}
			KdNode& leafNode = m_KdNodes[static_cast<size_t>(nodeIdx)];
			leafNode.ClipMask = clipMask;
			leafNode.HasHighClip = hasHighClip;
			leafNode.MinTime = minTime;
			leafNode.MaxTime = maxTime;
			return nodeIdx;
		}

		std::array<double, MotionFeatureVector::kDim> mean {};
		for (uint32_t i = 0; i < count; ++i)
		{
			const auto& feat = m_Candidates[m_KdIndices[start + i]].NormFeatures.Data;
			for (size_t d = 0; d < MotionFeatureVector::kDim; ++d)
				mean[d] += static_cast<double>(feat[d]);
		}
		const double invCount = 1.0 / static_cast<double>(count);
		for (size_t d = 0; d < MotionFeatureVector::kDim; ++d)
			mean[d] *= invCount;

		std::array<double, MotionFeatureVector::kDim> var {};
		for (uint32_t i = 0; i < count; ++i)
		{
			const auto& feat = m_Candidates[m_KdIndices[start + i]].NormFeatures.Data;
			for (size_t d = 0; d < MotionFeatureVector::kDim; ++d)
			{
				const double diff = static_cast<double>(feat[d]) - mean[d];
				var[d] += diff * diff;
			}
		}
		uint8_t splitDim = 0;
		double maxVar = -1.0;
		for (size_t d = 0; d < MotionFeatureVector::kDim; ++d)
		{
			if (var[d] > maxVar)
			{
				maxVar = var[d];
				splitDim = static_cast<uint8_t>(d);
			}
		}

		const uint32_t leftCount = count / 2u;
		const uint32_t rightCount = count - leftCount;
		using DiffType = std::vector<uint32_t>::difference_type;
		auto beginIt = m_KdIndices.begin() + static_cast<DiffType>(start);
		auto midIt = beginIt + static_cast<DiffType>(leftCount);
		auto endIt = beginIt + static_cast<DiffType>(count);
		std::nth_element(beginIt, midIt, endIt, [this, splitDim](uint32_t lhs, uint32_t rhs)
		{
			const float va = m_Candidates[lhs].NormFeatures.Data[splitDim];
			const float vb = m_Candidates[rhs].NormFeatures.Data[splitDim];
			if (va != vb)
				return va < vb;
			return lhs < rhs;
		});

		const float splitValue = m_Candidates[*midIt].NormFeatures.Data[splitDim];
		m_KdNodes[static_cast<size_t>(nodeIdx)].SplitDim = splitDim;
		m_KdNodes[static_cast<size_t>(nodeIdx)].SplitValue = splitValue;

		const int32_t leftIdx = BuildKdTreeNode(start, leftCount);
		const int32_t rightIdx = BuildKdTreeNode(start + leftCount, rightCount);
		KdNode& curNode = m_KdNodes[static_cast<size_t>(nodeIdx)];
		curNode.Left = leftIdx;
		curNode.Right = rightIdx;
		uint64_t clipMask = 0ull;
		bool hasHighClip = false;
		float minTime = 0.0f;
		float maxTime = 0.0f;
		bool hasTime = false;
		if (leftIdx >= 0)
		{
			const KdNode& leftNode = m_KdNodes[static_cast<size_t>(leftIdx)];
			clipMask |= leftNode.ClipMask;
			hasHighClip = hasHighClip || leftNode.HasHighClip;
			minTime = leftNode.MinTime;
			maxTime = leftNode.MaxTime;
			hasTime = true;
		}
		if (rightIdx >= 0)
		{
			const KdNode& rightNode = m_KdNodes[static_cast<size_t>(rightIdx)];
			clipMask |= rightNode.ClipMask;
			hasHighClip = hasHighClip || rightNode.HasHighClip;
			if (hasTime)
			{
				minTime = std::min(minTime, rightNode.MinTime);
				maxTime = std::max(maxTime, rightNode.MaxTime);
			}
			else
			{
				minTime = rightNode.MinTime;
				maxTime = rightNode.MaxTime;
				hasTime = true;
			}
		}
		curNode.ClipMask = clipMask;
		curNode.HasHighClip = hasHighClip;
		curNode.MinTime = minTime;
		curNode.MaxTime = maxTime;
		return nodeIdx;
	}

	bool MotionMatchingDatabase::Build(const Asset::WSkeletonData& skeleton, float sampleRate)
	{
		m_Candidates.clear();
		m_KdIndices.clear();
		m_KdNodes.clear();
		m_Built = false;
		if (m_Clips.empty() || skeleton.Bones.empty())
			return false;

		const float sr = std::clamp(sampleRate, 10.0f, 120.0f);
		const float dt = 1.0f / sr;
		const int32_t leftFootIdx = FindFootBone(skeleton, "foot_l");
		const int32_t rightFootIdx = FindFootBone(skeleton, "foot_r");

		constexpr float kHorizon[3] = { 0.2f, 0.4f, 0.6f };
		std::vector<JointTransform> poseCur, posePrev, poseFut;

		for (size_t ci = 0; ci < m_Clips.size(); ++ci)
		{
			const Asset::WAnimationClipData& clip = m_Clips[ci];
			if (clip.Duration <= 1e-4f) continue;

			const uint32_t frameCount = std::max<uint32_t>(2u, static_cast<uint32_t>(std::floor(clip.Duration * sr)));

			// For In-Place clips without RootTranslation keys, estimate virtual locomotion velocity via
			// stance-foot no-slip ground kinematics (velocity of body == -velocity of lowest stance foot).
			const bool hasRootTranslation = clip.HasRootMotion && clip.RootTranslation.size() >= 2u;
			glm::vec2 estimatedClipVelXZ(0.0f);
			if (!hasRootTranslation && leftFootIdx >= 0 && rightFootIdx >= 0)
			{
				glm::vec2 velSum(0.0f);
				uint32_t stanceSamples = 0;
				for (uint32_t f = 1; f < frameCount; ++f)
				{
					const float t = static_cast<float>(f) * dt;
					Asset::WAnimationClipIO::SampleAnimationClip(clip, t, clip.Loop, skeleton, poseCur);
					Asset::WAnimationClipIO::SampleAnimationClip(clip, t - dt, clip.Loop, skeleton, posePrev);
					const auto wCur = ComputeSkeletonWorldPositions(skeleton, poseCur);
					const auto wPrev = ComputeSkeletonWorldPositions(skeleton, posePrev);
					if (static_cast<size_t>(leftFootIdx) >= wCur.size() || static_cast<size_t>(rightFootIdx) >= wCur.size())
						continue;
					const glm::vec3 lfCur = wCur[static_cast<size_t>(leftFootIdx)];
					const glm::vec3 rfCur = wCur[static_cast<size_t>(rightFootIdx)];
					const bool leftStance = lfCur.y <= rfCur.y;
					const glm::vec3 footVel = leftStance
						? ((lfCur - wPrev[static_cast<size_t>(leftFootIdx)]) / dt)
						: ((rfCur - wPrev[static_cast<size_t>(rightFootIdx)]) / dt);
					velSum += glm::vec2(-footVel.x, -footVel.z);
					++stanceSamples;
				}
				if (stanceSamples > 0u)
					estimatedClipVelXZ = velSum / static_cast<float>(stanceSamples);
			}

			for (uint32_t f = 0; f < frameCount; ++f)
			{
				const float t = static_cast<float>(f) * dt;
				glm::vec3 rootPos(0.0f), prevRootPos(0.0f);
				glm::quat rootRot(1.0f, 0.0f, 0.0f, 0.0f), prevRootRot(1.0f, 0.0f, 0.0f, 0.0f);
				Asset::WAnimationClipIO::SampleAnimationClip(clip, t, clip.Loop, skeleton, poseCur, &rootPos, &rootRot);
				Asset::WAnimationClipIO::SampleAnimationClip(clip, std::max(0.0f, t - dt), clip.Loop, skeleton, posePrev, &prevRootPos, &prevRootRot);

				const std::vector<glm::vec3> worldCur = ComputeSkeletonWorldPositions(skeleton, poseCur);
				const std::vector<glm::vec3> worldPrev = ComputeSkeletonWorldPositions(skeleton, posePrev);

				const glm::quat invRootRot = glm::conjugate(glm::normalize(rootRot));
				MotionMatchingQuery feat;

				if (hasRootTranslation)
				{
					const glm::vec3 rootVelWorld = (f > 0u) ? ((rootPos - prevRootPos) / dt) : glm::vec3(0.0f);
					const glm::vec3 rootVelLocal = invRootRot * rootVelWorld;
					feat.RootVelXZ = glm::vec2(rootVelLocal.x, rootVelLocal.z);
				}
				else
				{
					feat.RootVelXZ = estimatedClipVelXZ;
				}

				const glm::quat dRot = glm::normalize(rootRot * glm::conjugate(prevRootRot));
				feat.RootYawVel = (f > 0u) ? (2.0f * std::atan2(dRot.y, dRot.w) / dt) : 0.0f;

				for (int h = 0; h < 3; ++h)
				{
					if (hasRootTranslation)
					{
						glm::vec3 futPos(0.0f);
						glm::quat futRot(1.0f, 0.0f, 0.0f, 0.0f);
						Asset::WAnimationClipIO::SampleAnimationClip(clip, t + kHorizon[h], clip.Loop, skeleton, poseFut, &futPos, &futRot);
						const glm::vec3 relPos = invRootRot * (futPos - rootPos);
						feat.FutureLocalPosXZ[h] = glm::vec2(relPos.x, relPos.z);
						const glm::vec3 fwd = (invRootRot * futRot) * glm::vec3(0.0f, 0.0f, 1.0f);
						const glm::vec2 fwdXZ(fwd.x, fwd.z);
						const float fl = glm::length(fwdXZ);
						feat.FutureLocalFacingXZ[h] = fl > 1e-4f ? (fwdXZ / fl) : glm::vec2(0.0f, 1.0f);
					}
					else
					{
						feat.FutureLocalPosXZ[h] = estimatedClipVelXZ * kHorizon[h];
						feat.FutureLocalFacingXZ[h] = glm::vec2(0.0f, 1.0f);
					}
				}

				if (leftFootIdx >= 0 && static_cast<size_t>(leftFootIdx) < worldCur.size())
				{
					feat.LeftFootPos = worldCur[static_cast<size_t>(leftFootIdx)];
					feat.LeftFootVel = (worldCur[static_cast<size_t>(leftFootIdx)] - worldPrev[static_cast<size_t>(leftFootIdx)]) / dt;
				}
				if (rightFootIdx >= 0 && static_cast<size_t>(rightFootIdx) < worldCur.size())
				{
					feat.RightFootPos = worldCur[static_cast<size_t>(rightFootIdx)];
					feat.RightFootVel = (worldCur[static_cast<size_t>(rightFootIdx)] - worldPrev[static_cast<size_t>(rightFootIdx)]) / dt;
				}

				MotionCandidateEntry entry;
				entry.ClipIndex = static_cast<int32_t>(ci);
				entry.Time = t;
				entry.RawFeatures = PackQueryFeatures(feat);
				m_Candidates.push_back(entry);
			}
		}

		if (m_Candidates.empty())
			return false;

		// Z-Score standardization across the whole animation database
		m_Mean.fill(0.0f);
		for (const auto& c : m_Candidates)
			for (size_t d = 0; d < MotionFeatureVector::kDim; ++d)
				m_Mean[d] += c.RawFeatures.Data[d];
		const float invN = 1.0f / static_cast<float>(m_Candidates.size());
		for (size_t d = 0; d < MotionFeatureVector::kDim; ++d)
			m_Mean[d] *= invN;

		std::array<float, MotionFeatureVector::kDim> var {};
		for (const auto& c : m_Candidates)
			for (size_t d = 0; d < MotionFeatureVector::kDim; ++d)
			{
				const float diff = c.RawFeatures.Data[d] - m_Mean[d];
				var[d] += diff * diff;
			}
		for (size_t d = 0; d < MotionFeatureVector::kDim; ++d)
		{
			const float stdDev = std::sqrt(var[d] * invN);
			m_InvStd[d] = (stdDev > 1e-4f) ? (1.0f / stdDev) : 1.0f;
		}
		for (auto& c : m_Candidates)
			c.NormFeatures = NormalizeFeature(c.RawFeatures);

		m_KdIndices.resize(m_Candidates.size());
		for (size_t i = 0; i < m_Candidates.size(); ++i)
			m_KdIndices[i] = static_cast<uint32_t>(i);
		m_KdNodes.reserve(m_Candidates.size() + 8u);
		BuildKdTreeNode(0u, static_cast<uint32_t>(m_KdIndices.size()));

		m_Built = true;
		return true;
	}

	MotionMatchingResult MotionMatchingDatabase::QueryBruteForce(const MotionMatchingQuery& query,
		const MotionMatchingWeights& weights) const
	{
		MotionMatchingResult best;
		if (!m_Built || m_Candidates.empty())
			return best;

		const MotionFeatureVector qNorm = NormalizeFeature(PackQueryFeatures(query));
		const std::array<float, MotionFeatureVector::kDim> dimW = ComputeDimWeights(weights);
		const float clampedBias = std::clamp(weights.ContinuingPoseBias, 0.1f, 1.0f);

		float bestCost = std::numeric_limits<float>::max();
		uint32_t bestIdx = std::numeric_limits<uint32_t>::max();
		for (size_t i = 0; i < m_Candidates.size(); ++i)
		{
			const float cost = EvaluateCandidateCost(m_Candidates[i], qNorm, dimW, query, clampedBias);
			if (cost < bestCost)
			{
				bestCost = cost;
				bestIdx = static_cast<uint32_t>(i);
			}
		}
		if (bestIdx != std::numeric_limits<uint32_t>::max())
			return BuildMatchResult(m_Candidates[bestIdx], bestCost, query);
		return best;
	}

	MotionMatchingResult MotionMatchingDatabase::Query(const MotionMatchingQuery& query,
		const MotionMatchingWeights& weights, size_t* outVisitedCount) const
	{
		if (outVisitedCount)
			*outVisitedCount = 0u;
		MotionMatchingResult best;
		if (!m_Built || m_Candidates.empty())
			return best;
		if (m_KdNodes.empty())
			return QueryBruteForce(query, weights);

		const MotionFeatureVector qNorm = NormalizeFeature(PackQueryFeatures(query));
		for (size_t dimIdx = 0; dimIdx < MotionFeatureVector::kDim; ++dimIdx)
		{
			if (!std::isfinite(qNorm.Data[dimIdx]))
			{
				if (outVisitedCount)
					*outVisitedCount = m_Candidates.size();
				return QueryBruteForce(query, weights);
			}
		}

		const std::array<float, MotionFeatureVector::kDim> dimW = ComputeDimWeights(weights);
		for (size_t dimIdx = 0; dimIdx < MotionFeatureVector::kDim; ++dimIdx)
		{
			if (!std::isfinite(dimW[dimIdx]))
			{
				if (outVisitedCount)
					*outVisitedCount = m_Candidates.size();
				return QueryBruteForce(query, weights);
			}
		}
		const float clampedBias = std::clamp(weights.ContinuingPoseBias, 0.1f, 1.0f);
		const float biasLowerBoundScale = (query.CurrentClipIndex >= 0) ? clampedBias : 1.0f;

		float bestCost = std::numeric_limits<float>::max();
		uint32_t bestIdx = std::numeric_limits<uint32_t>::max();
		size_t visitedCount = 0u;

		const bool queryTimeFinite = std::isfinite(query.CurrentTime);
		const auto nodeLowerBound = [&](int32_t nodeIdx) -> float
		{
			const KdNode& node = m_KdNodes[static_cast<size_t>(nodeIdx)];
			float lb = 0.0f;
			for (size_t dimIdx = 0; dimIdx < MotionFeatureVector::kDim; ++dimIdx)
			{
				const float qv = qNorm.Data[dimIdx];
				float dd = 0.0f;
				if (qv < node.BoundsMin[dimIdx])
					dd = node.BoundsMin[dimIdx] - qv;
				else if (qv > node.BoundsMax[dimIdx])
					dd = qv - node.BoundsMax[dimIdx];
				lb += dd * dd * dimW[dimIdx];
			}

			bool mayContainCurrentClip = false;
			if (query.CurrentClipIndex >= 0)
			{
				if (query.CurrentClipIndex < 64)
					mayContainCurrentClip = (node.ClipMask & (1ull << static_cast<uint32_t>(query.CurrentClipIndex))) != 0ull;
				else
					mayContainCurrentClip = node.HasHighClip;
			}

			bool mayReceiveBias = mayContainCurrentClip && queryTimeFinite;
			if (mayReceiveBias)
			{
				float timeDist = 0.0f;
				if (query.CurrentTime < node.MinTime)
					timeDist = node.MinTime - query.CurrentTime;
				else if (query.CurrentTime > node.MaxTime)
					timeDist = query.CurrentTime - node.MaxTime;
				const float timeTol = 0.1501f + 1e-5f * std::max(std::fabs(query.CurrentTime), std::max(std::fabs(node.MinTime), std::fabs(node.MaxTime)));
				mayReceiveBias = (timeDist < timeTol);
			}

			const float scale = mayReceiveBias ? biasLowerBoundScale : 1.0f;
			return lb * scale;
		};

		struct QueueEntry
		{
			float LowerBound = 0.0f;
			int32_t NodeIdx = 0;
			uint16_t Depth = 0;
			uint8_t SideOrder = 0;
		};
		const auto worsePriority = [](const QueueEntry& lhs, const QueueEntry& rhs) -> bool
		{
			if (lhs.LowerBound != rhs.LowerBound)
				return lhs.LowerBound > rhs.LowerBound;
			if (lhs.Depth != rhs.Depth)
				return lhs.Depth < rhs.Depth;
			if (lhs.SideOrder != rhs.SideOrder)
				return lhs.SideOrder > rhs.SideOrder;
			return lhs.NodeIdx > rhs.NodeIdx;
		};

		std::vector<QueueEntry> openNodes;
		openNodes.reserve(64u);
		openNodes.push_back(QueueEntry{ nodeLowerBound(0), 0, 0u, 0u });

		while (!openNodes.empty())
		{
			std::pop_heap(openNodes.begin(), openNodes.end(), worsePriority);
			const QueueEntry current = openNodes.back();
			openNodes.pop_back();

			if (bestIdx != std::numeric_limits<uint32_t>::max() && current.LowerBound > bestCost * (1.0f + 1e-6f))
				break;

			const KdNode& node = m_KdNodes[static_cast<size_t>(current.NodeIdx)];
			if (node.Left < 0 && node.Right < 0)
			{
				for (uint32_t idx = 0; idx < node.Count; ++idx)
				{
					const uint32_t candIdx = m_KdIndices[node.Start + idx];
					const float cost = EvaluateCandidateCost(m_Candidates[candIdx], qNorm, dimW, query, clampedBias);
					++visitedCount;
					if (cost < bestCost || (cost == bestCost && candIdx < bestIdx))
					{
						bestCost = cost;
						bestIdx = candIdx;
					}
				}
				continue;
			}

			const uint16_t nextDepth = static_cast<uint16_t>(current.Depth + 1u);
			const bool preferLeft = (qNorm.Data[node.SplitDim] <= node.SplitValue);
			auto pushChild = [&](int32_t childIdx, uint8_t sideOrder)
			{
				if (childIdx < 0)
					return;
				const float childLb = nodeLowerBound(childIdx);
				if (bestIdx == std::numeric_limits<uint32_t>::max() || childLb <= bestCost * (1.0f + 1e-6f))
				{
					openNodes.push_back(QueueEntry{ childLb, childIdx, nextDepth, sideOrder });
					std::push_heap(openNodes.begin(), openNodes.end(), worsePriority);
				}
			};

			pushChild(node.Left, preferLeft ? 0u : 1u);
			pushChild(node.Right, preferLeft ? 1u : 0u);
		}
		if (outVisitedCount)
			*outVisitedCount = visitedCount;
		if (bestIdx != std::numeric_limits<uint32_t>::max())
			return BuildMatchResult(m_Candidates[bestIdx], bestCost, query);
		return best;
	}

	void MotionMatchingController::SetDatabase(const MotionMatchingDatabase* db, const Asset::WSkeletonData* skeleton)
	{
		m_Database = db;
		m_Skeleton = skeleton;
		m_CurrentClip = -1;
		m_CurrentTime = 0.0f;
		m_SearchTimer = 0.0f;
		m_SwitchCount = 0;
		m_HasPrevPose = false;
		m_Inertializer.Reset();
	}

	bool MotionMatchingController::Update(float deltaSeconds, const MotionMatchingQuery& desiredTrajectory,
		const MotionMatchingWeights& weights, AnimPose& outPose)
	{
		if (!m_Database || !m_Skeleton || m_Database->GetClipCount() == 0u)
			return false;

		const float dt = std::clamp(deltaSeconds, 0.0f, 0.1f);
		m_CurrentTime += dt;
		m_SearchTimer += dt;

		bool needSearch = (m_CurrentClip < 0) || (m_SearchTimer >= m_SearchInterval);
		if (const auto* curClip = m_Database->GetClip(m_CurrentClip))
		{
			if (curClip->Duration > 1e-4f && m_CurrentTime >= curClip->Duration)
			{
				if (curClip->Loop) m_CurrentTime = std::fmod(m_CurrentTime, curClip->Duration);
				else needSearch = true;
			}
		}

		bool triggeredSwitch = false;
		if (needSearch)
		{
			m_SearchTimer = 0.0f;
			MotionMatchingQuery q = desiredTrajectory;
			q.CurrentClipIndex = m_CurrentClip;
			q.CurrentTime = m_CurrentTime;
			const MotionMatchingResult match = m_Database->Query(q, weights);
			m_LastMatchCost = match.Cost;
			if (match.ClipIndex >= 0 && match.SwitchedClip)
			{
				m_CurrentClip = match.ClipIndex;
				m_CurrentTime = match.Time;
				triggeredSwitch = true;
				++m_SwitchCount;
			}
			else if (m_CurrentClip < 0 && match.ClipIndex >= 0)
			{
				m_CurrentClip = match.ClipIndex;
				m_CurrentTime = match.Time;
			}
		}

		const Asset::WAnimationClipData* activeClip = m_Database->GetClip(m_CurrentClip);
		if (!activeClip) return false;

		std::vector<JointTransform> localPose;
		Asset::WAnimationClipIO::SampleAnimationClip(*activeClip, m_CurrentTime, activeClip->Loop, *m_Skeleton, localPose);
		outPose.Joints = std::move(localPose);

		if (triggeredSwitch && m_HasPrevPose)
			m_Inertializer.Capture(m_PrevPose, m_PrevPrevPose, std::max(dt, 1e-3f), outPose, m_InertialDuration);

		if (m_Inertializer.IsActive())
			m_Inertializer.Apply(outPose, dt);

		m_PrevPrevPose = m_PrevPose;
		m_PrevPose = outPose;
		m_HasPrevPose = true;
		return true;
	}

	namespace
	{
		std::filesystem::path ResolveMotionMatchingPath(const std::string& logical)
		{
			std::string norm = logical;
			std::replace(norm.begin(), norm.end(), '\\', '/');
			std::filesystem::path p(norm);
			std::error_code ec;
			if (std::filesystem::exists(p, ec))
				return p;
			if (norm.rfind("engine/", 0) == 0 && !Paths::EngineContentRoot().empty())
			{
				const auto eng = Paths::EngineContentRoot() / norm.substr(7);
				if (std::filesystem::exists(eng, ec)) return eng;
			}
			if (!Paths::AssetRoot().empty())
			{
				const auto asset = Paths::AssetRoot() / p;
				if (std::filesystem::exists(asset, ec)) return asset;
			}
			if (!Paths::ProjectDir().empty())
			{
				const auto proj = Paths::ProjectDir() / p;
				if (std::filesystem::exists(proj, ec)) return proj;
			}
			return !Paths::AssetRoot().empty() && !p.is_absolute() ? (Paths::AssetRoot() / p) : p;
		}

		struct CachedMotionDb
		{
			MotionMatchingAssetData Asset;
			Asset::WSkeletonData Skeleton;
			MotionMatchingDatabase Database;
			bool Valid = false;
		};

		struct MotionEntityRuntime
		{
			const Scene* Owner = nullptr;
			std::string LoadedAssetPath;
			MotionMatchingController Controller;
			std::vector<glm::mat4> Palette;
			std::string ActiveClipName;
			glm::vec3 PrevLeftFoot { 0.0f };
			glm::vec3 PrevRightFoot { 0.0f };
			bool HasPrevFeet = false;
		};

		std::unordered_map<std::string, CachedMotionDb>& DbCache()
		{
			static std::unordered_map<std::string, CachedMotionDb> cache;
			return cache;
		}

		std::unordered_map<entt::entity, MotionEntityRuntime>& EntityRuntimes()
		{
			static std::unordered_map<entt::entity, MotionEntityRuntime> runtimes;
			return runtimes;
		}

		const CachedMotionDb* GetOrLoadDb(const std::string& logicalPath)
		{
			if (logicalPath.empty()) return nullptr;
			auto& cache = DbCache();
			if (auto it = cache.find(logicalPath); it != cache.end())
				return it->second.Valid ? &it->second : nullptr;

			CachedMotionDb entry;
			std::string err;
			if (MotionMatchingIO::ReadFile(logicalPath, entry.Asset, &err))
			{
				const std::string skelPath = entry.Asset.SkeletonPath.empty()
					? "engine/models/characters/mannequin.wskeleton" : entry.Asset.SkeletonPath;
				if (Asset::WSkeletonIO::ReadFile(skelPath, entry.Skeleton, &err))
				{
					for (const std::string& clipPath : entry.Asset.ClipPaths)
					{
						Asset::WAnimationClipData clip;
						if (Asset::WAnimationClipIO::ReadFile(clipPath, clip, &err))
							entry.Database.AddClip(clip);
					}
					if (entry.Database.GetClipCount() > 0u)
						entry.Valid = entry.Database.Build(entry.Skeleton, std::clamp(entry.Asset.SampleRate, 10.0f, 60.0f));
				}
			}
			auto [ins, _] = cache.emplace(logicalPath, std::move(entry));
			return ins->second.Valid ? &ins->second : nullptr;
		}
	}

	bool MotionMatchingIO::ReadFile(const std::string& path, MotionMatchingAssetData& out, std::string* error)
	{
		const std::filesystem::path phys = ResolveMotionMatchingPath(path);
		std::error_code ec;
		if (!std::filesystem::exists(phys, ec))
		{
			if (error) *error = "motion matching asset not found: " + phys.string();
			return false;
		}
		try
		{
			YAML::Node root = YAML::LoadFile(phys.string());
			if (!root || !root.IsMap())
			{
				if (error) *error = "invalid .wmm YAML";
				return false;
			}
			out = MotionMatchingAssetData{};
			if (root["uuid"])
			{
				AssetId parsed;
				if (ParseAssetId(root["uuid"].as<std::string>(), &parsed))
					out.Identity = parsed;
			}
			if (root["name"]) out.Name = root["name"].as<std::string>();
			if (root["skeleton"]) out.SkeletonPath = root["skeleton"].as<std::string>();
			if (root["sample_rate"]) out.SampleRate = root["sample_rate"].as<float>();
			if (const YAML::Node w = root["weights"]; w && w.IsMap())
			{
				if (w["trajectory_pos"]) out.Weights.TrajectoryPosWeight = w["trajectory_pos"].as<float>();
				if (w["trajectory_facing"]) out.Weights.TrajectoryFacingWeight = w["trajectory_facing"].as<float>();
				if (w["foot_pos"]) out.Weights.FootPosWeight = w["foot_pos"].as<float>();
				if (w["foot_vel"]) out.Weights.FootVelWeight = w["foot_vel"].as<float>();
				if (w["root_vel"]) out.Weights.RootVelWeight = w["root_vel"].as<float>();
				if (w["continuing_pose_bias"]) out.Weights.ContinuingPoseBias = w["continuing_pose_bias"].as<float>();
			}
			if (const YAML::Node clips = root["clips"]; clips && clips.IsSequence())
			{
				for (const auto& item : clips)
				{
					const std::string cp = item.as<std::string>("");
					if (!cp.empty()) out.ClipPaths.push_back(cp);
				}
			}
			return true;
		}
		catch (const std::exception& ex)
		{
			if (error) *error = ex.what();
			return false;
		}
	}

	bool MotionMatchingIO::WriteFile(const std::string& path, const MotionMatchingAssetData& data, std::string* error)
	{
		const std::filesystem::path phys = ResolveMotionMatchingPath(path);
		std::error_code ec;
		if (phys.has_parent_path())
			std::filesystem::create_directories(phys.parent_path(), ec);
		YAML::Emitter em;
		em << YAML::BeginMap;
		em << YAML::Key << "format" << YAML::Value << "worldengine-motion-matching/1";
		const AssetId id = data.Identity.IsValid() ? data.Identity : GenerateAssetId();
		em << YAML::Key << "uuid" << YAML::Value << FormatAssetId(id);
		em << YAML::Key << "name" << YAML::Value << (data.Name.empty() ? "MotionMatchingDB" : data.Name);
		em << YAML::Key << "skeleton" << YAML::Value << data.SkeletonPath;
		em << YAML::Key << "sample_rate" << YAML::Value << data.SampleRate;
		em << YAML::Key << "weights" << YAML::Value << YAML::BeginMap;
		em << YAML::Key << "trajectory_pos" << YAML::Value << data.Weights.TrajectoryPosWeight;
		em << YAML::Key << "trajectory_facing" << YAML::Value << data.Weights.TrajectoryFacingWeight;
		em << YAML::Key << "foot_pos" << YAML::Value << data.Weights.FootPosWeight;
		em << YAML::Key << "foot_vel" << YAML::Value << data.Weights.FootVelWeight;
		em << YAML::Key << "root_vel" << YAML::Value << data.Weights.RootVelWeight;
		em << YAML::Key << "continuing_pose_bias" << YAML::Value << data.Weights.ContinuingPoseBias;
		em << YAML::EndMap;
		em << YAML::Key << "clips" << YAML::Value << YAML::BeginSeq;
		for (const std::string& cp : data.ClipPaths)
			em << cp;
		em << YAML::EndSeq;
		em << YAML::EndMap;

		std::ofstream out(phys, std::ios::binary | std::ios::trunc);
		if (!out.is_open())
		{
			if (error) *error = "failed to open " + phys.string() + " for writing";
			return false;
		}
		out << em.c_str() << "\n";
		out.flush();
		return out.good();
	}

	void MotionMatchingSystem::Update(Scene& scene, float deltaSeconds)
	{
		const entt::registry& registry = static_cast<const Scene&>(scene).GetRegistry();
		auto view = registry.view<MotionMatchingComponent, SkinnedMeshRendererComponent>();
		bool anyActive = false;
		for (const entt::entity e : view)
		{
			const auto& mm = view.get<MotionMatchingComponent>(e);
			if (mm.Enabled != 0) { anyActive = true; break; }
		}
		if (!anyActive)
			return;

		IkSystem::BeginFrame(scene);
		auto& runtimes = EntityRuntimes();
		const float dt = std::clamp(deltaSeconds, 0.0f, 0.1f);

		for (const entt::entity entity : view)
		{
			auto& mm = const_cast<MotionMatchingComponent&>(view.get<MotionMatchingComponent>(entity));
			const auto& skinned = view.get<SkinnedMeshRendererComponent>(entity);
			if (mm.Enabled == 0 || !mm.DatabaseAsset.HasPath() || !skinned.Mesh.HasPath())
			{
				mm.DatabaseLoaded = 0;
				continue;
			}

			const std::string dbPath = StringPool::Get().PathOf(mm.DatabaseAsset.Path);
			const CachedMotionDb* cached = GetOrLoadDb(dbPath);
			if (!cached)
			{
				mm.DatabaseLoaded = 0;
				mm.TotalPoseCount = 0;
				continue;
			}

			mm.DatabaseLoaded = 1;
			mm.TotalPoseCount = static_cast<uint32_t>(cached->Database.GetCandidateCount());

			MotionEntityRuntime& rt = runtimes[entity];
			if (rt.Owner != &scene || rt.LoadedAssetPath != dbPath)
			{
				rt.Owner = &scene;
				rt.LoadedAssetPath = dbPath;
				rt.Controller.SetDatabase(&cached->Database, &cached->Skeleton);
				rt.HasPrevFeet = false;
			}
			rt.Controller.SetInertialBlendDuration(std::clamp(mm.InertialBlendDuration, 0.05f, 0.8f));

			glm::vec3 desiredWorldVel = mm.DesiredVelocity;
			if (mm.AutoFromVelocity != 0 && glm::dot(desiredWorldVel, desiredWorldVel) < 1e-6f)
			{
				if (const auto* vel = registry.try_get<VelocityComponent>(entity))
					desiredWorldVel = vel->Linear;
			}

			glm::mat4 charWorld(1.0f);
			glm::quat charRot(1.0f, 0.0f, 0.0f, 0.0f);
			if (const auto* wt = registry.try_get<WorldTransformComponent>(entity))
				charWorld = wt->Matrix;
			else if (const auto* tc = registry.try_get<TransformComponent>(entity))
				charWorld = tc->GetLocalMatrix();
			if (const auto* tc = registry.try_get<TransformComponent>(entity))
				charRot = glm::normalize(tc->Rotation);

			const glm::vec3 localVel = glm::inverse(charRot) * desiredWorldVel;
			const glm::vec2 localVelXZ(localVel.x, localVel.z);
			const float faceRad = glm::radians(mm.DesiredFacingDeg);
			const glm::vec2 desiredFaceXZ(std::sin(faceRad), std::cos(faceRad));

			MotionMatchingQuery q;
			q.RootVelXZ = localVelXZ;
			q.RootYawVel = 0.0f;
			constexpr float kHorizons[3] = { 0.2f, 0.4f, 0.6f };
			for (int h = 0; h < 3; ++h)
			{
				q.FutureLocalPosXZ[h] = localVelXZ * kHorizons[h];
				q.FutureLocalFacingXZ[h] = desiredFaceXZ;
			}
			if (rt.HasPrevFeet)
			{
				q.LeftFootPos = rt.PrevLeftFoot;
				q.RightFootPos = rt.PrevRightFoot;
			}

			MotionMatchingWeights w = cached->Asset.Weights;
			w.TrajectoryPosWeight = std::max(0.0f, mm.TrajectoryWeight);
			w.FootPosWeight = std::max(0.0f, mm.PoseWeight);
			w.FootVelWeight = std::max(0.0f, mm.PoseWeight * 0.8f);

			AnimPose skelPose;
			if (!rt.Controller.Update(dt, q, w, skelPose))
				continue;

			mm.ActiveClipIndex = rt.Controller.GetCurrentClipIndex();
			mm.CurrentClipTime = rt.Controller.GetCurrentTime();
			mm.LastMatchCost = rt.Controller.GetLastMatchCost();
			if (const auto* activeClip = cached->Database.GetClip(mm.ActiveClipIndex))
				rt.ActiveClipName = activeClip->Name;

			const int32_t lFootIdx = FindFootBone(cached->Skeleton, "foot_l");
			const int32_t rFootIdx = FindFootBone(cached->Skeleton, "foot_r");
			const auto skelPos = ComputeSkeletonWorldPositions(cached->Skeleton, skelPose.Joints);
			if (lFootIdx >= 0 && static_cast<size_t>(lFootIdx) < skelPos.size())
				rt.PrevLeftFoot = skelPos[static_cast<size_t>(lFootIdx)];
			if (rFootIdx >= 0 && static_cast<size_t>(rFootIdx) < skelPos.size())
				rt.PrevRightFoot = skelPos[static_cast<size_t>(rFootIdx)];
			rt.HasPrevFeet = true;

			std::string meshErr;
			Ref<Mesh> mesh = Mesh::LoadWModel(skinned.Mesh.Path, &meshErr);
			const Asset::WModelData* modelPtr = mesh ? mesh->GetSkinSourceData() : nullptr;
			if (!modelPtr)
				continue;
			const Asset::WModelData& model = *modelPtr;
			const uint32_t meshIdx = (skinned.MeshIndex < model.Meshes.size()) ? skinned.MeshIndex : 0u;
			const int32_t skinIdx = (meshIdx < model.Meshes.size()) ? model.Meshes[meshIdx].SkinIndex : -1;
			if (skinIdx < 0 || static_cast<size_t>(skinIdx) >= model.Skins.size())
				continue;

			AnimPose modelPose;
			modelPose.Joints.resize(model.Nodes.size());
			for (size_t n = 0; n < model.Nodes.size(); ++n)
			{
				modelPose.Joints[n].Translation = model.Nodes[n].Translation;
				modelPose.Joints[n].Rotation = model.Nodes[n].Rotation;
				modelPose.Joints[n].Scale = model.Nodes[n].Scale;
			}
			for (size_t b = 0; b < cached->Skeleton.Bones.size() && b < skelPose.Joints.size(); ++b)
			{
				const std::string& bName = cached->Skeleton.Bones[b].NameStr;
				for (size_t n = 0; n < model.Nodes.size(); ++n)
				{
					if (model.Nodes[n].Name == bName)
					{
						modelPose.Joints[n] = skelPose.Joints[b];
						break;
					}
				}
			}

			IkSystem::ApplyToPose(scene, entity, model, charWorld, modelPose, true, dt);

			const size_t nodeCount = model.Nodes.size();
			std::vector<glm::mat4> nodeWorld(nodeCount, glm::mat4(1.0f));
			std::vector<uint8_t> computed(nodeCount, 0u);
			auto computeNode = [&](auto&& self, size_t idx) -> void
			{
				if (idx >= nodeCount || computed[idx]) return;
				const glm::mat4 local = modelPose.Joints[idx].ToMatrix();
				const int32_t parent = model.Nodes[idx].Parent;
				if (parent >= 0 && static_cast<size_t>(parent) < nodeCount && static_cast<size_t>(parent) != idx)
				{
					self(self, static_cast<size_t>(parent));
					nodeWorld[idx] = nodeWorld[static_cast<size_t>(parent)] * local;
				}
				else
				{
					nodeWorld[idx] = local;
				}
				computed[idx] = 1u;
			};
			for (size_t n = 0; n < nodeCount; ++n) computeNode(computeNode, n);

			const Asset::WModelSkin& skin = model.Skins[static_cast<size_t>(skinIdx)];
			const size_t jointCount = skin.JointNodes.size();
			rt.Palette.resize(jointCount, glm::mat4(1.0f));
			for (size_t j = 0; j < jointCount; ++j)
			{
				const uint32_t jn = skin.JointNodes[j];
				const glm::mat4 invBind = (j < skin.InverseBindMatrices.size()) ? skin.InverseBindMatrices[j] : glm::mat4(1.0f);
				rt.Palette[j] = (jn < nodeCount) ? (nodeWorld[jn] * invBind) : glm::mat4(1.0f);
			}

			AnimationSystem::SetBoneModelMatrices(entity, std::move(nodeWorld));
			AnimationSystem::SetPalette(entity, rt.Palette);
		}

		IkSystem::EndFrame();
	}

	const std::vector<glm::mat4>* MotionMatchingSystem::GetPalette(entt::entity entity)
	{
		const auto& runtimes = EntityRuntimes();
		const auto it = runtimes.find(entity);
		if (it == runtimes.end() || it->second.Palette.empty())
			return nullptr;
		return &it->second.Palette;
	}

	std::string MotionMatchingSystem::GetActiveClipName(entt::entity entity)
	{
		const auto& runtimes = EntityRuntimes();
		const auto it = runtimes.find(entity);
		return (it != runtimes.end()) ? it->second.ActiveClipName : std::string();
	}

	void MotionMatchingSystem::ClearCache()
	{
		DbCache().clear();
		EntityRuntimes().clear();
	}
}

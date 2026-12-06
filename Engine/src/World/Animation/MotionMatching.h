#pragma once

#include "World/Animation/AnimGraph.h"
#include "World/Asset/WAnimationClipIO.h"
#include "World/Asset/WSkeletonIO.h"
#include "World/Core/AssetId.h"
#include "World/Core/Export.h"
#include <entt.hpp>

#include <glm/glm.hpp>
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace World
{
	// 27-dimensional standardized physical motion feature vector:
	//   [0..5]   Future trajectory local XZ positions at +0.2s, +0.4s, +0.6s
	//   [6..11]  Future trajectory local XZ facing dirs at +0.2s, +0.4s, +0.6s
	//   [12..17] Left & Right foot local XYZ positions in root space
	//   [18..23] Left & Right foot local XYZ velocities in root space
	//   [24..26] Pelvis local linear XZ velocity + yaw angular velocity
	struct MotionFeatureVector
	{
		static constexpr size_t kDim = 27;
		std::array<float, kDim> Data {};
	};

	struct MotionMatchingWeights
	{
		float TrajectoryPosWeight = 1.4f;
		float TrajectoryFacingWeight = 1.0f;
		float FootPosWeight = 0.85f;
		float FootVelWeight = 0.70f;
		float RootVelWeight = 1.25f;
		float ContinuingPoseBias = 0.85f; // multiplier < 1.0 favors continuing current clip to avoid chatter
	};

	struct MotionMatchingQuery
	{
		std::array<glm::vec2, 3> FutureLocalPosXZ {};
		std::array<glm::vec2, 3> FutureLocalFacingXZ { glm::vec2(0, 1), glm::vec2(0, 1), glm::vec2(0, 1) };
		glm::vec3 LeftFootPos { 0.0f };
		glm::vec3 RightFootPos { 0.0f };
		glm::vec3 LeftFootVel { 0.0f };
		glm::vec3 RightFootVel { 0.0f };
		glm::vec2 RootVelXZ { 0.0f };
		float RootYawVel = 0.0f;
		int32_t CurrentClipIndex = -1;
		float CurrentTime = 0.0f;
	};

	struct MotionMatchingResult
	{
		int32_t ClipIndex = -1;
		float Time = 0.0f;
		float Cost = 1e30f;
		bool SwitchedClip = false;
	};

	struct MotionCandidateEntry
	{
		int32_t ClipIndex = 0;
		float Time = 0.0f;
		MotionFeatureVector RawFeatures;
		MotionFeatureVector NormFeatures;
	};

	class WLD_API MotionMatchingDatabase
	{
	public:
		void Clear();
		void AddClip(const Asset::WAnimationClipData& clip);
		bool Build(const Asset::WSkeletonData& skeleton, float sampleRate = 30.0f);

		MotionMatchingResult Query(const MotionMatchingQuery& query,
			const MotionMatchingWeights& weights = MotionMatchingWeights{},
			size_t* outVisitedCount = nullptr) const;

		MotionMatchingResult QueryBruteForce(const MotionMatchingQuery& query,
			const MotionMatchingWeights& weights = MotionMatchingWeights{}) const;

		size_t GetClipCount() const { return m_Clips.size(); }
		size_t GetCandidateCount() const { return m_Candidates.size(); }
		const Asset::WAnimationClipData* GetClip(int32_t index) const;

	private:
		struct KdNode
		{
			std::array<float, MotionFeatureVector::kDim> BoundsMin {};
			std::array<float, MotionFeatureVector::kDim> BoundsMax {};
			uint64_t ClipMask = 0;
			uint32_t Start = 0;
			uint32_t Count = 0;
			int32_t Left = -1;
			int32_t Right = -1;
			float SplitValue = 0.0f;
			float MinTime = 0.0f;
			float MaxTime = 0.0f;
			uint8_t SplitDim = 0;
			bool HasHighClip = false;
		};

		MotionFeatureVector NormalizeFeature(const MotionFeatureVector& raw) const;
		int32_t BuildKdTreeNode(uint32_t start, uint32_t count);

		std::vector<Asset::WAnimationClipData> m_Clips;
		std::vector<MotionCandidateEntry> m_Candidates;
		std::vector<uint32_t> m_KdIndices;
		std::vector<KdNode> m_KdNodes;
		std::array<float, MotionFeatureVector::kDim> m_Mean {};
		std::array<float, MotionFeatureVector::kDim> m_InvStd {};
		bool m_Built = false;
	};

	class WLD_API MotionMatchingController
	{
	public:
		void SetDatabase(const MotionMatchingDatabase* db, const Asset::WSkeletonData* skeleton);
		void SetSearchInterval(float seconds) { m_SearchInterval = std::max(0.016f, seconds); }
		void SetInertialBlendDuration(float seconds) { m_InertialDuration = std::max(0.05f, seconds); }

		bool Update(float deltaSeconds, const MotionMatchingQuery& desiredTrajectory,
			const MotionMatchingWeights& weights, AnimPose& outPose);

		int32_t GetCurrentClipIndex() const { return m_CurrentClip; }
		float GetCurrentTime() const { return m_CurrentTime; }
		uint32_t GetSwitchCount() const { return m_SwitchCount; }
		float GetLastMatchCost() const { return m_LastMatchCost; }

	private:
		const MotionMatchingDatabase* m_Database = nullptr;
		const Asset::WSkeletonData* m_Skeleton = nullptr;
		int32_t m_CurrentClip = -1;
		float m_CurrentTime = 0.0f;
		float m_SearchTimer = 0.0f;
		float m_SearchInterval = 0.10f;
		float m_InertialDuration = 0.22f;
		uint32_t m_SwitchCount = 0;
		float m_LastMatchCost = 0.0f;
		AnimPose m_PrevPose;
		AnimPose m_PrevPrevPose;
		bool m_HasPrevPose = false;
		PoseInertializer m_Inertializer;
	};

	struct MotionMatchingAssetData
	{
		AssetId Identity;
		std::string Name { "MotionMatchingDB" };
		std::string SkeletonPath { "engine/models/characters/mannequin.wskeleton" };
		float SampleRate = 30.0f;
		MotionMatchingWeights Weights;
		std::vector<std::string> ClipPaths;
	};

	class WLD_API MotionMatchingIO
	{
	public:
		static bool ReadFile(const std::string& path, MotionMatchingAssetData& out, std::string* error = nullptr);
		static bool WriteFile(const std::string& path, const MotionMatchingAssetData& data, std::string* error = nullptr);
	};

	class Scene;

	class WLD_API MotionMatchingSystem
	{
	public:
		static void Update(Scene& scene, float deltaSeconds);
		static const std::vector<glm::mat4>* GetPalette(entt::entity entity);
		static std::string GetActiveClipName(entt::entity entity);
		static void ClearCache();
	};
}

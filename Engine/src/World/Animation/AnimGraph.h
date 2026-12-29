#pragma once

#include "World/Asset/WModelIO.h"
#include "World/Core/Export.h"
#include "World/Terrain/Terrain.h"
#include "World/Core/AssetRef.h"

namespace World
{
	enum class RootMotionMode : uint8_t
	{
		None = 0,
		Planar = 1,
		Full = 2
	};
}

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace World
{
	struct WLD_API JointTransform
	{
		glm::vec3 Translation { 0.0f };
		glm::quat Rotation { 1.0f, 0.0f, 0.0f, 0.0f };
		glm::vec3 Scale { 1.0f };

		glm::mat4 ToMatrix() const;
		static JointTransform Lerp(const JointTransform& a, const JointTransform& b, float factor);
	};

	struct WLD_API AnimPose
	{
		std::vector<JointTransform> Joints;
		glm::vec3 RootMotionDelta { 0.0f };
		glm::quat RootRotationDelta { 1.0f, 0.0f, 0.0f, 0.0f };

		static AnimPose Blend(const AnimPose& a, const AnimPose& b, float factor);
		static AnimPose LayeredBlend(const AnimPose& basePose, const AnimPose& layerPose,
			const std::vector<float>& boneMask, float weight);
		static AnimPose MakeAdditive(const AnimPose& targetPose, const AnimPose& referencePose);
		static AnimPose ApplyAdditive(const AnimPose& basePose, const AnimPose& additivePose,
			float weight, const std::vector<float>* boneMask = nullptr);
	};

	// Quintic polynomial C2-continuous critically-damped pose inertialization (Bollo / UE5 algorithm).
	class WLD_API PoseInertializer
	{
	public:
		struct JointOffset
		{
			glm::vec3 PosDir { 0.0f };
			float PosX0 = 0.0f;
			float PosV0 = 0.0f;
			float PosDuration = 0.0f;
			glm::vec3 RotAxis { 0.0f, 1.0f, 0.0f };
			float RotAngle0 = 0.0f;
			float RotVel0 = 0.0f;
			float RotDuration = 0.0f;
			glm::vec3 ScaleOffset { 0.0f };
		};

		void Capture(const AnimPose& prevPose, const AnimPose& prevPrevPose, float prevDt,
			const AnimPose& targetPose, float duration);
		void Apply(AnimPose& inOutTargetPose, float deltaSeconds);
		void Reset();
		bool IsActive() const { return m_Active; }
		float GetElapsed() const { return m_Elapsed; }
		float GetDuration() const { return m_Duration; }

		static float EvaluateQuinticDecay(float x0, float v0, float duration, float t);

	private:
		std::vector<JointOffset> m_Offsets;
		float m_Elapsed = 0.0f;
		float m_Duration = 0.0f;
		bool m_Active = false;
	};

	class WLD_API TwoBoneIK
	{
	public:
		static bool Solve(
			const glm::vec3& rootPos,
			const glm::vec3& midPos,
			const glm::vec3& endPos,
			const glm::vec3& targetPos,
			const glm::vec3& poleVector,
			glm::quat& outRootRot,
			glm::quat& outMidRot);
	};

	class WLD_API FootIK
	{
	public:
		static void SolveTerrainPlacement(
			const TerrainData& terrain,
			const glm::vec3& characterPos,
			const glm::vec3& characterForward,
			float footSpacing,
			float& outPelvisYOffset,
			float& outLeftFootYOffset,
			float& outRightFootYOffset,
			glm::vec3& outLeftNormal,
			glm::vec3& outRightNormal);
	};

	struct WLD_API BlendSample1D
	{
		float Value { 0.0f };
		std::string ClipName;
	};

	class WLD_API BlendSpace1D
	{
	public:
		void AddSample(float value, const std::string& clipName);
		void Clear() { m_Samples.clear(); }
		size_t GetSampleCount() const { return m_Samples.size(); }
		const std::vector<BlendSample1D>& GetSamples() const { return m_Samples; }

		void Evaluate(float param, size_t& outIdx0, size_t& outIdx1, float& outFactor) const;

	private:
		std::vector<BlendSample1D> m_Samples;
	};

	struct WLD_API BlendSample2D
	{
		glm::vec2 Point { 0.0f }; // x=Speed, y=Direction
		std::string ClipName;
	};

	struct WLD_API BlendTriangle2D
	{
		uint32_t A { 0 };
		uint32_t B { 0 };
		uint32_t C { 0 };
	};

	class WLD_API BlendSpace2D
	{
	public:
		void AddSample(const glm::vec2& point, const std::string& clipName);
		void Clear() { m_Samples.clear(); m_TrianglesDirty = true; }
		size_t GetSampleCount() const { return m_Samples.size(); }
		const std::vector<BlendSample2D>& GetSamples() const { return m_Samples; }

		const std::vector<BlendTriangle2D>& GetTriangles() const;

		void Evaluate(const glm::vec2& param, std::vector<std::pair<size_t, float>>& outWeights) const;

	private:
		void RebuildTriangulation() const;

		std::vector<BlendSample2D> m_Samples;
		mutable std::vector<BlendTriangle2D> m_Triangles;
		mutable bool m_TrianglesDirty { true };
	};

	enum class AnimStateKind : uint8_t
	{
		SingleClip = 0,
		BlendSpace1D = 1,
		BlendSpace2D = 2
	};

	struct WLD_API BoneMaskEntry
	{
		std::string BoneName;
		float Weight { 1.0f };
	};

	struct WLD_API AnimLayer
	{
		std::string Name;
		std::string ClipName;
		std::string WeightParameter;
		bool RecursiveMask { false };
		bool IsAdditive { false };
		std::string ReferenceClipName;
		std::vector<BoneMaskEntry> BoneMask;
	};

	struct WLD_API AnimMontageRequest
	{
		std::string ClipName;
		float BlendIn { 0.15f };
		float BlendOut { 0.20f };
		float PlayRate { 1.0f };
		float Weight { 1.0f };
		bool IsAdditive { false };
		bool RecursiveMask { true };
		std::string ReferenceClipName;
		std::vector<BoneMaskEntry> BoneMask;
	};

	struct WLD_API AnimTransition
	{
		std::string TargetState;
		float Duration { 0.2f };
		bool UseInertialization { false };
		std::string ConditionExpression;
		std::function<bool(const std::unordered_map<std::string, float>&)> Condition;
	};

	struct WLD_API AnimState
	{
		std::string Name;
		AnimStateKind Kind { AnimStateKind::SingleClip };
		std::string ClipName;
		BlendSpace1D Blend1D;
		BlendSpace2D Blend2D;
		std::string ParameterX { "Speed" };   // blend1d / blend2d
		std::string ParameterY { "Direction" }; // blend2d
		std::string SyncGroup;
		float Speed { 1.0f };
		bool Loop { true };

		std::vector<AnimTransition> Transitions;
	};

	class WLD_API AnimGraph
	{
	public:
		AnimGraph();
		~AnimGraph() = default;

		void AddState(const AnimState& state);
		void SetInitialState(const std::string& stateName);

		void SetFloat(const std::string& name, float value);
		float GetFloat(const std::string& name, float fallback = 0.0f) const;
		void SetBool(const std::string& name, bool value);
		bool GetBool(const std::string& name, bool fallback = false) const;
		const std::unordered_map<std::string, float>& GetParameters() const { return m_Parameters; }

		void Update(float deltaSeconds);

		bool EvaluatePose(const Asset::WModelData& model, AnimPose& outPose);

		bool EvaluatePalette(const Asset::WModelData& model, uint32_t skinIndex,
			std::vector<glm::mat4>& outPalette, glm::vec3& outRootMotionDelta);

		bool BuildPalette(const Asset::WModelData& model, uint32_t skinIndex,
			const AnimPose& pose, std::vector<glm::mat4>& outPalette) const;

		bool BuildPaletteAndNodeWorld(const Asset::WModelData& model, uint32_t skinIndex,
			const AnimPose& pose, std::vector<glm::mat4>& outPalette,
			std::vector<glm::mat4>& outNodeWorld) const;

		void PlayMontage(const AnimMontageRequest& request);
		void StopMontage(float blendOut = 0.15f);
		bool IsMontagePlaying() const { return m_MontageActive; }
		float GetMontageTime() const { return m_MontageTime; }
		const std::string& GetMontageClipName() const { return m_Montage.ClipName; }
		bool IsInertializing() const { return m_Inertializer.IsActive(); }
		void ConsumeTriggeredEvents(std::vector<std::pair<std::string, uint32_t>>& outEvents);

		const std::string& GetCurrentStateName() const { return m_CurrentStateName; }
		float GetTransitionProgress() const { return m_TransitionProgress; }
		float GetStateTime() const { return m_StateTime; }
		const std::string& GetTransitionTargetState() const { return m_TransitionTargetState; }
		bool IsInTransition() const { return m_InTransition; }

		void Clear();
		const std::map<std::string, AnimState>& GetStates() const { return m_States; }
		const AnimState* FindState(const std::string& name) const;
		bool RemoveState(const std::string& name);

		const std::vector<AnimLayer>& GetLayers() const { return m_Layers; }
		void SetLayers(std::vector<AnimLayer> layers) { m_Layers = std::move(layers); }
		void AddLayer(const AnimLayer& layer) { m_Layers.push_back(layer); }

		void SetModelHint(const std::string& logicalPath) { m_ModelHint = logicalPath; }
		const std::string& GetModelHint() const { return m_ModelHint; }

		void SetSkeleton(const AssetRef& skeleton) { m_Skeleton = skeleton; }
		const AssetRef& GetSkeleton() const { return m_Skeleton; }
		void SetSkeletonPath(const std::string& path) { m_SkeletonPath = path; }
		const std::string& GetSkeletonPath() const { return m_SkeletonPath; }

		void SetRootMotionMode(RootMotionMode mode) { m_RootMotionMode = mode; }
		RootMotionMode GetRootMotionMode() const { return m_RootMotionMode; }
		void SetGraphName(const std::string& name) { m_GraphName = name; }
		const std::string& GetGraphName() const { return m_GraphName; }
		uint32_t GetVersion() const { return m_Version; }
		void SetVersion(uint32_t v) { m_Version = v; }

		enum class AnimParameterType : uint8_t
		{
			Float = 0,
			Bool = 1
		};

		struct WLD_API AnimParameterDefinition
		{
			std::string Name;
			AnimParameterType Type { AnimParameterType::Float };
			float DefaultValue { 0.0f };
			float MinValue { 0.0f };
			float MaxValue { 1.0f };
			std::string Unit;
		};

		void SetParameterDefault(const std::string& name, float value);
		const std::map<std::string, float>& GetParameterDefaults() const { return m_ParameterDefaults; }

		void SetParameterDefinition(const AnimParameterDefinition& definition);
		bool RemoveParameterDefinition(const std::string& name);
		const AnimParameterDefinition* FindParameterDefinition(const std::string& name) const;
		const std::map<std::string, AnimParameterDefinition>& GetParameterDefinitions() const
		{
			return m_ParameterDefinitions;
		}
		AnimParameterType GetParameterType(const std::string& name,
			AnimParameterType fallback = AnimParameterType::Float) const;

		std::string SerializeText() const;
		bool LoadFromText(std::string text, std::string* error = nullptr);
		bool SaveToFile(const std::string& path) const;
		bool LoadFromFile(const std::string& path);
		bool SaveToFile(const std::string& path, std::string* error) const;
		bool LoadFromFile(const std::string& path, std::string* error);

	private:
		void SampleStatePose(const AnimState& state, float time, const Asset::WModelData& model, AnimPose& outPose) const;
		void EnsureTransitionConditions();

		std::map<std::string, AnimState> m_States;
		std::string m_CurrentStateName;
		std::string m_InitialStateName;
		std::string m_TransitionTargetState;

		float m_StateTime { 0.0f };
		float m_TransitionTargetTime { 0.0f };
		float m_TransitionDuration { 0.2f };
		float m_TransitionElapsed { 0.0f };
		float m_TransitionProgress { 0.0f };
		bool m_InTransition { false };

		std::vector<AnimLayer> m_Layers;
		std::string m_ModelHint;
		std::string m_GraphName;
		uint32_t m_Version { 1 };
		std::map<std::string, float> m_ParameterDefaults;
		std::map<std::string, AnimParameterDefinition> m_ParameterDefinitions;
		std::unordered_map<std::string, float> m_Parameters;

		AssetRef m_Skeleton;
		std::string m_SkeletonPath;
		RootMotionMode m_RootMotionMode { RootMotionMode::Planar };

		glm::vec3 m_TotalCycleDisplacement { 0.0f };
		bool m_LoopWrappedThisFrame { false };

		glm::vec3 m_LastRootPos { 0.0f };
		glm::quat m_LastRootRot { 1.0f, 0.0f, 0.0f, 0.0f };
		bool m_HaveRootSample { false };

		float m_LastDeltaSeconds { 1.0f / 60.0f };
		AnimPose m_PrevEvaluatedPose;
		AnimPose m_PrevPrevEvaluatedPose;
		bool m_HasPrevEvaluatedPose { false };
		bool m_PendingInertialCapture { false };
		float m_PendingInertialDuration { 0.2f };
		PoseInertializer m_Inertializer;

		AnimMontageRequest m_Montage;
		bool m_MontageActive { false };
		bool m_MontageStopping { false };
		float m_MontageTime { 0.0f };
		float m_MontageDuration { 0.0f };
		float m_MontageStopElapsed { 0.0f };
		float m_MontageStopDuration { 0.15f };

		std::unordered_map<std::string, float> m_SyncGroupPhases;
		std::vector<std::pair<std::string, uint32_t>> m_PendingEvents;
	};
}
